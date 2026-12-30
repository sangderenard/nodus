// exec_row_tool: a tool row that owns one external native program and passes byte spans through it.
//
// With a compressor as its program this is the byte-span compressor in waiting: a child is already started and
// waiting on its input, the row does nothing while its stack holds no span, and a span that arrives is handed to the
// waiting child at once while the next child is started behind it.
//
// Stack currency is the ordinary one for plugin rows: an AbstractTensorHandle (VT_ABSTRACT_TENSOR). A span is a
// tensor's payload, whatever its dtype and shape; what comes back is a rank-1 U8 tensor. As with every tensor row the
// input handle is taken from the stack and not destroyed (its producer owns it; the row copies the bytes in the same
// tick), and the output handle belongs to whoever takes it from the stack. For those handles to reach the row the
// module's stack contract must be AbstractTensorPointer and its edges typed, as for any tensor row.
//
// The row never blocks the tick. Each execute_stack:
//   1. collects what its children have written; a child that has exited makes one finished span,
//   2. takes every span handle on top of the stack (none is the normal case, and costs nothing),
//   3. pushes at most one finished span, oldest first (its one declared return).
// Spans come back in the order they went in, however long each took.
//
// The program is held to the rules in exec_pipe.h (never Git, never a working directory inside the core) against the
// core the HOST declared (exec_row.h), and a refused or missing program refuses the span: the handle is put back and
// ToolStackContext::succeeded is cleared, so the rows after this one do not take the stack for a result. A child that
// fails is answered with an empty span (a rank-1 U8 tensor of zero bytes) in its place, so every span that went in
// gets exactly one answer, in order; the tick that finds the failure is refused the same way and the reason goes to
// the host log, and the empty span is pushed on a later tick. If even the empty span cannot be made (the tensor
// arena refuses it), the failed span keeps its place at the front and the next tick tries again; the spans behind it
// wait, so the answers stay in order, and the host log says so once for that span, however often the row is ticked.
//
// Settings are the tool's own saved state (exec_row.h), read from ToolInitContext::serialized_path.
#include "exec_row.h"
#include "encapsidation.h"
#include "instance_policy.h"

#include "common/tensors/abstraction/abstract_tensor_handle.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "tool_api.h"
#include "value_types.h"

#include <cstdio>
#include <deque>
#include <memory>
#include <string>
#include <vector>

namespace {

HostAPI* g_host = nullptr;

#if defined(NODUS_EXEC_ROW_FAULTS)
// Fault injection, compiled only into the exec_row test project (tools/exec_row): while it is above zero, making an
// empty answer fails as an arena that is out of room would.
int g_fail_empty_answers = 0;
#endif

// The answer to a span whose program failed: a rank-1 U8 tensor of zero bytes; 0 when it cannot be made.
uint64_t make_empty_answer() {
#if defined(NODUS_EXEC_ROW_FAULTS)
    if (g_fail_empty_answers > 0) { --g_fail_empty_answers; return 0; }
#endif
    const uint64_t none[1] = {0};
    return nodus_tensor_create(NODUS_DTYPE_U8, 1, none);
}

class ExecRowTool : public ITool {
public:
    const char* id_cstr() const noexcept override { return "exec_row"; }
    const char* name_cstr() const noexcept override { return "Exec"; }

    void initialize(const ToolInitContext& ctx) override {
        if (ctx.serialized_path && ctx.serialized_path[0] != '\0') {
            FileInputArchive in(ctx.serialized_path);
            if (in.ok()) deserialize(in);
        }
    }

    void shutdown() override {
        capsule_.reset();
        waiting_.reset();
        working_.clear();
        queued_.clear();
        for (uint64_t handle : ready_) nodus_tensor_destroy(handle);
        ready_.clear();
    }

    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}

    ToolCaps caps() const override { return capsule_caps_.load(std::memory_order_relaxed); }
    int32_t row_port_count() const override { return settings_.capsule_bytes ? 2 : 0; }
    ToolRowPort row_port(int32_t i) const override {
        if (settings_.capsule_bytes && (i == 0 || i == 1))
            return {i == 0 ? ToolPortKind::Argument : ToolPortKind::Return,
                    float(i), .5f, i == 0 ? "turn" : "result", settings_.capsule_bytes};
        return {};
    }
    int32_t port_count() const override { return settings_.capsule_bytes ? 0 : settings_.stream ? 1 : 2; }
    ToolPortSpec port_spec(int32_t idx) const override {
        if (idx == 0) return {ToolPortKind::Argument, 1};
        if (idx == 1 && !settings_.stream) return {ToolPortKind::Return, 1};
        return {};
    }

    bool serialize(OutputArchive& out) const override {
        // The host declaration is the authority for which executable may run. A capsule saves how it sleeps, and nothing else.
        if (!settings_.capsule_bytes) return nodus::exec::write_settings(out, settings_);
        using Policy = nodus::instance_policy::CapsulePolicy;
        Policy p;
        p.changed = policy_changed_; p.awake = awake_;
        p.fast_ms = settings_.capsule_fast_ms; p.slow_ms = settings_.capsule_slow_ms; p.idle_ms = settings_.capsule_idle_ms;
        const auto caps = capsule_caps_.load(std::memory_order_relaxed);
        const auto has = [&](ToolCaps c) { return (caps & c) != ToolCaps::None; };
        p.state = has(ToolCaps::CapsuleFailed) ? Policy::failed : has(ToolCaps::CapsuleWaking) ? Policy::waking : has(ToolCaps::CapsuleDormant) ? Policy::dormant : Policy::running;
        return out.write(&p, sizeof(p));
    }

    bool deserialize(InputArchive& in) override {
        if (settings_.capsule_bytes) {
            nodus::instance_policy::CapsulePolicy p;
            if (!in.read(&p, sizeof(p)) || !p.ok()) return false;
            if (!p.changed) return true;                         // as the host declares it, whatever that was when it was saved
            policy_changed_ = true; awake_ = p.awake != 0;
            settings_.capsule_fast_ms = p.fast_ms; settings_.capsule_slow_ms = p.slow_ms; settings_.capsule_idle_ms = p.idle_ms;
            if (p.now == p.rest && capsule_) capsule_->rest();
            if (p.now == p.again && capsule_ && capsule_->state() == nodus::exec::Encapsidation::State::Failed) {
                capsule_ = std::make_unique<nodus::exec::Encapsidation>();
                capsule_caps_.store(ToolCaps::Capsule | ToolCaps::CapsuleDormant, std::memory_order_relaxed);
            }
            return true;
        }
        nodus::exec::RowSettings read;
        if (!nodus::exec::read_settings(in, read)) return false;
        configure(std::move(read));
        return true;
    }

    // The row's settings, replacing whatever it had. A declared row is given its settings this way when it is made.
    void configure(nodus::exec::RowSettings settings) {
        shutdown();
        settings_ = std::move(settings);
        refused_.clear();
        capsule_caps_.store(ToolCaps::None, std::memory_order_relaxed);
        if (settings_.capsule_bytes) {
            if (nodus::exec::row_program(settings_, capsule_program_, refused_)) {
                capsule_ = std::make_unique<nodus::exec::Encapsidation>();
                capsule_caps_.store(ToolCaps::Capsule | ToolCaps::CapsuleDormant, std::memory_order_relaxed);
            } else {
                capsule_caps_.store(ToolCaps::Capsule | ToolCaps::CapsuleFailed, std::memory_order_relaxed);
                report(refused_);
            }
        } else keep_one_waiting();
    }

    void execute_stack(ToolStackContext& ctx) override {
        if (settings_.capsule_bytes) {
            if (capsule_) execute_capsule(ctx);
            else ctx.succeeded = false;
            return;
        }
        if (!ctx.stack.raw) return;
        if (settings_.stream) { execute_stream(ctx); return; }
        RawStackFrame& frame = *ctx.stack.raw;
        if (!collect()) ctx.succeeded = false;

        // Every span on top of the stack, in the order they were pushed.
        std::vector<nodus::tensors::AbstractTensorHandle> arrived;
        nodus::tensors::AbstractTensorHandle handle{};
        while (raw_stack_pop_abstract_tensor(frame, handle)) arrived.push_back(handle);
        if (!arrived.empty()) {
            // All of them or none: nothing is queued until every one has been read and a program may start.
            std::vector<std::string> spans(arrived.size());
            bool taken = keep_one_waiting();
            const bool startable = taken;
            for (size_t i = arrived.size(); taken && i-- > 0;) taken = read_span(arrived[i], spans[arrived.size() - 1 - i]);
            if (!taken) {
                for (size_t back = arrived.size(); back-- > 0;) raw_stack_push_abstract_tensor(frame, arrived[back]);   // as it was
                ctx.succeeded = false;
                report(startable ? "a handle on the stack is not a readable tensor" : refused_);
                return;
            }
            for (std::string& span : spans) queued_.push_back(std::move(span));
            feed();
        }

        if (ctx.succeeded && !ready_.empty()) {
            nodus::tensors::AbstractTensorHandle out{};
            out.id = ready_.front();
            if (raw_stack_push_abstract_tensor(frame, out)) ready_.pop_front();
        }
    }

private:
    void execute_capsule(ToolStackContext& ctx) {
        const auto* ports = ctx.row_ports;
        if (!ports || !ports->consume || !ports->publish) { ctx.succeeded = false; return; }
        const size_t size = settings_.capsule_bytes;
        using Capsule = nodus::exec::Encapsidation;
        const auto now = Capsule::Clock::now();
        const Capsule::Timing timing{settings_.capsule_fast_ms, settings_.capsule_slow_ms, settings_.capsule_idle_ms, awake_};
        if (const auto* answer = capsule_->reply(size); answer && ports->publish(ports->host, 1, answer->data(), answer->size()))
            capsule_->delivered();
        if (capsule_->wants_input()) {
            input_.resize(size);
            size_t used = 0;
            if (ports->consume(ports->host, 0, input_.data(), size, &used)) {
                if (used != size) { report("capsule input does not match its fixed frame"); ctx.succeeded = false; return; }
                capsule_->accept(input_, now, timing);
            }
        }
        capsule_->poll(capsule_program_, size, timing, now);
        auto caps = ToolCaps::Capsule;
        switch (capsule_->state()) {
        case Capsule::State::Dormant: caps = caps | ToolCaps::CapsuleDormant; break;
        case Capsule::State::Waking: caps = caps | ToolCaps::CapsuleWaking; break;
        case Capsule::State::Failed:
            if ((capsule_caps_.load(std::memory_order_relaxed) & ToolCaps::CapsuleFailed) == ToolCaps::None)
                report(capsule_->error());
            caps = caps | ToolCaps::CapsuleFailed;
            ctx.succeeded = false;
            break;
        default: break;
        }
        capsule_caps_.store(caps, std::memory_order_relaxed);
    }

    struct Work {
        std::unique_ptr<nodus::exec::Child> child;
        std::string out;
        bool failed = false;     // its answer is the empty span; the failure is in the host log already
        bool owed_said = false;  // the host log already says that its empty answer could not be made yet
    };

    // A child started and waiting on its input, so a span never waits for a process to start.
    bool keep_one_waiting() {
        if (waiting_) return true;
        nodus::exec::Program program;
        if (!nodus::exec::row_program(settings_, program, refused_)) return false;
        auto child = std::make_unique<nodus::exec::Child>();
        if (!child->start(program, refused_, settings_.stream)) return false;
        waiting_ = std::move(child);
        return true;
    }

    static bool read_span(nodus::tensors::AbstractTensorHandle handle, std::string& span) {
        // The payload as the descriptor counts it. A mapping's length is the arena lease, which is rounded up.
        NodusTensorDesc desc{};
        if (handle.id == 0 || nodus_tensor_describe(handle.id, &desc) != NODUS_OK) return false;
        span.assign(static_cast<size_t>(desc.total_bytes), '\0');
        return span.empty() ||
               nodus_tensor_read(handle.id, 0, span.data(), span.size()) == static_cast<int64_t>(span.size());
    }

    void execute_stream(ToolStackContext& ctx) {
        RawStackFrame& frame = *ctx.stack.raw;
        if (waiting_ && !waiting_->running()) {
            const int code = waiting_->exit_code();
            waiting_.reset();
            ctx.succeeded = false;
            report("stream program ended with exit code " + std::to_string(code));
        }
        std::vector<nodus::tensors::AbstractTensorHandle> arrived;
        nodus::tensors::AbstractTensorHandle handle{};
        while (raw_stack_pop_abstract_tensor(frame, handle)) arrived.push_back(handle);
        if (arrived.empty()) return;
        std::vector<std::string> spans(arrived.size());
        bool accepted = keep_one_waiting();
        for (size_t i = arrived.size(); accepted && i-- > 0;)
            accepted = read_span(arrived[i], spans[arrived.size() - 1 - i]);
        if (accepted) accepted = waiting_->try_send_many(spans, settings_.queue_bytes);
        if (!accepted) {
            for (size_t back = arrived.size(); back-- > 0;) raw_stack_push_abstract_tensor(frame, arrived[back]);
            ctx.succeeded = false;
            report(waiting_ ? "stream input queue is full or a tensor is unreadable" : refused_);
        }
    }

    // Queued spans go to children, oldest first, while fewer than most_at_once are working.
    void feed() {
        while (!queued_.empty() && working_.size() < settings_.most_at_once && keep_one_waiting()) {
            Work work;
            work.child = std::move(waiting_);
            work.child->send(std::move(queued_.front()));
            work.child->finish_input();
            queued_.pop_front();
            working_.push_back(std::move(work));
            keep_one_waiting();
        }
    }

    // False when this call found a child that failed; the reason is reported once. A failed span is answered with an
    // empty span in its place. When even that cannot be made, the span stays at the front, owed its answer, and the
    // next call tries again; the spans behind it wait, so every span gets exactly one answer, in order.
    bool collect() {
        bool all_good = true;
        for (Work& work : working_) work.child->take(work.out);
        while (!working_.empty() && working_.front().child->finished()) {
            Work& done = working_.front();
            done.child->take(done.out);
            const int code = done.child->exit_code();
            uint64_t made = 0;
            if (!done.failed && code == 0) {
                const uint64_t shape[1] = {static_cast<uint64_t>(done.out.size())};
                made = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
                if (made && !done.out.empty() &&
                    nodus_tensor_write(made, 0, done.out.data(), done.out.size()) != static_cast<int64_t>(done.out.size())) {
                    nodus_tensor_destroy(made);
                    made = 0;
                }
            }
            if (!made && !done.failed) {
                done.failed = true;
                all_good = false;
                report(code == 0 ? "the result could not be made into a tensor; its span is answered empty"
                                 : "the program ended with exit code " + std::to_string(code) + "; its span is answered empty");
            }
            if (!made) {
                // The span still gets its one answer, in its place: zero bytes. Whoever waits on it (a decoder's
                // caller, a consumer pairing answers with requests) learns that nothing was made, instead of waiting
                // for an answer that never comes.
                made = make_empty_answer();
                if (!made) {
                    if (!done.owed_said) {
                        done.owed_said = true;
                        report("no empty answer could be made yet; the failed span keeps its place and is answered on a later tick");
                    }
                    break;      // the spans behind it wait: answers stay in order
                }
            }
            ready_.push_back(made);
            working_.pop_front();
        }
        feed();
        return all_good;
    }

    void report(const std::string& why) {
        if (g_host) g_host->log(("exec row: " + why).c_str());
        else std::fprintf(stderr, "exec row: %s\n", why.c_str());      // compiled into the image: no plugin host
    }

    nodus::exec::RowSettings settings_;
    nodus::exec::Program capsule_program_;
    std::unique_ptr<nodus::exec::Encapsidation> capsule_;
    bool policy_changed_ = false, awake_ = false;     // an administrator's (instance_policy.h), over the host's declaration
    std::atomic<ToolCaps> capsule_caps_{ToolCaps::None};
    std::string input_;
    std::unique_ptr<nodus::exec::Child> waiting_;
    std::deque<std::string> queued_;     // spans that arrived while most_at_once children were working
    std::deque<Work> working_;           // oldest first
    std::deque<uint64_t> ready_;         // finished spans not yet pushed, oldest first
    std::string refused_;
};

} // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new ExecRowTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* tool) { delete tool; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
#if defined(NODUS_EXEC_ROW_FAULTS)
// Test only: the next `count` empty answers fail to be made (0 clears it).
extern "C" NODUS_PLUGIN_EXPORT void exec_row_fail_empty_answers(int count) { g_fail_empty_answers = count; }
#endif
#if !defined(NODUS_PLUGIN_COMPOSITE)
extern "C" NODUS_PLUGIN_EXPORT int plugin_init(HostAPI* host) { g_host = host; return 1; }
extern "C" NODUS_PLUGIN_EXPORT void plugin_shutdown() { g_host = nullptr; }
#endif
