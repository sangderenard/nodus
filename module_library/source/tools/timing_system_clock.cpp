#include "tool_api.h"

#include <chrono>

namespace {

class SystemClockRow final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "nodus.timing.system_clock"; }
    const char* name_cstr() const noexcept override { return "System clock reference"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 1; }

    ToolRowPort row_port(int32_t) const override {
        return {ToolPortKind::Return, 1.0f, 0.5f, "clock_seconds", sizeof(double)};
    }

    void execute_stack(ToolStackContext& context) override {
        context.succeeded = false;
        const auto* ports = context.row_ports;
        if (!ports || !ports->publish || !ports->can_publish ||
            !ports->can_publish(ports->host, 0, 1)) return;

        const double seconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        context.succeeded = ports->publish(ports->host, 0, &seconds, sizeof(seconds));
    }
};

} // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new SystemClockRow(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* tool) { delete tool; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }

