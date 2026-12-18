// stack_echo: a test row for stack loopback options (tests/stack_loopback_test.cpp). Each tick it publishes, on its row
// port "dump", what its table's stack holds, without changing it: 64 bytes, a uint32 count, then up to 15 uint32
// items bottom first (an item of another type reads 0xFFFFFFFF).
#include "tool_api.h"
#include "value_types.h"

#include <cstring>

namespace {

class StackEchoTool final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "stack_echo"; }
    const char* name_cstr() const noexcept override { return "Stack echo"; }
    ToolCaps caps() const override { return static_cast<ToolCaps>(0); }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t port_count() const override { return 0; }
    ToolPortSpec port_spec(int32_t) const override { return ToolPortSpec{}; }
    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t idx) const override {
        return idx == 0 ? ToolRowPort{ToolPortKind::Return, 1.0f, 0.5f, "dump", 64} : ToolRowPort{};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        const RawStackFrame* f = ctx.stack.raw;
        if (!f || !ctx.row_ports || !ctx.row_ports->publish) return;
        static const ValueTypeId u32 = ValueTypeRegistry::global().builtin(VT_UINT32);
        uint32_t out[16] = {};
        void* m = f->backend && f->byte_count ? gp_mem_backend_map_or_null(f->backend) : nullptr;
        for (size_t at = 0; at < f->byte_count && out[0] < 15;) {
            const ValueType* vt = ValueTypeRegistry::global().get(f->types_per_byte[at]);
            const size_t n = vt && vt->size ? vt->size : 1;
            uint32_t v = 0xFFFFFFFFu;
            if (m && f->types_per_byte[at] == u32) std::memcpy(&v, static_cast<const uint8_t*>(m) + at, 4);
            out[1 + out[0]++] = v;
            at += n;
        }
        if (m) gp_mem_backend_unmap(f->backend);
        ctx.row_ports->publish(ctx.row_ports->host, 0, out, sizeof(out));
    }
};

}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new StackEchoTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
