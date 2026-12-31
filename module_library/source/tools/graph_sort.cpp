// graph_sort: takes the graph records (graph_peer.h) off a link's arrivals: Looks and orders to its port "looks", what answers them to
// "answers". Every other tensor stays on the stack for the rows below. A record waits on the stack while its port is
// full; one whose port has no cable is dropped, so an instance that shares nothing answers nothing.
#include "graph_peer.h"
#include "tool_api.h"
#include "value_types.h"

namespace {

class GraphSortTool final : public ITool {
public:
    explicit GraphSortTool(const char* id = "graph_sort") : id_(id) {}
    const char* id_cstr() const noexcept override { return id_; }
    const char* name_cstr() const noexcept override { return "Graph records"; }
    ToolCaps caps() const override { return static_cast<ToolCaps>(0); }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t port_count() const override { return 0; }
    ToolPortSpec port_spec(int32_t) const override { return {}; }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t i) const override {
        if (i == 0) return {ToolPortKind::Return, 1.f, .33f, "looks", 8};
        if (i == 1) return {ToolPortKind::Return, 1.f, .67f, "answers", 8};
        return {};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        if (!ctx.stack.raw || !ctx.row_ports || !ctx.row_ports->publish) return;
        auto& stack = *ctx.stack.raw;
        ValueTypeId top = kInvalidValueTypeId;
        nodus::tensors::AbstractTensorHandle t{};
        if (!raw_stack_peek_type(stack, top) || top != ValueTypeRegistry::global().builtin(VT_ABSTRACT_TENSOR) ||
            !raw_stack_peek_abstract_tensor(stack, t))
            return;
        const auto kind = nodus::graph_peer::kind_of(t.id);
        if (kind == nodus::graph_peer::Kind::other) return;
        const int32_t port = kind == nodus::graph_peer::Kind::look || kind == nodus::graph_peer::Kind::order ? 0 : 1;
        if (ctx.row_ports->publish(ctx.row_ports->host, port, &t.id, sizeof(t.id))) raw_stack_pop_abstract_tensor(stack, t);
        else if (ctx.row_ports->connected && !ctx.row_ports->connected(ctx.row_ports->host, port)) {
            if (raw_stack_pop_abstract_tensor(stack, t)) nodus_tensor_destroy(t.id);
        } else ctx.succeeded = false;
    }
private:
    const char* id_;
};

}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new GraphSortTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
