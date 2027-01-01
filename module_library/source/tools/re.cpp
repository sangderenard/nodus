// One caller-owned writable request enters and leaves on the same stack slot.
// Only the action and flags are sticky controls. They carry no request data.
#include "tool_api.h"
#include "value_types.h"
#include "nodus_headless_abi.h"

namespace {
bool unique_on_stack(RawStackFrame frame, uint64_t id) {
    const auto& registry = ValueTypeRegistry::global();
    const auto tensor = registry.builtin(VT_ABSTRACT_TENSOR);
    bool found = false;
    while (frame.byte_count) {
        ValueTypeId type{};
        if (!raw_stack_peek_type(frame, type)) return false;
        const auto* item = registry.get(type);
        if (!item || !item->size || item->size > frame.byte_count) return false;
        if (type == tensor) {
            nodus::tensors::AbstractTensorHandle handle{};
            if (!raw_stack_peek_abstract_tensor(frame, handle)) return false;
            if (handle.id == id) {
                if (found) return false;
                found = true;
            }
        }
        frame.byte_count -= item->size;
    }
    return found;
}

class RegexTool final : public ITool {
    uint32_t defaults_[2] = {NODUS_RE_FINDITER, 0};

public:
    const char* id_cstr() const noexcept override { return "re"; }
    const char* name_cstr() const noexcept override { return "Regular expression"; }
    ToolCaps caps() const override { return static_cast<ToolCaps>(0); }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    ToolTensorRole tensor_role() const override { return ToolTensorRole::Owner; }
    int32_t port_count() const override { return 2; }
    ToolPortSpec port_spec(int32_t i) const override {
        if (i == 0) return {ToolPortKind::Argument, 1};
        if (i == 1) return {ToolPortKind::Return, 1};
        return {};
    }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t i) const override {
        if (i == 0) return {ToolPortKind::Argument, 0.f, .33f, "action", sizeof(uint32_t)};
        if (i == 1) return {ToolPortKind::Argument, 0.f, .67f, "flags", sizeof(uint32_t)};
        return {};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = false;
        const auto* ports = ctx.row_ports;
        if (ports && ports->consume) {
            for (int i = 0; i < row_port_count(); ++i) {
                uint32_t override_value{};
                size_t got = 0;
                if (ports->consume(ports->host, i, &override_value, sizeof(override_value), &got)) {
                    if (got != sizeof(override_value)) return;
                    defaults_[i] = override_value;
                }
            }
        }
        nodus::tensors::AbstractTensorHandle handle{};
        if (!ctx.stack.raw || !raw_stack_peek_abstract_tensor(*ctx.stack.raw, handle) ||
            !unique_on_stack(*ctx.stack.raw, handle.id)) return;
        NodusTensorDesc d{};
        if (nodus_tensor_describe(handle.id, &d) != NODUS_OK || d.is_readonly ||
            d.dtype != NODUS_DTYPE_U8 || d.rank != 1 || d.strides[0] > 1 ||
            d.shape[0] != d.total_bytes) return;
        void* data = nullptr;
        uint64_t bytes = 0;
        if (nodus_tensor_map(handle.id, &data, &bytes) != NODUS_OK) return;
        ctx.succeeded = bytes >= d.total_bytes &&
            nodus_regex_request(data, d.total_bytes, defaults_[0], defaults_[1]) == 1;
        nodus_tensor_unmap(handle.id);
    }
};
}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new RegexTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
