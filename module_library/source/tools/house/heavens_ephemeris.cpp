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
#include <optional>
#include <string_view>

namespace studio::machines {
namespace {
// The law's columns are fields of the table's object, float64: inputs latitude_deg, longitude_deg, heading_deg, days;
// outputs sun_x, sun_y, sun_z, sun_elevation_deg, sun_azimuth_deg, sun_declination_deg, moon_x, moon_y, moon_z,
// moon_elevation_deg, moon_azimuth_deg, moon_illuminated, local_sidereal_deg. The CPU law row (object mode, batch 1,
// steps 1) stands between the two halves of this board, all in one tick: heavens_ephemeris_in writes the inputs and
// raises ephemeris_ask; [flow_if ephemeris_ask] law row [flow_end]; heavens_ephemeris_out reads the outputs the same
// tick and lowers ephemeris_ask. Two more fields (float64) carry the weather from the in half to the out half:
// ephemeris_cloud_cover, ephemeris_rain_mm_h.
struct Fields {
    double *latitude{}, *longitude{}, *heading{}, *days{}, *ask{}, *cloud{}, *rain{};
    double *sun_x{}, *sun_y{}, *sun_z{}, *sun_elevation{}, *sun_azimuth{}, *sun_declination{};
    double *moon_x{}, *moon_y{}, *moon_z{}, *moon_elevation{}, *moon_azimuth{}, *moon_illuminated{}, *sidereal{};
    double *clock_seconds{}, *clock_opportunity{};
    bool resolve(const ToolTableObject* object) {
        if (!object || !object->field) return false;
        const auto get = [&](const char* name, double*& out) {
            std::uint64_t count{};
            const char* storage{};
            out = static_cast<double*>(object->field(object->host, name, &count, &storage));
            if (!out || !storage || std::string_view(storage) != "float64" || count < 1) out = nullptr;
            return out != nullptr;
        };
        // Versioned older canvases have no environment readback fields.
        get("ephemeris_clock_seconds",clock_seconds);
        get("ephemeris_clock_opportunity",clock_opportunity);
        return get("latitude_deg", latitude) & get("longitude_deg", longitude) & get("heading_deg", heading) &
               get("days", days) & get("sun_x", sun_x) & get("sun_y", sun_y) & get("sun_z", sun_z) &
               get("sun_elevation_deg", sun_elevation) & get("sun_azimuth_deg", sun_azimuth) &
               get("sun_declination_deg", sun_declination) & get("moon_x", moon_x) & get("moon_y", moon_y) &
               get("moon_z", moon_z) & get("moon_elevation_deg", moon_elevation) &
               get("moon_azimuth_deg", moon_azimuth) & get("moon_illuminated", moon_illuminated) &
               get("local_sidereal_deg", sidereal) & get("ephemeris_ask", ask) & get("ephemeris_cloud_cover", cloud) &
               get("ephemeris_rain_mm_h", rain);
    }
};

enum class EphemerisStage { in, out };

class HeavensEphemeris final : public ITool {
public:
    explicit HeavensEphemeris(EphemerisStage stage) : stage_(stage) { vane_ = setup_.vane; epoch_ = setup_.epoch_days; }
    const char* id_cstr() const noexcept override {
        return stage_ == EphemerisStage::in ? "heavens_ephemeris_in" : "heavens_ephemeris_out";
    }
    const char* name_cstr() const noexcept override {
        return stage_ == EphemerisStage::in ? "Heavens ephemeris in" : "Heavens ephemeris out";
    }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: the vane, the epoch until the shell clock speaks, the evaluation period and the rated sun (magic 'HEPH').
    bool serialize(OutputArchive& out) const override {
        auto saved = setup_;
        if (stage_ == EphemerisStage::in) {
            saved.vane = vane_;
            saved.epoch_days = epoch_;
            saved.epoch_taken = epoch_taken_;
            saved.seconds = seconds_;
            saved.weather = weather_;
            saved.opportunity = opportunity_;
            saved.explicit_clock = explicit_clock_;
        }
        return saved.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        EphemerisSetup s;
        std::uint32_t tag{}, version{};
        if (!r(tag)(version).ok || tag != house::magic("HEPH") || version < 1 || version > 4 ||
            !r(s.vane)(s.epoch_days)(s.period_s)(s.rated_sun_sine).ok || !std::isfinite(s.vane.heading_deg) ||
            !std::isfinite(s.vane.latitude_deg) || !std::isfinite(s.vane.longitude_deg) ||
            !std::isfinite(s.epoch_days) || !std::isfinite(s.period_s) || s.period_s < 0. ||
            !std::isfinite(s.rated_sun_sine) || s.rated_sun_sine <= 0.)
            return false;
        if (version >= 2 && (!r(s.epoch_taken)(s.seconds)(s.weather).ok || s.epoch_taken > 1 ||
            !std::isfinite(s.seconds) || !std::isfinite(s.weather.cloud_cover) || !std::isfinite(s.weather.rain_mm_h)))
            return false;
        if (version >= 3 && (!r(s.opportunity).ok || !std::isfinite(s.opportunity)))return false;
        if (version >= 4 && (!r(s.follow_shell)(s.explicit_clock).ok || s.follow_shell>1 || s.explicit_clock>1))return false;
        setup_ = s;
        explicit_clock_ = s.explicit_clock;
        vane_ = s.vane;
        if (!epoch_taken_ || s.epoch_taken) epoch_ = s.epoch_days;
        if (s.epoch_taken) {
            epoch_taken_ = true;
            seconds_ = s.seconds;
            opportunity_ = s.opportunity;
            weather_ = s.weather;
            dirty_ = true;
        }
        return true;
    }
    // in: 0 game clock, 1 vane, 2 shell clock, 3 weather. out: 0 sky, 1 sunlight, 2 vane heading, 3 sky to objects.
    int32_t row_port_count() const override { return stage_ == EphemerisStage::in ? 4 : 5; }
    ToolRowPort row_port(int32_t pin) const override {
        if (stage_ == EphemerisStage::in) {
            switch (pin) {
            case 0: return {ToolPortKind::Argument, 0.f, .2f, "game clock", std::uint32_t(sizeof(ClockSample))};
            case 1: return {ToolPortKind::Argument, 0.f, .4f, "vane", std::uint32_t(sizeof(VaneSettings))};
            case 2: return {ToolPortKind::Argument, 0.f, .6f, "shell clock", std::uint32_t(sizeof(NodusShellClock))};
            default: return {ToolPortKind::Argument, 0.f, .8f, "weather", std::uint32_t(sizeof(SkyWeather))};
            }
        }
        switch (pin) {
        case 0: return {ToolPortKind::Return, 1.f, .2f, "sky", std::uint32_t(sizeof(SkyState))};
        case 1: return {ToolPortKind::Return, 1.f, .4f, "sunlight", std::uint32_t(sizeof(double))};
        case 2: return {ToolPortKind::Return, 1.f, .6f, "vane heading", std::uint32_t(sizeof(double))};
        case 3: return {ToolPortKind::Return, 1.f, .8f, "sky to objects", 8};
        default: return {ToolPortKind::Return, 1.f, .9f, "environment state", sizeof(EnvironmentReading)};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        Fields fields;
        if (!context.row_ports || !fields.resolve(context.object)) return;
        const auto& ports = *context.row_ports;
        if (stage_ == EphemerisStage::out) {
            // The law answered earlier in this very tick: the sky it worked out is published now.
            if (*fields.ask != 0. && ports.can_publish(ports.host, 0, 1)) {
                collect(ports, fields);
                *fields.ask = 0.;
            }
            if (reading_ && ports.can_publish(ports.host,4,1) && ports.publish(ports.host,4,&*reading_,sizeof(*reading_)))
                reading_.reset();
            return;
        }
        std::size_t used{};
        for (VaneSettings vane{}; ports.consume(ports.host, 1, &vane, sizeof(vane), &used);)
            if (used == sizeof(vane)) { vane_ = vane; dirty_ = true; }
        // The first wall clock reading sets game second zero, in days since J2000.0.
        std::optional<NodusShellClock> wall;
        for (NodusShellClock clock{}; ports.consume(ports.host, 2, &clock, sizeof(clock), &used);)
            if (used == sizeof(clock)) {
                wall=clock;
                if (!epoch_taken_) {
                    epoch_ = (double(clock.unix_ns) * 1e-9 - 946728000.) / 86400.;
                    epoch_taken_ = dirty_ = true;
                }
            }
        for (SkyWeather weather{}; ports.consume(ports.host, 3, &weather, sizeof(weather), &used);)
            if (used == sizeof(weather)) {
                weather.cloud_cover = std::clamp(weather.cloud_cover, 0., 1.);
                weather.rain_mm_h = std::clamp(weather.rain_mm_h, 0., 100.);
                dirty_ = dirty_ || weather.cloud_cover != weather_.cloud_cover || weather.rain_mm_h != weather_.rain_mm_h;
                weather_ = weather;
            }
        bool timed = false;
        for (ClockSample sample{}; ports.consume(ports.host, 0, &sample, sizeof(sample), &used);)
            if (used == sizeof(sample) && std::isfinite(sample.seconds) && std::isfinite(sample.opportunity)) {
                explicit_clock_ = true;
                seconds_ = sample.seconds; opportunity_ = sample.opportunity; timed = true;
                if(setup_.period_s==0. && (seconds_!=last_ || opportunity_!=last_opportunity_))dirty_=true;
                else if(seconds_!=last_ && std::abs(seconds_ - last_) >= setup_.period_s)dirty_=true;
            }
        double period=setup_.period_s;
        if (setup_.follow_shell && !explicit_clock_) {
            period=std::max(period,EphemerisSetup::live_period_s);
            if (wall) {
                seconds_=(double(wall->unix_ns)*1e-9-946728000.)-epoch_*86400.;
                opportunity_=double(wall->monotonic_ns)*1e-9;
                timed=true;
            }
        }
        // A sky the out half could not yet publish is still held: the law runs again over the same inputs.
        if (*fields.ask != 0.) return;
        if (!timed && !dirty_) return;
        if (!dirty_ && evaluated_ && (seconds_ == last_ || std::abs(seconds_ - last_) < period)) return;
        *fields.cloud = weather_.cloud_cover;
        *fields.rain = weather_.rain_mm_h;
        *fields.latitude = vane_.latitude_deg;
        *fields.longitude = vane_.longitude_deg;
        *fields.heading = vane_.heading_deg;
        *fields.days = epoch_ + seconds_ / 86400.;
        if(fields.clock_seconds)*fields.clock_seconds=seconds_;
        if(fields.clock_opportunity)*fields.clock_opportunity=opportunity_;
        *fields.ask = 1.;
        last_ = seconds_;
        last_opportunity_ = opportunity_;
        evaluated_ = true;
        dirty_ = false;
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
        sky.latitude_deg = *f.latitude;
        sky.heading_deg = *f.heading;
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
        const double clear = 1. - *f.cloud;
        sky.light_intensity = intensity * clear;
        sky.sunlight_fraction = clear * sun_up * std::max(0., sky.sun[1]) / std::max(.01, setup_.rated_sun_sine);
        sky.cloud_cover = *f.cloud;
        sky.rain_mm_h = *f.rain;
        sky.revision = ++revision_;
        ports.publish(ports.host, 0, &sky, sizeof(sky));
        if(f.clock_seconds && f.clock_opportunity && (!ports.connected || ports.connected(ports.host,4)))
            reading_=EnvironmentReading{sky,{*f.clock_seconds,*f.clock_opportunity}};
        publish_record(ports, 3, &sky, sizeof(sky));
        if (sky.heading_deg != heading_sent_ && ports.can_publish(ports.host, 2, 1) &&
            ports.publish(ports.host, 2, &sky.heading_deg, sizeof(double)))
            heading_sent_ = sky.heading_deg;
        if (sky.sunlight_fraction != sunlight_ && ports.can_publish(ports.host, 1, 1) &&
            ports.publish(ports.host, 1, &sky.sunlight_fraction, sizeof(double)))
            sunlight_ = sky.sunlight_fraction;
    }
    EphemerisSetup setup_;
    EphemerisStage stage_;
    VaneSettings vane_{};
    SkyWeather weather_{};
    bool epoch_taken_{},explicit_clock_{};
    double epoch_{}, seconds_{}, opportunity_{}, last_{}, last_opportunity_{}, sunlight_{-1.}, revision_{}, heading_sent_{std::numeric_limits<double>::quiet_NaN()};
    std::optional<EnvironmentReading> reading_;
    bool evaluated_{}, dirty_{};
};
}

ITool* make_heavens_ephemeris_in() { return new HeavensEphemeris(EphemerisStage::in); }
ITool* make_heavens_ephemeris_out() { return new HeavensEphemeris(EphemerisStage::out); }
}
