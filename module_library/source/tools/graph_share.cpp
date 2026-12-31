// graph_share: lets the peer of a link look at this graph (graph_peer.h), and, only where it was told to, say how the graph
// fuses and encapsidates itself (instance_policy.h). Nothing else can be asked through it. It stands above the
// link's bulk send row. Ports: "looks" in, "ask" out to the canvas's hook port, "answers" in from it. A Look becomes at
// most two requests this row writes itself: listen to the paths for a while, and one TimingSnapshot. The snapshot goes on
// the stack, for the send row, and after it, one at a time, those of the instances this one looks at itself. Looks that arrive while one is being answered are answered by it: the newest is enough.
#include "graph_peer.h"
#include "tool_api.h"
#include "value_types.h"

namespace {

namespace hook = nodus::canvas_hook;
namespace peer = nodus::graph_peer;

class GraphShareTool final : public ITool {
public:
    explicit GraphShareTool(const char* id = "graph_share") : id_(id) {}
    const char* id_cstr() const noexcept override { return id_; }
    const char* name_cstr() const noexcept override { return "Share this graph"; }
    ToolCaps caps() const override { return static_cast<ToolCaps>(0); }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t port_count() const override { return 0; }
    ToolPortSpec port_spec(int32_t) const override { return {}; }
    int32_t row_port_count() const override { return 3; }
    ToolRowPort row_port(int32_t i) const override {
        switch (i) {
            case 0: return {ToolPortKind::Argument, 0.f, .25f, "looks", 8};
            case 1: return {ToolPortKind::Return, 1.f, .5f, "ask", 8};
            case 2: return {ToolPortKind::Argument, 0.f, .75f, "answers", 8};
            default: return {};
        }
    }
    // Saved: bit 0, whether it may also give what its cables carry; bit 1, whether it takes orders. A row without a state gives the
    // graph and its readings only.
    bool serialize(OutputArchive& out) const override {
        const uint32_t state[2] = {kMagic, (gives_samples_ ? 1u : 0u) | (takes_orders_ ? 2u : 0u)};
        return out.write(state, sizeof(state));
    }
    bool deserialize(InputArchive& in) override {
        uint32_t state[2]{};
        if (!in.read(state, sizeof(state)) || state[0] != kMagic || state[1] > 3) return false;
        gives_samples_ = (state[1] & 1) != 0;
        takes_orders_ = (state[1] & 2) != 0;
        return true;
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        const auto* ports = ctx.row_ports;
        if (!ctx.stack.raw || !ports || !ports->publish || !ports->consume || !ports->can_publish) return;
        uint64_t h = 0;
        size_t got = 0;
        while (ports->consume(ports->host, 0, &h, sizeof(h), &got) && got == sizeof(h)) {
            peer::Look look;
            if (peer::kind_of(h) == peer::Kind::order) take(h);
            else if (!peer::read_look(h, look)) {}
            else if (look.columns) { columns_ = gives_samples_ ? int32_t(look.columns) : 0; sample_tag_ = look.tag; }
            else { look_ = look; wanted_ = true; }
            nodus_tensor_destroy(h);
        }
        if (!order_.empty() && ports->can_publish(ports->host, 1, 1) &&
            ask(ports, hook::request(hook::Op::InstancePolicy, order_tag_, -1, -1, -1, -1, order_, nullptr, 0))) order_.clear();
        if (columns_ && !sampling_ && ports->can_publish(ports->host, 1, 1)) {
            sampling_ = ask(ports, hook::request(hook::Op::EdgeSamples, sample_tag_, -1, -1, columns_, 0, "", nullptr, 0));
            if (sampling_) columns_ = 0;
        }
        // One snapshot at a time, and two places free, so a request is never half made.
        if (passing_ >= 0 && !asked_ && ports->can_publish(ports->host, 1, 1))
            asked_ = ask(ports, hook::request(hook::Op::PeerGraph, look_.tag, -1, passing_, -3, -1, "", nullptr, 0));
        if (wanted_ && passing_ < 0 && !asked_ && ports->can_publish(ports->host, 1, 2)) {
            if (look_.seconds)   // row 1: for a linked instance; unnamed: it lengthens whatever listening is on and never restarts another viewer's
                ask(ports, hook::request(hook::Op::MeterEdges, 0, -1, 1, int32_t(look_.seconds * 60), -1, "", nullptr, 0));
            asked_ = ask(ports, hook::timing_request(look_.tag, true, look_.seconds != 0, true));
            wanted_ = !asked_;
        }
        // A refused send is still on the stack: the next answer waits on its edge.
        auto& stack = *ctx.stack.raw;
        const auto tensor = ValueTypeRegistry::global().builtin(VT_ABSTRACT_TENSOR);
        ValueTypeId top = kInvalidValueTypeId;
        nodus::tensors::AbstractTensorHandle waiting{};
        if (raw_stack_peek_type(stack, top) && top == tensor && raw_stack_peek_abstract_tensor(stack, waiting) && waiting.id) return;
        if (refused_) {
            const std::string why = "It was started without letting this page change it (--share-control)";
            hook::Result no;
            no.op = uint32_t(hook::Op::InstancePolicy); no.tag = order_tag_;
            std::vector<uint8_t> bytes(sizeof(no) + why.size());
            std::memcpy(bytes.data(), &no, sizeof(no));
            std::memcpy(bytes.data() + sizeof(no), why.data(), why.size());
            const uint64_t t = peer::tensor_of(bytes.data(), bytes.size());
            if (t && raw_stack_push_abstract_tensor(stack, {t})) { refused_ = false; return; }
            if (t) nodus_tensor_destroy(t);
        }
        while (ports->consume(ports->host, 2, &h, sizeof(h), &got) && got == sizeof(h)) {
            hook::Result head;
            const bool read = nodus_tensor_read(h, 0, &head, sizeof(head)) == int64_t(sizeof(head));
            const bool snapshot = read && head.op == uint32_t(hook::Op::TimingSnapshot);
            const bool passed = read && head.op == uint32_t(hook::Op::PeerGraph) && passing_ >= 0;
            if (read && head.op == uint32_t(hook::Op::EdgeSamples)) {
                sampling_ = false;
                if (head.status == 1 && raw_stack_push_abstract_tensor(stack, {h})) return;
                nodus_tensor_destroy(h);
                continue;
            }
            if (read && head.op == uint32_t(hook::Op::InstancePolicy)) {
                if (raw_stack_push_abstract_tensor(stack, {h})) return;
                nodus_tensor_destroy(h);
                continue;
            }
            NodusTensorDesc d{};
            const bool full = passed && nodus_tensor_describe(h, &d) == NODUS_OK && d.total_bytes > sizeof(head);
            if (snapshot || passed) asked_ = false;
            if (snapshot) passing_ = 0;
            else if (passed) passing_ = head.status == 1 && passing_ + 1 < head.value ? passing_ + 1 : -1;
            if ((snapshot || full) && head.status == 1 && raw_stack_push_abstract_tensor(stack, {h})) return;
            nodus_tensor_destroy(h);
        }
    }
private:
    // The newest order counts. Its text alone is kept: what is asked of the canvas is written here.
    void take(uint64_t h) {
        NodusTensorDesc d{};
        if (nodus_tensor_describe(h, &d) != NODUS_OK) return;
        std::vector<uint8_t> bytes(size_t(d.total_bytes));
        hook::RequestHead head;
        std::string text;
        const uint8_t* data = nullptr;
        if (nodus_tensor_read(h, 0, bytes.data(), bytes.size()) != int64_t(bytes.size()) || !hook::parse(bytes.data(), bytes.size(), head, text, data) ||
            head.data_bytes || text.empty()) return;
        order_tag_ = head.tag;
        if (takes_orders_) order_ = std::move(text);
        else refused_ = true;
    }
    static bool ask(const ToolRowPortAccess* ports, const std::vector<uint8_t>& bytes) {
        const uint64_t t = peer::tensor_of(bytes.data(), bytes.size());
        if (t && ports->publish(ports->host, 1, &t, sizeof(t))) return true;
        if (t) nodus_tensor_destroy(t);
        return false;
    }
    static constexpr uint32_t kMagic = 0x3153474Eu;            // "NGS1"
    const char* id_;
    bool gives_samples_ = false, sampling_ = false, takes_orders_ = false, refused_ = false;
    std::string order_;                                         // not asked of the canvas yet
    uint64_t order_tag_ = 0;
    int32_t columns_ = 0;                                       // asked for and not yet passed on
    uint64_t sample_tag_ = 0;
    peer::Look look_{};
    bool wanted_ = false, asked_ = false;
    int32_t passing_ = -1;                                      // which of the others is next; -1: none
};

}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new GraphShareTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
