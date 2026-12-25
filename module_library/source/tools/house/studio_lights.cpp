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
        circuit_.clear();
        due_ = !s_.lamps.empty();
        return true;
    }
    int32_t row_port_count() const override { return 3; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument, 0.f, .2f, "dials", sizeof(StudioLampOrder)};
        if (pin == 1) return {ToolPortKind::Argument, 0.f, .7f, "circuit levels", 8};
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
        for (std::uint64_t tensor{}; ports.consume(ports.host, 1, &tensor, sizeof(tensor), &used);)
            if (used == sizeof(tensor) && tensor) circuits(tensor);
        if (due_ && ports.can_publish(ports.host, 2, 1)) send(ports);
    }

private:
    void circuits(std::uint64_t tensor) {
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
            auto& was = circuit_.try_emplace(group, 1.).first->second;
            due_ |= was != level;
            was = level;
        }
    }
    void send(const ToolRowPortAccess& ports) {
        std::ostringstream lines;
        lines << std::setprecision(9);
        for (std::size_t i = 0; i < s_.lamps.size(); ++i) {
            const auto& l = s_.lamps[i];
            const auto at = circuit_.find(l.group);
            lines << std::quoted(l.group) << ' ' << std::quoted(l.profile) << ' '
                  << l.full * kStops[std::size_t(stops_[i])] * (at == circuit_.end() ? 1. : at->second) << '\n';
        }
        const auto text = lines.str();
        const std::uint64_t shape = text.size();
        const auto tensor = nodus_tensor_create(NODUS_DTYPE_U8, 1, &shape);
        if (!tensor) return;
        if (nodus_tensor_write(tensor, 0, text.data(), text.size()) == std::int64_t(text.size()) && ports.publish(ports.host, 2, &tensor, sizeof(tensor)))
            due_ = false;
        else nodus_tensor_destroy(tensor);
    }

    StudioLightsSettings s_;
    std::vector<int> stops_;                    // each lamp's dial
    std::map<std::string, double> circuit_;     // what each lamp's circuit last delivered
    bool due_{};
};

}  // namespace

ITool* make_studio_lights() { return new StudioLights(); }

}  // namespace studio::machines
