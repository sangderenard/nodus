// The estate energy controller's link row. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "energy_link.h"

#include "estate_backbone.h"
#include "plant_coupling.h"
#include "row_settings.h"
#include "tool_api.h"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace studio::machines {
namespace {
class EnergyLink final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "energy_link"; }
    const char* name_cstr() const noexcept override { return "Energy link"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: the contract's prices, the plant's kW and the day tank's litres (magic 'HELK', version 1).
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HELK"), 1) && w(setup_.prices)(setup_.plant_kw)(setup_.day_tank_l).ok;
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        EnergyLinkSetup s;
        if (!house::open_settings(r, house::magic("HELK"), 1) || !r(s.prices)(s.plant_kw)(s.day_tank_l).ok) return false;
        for (const double v : {s.prices.service_rate, s.prices.fuel_price, s.prices.offer_rate, s.prices.offer_kw,
                               s.prices.refill_l, s.prices.registered_l_per_kwh, s.plant_kw, s.day_tank_l})
            if (!std::isfinite(v)) return false;
        setup_ = s;
        prices_ = s.prices;
        return true;
    }
    int32_t row_port_count() const override { return 7; }
    ToolRowPort row_port(int32_t pin) const override {
        switch (pin) {
        case 0: return {ToolPortKind::Argument, 0.f, .2f, "backbone meter", std::uint32_t(sizeof(BackboneMeter))};
        case 1: return {ToolPortKind::Argument, 0.f, .4f, "plant reading", std::uint32_t(sizeof(PlantReading))};
        case 2: return {ToolPortKind::Argument, 0.f, .6f, "prices", std::uint32_t(sizeof(EnergyPrices))};
        case 3: return {ToolPortKind::Argument, 0.f, .8f, "resupply", std::uint32_t(sizeof(FuelDelivery))};
        case 4: return {ToolPortKind::Return, 1.f, .25f, "plant dispatch", std::uint32_t(sizeof(PlantDispatch))};
        case 5: return {ToolPortKind::Return, 1.f, .5f, "recloser", std::uint32_t(sizeof(double))};
        default: return {ToolPortKind::Return, 1.f, .75f, "controller reading", std::uint32_t(sizeof(EnergyReading))};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.flow_taken = false;
        context.succeeded = true;
        if (!context.row_ports || !context.object) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};
        for (BackboneMeter m{}; ports.consume(ports.host, 0, &m, sizeof(m), &used);)
            if (used == sizeof(m)) meter_ = m;
        for (PlantReading r{}; ports.consume(ports.host, 1, &r, sizeof(r), &used);)
            if (used == sizeof(r)) plant_ = r;
        for (EnergyPrices p{}; ports.consume(ports.host, 2, &p, sizeof(p), &used);)
            if (used == sizeof(p)) prices_ = p;
        bool delivered{};
        FuelDelivery delivery{};
        for (FuelDelivery d{}; ports.consume(ports.host, 3, &d, sizeof(d), &used);)
            if (used == sizeof(d)) delivery = d, delivered = true;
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
        // The plant's specific consumption, measured: the day tank's fall over the energy it delivered while
        // synchronized; the registration until a kilowatt-hour has been measured.
        const double fuel_l = plant_.fuel_frac * setup_.day_tank_l;
        const double period = value("period_s");
        if (plant_.synchronized != 0. && have_fuel_ && plant_.injected_w > 0.) {
            measured_l_ += std::max(0., last_fuel_l_ - fuel_l);
            measured_kwh_ += plant_.injected_w * period / 3.6e6;
        }
        last_fuel_l_ = fuel_l;
        have_fuel_ = true;
        const double l_per_kwh = measured_kwh_ >= 1. ? measured_l_ / measured_kwh_ : prices_.registered_l_per_kwh;
        // The chip's decision from the turn before: dispatch and the recloser.
        EnergyReading r;
        r.mode = value("mode_out");
        r.plant_w = value("plant_w");
        r.grid_w = value("grid_w");
        r.grid_rate = value("grid_rate");
        r.plant_rate = value("plant_rate");
        r.resupply_needed = value("resupply_needed");
        r.last_error = value("last_error");
        r.error_total = value("error_total");
        r.fuel_l = fuel_l;
        r.load_w = meter_.load_w;
        r.load_var = meter_.load_var;
        r.service_w = meter_.service_w;
        r.service_var = meter_.service_var;
        r.l_per_kwh = l_per_kwh;
        r.plant_rpm = plant_.rpm;
        r.plant_running = plant_.running;
        r.plant_synchronized = plant_.synchronized;
        r.plant_frequency_hz = plant_.frequency_hz;
        r.plant_output_w = plant_.output_w;
        r.plant_output_var = plant_.output_var;
        r.plant_port_v = plant_.port_v;
        const PlantDispatch dispatch{r.mode != 0. ? 1. : 0., r.mode != 0. ? r.plant_w : 0., 0.};
        const double closed = 1.;
        // What the controller is told, for the chip's turn now.
        set("service_rate", prices_.service_rate);
        set("fuel_price", prices_.fuel_price);
        set("l_per_kwh", l_per_kwh);
        set("plant_kw", setup_.plant_kw);
        set("offer_rate", prices_.offer_rate);
        set("offer_kw", prices_.offer_kw);
        set("load_w", meter_.load_w);
        set("fuel_l", fuel_l);
        set("refill_l", prices_.refill_l);
        set("resupply_answered", delivered ? 1. : 0.);
        set("market_price", delivery.market_price);
        set("delivered_l", delivery.delivered_l);
        ports.publish(ports.host, 4, &dispatch, sizeof(dispatch));
        ports.publish(ports.host, 5, &closed, sizeof(closed));
        if (!ports.can_publish || ports.can_publish(ports.host, 6, 1)) ports.publish(ports.host, 6, &r, sizeof(r));
    }
private:
    EnergyLinkSetup setup_{};
    EnergyPrices prices_{};
    BackboneMeter meter_{};
    PlantReading plant_{};
    double measured_l_{}, measured_kwh_{}, last_fuel_l_{};
    bool have_fuel_{};
};
}  // namespace

ITool* make_energy_link() { return new EnergyLink(); }
}
