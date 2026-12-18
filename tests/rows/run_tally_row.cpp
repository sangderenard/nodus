#include "tool_api.h"
// run_tally: a test row (tests/ring_clock_test.cpp). Each time it runs it counts one and puts the count on its row port
// "runs", so a test sees how often the rows above it let it run.

namespace {

class RunTallyTool final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "run_tally"; }
    const char* name_cstr() const noexcept override { return "Run tally"; }
    ToolCaps caps() const override { return static_cast<ToolCaps>(0); }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t) const override { return ToolRowPort{ToolPortKind::Return, 1.0f, 0.5f, "runs", 4}; }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        ++runs_;
        if (const ToolRowPortAccess* rp = ctx.row_ports; rp && rp->publish) rp->publish(rp->host, 0, &runs_, sizeof(runs_));
    }

private:
    uint32_t runs_ = 0;
};

}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new RunTallyTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
