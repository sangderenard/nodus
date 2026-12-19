// tensor_clone: the AbstractTensor on top of the stack, copied. Owner, 2026-12-19: "clone row followed by a multi port
// output" -- one value to several cables, each cable's reader owning its own tensor.
//
// tensor_handle_dup pushes the same handle again, for readers that only borrow it. A cable's reader takes the tensor
// it is handed and destroys it, so two cables need two tensors: this row pushes `copies` new tensors of the same dtype,
// shape and bytes over the one on top, which stays where it was. A top of stack that is not an AbstractTensor, a copy
// the backend refuses, or a full stack is refused, and the frame is left as it was found.
#include "tool_api.h"
#include "value_types.h"
#include "stack_fan_settings.h"
#include "common/tensors/abstraction/abstract_tensor_handle.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <cstdint>
#include <vector>

namespace {

std::uint64_t copy_of(std::uint64_t id) {
    NodusTensorDesc desc{};
    if (!id || nodus_tensor_describe(id, &desc) != NODUS_OK) return 0;
    std::vector<std::uint8_t> bytes(desc.total_bytes);
    if (!bytes.empty() && nodus_tensor_read(id, 0, bytes.data(), bytes.size()) != std::int64_t(bytes.size())) return 0;
    const std::uint64_t copy = nodus_tensor_create(desc.dtype, desc.rank, desc.shape);
    if (!copy) return 0;
    if (!bytes.empty() && nodus_tensor_write(copy, 0, bytes.data(), bytes.size()) != std::int64_t(bytes.size())) {
        nodus_tensor_destroy(copy);
        return 0;
    }
    return copy;
}

class TensorCloneTool final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "tensor_clone"; }
    const char* name_cstr() const noexcept override { return "Tensor clone"; }
    ToolCaps caps() const override { return static_cast<ToolCaps>(0); }
    void initialize(const ToolInitContext& ctx) override {
        if (ctx.serialized_path && ctx.serialized_path[0] != '\0') {
            FileInputArchive in(ctx.serialized_path);
            if (in.ok()) deserialize(in);
        }
    }
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        TensorCloneSettings s;
        if (!s.deserialize(in)) return false;
        settings_ = s;
        return true;
    }
    ToolTensorRole tensor_role() const override { return ToolTensorRole::Borrower; }
    int32_t port_count() const override { return 2; }
    ToolPortSpec port_spec(int32_t idx) const override {
        if (idx == 0) return ToolPortSpec{ToolPortKind::Argument, 1};
        if (idx == 1) return ToolPortSpec{ToolPortKind::Return, static_cast<int32_t>(settings_.copies) + 1};
        return ToolPortSpec{};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = false;
        if (!ctx.stack.raw) return;
        RawStackFrame& frame = *ctx.stack.raw;
        nodus::tensors::AbstractTensorHandle top{};
        if (!raw_stack_peek_abstract_tensor(frame, top)) return;
        std::uint32_t pushed = 0;
        for (; pushed < settings_.copies; ++pushed) {
            const std::uint64_t copy = copy_of(top.id);
            if (!copy) break;
            if (!raw_stack_push_abstract_tensor(frame, {copy})) { nodus_tensor_destroy(copy); break; }
        }
        if (pushed == settings_.copies) { ctx.succeeded = true; return; }
        // Refused: take back and destroy the copies pushed, so the frame is as it was.
        for (nodus::tensors::AbstractTensorHandle h{}; pushed > 0 && raw_stack_pop_abstract_tensor(frame, h); --pushed)
            nodus_tensor_destroy(h.id);
    }

private:
    TensorCloneSettings settings_;
};

}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new TensorCloneTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
