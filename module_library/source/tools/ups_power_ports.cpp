// The UPS board's line, backed-rail load sense, and RMS output.
#include "tool_api.h"

#include <cmath>
#include <string_view>

namespace {
class UpsPowerPorts final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "ups_power_ports"; }
    const char* name_cstr() const noexcept override { return "UPS power contacts"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 3; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument, 0.f, .3f, "line", sizeof(double)};
        if (pin == 1) return {ToolPortKind::Argument, 0.f, .7f, "load sense", sizeof(double)};
        return {ToolPortKind::Return, 1.f, .5f, "output", sizeof(double)};
    }
    void execute_stack(ToolStackContext& ctx) override {
        const auto* ports = ctx.row_ports;
        if (!ports || !ctx.object || !ctx.object->field) return;
        const auto field = [&](const char* name) -> double* {
            std::uint64_t count{};
            const char* storage = nullptr;
            auto* value = ctx.object->field(ctx.object->host, name, &count, &storage);
            return count == 1 && storage && std::string_view(storage) == "float64" ? static_cast<double*>(value) : nullptr;
        };
        auto* line = field("line_v");
        auto* load = field("rack_v");
        auto* period = field("period_s");
        const auto* output = field("output_v");
        if (!line || !load || !period || !output) return;
        for (int pin = 0; pin < 2; ++pin) {
            double value{};
            std::size_t bytes{};
            while (ports->consume(ports->host, pin, &value, sizeof(value), &bytes))
                if (bytes == sizeof(value)) *(pin == 0 ? line : load) = std::isfinite(value) ? value : 0.;
        }
        *period = ctx.dt;
        const double volts = std::isfinite(*output) ? *output : 0.;
        if ((!sent_ || volts != last_) && ports->publish(ports->host, 2, &volts, sizeof(volts))) {
            last_ = volts;
            sent_ = true;
        }
        ctx.succeeded = true;
    }
private:
    bool sent_{};
    double last_{};
};
}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new UpsPowerPorts; }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* tool) { delete tool; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
