// stack_count: a test row for row addressing (tests/stack_address_test.cpp). When it runs and the top of its table's
// stack is a uint32, it adds one to it; otherwise it leaves the stack as it is. A table's count says which rows ran.
#include "tool_api.h"
#include "value_types.h"

namespace {

class StackCountTool final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "stack_count"; }
    const char* name_cstr() const noexcept override { return "Stack count"; }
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
        static const ValueTypeId u32 = ValueTypeRegistry::global().builtin(VT_UINT32);
        uint32_t v = 0;
        if (!frame || !raw_stack_peek_known_type(*frame, &v, u32, sizeof(v))) return;
        raw_stack_pop_known_type(*frame, &v, u32, sizeof(v), false);
        ++v;
        raw_stack_push_known_type(*frame, &v, u32, sizeof(v));
    }
};

}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new StackCountTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
