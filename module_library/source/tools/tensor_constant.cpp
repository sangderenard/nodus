// tensor_constant: pushes the f32 tensor it was set with, a new copy each run: the operand of an abstract_tensor row that
// no cable brings.
#include "tensor_held.h"
#include "value_types.h"
#include "common/tensors/abstraction/abstract_tensor_handle.h"

namespace {
class TensorConstant final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "tensor_constant"; }
    const char* name_cstr() const noexcept override { return "Tensor constant"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t port_count() const override { return 1; }
    ToolPortSpec port_spec(int32_t idx) const override { return idx == 0 ? ToolPortSpec{ToolPortKind::Return, 1} : ToolPortSpec{}; }
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        auto held = held_;
        return house::open_settings(w, house::magic("TCON"), 1) && held.pass(w);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        HeldTensor read;
        if (!house::open_settings(r, house::magic("TCON"), 1) || !read.pass(r)) return false;
        held_ = std::move(read);
        return true;
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = false;
        if (!context.stack.raw) return;
        const std::uint64_t t = held_.copy();
        if (!t) return;
        if (!raw_stack_push_abstract_tensor(*context.stack.raw, {t})) { nodus_tensor_destroy(t); return; }
        context.succeeded = true;
    }

private:
    HeldTensor held_;
};
}  // namespace

HOUSE_ROW_PLUGIN(new TensorConstant())
