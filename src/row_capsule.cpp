#include "row_capsule.h"
#include "fused_state.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <future>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <utility>

namespace nodus {
namespace {
using instance_policy::CapsulePolicy;

// What a merged row could not put in its state: the last 16 bytes of it (fused_rows.h). A merged row that says nothing
// about it was built before it could.
std::string unsaved_in(const std::vector<uint8_t>& state) {
    uint64_t head = 0, tail[2] = {};
    if (state.size() < sizeof(head)) return {};
    std::memcpy(&head, state.data(), sizeof(head));
    if (head != fused::kStateMagic) return {};
    if (state.size() >= sizeof(head) + sizeof(tail)) std::memcpy(tail, state.data() + state.size() - sizeof(tail), sizeof(tail));
    if (tail[0] != fused::kUnsavedMagic) return "it was merged before it could say what it holds; merge it again";
    return tail[1] ? std::to_string(tail[1]) + " things inside it are not in its state" : std::string();
}

class RowCapsule final : public ITool {
    using Clock = std::chrono::steady_clock;
    struct Launch { RowInstance row{nullptr, [](ITool*) {}}; std::string error; };

public:
    RowCapsule(ITool& row, std::string library, std::vector<uint8_t> state, bool saved, uint64_t user, const CapsulePolicy& policy)
        : library_(std::move(library)), state_(std::move(state)), saved_(saved), user_(user), policy_(policy) {
        look(row);
        arrived_ = Clock::now();
        start_ = std::exchange(policy_.now, uint32_t(CapsulePolicy::nothing)) == CapsulePolicy::again;
    }
    ~RowCapsule() override { if (starting_.valid()) starting_.wait(); }

    const char* id_cstr() const noexcept override { return id_.c_str(); }
    const char* name_cstr() const noexcept override { return name_.c_str(); }
    ToolCaps caps() const override {
        switch (stands_.load(std::memory_order_acquire)) {
        case CapsulePolicy::dormant: return ToolCaps::Capsule | ToolCaps::CapsuleDormant;
        case CapsulePolicy::waking: return ToolCaps::Capsule | ToolCaps::CapsuleWaking;
        case CapsulePolicy::failed: return ToolCaps::Capsule | ToolCaps::CapsuleFailed;
        default: return ToolCaps::Capsule;
        }
    }
    void initialize(const ToolInitContext& c) override { user_ = reinterpret_cast<uintptr_t>(c.user); }
    void shutdown() override { const std::lock_guard lock(turn_); if (live_) live_->shutdown(); }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}

    void execute_stack(ToolStackContext& c) override {
        const std::lock_guard lock(turn_);
        c.succeeded = true;
        if (!c.row_ports || stands_ == CapsulePolicy::failed) return;
        const auto now = Clock::now();
        held_ += c.dt;
        const auto before = row_port_traffic(*c.row_ports, row_port_count());
        if (before.waiting > left_) { arrived_ = now; pending_ = true; }
        left_ = before.waiting;
        if (stands_ == CapsulePolicy::dormant) {
            held_ = std::min(held_, policy_.slow_ms / 1000.);
            if (pending_ || start_ || policy_.awake) wake();
            return;
        }
        if (stands_ == CapsulePolicy::waking) {
            if (starting_.wait_for(std::chrono::seconds(0)) != std::future_status::ready || !up()) return;
        }
        // With input it runs as often as it may; without, less often the longer nothing came.
        const auto ms = [](int64_t n) { return std::chrono::milliseconds(n); };
        const int64_t quiet = std::chrono::duration_cast<std::chrono::milliseconds>(now - arrived_).count();
        if (now < last_ + ms(pending_ ? policy_.fast_ms : std::clamp<int64_t>(quiet, policy_.fast_ms, policy_.slow_ms))) return;
        if (!pending_ && !policy_.awake && idle(quiet) && sleep(now)) return;
        const double dt = std::exchange(c.dt, std::exchange(held_, 0.));
        last_ = now;
        try { live_->execute_stack(c); }
        catch (const std::exception& e) { fail(e.what()); }
        c.dt = dt;
        const auto after = row_port_traffic(*c.row_ports, row_port_count());
        if (after.written != before.written) arrived_ = now;
        pending_ = after.waiting && after.waiting < before.waiting;      // it took some and left some: at once again
        left_ = after.waiting;
    }

    bool serialize(OutputArchive& out) const override {
        const std::lock_guard lock(turn_);
        if (live_) try { save(); } catch (const std::exception&) {}          // else as it last was
        return saved_ && (state_.empty() || out.write(state_.data(), state_.size()));
    }
    bool deserialize(InputArchive& in) override {
        const std::lock_guard lock(turn_);
        auto* memory = dynamic_cast<MemoryInputArchive*>(&in);
        if (!memory) return false;
        std::vector<uint8_t> state(memory->remaining());
        if (!state.empty() && !memory->read(state.data(), state.size())) return false;
        if (stands_ == CapsulePolicy::waking) { starting_.wait(); up(); }
        if (live_) {
            MemoryInputArchive again(state);
            if (!live_->deserialize(again)) return false;
            look(*live_);
        }
        state_ = std::move(state);
        saved_ = true;
        return true;
    }

    int32_t row_height_px() const override { return height_; }
    int32_t row_port_count() const override { return int32_t(ports_.size()); }
    ToolRowPort row_port(int32_t i) const override {
        if (i < 0 || size_t(i) >= ports_.size()) return {};
        auto p = ports_[size_t(i)].spec;
        p.name = ports_[size_t(i)].name.c_str();
        return p;
    }
    int32_t row_control_count() const override { return int32_t(controls_.size()); }
    ToolRowControl row_control(int32_t i) const override {
        if (i < 0 || size_t(i) >= controls_.size()) return {};
        auto c = controls_[size_t(i)].spec;
        c.label = controls_[size_t(i)].name.c_str();
        return c;
    }
    void on_row_control(int32_t id, const ToolRowControlEvent& event) override {
        const std::lock_guard lock(turn_);
        if (live_) { live_->on_row_control(id, event); look(*live_); return; }
        asked_.push_back({id, event});       // somebody works its controls: it wakes for that too
        start_ = true;
    }
    ToolTensorRole tensor_role() const override { return role_; }

    CapsulePolicy policy() const {
        auto p = policy_;
        p.now = CapsulePolicy::nothing;
        p.state = stands_.load(std::memory_order_acquire);
        return p;
    }
    bool set(const CapsulePolicy& p) {
        if (!p.ok()) return false;
        const std::lock_guard lock(turn_);
        policy_ = p;
        if (p.now == CapsulePolicy::rest) rest_ = true;
        else if (p.awake) rest_ = false;
        if (p.now == CapsulePolicy::again && stands_ == CapsulePolicy::failed) { says_.clear(); stands_ = CapsulePolicy::dormant; start_ = true; }
        return true;
    }
    int32_t look_again(bool ran) {
        const std::lock_guard lock(turn_);
        if (stands_ == CapsulePolicy::dormant && (start_ || policy_.awake)) wake();
        if (stands_ == CapsulePolicy::waking && (starting_.wait_for(std::chrono::seconds(0)) != std::future_status::ready || !up()))
            return stands_ == CapsulePolicy::waking ? 2 : -1;
        if (stands_ != CapsulePolicy::running) return -1;
        const auto now = Clock::now();
        const int64_t quiet = std::chrono::duration_cast<std::chrono::milliseconds>(now - arrived_).count();
        if (!ran && !pending_ && !policy_.awake && idle(quiet) && sleep(now)) return -1;
        return int32_t(std::clamp<int64_t>(pending_ || quiet < policy_.slow_ms ? policy_.fast_ms : 10, 1, 10));
    }
    CapsuleBefore before;
    std::string says() const { const std::lock_guard lock(turn_); return says_; }

private:
    template <class T> struct Named { T spec; std::string name; };
    void look(ITool& row) {
        const auto text = [](const char* s) { return std::string(s ? s : ""); };
        id_ = text(row.id_cstr()); name_ = text(row.name_cstr());
        height_ = row.row_height_px();
        role_ = row.tensor_role();
        ports_.clear(); controls_.clear();
        for (int32_t i = 0; i < row.row_port_count(); ++i) { const auto p = row.row_port(i); ports_.push_back({p, text(p.name)}); }
        for (int32_t i = 0; i < row.row_control_count(); ++i) { const auto c = row.row_control(i); controls_.push_back({c, text(c.label)}); }
    }
    void save() const { saved_ = whole_row_state(*live_, state_); }
    void wake() {
        stands_ = CapsulePolicy::waking;
        rest_ = start_ = false;
        // The one before has to be gone first: it may hold what there can be only one of, a listening port or a file.
        starting_ = std::async(std::launch::async, [library = library_, state = state_, saved = saved_, user = user_, ending = std::move(ending_)]() mutable {
            Launch l;
            try {
                if (ending.valid()) ending.wait();
                const auto process = start_row_process(library, l.error);
                if (!process) return l;
                l.row = row_apart(process);
                ToolInitContext c{};
                c.user = reinterpret_cast<void*>(static_cast<uintptr_t>(user));
                l.row->initialize(c);
                if (saved) {
                    MemoryInputArchive in(state);
                    if (!l.row->deserialize(in)) throw std::runtime_error("it does not take the state it had");
                }
            } catch (const std::exception& e) { l.error = e.what(); l.row.reset(); }
            catch (...) { l.error = "it failed while it started"; l.row.reset(); }
            return l;
        });
    }
    bool up() {
        Launch l = starting_.get();
        if (!l.row) { fail(l.error.empty() ? "it did not start" : l.error); return false; }
        live_ = std::move(l.row);
        stands_ = CapsulePolicy::running;
        arrived_ = Clock::now();
        try {
            for (const auto& [id, event] : std::exchange(asked_, {})) live_->on_row_control(id, event);
            look(*live_);
        } catch (const std::exception& e) { fail(e.what()); return false; }
        return true;
    }
    // Told to sleep, or nothing came or went for long. While a packet waits that it has not taken it goes on, slowly: what
    // holds it back, a full output perhaps, gives no sign when it is gone.
    bool idle(int64_t quiet) {
        if (rest_) return true;
        if (quiet < policy_.idle_ms) { says_.clear(); return false; }
        if (left_) says_ = std::to_string(left_) + " packets wait at its inputs, which it does not take";
        return !left_;
    }
    // Its state comes home and its program ends; false when it cannot yet.
    bool sleep(Clock::time_point now) {
        try { save(); } catch (const std::exception& e) { fail(e.what()); return true; }
        says_ = unsaved_in(state_);
        if (!says_.empty()) { arrived_ = now; rest_ = false; return false; }
        if (!saved_) says_ = "it saves no state, so it starts afresh each time it wakes";
        rest_ = false;
        end();
        stands_ = CapsulePolicy::dormant;
        return true;
    }
    void end() {
        if (live_) ending_ = std::async(std::launch::async, [row = std::make_shared<RowInstance>(std::move(live_))] { row->reset(); });
        live_ = RowInstance{nullptr, [](ITool*) {}};
    }
    void fail(const std::string& why) {
        says_ = why;
        end();
        pending_ = false;
        stands_ = CapsulePolicy::failed;
        std::fprintf(stderr, "[capsule] %s stands still: %s\n", id_.c_str(), why.c_str());
    }

    const std::string library_;
    mutable std::vector<uint8_t> state_;      // the row's, as it was last known
    mutable bool saved_;
    uint64_t user_;
    CapsulePolicy policy_;
    mutable std::mutex turn_;
    std::atomic<uint32_t> stands_{CapsulePolicy::dormant};
    std::string says_;
    RowInstance live_{nullptr, [](ITool*) {}};
    std::future<void> ending_;
    std::future<Launch> starting_;
    Clock::time_point arrived_{}, last_{};
    double held_ = 0.;                        // seconds of ticks it has not run for
    int64_t left_ = 0;                        // packets it was offered and has not taken
    bool pending_ = false;                    // packets it has not looked at since they came, or left for its next run
    bool rest_ = false, start_ = false;       // to sleep, or to wake, without waiting for the traffic
    std::vector<std::pair<int32_t, ToolRowControlEvent>> asked_;
    std::string id_, name_;
    int32_t height_ = 0;
    ToolTensorRole role_ = ToolTensorRole::Owner;
    std::vector<Named<ToolRowPort>> ports_;
    std::vector<Named<ToolRowControl>> controls_;
};
const RowCapsule* of(const ITool* row) { return dynamic_cast<const RowCapsule*>(row); }
}  // namespace

RowInstance row_capsule(ITool& row, std::string library, std::vector<uint8_t> state, bool saved, uint64_t user, const CapsulePolicy& policy) {
    return RowInstance(new RowCapsule(row, std::move(library), std::move(state), saved, user, policy), [](ITool* t) { delete t; });
}
bool whole_row_state(ITool& row, std::vector<uint8_t>& state) {
    MemoryOutputArchive out;
    bool saved = row.serialize(out);
    if (saved && !unsaved_in(out.bytes).empty()) {
        const uint64_t whole[2] = {fused::kWholeMagic, 0};
        std::vector<uint8_t> ask(sizeof(whole));
        std::memcpy(ask.data(), whole, sizeof(whole));
        MemoryInputArchive in(ask);
        out.bytes.clear();
        saved = row.deserialize(in) && row.serialize(out);
    }
    state = std::move(out.bytes);
    return saved;
}
std::string row_state_unsaved(const std::vector<uint8_t>& state) { return unsaved_in(state); }
bool is_row_capsule(const ITool* row) { return of(row) != nullptr; }
bool row_capsule_policy(const ITool* row, CapsulePolicy& out) { const auto* c = of(row); if (c) out = c->policy(); return c != nullptr; }
bool set_row_capsule_policy(ITool* row, const CapsulePolicy& policy) { auto* c = dynamic_cast<RowCapsule*>(row); return c && c->set(policy); }
int32_t row_capsule_look(ITool* row, bool ran) { auto* c = dynamic_cast<RowCapsule*>(row); return c ? c->look_again(ran) : -1; }
CapsuleBefore* row_capsule_before(ITool* row) { auto* c = dynamic_cast<RowCapsule*>(row); return c ? &c->before : nullptr; }
std::string row_capsule_says(const ITool* row) { const auto* c = of(row); return c ? c->says() : std::string(); }

}  // namespace nodus
