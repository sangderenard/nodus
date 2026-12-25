// link_hub_sort: takes the hub's packets (link_hub.cpp) off a link's control arrivals, to its port "hub". Every other packet
// stays on the stack for the rows below. A packet waits on the stack while the port is full.
#include "nodus_link.h"
#include "tool_api.h"
#include "value_types.h"
#include "common/tensors/abstraction/tensor_abi.h"

namespace {

class LinkHubSortTool final : public ITool {
public:
    explicit LinkHubSortTool(const char* id = "link_hub_sort") : id_(id) {}
    const char* id_cstr() const noexcept override { return id_; }
    const char* name_cstr() const noexcept override { return "Hub packets"; }
    ToolCaps caps() const override { return ToolCaps::None; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t port_count() const override { return 0; }
    ToolPortSpec port_spec(int32_t) const override { return {}; }
    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t i) const override {
        if (i == 0) return {ToolPortKind::Return, 1.f, .5f, "hub", 8};
        return {};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        if (!ctx.stack.raw || !ctx.row_ports || !ctx.row_ports->publish) return;
        auto& stack = *ctx.stack.raw;
        ValueTypeId top = kInvalidValueTypeId;
        nodus::tensors::AbstractTensorHandle t{};
        NodusTensorDesc d{};
        uint8_t head[8];
        if (!raw_stack_peek_type(stack, top) || top != ValueTypeRegistry::global().builtin(VT_ABSTRACT_TENSOR) ||
            !raw_stack_peek_abstract_tensor(stack, t) || !t.id || nodus_tensor_describe(t.id, &d) != NODUS_OK ||
            d.dtype != NODUS_DTYPE_U8 || d.total_bytes != nodus::link::kControlPacketBytes ||
            nodus_tensor_read(t.id, 0, head, sizeof(head)) != int64_t(sizeof(head)) ||
            nodus::link::get_le(head, 4) != nodus::link::kControlMagic ||
            nodus::link::get_le(head + 4, 2) != uint64_t(nodus::link::ControlKind::Hub)) return;
        if (ctx.row_ports->publish(ctx.row_ports->host, 0, &t.id, sizeof(t.id))) raw_stack_pop_abstract_tensor(stack, t);
        else ctx.succeeded = false;
    }
private:
    const char* id_;
};

}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new LinkHubSortTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
