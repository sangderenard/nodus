// A row for tests/output_room_test.cpp: keeps the newest byte tensor it was given in its own memory until its output takes it.
#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"

class KeepRow final : public ITool {
public:
    ~KeepRow() override { if (kept_) nodus_tensor_destroy(kept_); }
    const char* id_cstr() const noexcept override { return "keep_row"; }
    const char* name_cstr() const noexcept override { return "Keep row"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t i) const override { return {i ? ToolPortKind::Return : ToolPortKind::Argument, i ? 1.f : 0.f, .5f, i ? "out" : "in", 8}; }
    void execute_stack(ToolStackContext& c) override {
        if (!c.row_ports) return;
        const auto& p = *c.row_ports;
        size_t n = 0;
        for (uint64_t t = 0; p.consume(p.host, 0, &t, sizeof(t), &n);) { if (kept_) nodus_tensor_destroy(kept_); kept_ = t; }
        if (kept_ && p.can_publish(p.host, 1, 1) && p.publish(p.host, 1, &kept_, sizeof(kept_))) kept_ = 0;
    }
private:
    uint64_t kept_ = 0;
};
extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new KeepRow(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
