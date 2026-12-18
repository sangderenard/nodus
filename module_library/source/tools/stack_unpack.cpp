// stack_unpack: the row below a table's Input row where a whole stack comes into its table (include/stack_pack.h).
//
// Each packed stack the Input row put on top of the stack, it replaces with the items it holds, bottom item first, so
// the packed stack's top is the top again, and destroys the tensor. Anything else on top is left for the rows below. A
// packed stack it cannot unpack stays on the stack, whole, and the row reports the refusal.
#include "tool_api.h"
#include "value_types.h"
#include "stack_pack.h"

#include <string>

namespace {

class StackUnpackTool final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "stack_unpack"; }
    const char* name_cstr() const noexcept override { return "Stack unpack"; }
    ToolCaps caps() const override { return static_cast<ToolCaps>(0); }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t port_count() const override { return 0; }
    ToolPortSpec port_spec(int32_t) const override { return ToolPortSpec{}; }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        RawStackFrame* frame = ctx.stack.raw;
        if (!frame) return;
        nodus::tensors::AbstractTensorHandle top{};
        if (!raw_stack_peek_abstract_tensor(*frame, top) || !nodus::stack_pack::is_packed(top.id)) return;
        raw_stack_pop_abstract_tensor(*frame, top);
        std::string why;
        if (!nodus::stack_pack::unpack(*frame, top.id, why)) {
            raw_stack_push_abstract_tensor(*frame, top);   // whole, where it was
            ctx.succeeded = false;
            return;
        }
        nodus_tensor_destroy(top.id);
    }
};

}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new StackUnpackTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
