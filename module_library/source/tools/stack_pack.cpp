// stack_pack: the row above a table's Output row where a whole stack leaves its table (include/stack_pack.h).
//
// It takes the table's whole stack, of whatever size, copies it once into one tensor of the default tensor provider,
// and leaves that tensor's handle alone on the stack for the Output row to send. An empty stack sends nothing. A stack
// it cannot pack is left as it was, and the row reports the refusal. Its table is an AbstractTensor table, so the
// Output row sends the handle on a tensor FIFO.
#include "tool_api.h"
#include "value_types.h"
#include "stack_pack.h"

#include <string>

namespace {

class StackPackTool final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "stack_pack"; }
    const char* name_cstr() const noexcept override { return "Stack pack"; }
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
        uint64_t packed = 0;
        std::string why;
        if (!nodus::stack_pack::pack(*frame, packed, why)) {
            ctx.succeeded = why.empty();   // an empty stack is no refusal
            return;
        }
        if (!raw_stack_push_abstract_tensor(*frame, {packed})) {
            nodus_tensor_destroy(packed);   // cannot happen on the emptied stack; never leak it
            ctx.succeeded = false;
        }
    }
};

}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new StackPackTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
