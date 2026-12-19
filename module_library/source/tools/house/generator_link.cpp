// The generator card's link. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "generator_link.h"
#include "house_power_core.h"

#include "row_settings.h"
#include "tool_api.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace studio::machines {
namespace {

class GeneratorLink final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "generator_link"; }
    const char* name_cstr() const noexcept override { return "Generator link"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // No settings (magic 'HGLK', version 1).
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HGLK"), 1);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        return house::open_settings(r, house::magic("HGLK"), 1);
    }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t pin) const override {
        return pin == 0 ? ToolRowPort{ToolPortKind::Argument, 0.f, .5f, "request", sizeof(GeneratorLinkRequest)}
                        : ToolRowPort{ToolPortKind::Return, 1.f, .5f, "reading", sizeof(GeneratorLinkReading)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        context.flow_taken = false;
        if (!context.row_ports || !context.object) return;
        const auto& ports = *context.row_ports;
        const auto& table = *context.object;
        const auto field = [&](const char* name, std::string_view storage) -> void* {
            std::uint64_t count{};
            const char* kind{};
            auto* data = table.field(table.host, name, &count, &kind);
            return data && count == 1 && kind && storage == kind ? data : nullptr;
        };
        std::size_t used{};
        for (GeneratorLinkRequest r{}; ports.consume(ports.host, 0, &r, sizeof(r), &used);) {
            if (used != sizeof(r)) continue;
            if (auto* start = static_cast<std::uint8_t*>(field("start", "uint8"))) *start = r.start > .5 ? 1 : 0;
            if (auto* demand = static_cast<double*>(field("demand_w", "float64")))
                *demand = std::isfinite(r.demand_w) && r.demand_w > 0. ? r.demand_w : 0.;
        }
        const auto value = [&](const char* name) {
            const auto* v = static_cast<const double*>(field(name, "float64"));
            return v ? *v : 0.;
        };
        const auto* running = static_cast<const std::uint8_t*>(field("running", "uint8"));
        const GeneratorLinkReading reading{value("rpm"), value("crank_angle_deg"), value("phase_v"), value("line_v"),
            value("frequency_hz"), value("output_w"), value("fuel_frac"), running && *running ? 1. : 0.};
        if (std::memcmp(&reading, &sent_, sizeof(reading)) && ports.can_publish(ports.host, 1, 1) &&
            ports.publish(ports.host, 1, &reading, sizeof(reading))) sent_ = reading;
    }

private:
    GeneratorLinkReading sent_{-1., -1., -1., -1., -1., -1., -1., -1.};
};

} // namespace

ITool* make_generator_link() { return new GeneratorLink(); }

} // namespace studio::machines
