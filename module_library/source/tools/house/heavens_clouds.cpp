// The heavens' cloud board. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "heavens_clouds.h"
#include "board_timing_card.h"
#include "heavens_ephemeris.h"

#include "tool_api.h"
#include "record_out.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <numbers>
#include <optional>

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

class HeavensClouds final : public ITool {
public:
    HeavensClouds(std::string id, CloudLayout layout, CloudSetup setup)
        : id_(std::move(id)), layout_(std::move(layout)), setup_(setup), fields_(std::size_t(layout_.slots), 0.),
          texture_(std::make_unique<CloudTexture>()) {
        for (const int slot : layout_.buffer_slot) buffers_.push_back(&fields_.at(std::size_t(slot)));
    }
    const char* id_cstr() const noexcept override { return id_.c_str(); }
    const char* name_cstr() const noexcept override { return "Heavens clouds"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 11; }
    ToolRowPort row_port(int32_t pin) const override {
        switch (pin) {
        case 0: return {ToolPortKind::Argument, 0.f, .2f, "sky", std::uint32_t(sizeof(SkyState))};
        case 1: return {ToolPortKind::Argument, 0.f, .4f, "cover", std::uint32_t(sizeof(std::uint64_t))};
        case 2: return {ToolPortKind::Argument, 0.f, .6f, "rain", std::uint32_t(sizeof(std::uint64_t))};
        case 3: return {ToolPortKind::Argument, 0.f, .8f, "room clock", std::uint32_t(sizeof(ClockSample))};
        case 4: return {ToolPortKind::Return, 1.f, .2f, "sky", std::uint32_t(sizeof(SkyState))};
        case 5: return {ToolPortKind::Return, 1.f, .4f, "enable", std::uint32_t(sizeof(std::uint64_t))};
        case 6: return {ToolPortKind::Return, 1.f, .6f, "weather", std::uint32_t(sizeof(SkyWeather))};
        case 7: return {ToolPortKind::Return, 1.f, .8f, "texture", std::uint32_t(sizeof(CloudTexture))};
        case 8: return {ToolPortKind::Return, 1.f, .9f, "garden weather", std::uint32_t(sizeof(SkyWeather))};
        case 9: return {ToolPortKind::Return, 1.f, .95f, "sky to objects", 8};
        default: return {ToolPortKind::Return, 1.f, .97f, "texture to objects", 8};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports || !layout_.law) return;
        const auto& ports = *context.row_ports;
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
                auto& slot = pin == 1 ? cover_ : rain_;
                card_changed = card_changed || !slot || *slot != value;
                slot = value;
            }
        for (ClockSample sample{}; ports.consume(ports.host, 3, &sample, sizeof(sample), &used);)
            if (used == sizeof(sample) && std::isfinite(sample.seconds)) now_ = sample.seconds;
        // The question to the card, each ask_s of game time: a fresh packet each time (the card's feed takes it).
        if ((!asked_ || now_ - asked_at_ >= setup_.ask_s) && ports.can_publish(ports.host, 5, 1)) {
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
        const double cover = std::clamp(cover_.value_or(0.), 0., 1.), rain = std::max(0., rain_.value_or(0.));
        if (have_sky_ && (card_changed || !filled_ || now_ - filled_at_ >= setup_.refill_s ||
                          sky_.sun[1] != filled_sun_)) {
            fill(cover, rain);
            filled_ = true;
            filled_at_ = now_;
            filled_sun_ = sky_.sun[1];
            pending_texture_ = pending_weather_ = pending_garden_ = true;
        }
        if (pending_sky_ && ports.can_publish(ports.host, 4, 1)) {
            ports.publish(ports.host, 4, &sky_, sizeof(sky_));
            publish_record(ports, 9, &sky_, sizeof(sky_));
            pending_sky_ = false;
        }
        if (pending_weather_ && ports.can_publish(ports.host, 6, 1)) {
            ports.publish(ports.host, 6, &weather_, sizeof(weather_));
            pending_weather_ = false;
        }
        if (pending_garden_ && ports.can_publish(ports.host, 8, 1)) {
            ports.publish(ports.host, 8, &weather_, sizeof(weather_));
            pending_garden_ = false;
        }
        if (pending_texture_ && ports.can_publish(ports.host, 7, 1)) {
            ports.publish(ports.host, 7, texture_.get(), sizeof(CloudTexture));
            publish_record(ports, 10, texture_.get(), sizeof(CloudTexture));
            pending_texture_ = false;
        }
    }
private:
    double& at(int slot) { return fields_.at(std::size_t(slot)); }
    // The field where a ray from the house in direction (x, mu, z) meets the layer, and how far that is.
    double field(double x, double mu, double z, double& distance) {
        const double reach = setup_.base_m / std::max(mu, .02);
        const double px = x * reach - setup_.wind[0] * now_, pz = z * reach - setup_.wind[1] * now_;
        distance = reach;
        return fractal(px / setup_.feature_m, pz / setup_.feature_m, now_ / setup_.change_s);
    }
    void evaluate(double noise, double mu, double mu_s, double nu) {
        at(layout_.noise) = noise;
        at(layout_.mu) = mu;
        at(layout_.mu_s) = mu_s;
        at(layout_.nu) = std::clamp(nu, -1., 1.);
        const int32_t scalar_extent{};
        layout_.law(buffers_.data(), &scalar_extent);
    }
    void fill(double cover, double rain) {
        at(layout_.cover) = cover;
        at(layout_.rain) = rain;
        const double sun[3]{sky_.sun[0], sky_.sun[1], sky_.sun[2]};
        auto& t = *texture_;
        for (int row = 0; row < CloudTexture::height; ++row) {
            const double s = (row + .5) / CloudTexture::height, mu = s * s;
            const double across = std::sqrt(std::max(0., 1. - mu * mu));
            for (int column = 0; column < CloudTexture::width; ++column) {
                const double phi = 2. * std::numbers::pi * (column + .5) / CloudTexture::width;
                const double x = across * std::cos(phi), z = across * std::sin(phi);
                double distance{};
                const double noise = field(x, mu, z, distance);
                evaluate(noise, mu, sun[1], x * sun[0] + mu * sun[1] + z * sun[2]);
                // Distant clouds fade into the haze: what the layer adds and takes away both go with distance.
                const double near = std::exp(-distance / setup_.fade_m);
                auto* texel = t.texel[row][column];
                texel[0] = float(at(layout_.lit) * near);
                texel[1] = float(at(layout_.ambient) * near);
                texel[2] = float(1. - (1. - at(layout_.transmittance)) * near);
                texel[3] = 0.f;
            }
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
        // The sun's beam over the house (straight up when the sun is low: a low sun's beam crosses the layer far
        // away, where the texture has faded it).
        const double rise = std::max(sun[1], .05);
        double distance{};
        const double noise = field(sun[1] > .05 ? sun[0] : 0., rise, sun[1] > .05 ? sun[2] : 0., distance);
        evaluate(noise, rise, rise, 1.);
        weather_.cloud_cover = std::clamp(1. - at(layout_.sun_transmittance), 0., 1.);
        weather_.rain_mm_h = rain;
        t.revision += 1.;
    }

    std::string id_;
    CloudLayout layout_;
    CloudSetup setup_;
    std::vector<double> fields_;
    std::vector<void*> buffers_;
    std::unique_ptr<CloudTexture> texture_;
    SkyState sky_{};
    SkyWeather weather_{};
    std::optional<double> cover_, rain_;
    double now_{}, asked_at_{}, filled_at_{}, filled_sun_{};
    bool have_sky_{}, asked_{}, filled_{}, pending_sky_{}, pending_weather_{}, pending_texture_{}, pending_garden_{};
};
}

ITool* make_heavens_clouds(std::string id, CloudLayout layout, CloudSetup setup) {
    return new HeavensClouds(std::move(id), std::move(layout), setup);
}
}
