// The heavens' ephemeris board. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "nodus_shell_contract.h"
#include "heavens_ephemeris.h"
#include "board_timing_card.h"

#include "tool_api.h"
#include "record_out.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace studio::machines {
namespace {
class HeavensEphemeris final : public ITool {
public:
    HeavensEphemeris(std::string id, EphemerisLayout layout, EphemerisSetup setup)
        : id_(std::move(id)), layout_(std::move(layout)), setup_(setup), fields_(std::size_t(layout_.slots), 0.) {
        buffers_.reserve(layout_.buffer_slot.size());
        for (const int slot : layout_.buffer_slot) buffers_.push_back(&fields_.at(std::size_t(slot)));
        vane_ = setup_.vane;
        epoch_ = setup_.epoch_days;
    }
    const char* id_cstr() const noexcept override { return id_.c_str(); }
    const char* name_cstr() const noexcept override { return "Heavens ephemeris"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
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
        if (!context.row_ports || !layout_.law) return;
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
        if (!timed && !moved) return;
        if (!moved && evaluated_ && seconds_ - last_ < setup_.period_s) return;
        if (!ports.can_publish(ports.host, 3, 1)) return;
        evaluate(ports);
    }
private:
    double& field(int slot) { return fields_.at(std::size_t(slot)); }
    void evaluate(const ToolRowPortAccess& ports) {
        field(layout_.latitude) = vane_.latitude_deg;
        field(layout_.longitude) = vane_.longitude_deg;
        field(layout_.heading) = vane_.heading_deg;
        field(layout_.days) = epoch_ + seconds_ / 86400.;
        const int32_t scalar_extent{};
        layout_.law(buffers_.data(), &scalar_extent);
        last_ = seconds_;
        evaluated_ = true;
        SkyState sky{};
        sky.days = field(layout_.days);
        sky.sun[0] = field(layout_.sun_x); sky.sun[1] = field(layout_.sun_y); sky.sun[2] = field(layout_.sun_z);
        sky.sun_elevation_deg = field(layout_.sun_elevation);
        sky.sun_azimuth_deg = field(layout_.sun_azimuth);
        sky.sun_declination_deg = field(layout_.sun_declination);
        sky.moon[0] = field(layout_.moon_x); sky.moon[1] = field(layout_.moon_y); sky.moon[2] = field(layout_.moon_z);
        sky.moon_elevation_deg = field(layout_.moon_elevation);
        sky.moon_azimuth_deg = field(layout_.moon_azimuth);
        sky.moon_illuminated = field(layout_.moon_illuminated);
        sky.local_sidereal_deg = field(layout_.sidereal);
        sky.latitude_deg = vane_.latitude_deg;
        sky.heading_deg = vane_.heading_deg;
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
        if (vane_.heading_deg != heading_sent_ && ports.can_publish(ports.host, 6, 1) &&
            ports.publish(ports.host, 6, &vane_.heading_deg, sizeof(double)))
            heading_sent_ = vane_.heading_deg;
        if (sky.sunlight_fraction != sunlight_ && ports.can_publish(ports.host, 4, 1) &&
            ports.publish(ports.host, 4, &sky.sunlight_fraction, sizeof(double)))
            sunlight_ = sky.sunlight_fraction;
    }
    std::string id_;
    EphemerisLayout layout_;
    EphemerisSetup setup_;
    std::vector<double> fields_;
    std::vector<void*> buffers_;
    VaneSettings vane_{};
    SkyWeather weather_{};
    bool epoch_taken_{};
    double epoch_{}, seconds_{}, last_{}, sunlight_{-1.}, revision_{}, heading_sent_{std::numeric_limits<double>::quiet_NaN()};
    bool evaluated_{};
};
}

ITool* make_heavens_ephemeris(std::string id, EphemerisLayout layout, EphemerisSetup setup) {
    return new HeavensEphemeris(std::move(id), std::move(layout), setup);
}
}
