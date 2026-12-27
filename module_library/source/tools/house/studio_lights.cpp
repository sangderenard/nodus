// The Bright Studio's lamp levels (studio_lights.h). Machine code: compiled with STUDIO_MACHINE_ROW.
#include "studio_lights.h"

#include "common/tensors/abstraction/tensor_abi.h"
#include "tool_api.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <map>
#include <sstream>

namespace studio::machines {
namespace {

constexpr std::array<double, 7> kStops{0., 1. / 32., 1. / 16., 1. / 8., 1. / 4., 1. / 2., 1.};
int stop_of(double level) {
    return int(std::ranges::min_element(kStops, {}, [&](double s) { return std::abs(s - level); }) - kStops.begin());
}

class StudioLights final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "studio_lights"; }
    const char* name_cstr() const noexcept override { return "Studio lights"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // The dials are kept where they were turned.
    bool serialize(OutputArchive& out) const override {
        auto kept = s_;
        for (std::size_t i = 0; i < kept.lamps.size(); ++i) kept.lamps[i].level = kStops[std::size_t(stops_[i])];
        return kept.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        if (!s_.deserialize(in)) return false;
        stops_.clear();
        for (const auto& l : s_.lamps) stops_.push_back(stop_of(l.level));
        for (auto& levels : circuit_) levels.clear();
        due_ = !s_.lamps.empty();
        return true;
    }
    int32_t row_port_count() const override { return 5; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument, 0.f, .2f, "dials", sizeof(StudioLampOrder)};
        if (pin == 1) return {ToolPortKind::Argument, 0.f, .7f, "circuit levels", 8};
        if (pin == 3) return {ToolPortKind::Argument, 0.f, .9f, "rack levels", 8};
        if (pin == 4) return {ToolPortKind::Return, 1.f, .8f, "filament drive", 8};
        return {ToolPortKind::Return, 1.f, .5f, "lamp levels", 8};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};
        for (StudioLampOrder o{}; ports.consume(ports.host, 0, &o, sizeof(o), &used);) {
            if (used != sizeof(o) || o.lamp < 0 || std::size_t(o.lamp) >= stops_.size()) continue;
            auto& stop = stops_[std::size_t(o.lamp)];
            const int n = int(kStops.size()), next = o.step ? std::clamp(stop + std::clamp(o.step, -n, n), 0, n - 1) : (stop + 1) % n;
            due_ |= next != stop;
            stop = next;
        }
        for (const int pin : {1, 3})
            for (std::uint64_t tensor{}; ports.consume(ports.host, pin, &tensor, sizeof(tensor), &used);)
                if (used == sizeof(tensor) && tensor) take(tensor, circuit_[pin == 3]);
        if (due_ && ports.can_publish(ports.host, 2, 1)) send(ports);
        if (context.dt > 0. && std::isfinite(context.dt) && ports.connected &&
            ports.connected(ports.host, 4) && ports.can_publish(ports.host, 4, 1)) {
            std::ostringstream drive;
            drive << std::setprecision(17) << context.tick_id << ' ' << context.dt << '\n';
            for (std::size_t i = 0; i < s_.lamps.size(); ++i) {
                const auto& lamp = s_.lamps[i];
                if (lamp.profile != "tungsten_3200k") continue;
                const auto supply = circuit_[0].find(lamp.group);
                if (supply == circuit_[0].end()) continue;
                const auto switch_level = circuit_[1].find(lamp.group);
                const bool enabled = switch_level == circuit_[1].end() || switch_level->second > 0.;
                drive << std::quoted(lamp.group) << ' ' << supply->second * 120. << ' '
                      << (enabled ? kStops[std::size_t(stops_[i])] : 0.) << ' ' << lamp.full << '\n';
            }
            publish(ports, 4, drive.str());
        }
    }

private:
    void take(std::uint64_t tensor, std::map<std::string, double>& levels) {
        NodusTensorDesc d{};
        std::string text;
        if (nodus_tensor_describe(tensor, &d) == NODUS_OK && d.dtype == NODUS_DTYPE_U8 && d.rank == 1 && d.total_bytes <= 1024 * 1024) {
            text.resize(std::size_t(d.total_bytes));
            if (nodus_tensor_read(tensor, 0, text.data(), text.size()) != std::int64_t(text.size())) text.clear();
        }
        nodus_tensor_destroy(tensor);
        std::istringstream lines(text);
        std::string group;
        for (double level{}; lines >> std::quoted(group) >> level;) {
            if (!std::isfinite(level) || level < 0. || std::ranges::none_of(s_.lamps, [&](const auto& l) { return l.group == group; })) continue;
            auto& was = levels.try_emplace(group, 1.).first->second;
            due_ |= was != level;
            was = level;
        }
    }
    void send(const ToolRowPortAccess& ports) {
        std::ostringstream lines;
        lines << std::setprecision(9);
        for (std::size_t i = 0; i < s_.lamps.size(); ++i) {
            const auto& l = s_.lamps[i];
            double fed = 1.;
            for (const auto& levels : circuit_)
                if (const auto at = levels.find(l.group); at != levels.end()) fed *= at->second;
            lines << std::quoted(l.group) << ' ' << std::quoted(l.profile) << ' '
                  << l.full * kStops[std::size_t(stops_[i])] * fed << '\n';
        }
        if (publish(ports, 2, lines.str())) due_ = false;
    }
    static bool publish(const ToolRowPortAccess& ports, int pin, const std::string& text) {
        const std::uint64_t shape = text.size();
        const auto tensor = nodus_tensor_create(NODUS_DTYPE_U8, 1, &shape);
        if (!tensor) return false;
        if (nodus_tensor_write(tensor, 0, text.data(), text.size()) == std::int64_t(text.size()) &&
            ports.publish(ports.host, pin, &tensor, sizeof(tensor))) return true;
        nodus_tensor_destroy(tensor);
        return false;
    }

    StudioLightsSettings s_;
    std::vector<int> stops_;                    // each lamp's dial
    std::array<std::map<std::string, double>, 2> circuit_;   // what each lamp's circuit, and the photo rack, last delivered
    bool due_{};
};

}  // namespace

ITool* make_studio_lights() { return new StudioLights(); }

}  // namespace studio::machines
