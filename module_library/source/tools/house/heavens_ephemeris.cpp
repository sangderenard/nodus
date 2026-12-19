// The heavens' ephemeris board. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "nodus_shell_contract.h"
#include "heavens_ephemeris.h"
#include "board_timing_card.h"

#include "tool_api.h"
#include "record_out.h"
#include "row_settings.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string_view>

namespace studio::machines {
namespace {
// The law's columns are fields of the table's object, float64: inputs latitude_deg, longitude_deg, heading_deg, days;
// outputs sun_x, sun_y, sun_z, sun_elevation_deg, sun_azimuth_deg, sun_declination_deg, moon_x, moon_y, moon_z,
// moon_elevation_deg, moon_azimuth_deg, moon_illuminated, local_sidereal_deg. The CPU law row (object mode, batch 1,
// steps 1) follows this row in the table. This row writes the inputs on one tick and reads the outputs on the next:
// the sky is one tick behind the moment it was worked out for.
struct Fields {
    double *latitude{}, *longitude{}, *heading{}, *days{};
    double *sun_x{}, *sun_y{}, *sun_z{}, *sun_elevation{}, *sun_azimuth{}, *sun_declination{};
    double *moon_x{}, *moon_y{}, *moon_z{}, *moon_elevation{}, *moon_azimuth{}, *moon_illuminated{}, *sidereal{};
    bool resolve(const ToolTableObject* object) {
        if (!object || !object->field) return false;
        const auto get = [&](const char* name, double*& out) {
            std::uint64_t count{};
            const char* storage{};
            out = static_cast<double*>(object->field(object->host, name, &count, &storage));
            if (!out || !storage || std::string_view(storage) != "float64" || count < 1) out = nullptr;
            return out != nullptr;
        };
        return get("latitude_deg", latitude) & get("longitude_deg", longitude) & get("heading_deg", heading) &
               get("days", days) & get("sun_x", sun_x) & get("sun_y", sun_y) & get("sun_z", sun_z) &
               get("sun_elevation_deg", sun_elevation) & get("sun_azimuth_deg", sun_azimuth) &
               get("sun_declination_deg", sun_declination) & get("moon_x", moon_x) & get("moon_y", moon_y) &
               get("moon_z", moon_z) & get("moon_elevation_deg", moon_elevation) &
               get("moon_azimuth_deg", moon_azimuth) & get("moon_illuminated", moon_illuminated) &
               get("local_sidereal_deg", sidereal);
    }
};

class HeavensEphemeris final : public ITool {
public:
    HeavensEphemeris() { vane_ = setup_.vane; epoch_ = setup_.epoch_days; }
    const char* id_cstr() const noexcept override { return "heavens_ephemeris"; }
    const char* name_cstr() const noexcept override { return "Heavens ephemeris"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: the vane, the epoch until the shell clock speaks, the evaluation period and the rated sun (magic 'HEPH').
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HEPH"), 1) && w(setup_.vane)(setup_.epoch_days)(setup_.period_s)(
            setup_.rated_sun_sine).ok;
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        EphemerisSetup s;
        if (!house::open_settings(r, house::magic("HEPH"), 1) ||
            !r(s.vane)(s.epoch_days)(s.period_s)(s.rated_sun_sine).ok || !std::isfinite(s.vane.heading_deg) ||
            !std::isfinite(s.vane.latitude_deg) || !std::isfinite(s.vane.longitude_deg) ||
            !std::isfinite(s.epoch_days) || !std::isfinite(s.period_s) || s.period_s < 0. ||
            !std::isfinite(s.rated_sun_sine) || s.rated_sun_sine <= 0.)
            return false;
        setup_ = s;
        vane_ = s.vane;
        if (!epoch_taken_) epoch_ = s.epoch_days;
        return true;
    }
    int32_t row_port_count() const override { return 8; }
    ToolRowPort row_port(int32_t pin) const override {
        switch (pin) {
        case 0: return {ToolPortKind::Argument, 0.f, .2f, "game clock", std::uint32_t(sizeof(ClockSample))};
        case 1: return {ToolPortKind::Argument, 0.f, .5f, "vane", std::uint32_t(sizeof(VaneSettings))};
        case 2: return {ToolPortKind::Argument, 0.f, .8f, "shell clock", std::uint32_t(sizeof(NodusShellClock))};
        case 3: return {ToolPortKind::Return, 1.f, .33f, "sky", std::uint32_t(sizeof(SkyState))};
        case 4: return {ToolPortKind::Return, 1.f, .67f, "sunlight", std::uint32_t(sizeof(double))};
        case 5: return {ToolPortKind::Argument, 0.f, .95f, "weather", std::uint32_t(sizeof(SkyWeather))};
        case 6: return {ToolPortKind::Return, 1.f, .9f, "vane heading", std::uint32_t(sizeof(double))};
        default: return {ToolPortKind::Return, 1.f, .95f, "sky to objects", 8};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        Fields fields;
        if (!context.row_ports || !fields.resolve(context.object)) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};
        bool moved = false;
        for (VaneSettings vane{}; ports.consume(ports.host, 1, &vane, sizeof(vane), &used);)
            if (used == sizeof(vane)) { vane_ = vane; moved = true; }
        // The wall clock (nodus_shell_contract.h): its first reading is the moment game second 0 stands for, in days
        // since J2000.0 (2000-01-01 12:00 UT). Later readings change nothing: game time runs on the house clock.
        for (NodusShellClock clock{}; ports.consume(ports.host, 2, &clock, sizeof(clock), &used);)
            if (used == sizeof(clock) && !epoch_taken_) {
                epoch_ = (double(clock.unix_ns) * 1e-9 - 946728000.) / 86400.;
                epoch_taken_ = moved = true;
            }
        for (SkyWeather weather{}; ports.consume(ports.host, 5, &weather, sizeof(weather), &used);)
            if (used == sizeof(weather)) {
                weather.cloud_cover = std::clamp(weather.cloud_cover, 0., 1.);
                weather.rain_mm_h = std::clamp(weather.rain_mm_h, 0., 100.);
                moved = moved || weather.cloud_cover != weather_.cloud_cover || weather.rain_mm_h != weather_.rain_mm_h;
                weather_ = weather;
            }
        bool timed = false;
        for (ClockSample sample{}; ports.consume(ports.host, 0, &sample, sizeof(sample), &used);)
            if (used == sizeof(sample)) { seconds_ = sample.seconds; timed = true; }
        // What the law worked out since the last tick (the law row ran after this row).
        if (pending_) {
            if (!ports.can_publish(ports.host, 3, 1)) return;
            collect(ports, fields);
            pending_ = false;
        }
        if (!timed && !moved) return;
        if (!moved && evaluated_ && seconds_ - last_ < setup_.period_s) return;
        if (!ports.can_publish(ports.host, 3, 1)) return;
        *fields.latitude = vane_.latitude_deg;
        *fields.longitude = vane_.longitude_deg;
        *fields.heading = vane_.heading_deg;
        *fields.days = epoch_ + seconds_ / 86400.;
        vane_asked_ = vane_;
        last_ = seconds_;
        evaluated_ = pending_ = true;
    }
private:
    void collect(const ToolRowPortAccess& ports, const Fields& f) {
        SkyState sky{};
        sky.days = *f.days;
        sky.sun[0] = *f.sun_x; sky.sun[1] = *f.sun_y; sky.sun[2] = *f.sun_z;
        sky.sun_elevation_deg = *f.sun_elevation;
        sky.sun_azimuth_deg = *f.sun_azimuth;
        sky.sun_declination_deg = *f.sun_declination;
        sky.moon[0] = *f.moon_x; sky.moon[1] = *f.moon_y; sky.moon[2] = *f.moon_z;
        sky.moon_elevation_deg = *f.moon_elevation;
        sky.moon_azimuth_deg = *f.moon_azimuth;
        sky.moon_illuminated = *f.moon_illuminated;
        sky.local_sidereal_deg = *f.sidereal;
        sky.latitude_deg = vane_asked_.latitude_deg;
        sky.heading_deg = vane_asked_.heading_deg;
        // The outdoor light: the sun while it is up, with a short ramp through the last degrees above the horizon;
        // the moon, at its lit fraction of a full moon's share, while the sun is down and the moon is up.
        const double sun_up = std::clamp(sky.sun_elevation_deg / 3., 0., 1.);
        const double* toward = sky.sun;
        double intensity = sun_up;
        if (sun_up <= 0. && sky.moon_elevation_deg > 0.) {
            toward = sky.moon;
            intensity = .08 * sky.moon_illuminated * std::clamp(sky.moon_elevation_deg / 3., 0., 1.);
        }
        for (int k = 0; k < 3; ++k) sky.light[k] = -toward[k];
        const double clear = 1. - weather_.cloud_cover;
        sky.light_intensity = intensity * clear;
        sky.sunlight_fraction = clear * sun_up * std::max(0., sky.sun[1]) / std::max(.01, setup_.rated_sun_sine);
        sky.cloud_cover = weather_.cloud_cover;
        sky.rain_mm_h = weather_.rain_mm_h;
        sky.revision = ++revision_;
        ports.publish(ports.host, 3, &sky, sizeof(sky));
        publish_record(ports, 7, &sky, sizeof(sky));
        if (vane_asked_.heading_deg != heading_sent_ && ports.can_publish(ports.host, 6, 1) &&
            ports.publish(ports.host, 6, &vane_asked_.heading_deg, sizeof(double)))
            heading_sent_ = vane_asked_.heading_deg;
        if (sky.sunlight_fraction != sunlight_ && ports.can_publish(ports.host, 4, 1) &&
            ports.publish(ports.host, 4, &sky.sunlight_fraction, sizeof(double)))
            sunlight_ = sky.sunlight_fraction;
    }
    EphemerisSetup setup_;
    VaneSettings vane_{}, vane_asked_{};
    SkyWeather weather_{};
    bool epoch_taken_{};
    double epoch_{}, seconds_{}, last_{}, sunlight_{-1.}, revision_{}, heading_sent_{std::numeric_limits<double>::quiet_NaN()};
    bool evaluated_{}, pending_{};
};
}

ITool* make_heavens_ephemeris() { return new HeavensEphemeris(); }
}
