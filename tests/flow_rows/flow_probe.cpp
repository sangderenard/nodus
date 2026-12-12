// A test row for flow_rows_test: appends the value of the field its setting names to the table's trace.
#include "tool_api.h"

#include <cstdint>
#include <string>

namespace {
class FlowProbe final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "flow_probe"; }
    const char* name_cstr() const noexcept override { return "Flow test probe"; }
    ToolCaps caps() const override { return static_cast<ToolCaps>(0); }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t port_count() const override { return 0; }
    ToolPortSpec port_spec(int32_t) const override { return ToolPortSpec{}; }
    bool serialize(OutputArchive& out) const override {
        const std::uint32_t n = static_cast<std::uint32_t>(field_.size());
        return out.write(&n, 4) && (n == 0 || out.write(field_.data(), n));
    }
    bool deserialize(InputArchive& in) override {
        std::uint32_t n = 0;
        if (!in.read(&n, 4) || n > 256) return false;
        field_.assign(n, '\0');
        return n == 0 || in.read(field_.data(), n);
    }
    void execute_stack(ToolStackContext& ctx) override {
        if (!ctx.object) return;
        const ToolTableObject& o = *ctx.object;
        unsigned long long c = 0, tc = 0, nc = 0;
        const char* s = nullptr;
        const double* v = static_cast<const double*>(o.field(o.host, field_.c_str(), &c, &s));
        double* trace = static_cast<double*>(o.field(o.host, "trace", &tc, &s));
        double* count = static_cast<double*>(o.field(o.host, "trace_n", &nc, &s));
        if (!v || !trace || !count) return;
        const auto k = static_cast<unsigned long long>(*count);
        if (k < tc) { trace[k] = *v; *count = double(k + 1); }
    }
private:
    std::string field_;
};
}  // namespace
extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new FlowProbe(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
