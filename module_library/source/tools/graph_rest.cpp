// graph_rest: some of its canvas's tables rest while nobody looks at this graph, and go on when somebody does. The looking is
// known already: a graph page or a linked instance that wants readings holds the canvas's meter for a while each time it asks
// (canvas_hook.h Watched). A table that sends packets only while somebody is there, a game window's input, can count as well.
//
// It asks twice a second, on a clock of its own and never on the tick, and that is all it does while everything rests. What it
// pauses it notes by name and lets go on again; a table somebody else switched off stays off.
//
// Something that works only for a viewer who is there, a camera for its window, is told on the "viewer" port: one packet when
// somebody looks and that window (the "by" tables) is not sending, another when nobody looks any more.
//
// Ports: "answers" in and "requests" out, cabled to a hook port of the top canvas, and "viewer" out. Saved as text: "nodus graph
// rest 1", then "rest <table>", "by <table>", "come <bytes in hex>", "gone <bytes in hex>" and "resting <table>" lines.
#include "canvas_hook.h"
#include "graph_peer.h"
#include "tool_api.h"

#include <chrono>
#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

namespace nodus::work {

class GraphRestTool final : public ITool {
    using Clock = std::chrono::steady_clock;
public:
    const char* id_cstr() const noexcept override { return "nodus.graph.rest"; }
    const char* name_cstr() const noexcept override { return "Rests until watched"; }
    ToolCaps caps() const override { return static_cast<ToolCaps>(0); }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override {
        std::string all = kHead + tables_;
        if (!come_.empty()) all += "come " + come_ + "\n";
        if (!gone_.empty()) all += "gone " + gone_ + "\n";
        std::istringstream in(resting_);
        for (std::string l; std::getline(in, l);) all += "resting " + l + "\n";
        const uint64_t n = all.size();
        return out.write(&n, sizeof(n)) && out.write(all.data(), all.size());
    }
    bool deserialize(InputArchive& in) override {
        uint64_t n = 0;
        if (!in.read(&n, sizeof(n)) || n > 65536) return false;
        std::string all(size_t(n), '\0');
        if (!in.read(all.data(), all.size()) || all.compare(0, std::string(kHead).size(), kHead)) return false;
        std::istringstream lines(all.substr(std::string(kHead).size()));
        std::string tables, resting;
        for (std::string l; std::getline(lines, l);) {
            if (l.rfind("rest ", 0) == 0 || l.rfind("by ", 0) == 0) tables += l + "\n";
            else if (l.rfind("come ", 0) == 0) come_ = l.substr(5);
            else if (l.rfind("gone ", 0) == 0) gone_ = l.substr(5);
            else if (l.rfind("resting ", 0) == 0) resting += l.substr(8) + "\n";
            else return false;
        }
        tables_ = tables;
        // Settings given again while it runs say nothing about what rests: that is still so.
        if (!resting.empty()) { resting_ = resting; rests_ = true; }
        return true;
    }
    int32_t port_count() const override { return 0; }
    ToolPortSpec port_spec(int32_t) const override { return {}; }
    int32_t row_port_count() const override { return 3; }
    ToolRowPort row_port(int32_t i) const override {
        if (i == 0) return {ToolPortKind::Argument, 0.f, .5f, "answers", 8};
        if (i == 1) return {ToolPortKind::Return, 1.f, .5f, "requests", 8};
        if (i == 2) return {ToolPortKind::Return, 1.f, .8f, "viewer", uint32_t(come_.size() / 2)};
        return {};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        const auto* ports = ctx.row_ports;
        if (!ports || !ports->consume || !ports->publish || tables_.empty()) return;
        const auto now = Clock::now();
        uint64_t h = 0;
        for (size_t n = 0; ports->consume(ports->host, 0, &h, sizeof(h), &n) && n == sizeof(h) && h;) { hear(h, now); nodus_tensor_destroy(h); }
        tell(*ports, now);
        if (asked_ && now - asked_at_ < std::chrono::seconds(3)) return;      // one that was lost is asked again
        const bool want = knows_ && now < until_, turn = knows_ && want == rests_;
        if (!turn && now - asked_at_ < std::chrono::milliseconds(500)) return;
        doing_ = !turn ? 0 : want ? 2 : 1;
        const auto bytes = canvas_hook::request(canvas_hook::Op::Watched, ++tag_, -1, -1, doing_, 0, tables_, resting_.data(), resting_.size());
        const uint64_t t = graph_peer::tensor_of(bytes.data(), bytes.size());
        asked_at_ = now;
        asked_ = t && ports->publish(ports->host, 1, &t, sizeof(t));
        if (t && !asked_) nodus_tensor_destroy(t);
    }
private:
    void tell(const ToolRowPortAccess& ports, Clock::time_point now) {
        if (come_.empty() || !knows_) return;
        const bool window = now < window_until_;
        const int want = now >= until_ ? 0 : window ? 2 : 1;                    // nobody, a viewer here, the window itself
        if (want == told_) return;
        if (want == 2) { told_ = 2; return; }                                  // it speaks for itself
        const auto& hex = want ? come_ : gone_;
        std::vector<uint8_t> packet(hex.size() / 2);
        for (size_t i = 0; i < packet.size(); ++i) packet[i] = uint8_t(std::strtoul(hex.substr(2 * i, 2).c_str(), nullptr, 16));
        if (packet.empty() || ports.publish(ports.host, 2, packet.data(), packet.size())) told_ = want;
    }
    void hear(uint64_t h, Clock::time_point now) {
        NodusTensorDesc d{};
        canvas_hook::Result r;
        if (nodus_tensor_describe(h, &d) != NODUS_OK || d.total_bytes < sizeof(r) || d.total_bytes > (1u << 20)) return;
        std::string all(size_t(d.total_bytes), '\0');
        if (nodus_tensor_read(h, 0, all.data(), all.size()) != int64_t(all.size())) return;
        std::memcpy(&r, all.data(), sizeof(r));
        if (r.op != uint32_t(canvas_hook::Op::Watched) || r.tag != tag_ || !asked_) return;
        asked_ = false;
        if (r.status != 1) return;
        std::istringstream lines(all.substr(sizeof(r)));
        std::string resting;
        uint64_t moved = moved_;
        for (std::string l; std::getline(lines, l);) {
            if (l.rfind("moved ", 0) == 0) moved = std::strtoull(l.c_str() + 6, nullptr, 10);
            else if (l.rfind("resting ", 0) == 0) resting += l.substr(8) + "\n";
        }
        if (r.value > 0) until_ = std::max(until_, now + std::chrono::milliseconds(r.value));
        if (knows_ && moved != moved_) { until_ = std::max(until_, now + std::chrono::seconds(10)); window_until_ = now + std::chrono::seconds(2); }
        moved_ = moved;
        knows_ = true;
        if (doing_) { rests_ = doing_ == 1; resting_ = resting; }
    }
    static constexpr const char* kHead = "nodus graph rest 1\n";
    std::string come_, gone_;
    int told_ = -1;
    Clock::time_point window_until_{};
    std::string tables_, resting_;                 // as they are asked with; those this row has paused, a line each
    bool rests_ = false, asked_ = false, knows_ = false;
    int32_t doing_ = 0;
    uint64_t tag_ = 0, moved_ = 0;
    Clock::time_point asked_at_{}, until_{};
};

}  // namespace nodus::work

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new nodus::work::GraphRestTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* tool) { delete tool; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
