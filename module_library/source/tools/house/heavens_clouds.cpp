// The heavens' cloud board. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "heavens_clouds.h"
#include "board_timing_card.h"
#include "heavens_ephemeris.h"

#include "tool_api.h"
#include "record_out.h"
#include "row_settings.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <numbers>
#include <optional>
#include <string_view>
#include <vector>

namespace studio::machines {
namespace {
// The field: a value noise on an integer lattice (a hashed value at each corner, smoothly interpolated), five octaves
// each half the size and half the weight of the last, scaled to 0 to 1.
double lattice(std::int64_t x, std::int64_t y, std::int64_t z) {
    std::uint64_t h = std::uint64_t(x) * 0x9E3779B97F4A7C15ull ^ std::uint64_t(y) * 0xC2B2AE3D27D4EB4Full ^
                      std::uint64_t(z) * 0x165667B19E3779F9ull;
    h ^= h >> 31; h *= 0xBF58476D1CE4E5B9ull; h ^= h >> 29; h *= 0x94D049BB133111EBull; h ^= h >> 32;
    return double(h >> 11) / double(1ull << 53);
}
double value_noise(double x, double y, double z) {
    const double fx = std::floor(x), fy = std::floor(y), fz = std::floor(z);
    const auto ix = std::int64_t(fx), iy = std::int64_t(fy), iz = std::int64_t(fz);
    const auto smooth = [](double t) { return t * t * t * (t * (t * 6. - 15.) + 10.); };
    const double u = smooth(x - fx), v = smooth(y - fy), w = smooth(z - fz);
    const auto mix = [](double a, double b, double t) { return a + (b - a) * t; };
    double corners[2][2];
    for (int k = 0; k < 2; ++k)
        for (int j = 0; j < 2; ++j)
            corners[k][j] = mix(lattice(ix, iy + j, iz + k), lattice(ix + 1, iy + j, iz + k), u);
    return mix(mix(corners[0][0], corners[0][1], v), mix(corners[1][0], corners[1][1], v), w);
}
double fractal(double x, double y, double z) {
    double total = 0., weight = .5, norm = 0., scale = 1.;
    for (int octave = 0; octave < 5; ++octave) {
        total += weight * value_noise(x * scale + 17.1 * octave, y * scale - 9.3 * octave, z * scale);
        norm += weight;
        weight *= .5;
        scale *= 2.;
    }
    return total / norm;
}

// The law's columns are fields of the table's object, float64 (the CPU law row, object mode, batch 1, follows this row):
// per-sample (count >= CloudTexture::height * CloudTexture::width + 1, the sun's beam being the last sample; the law's
// steps are that many): inputs noise, mu, mu_s, nu; outputs transmittance, sun_transmittance, lit, ambient. Scalars
// (count >= 1): cover, rain. The board is two rows around the law, all in ONE tick:
//   heavens_clouds_in | flow_if heavens_cloud_request | CPU law row | flow_end | heavens_clouds_out
// The in half fills the inputs and sets "heavens_cloud_request" to 1; the out half reads the outputs the same tick
// and sets it back to 0. A further field "cloud_near" (float64, count >= samples) carries each texel's haze factor
// from the in half to the out half.
struct Fields {
    static constexpr std::uint64_t samples = std::uint64_t(CloudTexture::height) * CloudTexture::width + 1;
    double *noise{}, *mu{}, *mu_s{}, *nu{}, *transmittance{}, *sun_transmittance{}, *lit{}, *ambient{};
    double *cover{}, *rain{}, *request{}, *near{};
    bool resolve(const ToolTableObject* object) {
        if (!object || !object->field) return false;
        bool all = true;
        const auto get = [&](const char* name, double*& out, std::uint64_t need) {
            std::uint64_t count{};
            const char* storage{};
            out = static_cast<double*>(object->field(object->host, name, &count, &storage));
            if (!out || !storage || std::string_view(storage) != "float64" || count < need) { out = nullptr; all = false; }
        };
        get("noise", noise, samples); get("mu", mu, samples); get("mu_s", mu_s, samples); get("nu", nu, samples);
        get("transmittance", transmittance, samples); get("sun_transmittance", sun_transmittance, samples);
        get("lit", lit, samples); get("ambient", ambient, samples);
        get("cover", cover, 1); get("rain", rain, 1); get("heavens_cloud_request", request, 1);
        get("cloud_near", near, samples);
        return all;
    }
};

enum class CloudStage { in, out };

class HeavensClouds final : public ITool {
public:
    explicit HeavensClouds(CloudStage stage) : stage_(stage) {
        if (stage == CloudStage::out) texture_ = std::make_unique<CloudTexture>();
    }
    const char* id_cstr() const noexcept override {
        return stage_ == CloudStage::in ? "heavens_clouds_in" : "heavens_clouds_out";
    }
    const char* name_cstr() const noexcept override {
        return stage_ == CloudStage::in ? "Heavens clouds in" : "Heavens clouds out";
    }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: the layer's height, the wind, the feature size, the change time, the ask and refill periods and the
    // fade distance and the last clock and card readings (magic 'HCLD').
    bool serialize(OutputArchive& out) const override {
        auto saved = setup_;
        if (stage_ == CloudStage::in) {
            saved.seconds = now_;
            saved.cover = cover_.value_or(0.);
            saved.rain = rain_card_.value_or(0.);
            saved.have_cover = cover_.has_value();
            saved.have_rain = rain_card_.has_value();
        }
        return saved.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        CloudSetup s;
        std::uint32_t tag{}, version{};
        if (!r(tag)(version).ok || tag != house::magic("HCLD") || (version != 1 && version != 2) ||
            !r(s.base_m)(s.wind[0])(s.wind[1])(s.feature_m)(s.change_s)(s.ask_s)(s.refill_s)(s.fade_m).ok ||
            !std::isfinite(s.base_m) || s.base_m <= 0. || !std::isfinite(s.wind[0]) || !std::isfinite(s.wind[1]) ||
            !std::isfinite(s.feature_m) || s.feature_m <= 0. || !std::isfinite(s.change_s) || s.change_s <= 0. ||
            !std::isfinite(s.ask_s) || s.ask_s < 0. || !std::isfinite(s.refill_s) || s.refill_s < 0. ||
            !std::isfinite(s.fade_m) || s.fade_m <= 0.)
            return false;
        if (version == 2 && (!r(s.seconds)(s.cover)(s.rain)(s.have_cover)(s.have_rain).ok ||
            !std::isfinite(s.seconds) || !std::isfinite(s.cover) || !std::isfinite(s.rain) ||
            s.have_cover > 1 || s.have_rain > 1)) return false;
        setup_ = s;
        now_ = s.seconds;
        cover_ = s.have_cover ? std::optional<double>{s.cover} : std::nullopt;
        rain_card_ = s.have_rain ? std::optional<double>{s.rain} : std::nullopt;
        return true;
    }
    // in: 0 sky in, 1 cover in, 2 rain in, 3 room clock, 4 sky out, 5 enable out, 6 sky to Phong.
    // out: 0 weather out, 1 texture out, 2 garden weather, 3 texture to Phong.
    int32_t row_port_count() const override { return stage_ == CloudStage::in ? 7 : 4; }
    ToolRowPort row_port(int32_t pin) const override {
        if (stage_ == CloudStage::in) {
            switch (pin) {
            case 0: return {ToolPortKind::Argument, 0.f, .2f, "sky", std::uint32_t(sizeof(SkyState))};
            case 1: return {ToolPortKind::Argument, 0.f, .4f, "cover", std::uint32_t(sizeof(std::uint64_t))};
            case 2: return {ToolPortKind::Argument, 0.f, .6f, "rain", std::uint32_t(sizeof(std::uint64_t))};
            case 3: return {ToolPortKind::Argument, 0.f, .8f, "room clock", std::uint32_t(sizeof(ClockSample))};
            case 4: return {ToolPortKind::Return, 1.f, .2f, "sky", std::uint32_t(sizeof(SkyState))};
            case 5: return {ToolPortKind::Return, 1.f, .5f, "enable", std::uint32_t(sizeof(std::uint64_t))};
            default: return {ToolPortKind::Return, 1.f, .8f, "sky to objects", 8};
            }
        }
        switch (pin) {
        case 0: return {ToolPortKind::Return, 1.f, .2f, "weather", std::uint32_t(sizeof(SkyWeather))};
        case 1: return {ToolPortKind::Return, 1.f, .4f, "texture", std::uint32_t(sizeof(CloudTexture))};
        case 2: return {ToolPortKind::Return, 1.f, .6f, "garden weather", std::uint32_t(sizeof(SkyWeather))};
        default: return {ToolPortKind::Return, 1.f, .8f, "texture to objects", 8};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        Fields f;
        if (!context.row_ports || !f.resolve(context.object)) return;
        const auto& ports = *context.row_ports;
        if (stage_ == CloudStage::out) {
            // The law answered earlier in this very tick: read what it worked out for the texture asked of it.
            if (*f.request != 0.) collect(f);
            if (pending_weather_ && ports.can_publish(ports.host, 0, 1)) {
                ports.publish(ports.host, 0, &weather_, sizeof(weather_));
                pending_weather_ = false;
            }
            if (pending_garden_ && ports.can_publish(ports.host, 2, 1)) {
                ports.publish(ports.host, 2, &weather_, sizeof(weather_));
                pending_garden_ = false;
            }
            if (pending_texture_ && ports.can_publish(ports.host, 1, 1)) {
                ports.publish(ports.host, 1, texture_.get(), sizeof(CloudTexture));
                publish_record(ports, 3, texture_.get(), sizeof(CloudTexture));
                pending_texture_ = false;
            }
            return;
        }
        std::size_t used{};
        for (SkyState sky{}; ports.consume(ports.host, 0, &sky, sizeof(sky), &used);)
            if (used == sizeof(sky)) { sky_ = sky; have_sky_ = true; pending_sky_ = true; }
        bool card_changed = false;
        for (int pin : {1, 2})
            for (std::uint64_t packet{}; ports.consume(ports.host, pin, &packet, sizeof(packet), &used);) {
                if (used != sizeof(packet)) continue;
                double value{};
                const bool read = nodus_tensor_read(packet, 0, &value, sizeof(value)) == int64_t(sizeof(value));
                nodus_tensor_destroy(packet);
                if (!read || !std::isfinite(value)) continue;
                auto& slot = pin == 1 ? cover_ : rain_card_;
                card_changed = card_changed || !slot || *slot != value;
                slot = value;
            }
        for (ClockSample sample{}; ports.consume(ports.host, 3, &sample, sizeof(sample), &used);)
            if (used == sizeof(sample) && std::isfinite(sample.seconds) && std::isfinite(sample.opportunity)) now_ = sample.seconds;
        // The question to the card, each ask_s of game time: a fresh packet each time (the card's feed takes it).
        if ((!asked_ || (now_!=asked_at_ && std::abs(now_ - asked_at_) >= setup_.ask_s)) && ports.can_publish(ports.host, 5, 1)) {
            const std::uint64_t shape[1]{1};
            const double one = 1.;
            const auto packet = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
            if (packet && nodus_tensor_write(packet, 0, &one, sizeof(one)) == int64_t(sizeof(one)) &&
                ports.publish(ports.host, 5, &packet, sizeof(packet))) {
                asked_ = true;
                asked_at_ = now_;
            } else if (packet) nodus_tensor_destroy(packet);
        }
        // A card pulled, or not yet answered: clear skies.
        const double cover = std::clamp(cover_.value_or(0.), 0., 1.), rain = std::max(0., rain_card_.value_or(0.));
        const std::array<double,3> sun{sky_.sun[0],sky_.sun[1],sky_.sun[2]};
        if (have_sky_ && (card_changed || !filled_ || (now_!=filled_at_ && std::abs(now_ - filled_at_) >= setup_.refill_s) ||
                          sun != filled_sun_)) {
            request(f, cover, rain);
            filled_ = true;
            filled_at_ = now_;
            filled_sun_ = sun;
        }
        if (pending_sky_ && ports.can_publish(ports.host, 4, 1)) {
            ports.publish(ports.host, 4, &sky_, sizeof(sky_));
            publish_record(ports, 6, &sky_, sizeof(sky_));
            pending_sky_ = false;
        }
    }
private:
    // The field where a ray from the house in direction (x, mu, z) meets the layer, and how far that is.
    double field(double x, double mu, double z, double& distance) {
        const double reach = setup_.base_m / std::max(mu, .02);
        const double px = x * reach - setup_.wind[0] * now_, pz = z * reach - setup_.wind[1] * now_;
        distance = reach;
        return fractal(px / setup_.feature_m, pz / setup_.feature_m, now_ / setup_.change_s);
    }
    void sample(Fields& f, std::uint64_t k, double noise, double mu, double mu_s, double nu) {
        f.noise[k] = noise;
        f.mu[k] = mu;
        f.mu_s[k] = mu_s;
        f.nu[k] = std::clamp(nu, -1., 1.);
    }
    // The law's per-sample inputs: every texel's view direction, then the sun's beam over the house.
    void request(Fields& f, double cover, double rain) {
        *f.cover = cover;
        *f.rain = rain;
        const double sun[3]{sky_.sun[0], sky_.sun[1], sky_.sun[2]};
        std::uint64_t k = 0;
        for (int row = 0; row < CloudTexture::height; ++row) {
            const double s = (row + .5) / CloudTexture::height, mu = s * s;
            const double across = std::sqrt(std::max(0., 1. - mu * mu));
            for (int column = 0; column < CloudTexture::width; ++column, ++k) {
                const double phi = 2. * std::numbers::pi * (column + .5) / CloudTexture::width;
                const double x = across * std::cos(phi), z = across * std::sin(phi);
                double distance{};
                const double noise = field(x, mu, z, distance);
                sample(f, k, noise, mu, sun[1], x * sun[0] + mu * sun[1] + z * sun[2]);
                // Distant clouds fade into the haze: what the layer adds and takes away both go with distance.
                f.near[k] = std::exp(-distance / setup_.fade_m);
            }
        }
        // The sun's beam over the house (straight up when the sun is low: a low sun's beam crosses the layer far
        // away, where the texture has faded it).
        const double rise = std::max(sun[1], .05);
        double distance{};
        const double noise = field(sun[1] > .05 ? sun[0] : 0., rise, sun[1] > .05 ? sun[2] : 0., distance);
        sample(f, k, noise, rise, rise, 1.);
        *f.request = 1.;
    }
    void collect(Fields& f) {
        *f.request = 0.;
        auto& t = *texture_;
        std::uint64_t k = 0;
        for (int row = 0; row < CloudTexture::height; ++row)
            for (int column = 0; column < CloudTexture::width; ++column, ++k) {
                auto* texel = t.texel[row][column];
                texel[0] = float(f.lit[k] * f.near[k]);
                texel[1] = float(f.ambient[k] * f.near[k]);
                texel[2] = float(1. - (1. - f.transmittance[k]) * f.near[k]);
                texel[3] = 0.f;
            }
        // What reaches a surface facing up: each texel's share weighted by mu d omega, d omega = d mu d phi with
        // d mu = 2 s ds (rows are s = sqrt(mu)); normalised so a uniform value gives itself.
        double through = 0., scattered = 0., weights = 0.;
        for (int row = 0; row < CloudTexture::height; ++row) {
            const double s = (row + .5) / CloudTexture::height, weight = s * s * 2. * s;
            for (int column = 0; column < CloudTexture::width; ++column) {
                const auto* texel = t.texel[row][column];
                through += weight * (double(texel[2]) + texel[1]);
                scattered += weight * texel[0];
                weights += weight;
            }
        }
        t.sky_through = float(through / weights);
        t.sun_scattered = float(scattered / weights);
        weather_.cloud_cover = std::clamp(1. - f.sun_transmittance[k], 0., 1.);
        weather_.rain_mm_h = *f.rain;
        t.revision += 1.;
        pending_texture_ = pending_weather_ = pending_garden_ = true;
    }

    CloudStage stage_;
    CloudSetup setup_;
    std::unique_ptr<CloudTexture> texture_;
    SkyState sky_{};
    SkyWeather weather_{};
    std::optional<double> cover_, rain_card_;
    double now_{}, asked_at_{}, filled_at_{};
    std::array<double,3> filled_sun_{};
    bool have_sky_{}, asked_{}, filled_{}, pending_sky_{}, pending_weather_{}, pending_texture_{}, pending_garden_{};
};
}

ITool* make_heavens_clouds_in() { return new HeavensClouds(CloudStage::in); }
ITool* make_heavens_clouds_out() { return new HeavensClouds(CloudStage::out); }
}
