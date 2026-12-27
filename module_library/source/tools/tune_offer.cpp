// tune_offer: lets the peer of a link tune this graph (include/graph_tuning.h), and do nothing else. Ports: "orders" in from the
// link, "replies" out to it, "ask" out to the canvas's hook port and "answers" in from it; "may hold" in, U8: 1 the graph may be
// made to stand still, 0 not now; "held" out, U8: 1 when it does, 0 when it goes on; "findings" out, text.
// One order at a time: it is looked at, handed to the canvas in this row's own words where that matters, and the canvas's
// answer goes back as it came. An order that is not offered is answered with a refusal.
// Saved state: what is offered, where the kit's state is written, and the latest findings.
#include "graph_policy.h"
#include "graph_tuning.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "tool_api.h"

#include <algorithm>
#include <chrono>
#include <optional>
#include <string>
#include <vector>

namespace {

namespace hook = nodus::canvas_hook;
namespace policy = nodus::graph_policy;
namespace tuning = nodus::graph_tuning;

class TuneOfferTool final : public ITool {
public:
    using Clock = std::chrono::steady_clock;
    enum Pin { in_orders, out_replies, out_ask, in_answers, in_may_hold, out_held, out_findings, pins };
    const char* id_cstr() const noexcept override { return "nodus.tune.offer"; }
    const char* name_cstr() const noexcept override { return "May be tuned"; }
    ToolCaps caps() const override { return static_cast<ToolCaps>(0); }
    void initialize(const ToolInitContext& ctx) override {
        if (ctx.serialized_path && ctx.serialized_path[0]) {
            FileInputArchive in(ctx.serialized_path);
            if (in.ok()) deserialize(in);
        }
    }
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // "NTO1": may_hold, keep, the most seconds of a hold, then the link, the folder and the findings, each after its length.
    bool serialize(OutputArchive& out) const override {
        const uint32_t head[7] = {kMagic, may_hold_, keep_, most_, uint32_t(link_.size()), uint32_t(folder_.size()), uint32_t(findings_.size())};
        return out.write(head, sizeof(head)) && (link_.empty() || out.write(link_.data(), link_.size())) &&
               (folder_.empty() || out.write(folder_.data(), folder_.size())) && (findings_.empty() || out.write(findings_.data(), findings_.size()));
    }
    bool deserialize(InputArchive& in) override {
        uint32_t head[7]{};
        if (!in.read(head, sizeof(head)) || head[0] != kMagic || head[1] > 2 || head[2] > 1 || head[3] > 86400 || !head[4] || head[4] > 64 ||
            !head[5] || head[5] > 4096 || head[6] > kMostFindings) return false;
        std::string link(head[4], '\0'), folder(head[5], '\0'), findings(head[6], '\0');
        if (!in.read(link.data(), link.size()) || !in.read(folder.data(), folder.size()) || (!findings.empty() && !in.read(findings.data(), findings.size()))) return false;
        may_hold_ = head[1]; keep_ = head[2]; most_ = head[3];
        link_ = std::move(link); folder_ = std::move(folder);
        if (!findings.empty()) findings_ = std::move(findings);      // set up again, it still knows what it was told
        return true;
    }
    int32_t port_count() const override { return 0; }
    ToolPortSpec port_spec(int32_t) const override { return {}; }
    int32_t row_port_count() const override { return pins; }
    ToolRowPort row_port(int32_t i) const override {
        static constexpr const char* names[pins]{"orders", "replies", "ask", "answers", "may hold", "held", "findings"};
        if (i < 0 || i >= pins) return {};
        const bool in = i == in_orders || i == in_answers || i == in_may_hold;
        return {in ? ToolPortKind::Argument : ToolPortKind::Return, in ? 0.f : 1.f, .1f + .13f * float(i), names[i], 8};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        port_ = ctx.row_ports;
        if (!port_ || !port_->publish || !port_->consume || link_.empty()) return;
        uint64_t h = 0;
        size_t got = 0;
        while (port_->consume(port_->host, in_may_hold, &h, sizeof(h), &got) && got == sizeof(h)) {
            const auto said = bytes_of(h);
            if (!said.empty()) program_ = said[0] != 0;
            nodus_tensor_destroy(h);
        }
        for (;;) {
            if (reply_) {                                            // the link has not taken it yet
                if (!put(out_replies, reply_)) break;
                reply_ = 0;
            }
            if (!port_->consume(port_->host, in_answers, &h, sizeof(h), &got) || got != sizeof(h)) break;
            answered(h);
        }
        const auto now = Clock::now();
        if (asked_ && now - since_ > std::chrono::seconds(20)) asked_ = false;       // the canvas has nothing to say to it
        // The hold is over when nobody renewed it. The canvas lets go by itself; this only says so.
        if (held_ && now >= until_) went_on(now);
        if (held_ && !asked_ && !request_ && !allowed(now)) { request_ = tensor_of(hold(0, 0)); own_ = true; }
        if (!asked_ && !request_ && !reply_ && port_->consume(port_->host, in_orders, &h, sizeof(h), &got) && got == sizeof(h)) {
            order(bytes_of(h), now);
            nodus_tensor_destroy(h);
        }
        if (request_ && put(out_ask, request_)) { request_ = 0; asked_ = true; since_ = now; }
        if (tell_ && say(out_held, std::string(1, held_ ? char(1) : char(0)))) tell_ = false;
        if (news_ && say(out_findings, findings_)) news_ = false;
    }

private:
    static constexpr uint32_t kMagic = 0x314F544Eu;                  // "NTO1"
    static constexpr size_t kMostFindings = size_t(1) << 20;
    std::string link_, folder_, findings_;
    uint32_t may_hold_ = 0, keep_ = 0, most_ = 300;
    const ToolRowPortAccess* port_{};
    std::optional<bool> program_;                                    // what the program in the graph said last
    uint64_t request_{}, reply_{};                                   // made, and not taken yet
    bool asked_{}, own_{};                                           // the canvas is at it; and it was this row that asked
    Clock::time_point since_{}, until_{}, renewed_{}, rested_{};
    bool held_{}, tell_{}, news_{};
    double stood_{};                                                 // seconds of this hold and those just before it

    bool put(int pin, uint64_t h) { return port_->publish(port_->host, pin, &h, sizeof(h)) != 0; }
    bool say(int pin, const std::string& text) {                     // a port nobody has cabled hears nothing
        if (port_->connected && !port_->connected(port_->host, pin)) return true;
        const uint64_t t = tensor_of(std::vector<uint8_t>(text.begin(), text.end()));
        if (t && put(pin, t)) return true;
        if (t) nodus_tensor_destroy(t);
        return false;
    }
    static uint64_t tensor_of(const std::vector<uint8_t>& bytes) {
        const uint64_t shape[1] = {bytes.size()};
        const uint64_t t = bytes.empty() ? 0 : nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
        if (t) nodus_tensor_write(t, 0, bytes.data(), bytes.size());
        return t;
    }
    static std::vector<uint8_t> bytes_of(uint64_t h) {
        NodusTensorDesc d{};
        std::vector<uint8_t> b;
        if (!h || nodus_tensor_describe(h, &d) != NODUS_OK || d.dtype != NODUS_DTYPE_U8 || d.rank != 1 || d.total_bytes > (uint64_t(8) << 20)) return b;
        b.resize(size_t(d.total_bytes));
        if (nodus_tensor_read(h, 0, b.data(), b.size()) != int64_t(b.size())) b.clear();
        return b;
    }
    bool allowed(Clock::time_point now) const {
        const double all = stood_ + (held_ ? std::chrono::duration<double>(now - renewed_).count() : 0);
        return may_hold_ && all < double(most_) && program_.value_or(may_hold_ == uint32_t(tuning::MayHold::whenever_asked));
    }
    std::vector<uint8_t> hold(uint64_t tag, int32_t seconds) const {
        return hook::request(hook::Op::Hold, tag, -1, -1, seconds, -1, link_, nullptr, 0);
    }
    void went_on(Clock::time_point now) {
        stood_ += std::chrono::duration<double>(now - renewed_).count();
        held_ = false; tell_ = true; rested_ = now;
    }
    void answer(const hook::RequestHead& h, bool done, const std::string& why) {
        hook::Result r;
        r.op = h.op; r.tag = h.tag; r.status = done; r.value = done ? 1 : -1;
        std::vector<uint8_t> out(sizeof(r) + why.size());
        std::memcpy(out.data(), &r, sizeof(r));
        if (!why.empty()) std::memcpy(out.data() + sizeof(r), why.data(), why.size());
        reply_ = tensor_of(out);
    }
    void order(const std::vector<uint8_t>& bytes, Clock::time_point now) {
        hook::RequestHead h;
        std::string text;
        const uint8_t* data = nullptr;
        if (!hook::parse(bytes.data(), bytes.size(), h, text, data)) return;
        const auto pass = [&](std::vector<uint8_t> request) { request_ = tensor_of(request); own_ = false; };
        switch (hook::Op(h.op)) {
        case hook::Op::MeterEdges:
            return h.data_bytes || h.a < 0 || h.a > 1800 ? answer(h, false, "not for so long") : pass(hook::request(hook::Op::MeterEdges, h.tag, -1, -1, h.a, -1, "live page", nullptr, 0));
        case hook::Op::TimingSnapshot:
            return h.text_bytes || h.data_bytes ? answer(h, false, "not a request for a reading") : pass(bytes);
        case hook::Op::SetGraphPolicy: {
            policy::Policy p;
            if (!policy::decode(data, h.data_bytes, p)) return answer(h, false, "not a graph policy of this version");
            const auto command = policy::Command(p.head.command);
            if (command == policy::Command::confirm && !keep_) return answer(h, false, "what is found may not be kept");
            if (command == policy::Command::apply) {
                bool fine = p.head.trial_ticks > 0 && p.head.trial_ticks <= uint32_t(tuning::kLongestTrial) && p.paths.empty();
                for (const auto& t : p.tables) fine = fine && t.paused == policy::kLeave && t.guard == policy::kLeave && t.level == policy::kLeave && t.budget == policy::kLeave;
                if (!fine) return answer(h, false, "a change is offered only on trial, and only of how tables run");
            }
            return pass(bytes);
        }
        case hook::Op::FuseGroup: {
            if (h.b != tuning::kOriginalTables || h.data_bytes || h.text_bytes || h.a < 0 || h.a > tuning::kLongestLease)
                return answer(h, false, "only a request for the original tables is offered");
            const bool allowed_to_restore = may_hold_ && program_.value_or(may_hold_ == uint32_t(tuning::MayHold::whenever_asked));
            const int32_t seconds = h.a && !allowed_to_restore ? -1 : h.a;
            return pass(hook::request(hook::Op::FuseGroup, h.tag, -1, -1, seconds, h.b, link_, nullptr, 0));
        }
        case hook::Op::InstanceKit:
            if (h.data_bytes || h.a < 0 || h.a > 3) return answer(h, false, "no such part of the kit");
            return pass(hook::request(hook::Op::InstanceKit, h.tag, -1, h.row, h.a, h.b, h.a ? "" : folder_, nullptr, 0));
        case hook::Op::Hold:
            if (h.a <= 0) return pass(hold(h.tag, 0));
            if (!held_ && std::chrono::duration<double>(now - rested_).count() > stood_) stood_ = 0;     // it has gone on for as long as it stood
            if (!allowed(now)) return answer(h, false, !may_hold_ ? "it may not be held" : stood_ >= double(most_) ? "it has stood long enough" : "not now");
            return pass(hold(h.tag, std::min(h.a, tuning::kLongestLease)));
        case hook::Op::Findings:
            if (h.data_bytes || text.empty() || text.size() > kMostFindings) return answer(h, false, "no findings");
            findings_ = std::move(text);
            news_ = true;
            return answer(h, true, {});
        default:
            return answer(h, false, "not offered");
        }
    }
    void answered(uint64_t h) {
        hook::Result r;
        const bool read = nodus_tensor_read(h, 0, &r, sizeof(r)) == int64_t(sizeof(r));
        const auto now = Clock::now();
        if (read && r.op == uint32_t(hook::Op::Hold) && r.status == 1) {
            if (r.value > 0) {
                if (held_) stood_ += std::chrono::duration<double>(now - renewed_).count();
                else tell_ = true;
                held_ = true; renewed_ = now; until_ = now + std::chrono::seconds(r.value);
            } else if (held_) went_on(now);
        }
        asked_ = false;
        if (own_) { own_ = false; nodus_tensor_destroy(h); }
        else reply_ = h;
    }
};

}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new TuneOfferTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
