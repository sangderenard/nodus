// A test row for flow_rows_test: one loop body's arithmetic on the table's fields.
//   i_next = i + 1; acc_next = acc + i; more = (i_next < n); odd = i mod 2
#include "tool_api.h"

#include <cmath>

namespace {
double* f(const ToolTableObject& o, const char* name) {
    unsigned long long n = 0;
    const char* s = nullptr;
    return static_cast<double*>(o.field(o.host, name, &n, &s));
}
class FlowStep final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "flow_step"; }
    const char* name_cstr() const noexcept override { return "Flow test step"; }
    ToolCaps caps() const override { return static_cast<ToolCaps>(0); }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t port_count() const override { return 0; }
    ToolPortSpec port_spec(int32_t) const override { return ToolPortSpec{}; }
    void execute_stack(ToolStackContext& ctx) override {
        if (!ctx.object) return;
        const ToolTableObject& o = *ctx.object;
        const double i = *f(o, "i");
        *f(o, "i_next") = i + 1;
        *f(o, "acc_next") = *f(o, "acc") + i;
        *f(o, "more") = (i + 1 < *f(o, "n")) ? 1.0 : 0.0;
        *f(o, "odd") = std::fmod(i, 2.0);
    }
};
}  // namespace
extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new FlowStep(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
