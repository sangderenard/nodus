// graph_view_peer: looks at the graph of the instance at the other end of a link (graph_peer.h). It stands above the
// link's bulk send row. Ports: "answers" in, "report" out to the canvas's hook port, "receipts" in from it. It
// sends one Look a period; each snapshot goes, unread, to the report under this row's
// name for the peer. While nobody has the peer on the page here (canvas_hook.h Watched) a Look asks for no readings, so
// what rests over there until it is watched (graph_rest.cpp) goes on resting. An order this instance has for that one
// (canvas_hook.h PeerPolicy) goes over between two Looks, and its answer comes back the same way. Saved state: the name and the period.
#include "graph_peer.h"
#include "tool_api.h"
#include "value_types.h"

#include <algorithm>
#include <chrono>
#include <string>

namespace {

namespace hook = nodus::canvas_hook;
namespace peer = nodus::graph_peer;

class GraphViewPeerTool final : public ITool {
public:
    using Clock = std::chrono::steady_clock;
    explicit GraphViewPeerTool(const char* id = "graph_view_peer") : id_(id) {}
    const char* id_cstr() const noexcept override { return id_; }
    const char* name_cstr() const noexcept override { return "Look at a linked graph"; }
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
    bool serialize(OutputArchive& out) const override {
        const uint32_t head[4] = {kMagic, 1, period_ms_, uint32_t(name_.size())};
        return out.write(head, sizeof(head)) && out.write(name_.data(), name_.size());
    }
    bool deserialize(InputArchive& in) override {
        uint32_t head[4]{};
        if (!in.read(head, sizeof(head)) || head[0] != kMagic || head[1] != 1 || head[2] < 500 || head[2] > 600000 ||
            !head[3] || head[3] > 200) return false;
        std::string name(head[3], '\0');
        if (!in.read(name.data(), name.size())) return false;
        period_ms_ = head[2];
        name_ = std::move(name);
        return true;
    }
    int32_t port_count() const override { return 0; }
    ToolPortSpec port_spec(int32_t) const override { return {}; }
    int32_t row_port_count() const override { return 3; }
    ToolRowPort row_port(int32_t i) const override {
        switch (i) {
            case 0: return {ToolPortKind::Argument, 0.f, .25f, "answers", 8};
            case 1: return {ToolPortKind::Return, 1.f, .5f, "report", 8};
            case 2: return {ToolPortKind::Argument, 0.f, .75f, "receipts", 8};
            default: return {};
        }
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        const auto* ports = ctx.row_ports;
        if (!ctx.stack.raw || !ports || !ports->publish || !ports->consume || !ports->can_publish || name_.empty()) return;
        uint64_t h = 0;
        size_t got = 0;
        while (ports->consume(ports->host, 2, &h, sizeof(h), &got) && got == sizeof(h)) {
            hook::Result r;     // whether somebody here wants to see what that one's cables carry
            if (nodus_tensor_read(h, 0, &r, sizeof(r)) == int64_t(sizeof(r)) && r.op == uint32_t(hook::Op::EdgeSamples)) columns_ = r.status == 1 ? r.value : 0;
            else if (r.magic == hook::kResultMagic && r.op == uint32_t(hook::Op::PeerPolicy)) {
                NodusTensorDesc d{};
                if (r.status == 1 && r.value > 0 && nodus_tensor_describe(h, &d) == NODUS_OK && d.total_bytes > sizeof(r) && d.total_bytes <= sizeof(r) + peer::kMostOrder) {
                    std::string text(size_t(d.total_bytes) - sizeof(r), '\0');
                    if (nodus_tensor_read(h, sizeof(r), text.data(), text.size()) == int64_t(text.size())) { order_ = std::move(text); order_number_ = uint64_t(r.value); }
                }
            }
            else if (nodus_tensor_read(h, 0, &r, sizeof(r)) == int64_t(sizeof(r)) && r.op == uint32_t(hook::Op::Watched)) {
                const bool was = watched_;
                watched_ = r.status == 1 && r.value > 0;
                if (watched_ && !was) next_ = {};                       // somebody came: not after the rest of the period
            }
            nodus_tensor_destroy(h);
        }
        while (ports->can_publish(ports->host, 1, 2) && ports->consume(ports->host, 0, &h, sizeof(h), &got) && got == sizeof(h)) {
            NodusTensorDesc d{};
            const auto kind = peer::kind_of(h);
            if ((kind == peer::Kind::answer || kind == peer::Kind::passed || kind == peer::Kind::samples || kind == peer::Kind::ordered) && nodus_tensor_describe(h, &d) == NODUS_OK && d.total_bytes <= kMostBytes) {
                std::vector<uint8_t> bytes(size_t(d.total_bytes));
                if (nodus_tensor_read(h, 0, bytes.data(), bytes.size()) == int64_t(bytes.size())) {
                    if (kind == peer::Kind::ordered) {
                        hook::Result r;
                        std::memcpy(&r, bytes.data(), sizeof(r));
                        tell(ports, hook::request(hook::Op::PeerPolicy, r.tag, -1, -1, -1, 1, name_, bytes.data(), bytes.size()));
                    } else if (kind == peer::Kind::samples) {
                        sampled_ = {};
                        tell(ports, hook::request(hook::Op::EdgeSamples, 0, -1, -1, 0, 2, name_, bytes.data() + sizeof(hook::Result), bytes.size() - sizeof(hook::Result)));
                    } else {
                        tell(ports, hook::request(hook::Op::PeerGraph, 0, -1, -1, kind == peer::Kind::passed ? 1 : 0, -1, name_, bytes.data(), bytes.size()));
                        if (kind == peer::Kind::answer && !columns_) tell(ports, hook::request(hook::Op::EdgeSamples, 0, -1, -1, 0, 3, "", nullptr, 0));
                    }
                }
            }
            nodus_tensor_destroy(h);
        }
        const auto now = Clock::now();
        if (now >= wondered_ + kWonder && ports->can_publish(ports->host, 1, 3)) {
            wondered_ = now;
            tell(ports, hook::request(hook::Op::Watched, 0, -1, -1, 0, 1, "feed " + name_, nullptr, 0));
            tell(ports, hook::request(hook::Op::PeerPolicy, 0, -1, -1, -1, 0, name_, nullptr, 0));     // an order that waits for it
        }
        // One look at the samples at a time, some time apart; one that is not answered is given up after a while.
        const bool samples = columns_ >= 16 && now - looked_ >= kApart && (sampled_ == Clock::time_point{} || now - sampled_ >= kGivenUp);
        if (now < next_ && !samples && order_.empty()) return;
        auto& stack = *ctx.stack.raw;
        ValueTypeId top = kInvalidValueTypeId;
        nodus::tensors::AbstractTensorHandle waiting{};
        if (raw_stack_peek_type(stack, top) && top == ValueTypeRegistry::global().builtin(VT_ABSTRACT_TENSOR) &&
            raw_stack_peek_abstract_tensor(stack, waiting) && waiting.id) return;   // the link has not taken the last one
        if (!order_.empty()) {
            const auto bytes = hook::request(hook::Op::InstancePolicy, order_number_, -1, -1, -1, -1, order_, nullptr, 0);
            const uint64_t t = peer::tensor_of(bytes.data(), bytes.size());
            if (t && raw_stack_push_abstract_tensor(stack, {t})) order_.clear();
            else if (t) nodus_tensor_destroy(t);
            return;
        }
        peer::Look look;
        look.tag = ++tag_;
        if (now < next_) {
            look.seconds = 0; look.columns = uint32_t(columns_);
            const uint64_t t = peer::tensor_of(&look, sizeof(look));
            if (t && raw_stack_push_abstract_tensor(stack, {t})) looked_ = sampled_ = now;
            else if (t) nodus_tensor_destroy(t);
            return;
        }
        look.seconds = watched_ ? std::min(peer::kMostSeconds, period_ms_ * 3 / 1000 + 2) : 0;   // two lost looks do not end the listening
        look.tag |= peer::kLookLinkTopology;
        const uint64_t t = peer::tensor_of(&look, sizeof(look));
        if (t && !raw_stack_push_abstract_tensor(stack, {t})) nodus_tensor_destroy(t);
        next_ = now + std::chrono::milliseconds(period_ms_);
    }
private:
    static void tell(const ToolRowPortAccess* ports, const std::vector<uint8_t>& request) {
        const uint64_t t = peer::tensor_of(request.data(), request.size());
        if (t && !ports->publish(ports->host, 1, &t, sizeof(t))) nodus_tensor_destroy(t);
    }
    static constexpr auto kApart = std::chrono::milliseconds(200), kGivenUp = std::chrono::milliseconds(3000), kWonder = std::chrono::milliseconds(500);
    bool watched_ = false;                                     // whether somebody has it on the page here
    Clock::time_point wondered_{};
    std::string order_;                                        // how that one is to fuse and encapsidate itself, not sent yet
    uint64_t order_number_ = 0;
    int32_t columns_ = 0;                                      // wanted of that one's cables; 0: nobody here is looking
    Clock::time_point looked_{}, sampled_{};                   // the last look at them, and the one still unanswered
    static constexpr uint32_t kMagic = 0x3156474Eu;            // "NGV1"
    static constexpr uint64_t kMostBytes = 64ull << 20;
    const char* id_;
    std::string name_;
    uint32_t period_ms_ = 2000;
    uint64_t tag_ = 0;
    Clock::time_point next_{};
};

}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new GraphViewPeerTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
