// The heavens' atmosphere board. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "heavens_atmosphere.h"
#include "heavens_ephemeris.h"

#include "tool_api.h"
#include "record_out.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <numbers>

namespace studio::machines {
namespace {
// The sun's angular radius, and the solid angle of its disk.
constexpr double sun_radius = .2667 * std::numbers::pi / 180.;
const double sun_solid_angle = 2. * std::numbers::pi * (1. - std::cos(sun_radius));

class HeavensAtmosphere final : public ITool {
public:
    HeavensAtmosphere(std::string id, AtmosphereLayout layout, AtmosphereSetup setup)
        : id_(std::move(id)), layout_(std::move(layout)), setup_(setup),
          sky_fields_(std::size_t(layout_.sky_slots), 0.), sun_fields_(std::size_t(layout_.sun_slots), 0.),
          texture_(std::make_unique<SkyTexture>()) {
        for (const int slot : layout_.sky_buffer_slot) sky_buffers_.push_back(&sky_fields_.at(std::size_t(slot)));
        for (const int slot : layout_.sun_buffer_slot) sun_buffers_.push_back(&sun_fields_.at(std::size_t(slot)));
        // The scene's sun of intensity 1 is the zenith sun at the ground.
        if (layout_.sun) zenith_ = transmittance(1.);
    }
    const char* id_cstr() const noexcept override { return id_.c_str(); }
    const char* name_cstr() const noexcept override { return "Heavens atmosphere"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 5; }
    ToolRowPort row_port(int32_t pin) const override {
        switch (pin) {
        case 0: return {ToolPortKind::Argument, 0.f, .5f, "sky", std::uint32_t(sizeof(SkyState))};
        case 1: return {ToolPortKind::Return, 1.f, .33f, "sky", std::uint32_t(sizeof(SkyState))};
        case 2: return {ToolPortKind::Return, 1.f, .67f, "texture", std::uint32_t(sizeof(SkyTexture))};
        case 3: return {ToolPortKind::Return, 1.f, .8f, "sky to objects", 8};
        default: return {ToolPortKind::Return, 1.f, .9f, "texture to objects", 8};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports || !layout_.sky || !layout_.sun) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};
        bool arrived = false;
        for (SkyState sky{}; ports.consume(ports.host, 0, &sky, sizeof(sky), &used);)
            if (used == sizeof(sky)) { sky_ = sky; arrived = true; }
        if (arrived) {
            // The lighting body is the one the ephemeris lights the ground with: its direction is the light's,
            // reversed. Its colour is its transmittance through the air, relative to the zenith sun's.
            const double sine = -sky_.light[1];
            const auto through = transmittance(sine);
            for (int c = 0; c < 3; ++c) sky_.light_color[c] = zenith_[c] > 0. ? through[c] / zenith_[c] : 0.;
            pending_sky_ = true;
            const double elevation = std::asin(std::clamp(sky_.sun[1], -1., 1.)) * 180. / std::numbers::pi;
            if (!filled_ || std::abs(elevation - filled_elevation_) >= setup_.threshold_deg) {
                fill(sky_.sun[1]);
                filled_elevation_ = elevation;
                filled_ = true;
                pending_texture_ = true;
            }
        }
        if (pending_sky_ && ports.can_publish(ports.host, 1, 1)) {
            ports.publish(ports.host, 1, &sky_, sizeof(sky_));
            publish_record(ports, 3, &sky_, sizeof(sky_));
            pending_sky_ = false;
        }
        if (pending_texture_ && ports.can_publish(ports.host, 2, 1)) {
            ports.publish(ports.host, 2, texture_.get(), sizeof(SkyTexture));
            publish_record(ports, 4, texture_.get(), sizeof(SkyTexture));
            pending_texture_ = false;
        }
    }
private:
    std::array<double, 3> transmittance(double sine) {
        sun_fields_.at(std::size_t(layout_.sun_mu_s)) = std::clamp(sine, -1., 1.);
        sun_fields_.at(std::size_t(layout_.sun_aerosol)) = setup_.aerosol;
        const int32_t scalar_extent{};
        layout_.sun(sun_buffers_.data(), &scalar_extent);
        return {sun_fields_.at(std::size_t(layout_.sun_r)), sun_fields_.at(std::size_t(layout_.sun_g)),
                sun_fields_.at(std::size_t(layout_.sun_b))};
    }
    void fill(double sun_sine) {
        auto& t = *texture_;
        const double mu_s = std::clamp(sun_sine, -1., 1.);
        const double sun_cos = std::sqrt(std::max(0., 1. - mu_s * mu_s));
        auto& f = sky_fields_;
        const auto at = [&](int slot) -> double& { return f.at(std::size_t(slot)); };
        at(layout_.mu_s) = mu_s;
        at(layout_.aerosol) = setup_.aerosol;
        const int32_t scalar_extent{};
        for (int row = 0; row < SkyTexture::height; ++row) {
            const double s = -1. + 2. * (row + .5) / SkyTexture::height;
            const double mu = std::copysign(s * s, s);
            const double view_cos = std::sqrt(std::max(0., 1. - mu * mu));
            for (int column = 0; column < SkyTexture::width; ++column) {
                const double phi = std::numbers::pi * (column + .5) / SkyTexture::width;
                at(layout_.mu) = mu;
                at(layout_.nu) = std::clamp(view_cos * sun_cos * std::cos(phi) + mu * mu_s, -1., 1.);
                // The view ray's midpoint sum: each step's in-scattering attenuated by the optical depth to its
                // middle; then the ground, attenuated by the whole path.
                const int steps = std::max(1, setup_.view_steps);
                double radiance[3]{}, depth[3]{};
                for (int k = 0; k < steps; ++k) {
                    at(layout_.fraction) = (k + .5) / steps;
                    layout_.sky(sky_buffers_.data(), &scalar_extent);
                    const double step = at(layout_.ray) / steps;
                    for (int c = 0; c < 3; ++c) {
                        const double extinction = at(layout_.extinction[c]);
                        radiance[c] += std::exp(-(depth[c] + extinction * step / 2.)) * at(layout_.scatter[c]) * step;
                        depth[c] += extinction * step;
                    }
                }
                for (int c = 0; c < 3; ++c) {
                    radiance[c] += std::exp(-depth[c]) * at(layout_.ground[c]);
                    t.rgb[row][column][c] = zenith_[c] > 0. ? float(std::numbers::pi * radiance[c] / zenith_[c]) : 0.f;
                }
            }
        }
        // The sky's irradiance up and down: sum L |mu| d omega over each hemisphere, d omega = d mu d phi with
        // d mu = 2 |s| ds; the texture's 0 to 180 degrees is half the circle. Over pi: the scene's diffuse term
        // has no 1/pi, so this is what a white surface reflects (a uniform sky of radiance L gives L).
        double up[3]{}, down[3]{};
        const double ds = 2. / SkyTexture::height, dphi = std::numbers::pi / SkyTexture::width;
        for (int row = 0; row < SkyTexture::height; ++row) {
            const double s = -1. + 2. * (row + .5) / SkyTexture::height;
            const double mu = std::copysign(s * s, s);
            const double weight = std::abs(mu) * 2. * std::abs(s) * ds * dphi * 2. / std::numbers::pi;
            for (int column = 0; column < SkyTexture::width; ++column)
                for (int c = 0; c < 3; ++c) (mu > 0. ? up : down)[c] += weight * t.rgb[row][column][c];
        }
        for (int c = 0; c < 3; ++c) { t.irradiance_up[c] = float(up[c]); t.irradiance_down[c] = float(down[c]); }
        // The sun's disk: its transmitted irradiance spread over its solid angle, in the same units.
        const auto through = transmittance(mu_s);
        for (int c = 0; c < 3; ++c)
            t.sun_disk[c] = zenith_[c] > 0. ? float(through[c] / zenith_[c] / sun_solid_angle) : 0.f;
        t.body_sine = mu_s;
        t.revision += 1.;
    }

    std::string id_;
    AtmosphereLayout layout_;
    AtmosphereSetup setup_;
    std::vector<double> sky_fields_, sun_fields_;
    std::vector<void*> sky_buffers_, sun_buffers_;
    std::unique_ptr<SkyTexture> texture_;
    std::array<double, 3> zenith_{};
    SkyState sky_{};
    double filled_elevation_{};
    bool filled_{}, pending_sky_{}, pending_texture_{};
};
}

ITool* make_heavens_atmosphere(std::string id, AtmosphereLayout layout, AtmosphereSetup setup) {
    return new HeavensAtmosphere(std::move(id), std::move(layout), setup);
}
}
