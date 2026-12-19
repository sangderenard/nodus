// The estate plant's coupling row. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "plant_coupling.h"

#include "estate_backbone.h"
#include "row_settings.h"

#include "tool_api.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <string_view>

namespace studio::machines {
namespace {
class PlantCoupling final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "plant_coupling"; }
    const char* name_cstr() const noexcept override { return "Plant coupling"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: the plant's rating (magic 'HPCP', version 1).
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HPCP"), 1) && w(rating_.rated_w)(rating_.rated_hz)(rating_.rated_phase_v).ok;
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        PlantRating rating;
        if (!house::open_settings(r, house::magic("HPCP"), 1) || !r(rating.rated_w)(rating.rated_hz)(rating.rated_phase_v).ok ||
            !std::isfinite(rating.rated_w) || !std::isfinite(rating.rated_hz) || !std::isfinite(rating.rated_phase_v) ||
            rating.rated_w < 0. || rating.rated_hz <= 0. || rating.rated_phase_v < 0.)
            return false;
        rating_ = rating;
        return true;
    }
    int32_t row_port_count() const override { return 4; }
    ToolRowPort row_port(int32_t pin) const override {
        switch (pin) {
        case 0: return {ToolPortKind::Argument, 0.f, .25f, "pad-mount volts", std::uint32_t(sizeof(BoundaryVolts))};
        case 1: return {ToolPortKind::Argument, 0.f, .75f, "dispatch", std::uint32_t(sizeof(PlantDispatch))};
        case 2: return {ToolPortKind::Return, 1.f, .25f, "plant Norton", std::uint32_t(sizeof(BoundaryNorton))};
        default: return {ToolPortKind::Return, 1.f, .75f, "plant reading", std::uint32_t(sizeof(PlantReading))};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.flow_taken = false;
        context.succeeded = true;
        if (!context.row_ports || !context.object) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};
        for (BoundaryVolts v{}; ports.consume(ports.host, 0, &v, sizeof(v), &used);)
            if (used == sizeof(v)) volts_ = v, have_volts_ = true;
        for (PlantDispatch d{}; ports.consume(ports.host, 1, &d, sizeof(d), &used);)
            if (used == sizeof(d)) dispatch_ = d;
        const auto& table = *context.object;
        const auto value = [&](const char* name) {
            std::uint64_t count{};
            const char* storage{};
            const auto* at = table.field(table.host, name, &count, &storage);
            if (!at || !storage || !count) return 0.;
            const std::string_view kind(storage);
            if (kind == "float64") return *static_cast<const double*>(at);
            if (kind == "uint8") return double(*static_cast<const std::uint8_t*>(at));
            return 0.;
        };
        const auto set = [&](const char* name, double x) {
            std::uint64_t count{};
            const char* storage{};
            auto* at = table.field(table.host, name, &count, &storage);
            if (!at || !storage || !count) return;
            const std::string_view kind(storage);
            if (kind == "float64") *static_cast<double*>(at) = x;
            else if (kind == "uint8") *static_cast<std::uint8_t*>(at) = x != 0. ? 1 : 0;
        };
        PlantReading r;
        r.rpm = value("rpm");
        r.crank_angle_deg = value("crank_angle_deg");
        r.running = value("running");
        r.phase_v = value("phase_v");
        r.line_v = value("line_v");
        r.frequency_hz = value("frequency_hz");
        r.output_w = value("output_w");
        r.output_var = value("output_var");
        r.fuel_frac = value("fuel_frac");
        // The volts at the pad-mount's winding, per phase, and their mean magnitude.
        std::complex<double> v[3];
        double port{};
        for (int p = 0; p < 3; ++p) {
            v[p] = {volts_.re[p], volts_.im[p]};
            port += std::abs(v[p]) / 3.;
        }
        r.port_v = have_volts_ ? port : 0.;
        const bool start = dispatch_.start != 0.;
        r.synchronized = start && r.running != 0. && std::abs(r.frequency_hz - rating_.rated_hz) < .01 * rating_.rated_hz &&
                         r.port_v > .5 * rating_.rated_phase_v ? 1. : 0.;
        // What the plant is dispatched, held within its head: real power to its rating, vars to a 0.8 power factor.
        const double p_w = std::clamp(std::isfinite(dispatch_.p_w) ? dispatch_.p_w : 0., 0., rating_.rated_w);
        const double q_max = .75 * rating_.rated_w;
        const double q_var = std::clamp(std::isfinite(dispatch_.q_var) ? dispatch_.q_var : 0., -q_max, q_max);
        BoundaryNorton n{};
        std::complex<double> delivered{};
        if (r.synchronized != 0.) {
            const std::complex<double> s(p_w / 3., q_var / 3.);
            for (int p = 0; p < 3; ++p) {
                const auto current = std::conj(s / v[p]);   // into the backbone
                n.current_re[p] = current.real();
                n.current_im[p] = current.imag();
                delivered += v[p] * std::conj(current);
            }
        }
        r.injected_w = delivered.real();
        r.injected_var = delivered.imag();
        // The head carries what crosses the boundary; Engine Sim pays for it at the crank.
        set("start", start ? 1. : 0.);
        set("demand_w", r.injected_w);
        set("demand_var", r.injected_var);
        ports.publish(ports.host, 2, &n, sizeof(n));
        if (!ports.can_publish || ports.can_publish(ports.host, 3, 1)) ports.publish(ports.host, 3, &r, sizeof(r));
    }
private:
    PlantRating rating_;
    BoundaryVolts volts_{};
    bool have_volts_{};
    PlantDispatch dispatch_{};
};
}  // namespace

ITool* make_plant_coupling() { return new PlantCoupling(); }
}
