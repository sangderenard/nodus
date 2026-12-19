// The heavens' atmosphere board. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "heavens_atmosphere.h"
#include "heavens_ephemeris.h"

#include "tool_api.h"
#include "record_out.h"
#include "row_settings.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <numbers>
#include <string>
#include <string_view>

namespace studio::machines {
namespace {
// The sun's angular radius, and the solid angle of its disk.
constexpr double sun_radius = .2667 * std::numbers::pi / 180.;
const double sun_solid_angle = 2. * std::numbers::pi * (1. - std::cos(sun_radius));

// The laws' columns are fields of the table's object, float64 (the CPU law rows, object mode, batch 1, follow this row).
//  sky law   steps = SkyTexture::height * SkyTexture::width * view_steps, per-sample (count >= steps): inputs mu, nu, s;
//            outputs ray_m, scatter_r/g/b, extinction_r/g/b, ground_r/g/b; scalars (count >= 1): mu_s, aerosol.
//            Gated by a flow_if on the field "heavens_sky_request" (this row sets it to 1 on the tick it fills the
//            sample inputs, and back to 0 when it has read the outputs).
//  sun law   steps = 3, per-sample: input sun_mu_s (the zenith 1, the lighting body's sine, the sun's sine), outputs
//            sun_r, sun_g, sun_b; scalar sun_aerosol. The law's own columns mu_s and aerosol are mapped by its
//            settings to sun_mu_s and sun_aerosol, because the sky law's mu_s and aerosol are in the same object.
//            Gated by "heavens_sun_request" the same way.
// The board is two rows around the laws, all in ONE tick:
//   heavens_atmosphere_in | flow_if heavens_sun_request | sun law row | flow_end |
//   flow_if heavens_sky_request | sky law row | flow_end | heavens_atmosphere_out
// The in half writes the inputs and raises the requests; the out half reads the outputs the same tick and lowers
// them. The sky the laws were asked about travels to the out half in the field "atmosphere_sky" (float64, count
// sizeof(SkyState)/8: a SkyState's doubles in order).
struct Fields {
    double *mu{}, *nu{}, *s{}, *mu_s{}, *aerosol{}, *ray{};
    double *scatter[3]{}, *extinction[3]{}, *ground[3]{};
    double *sun_mu_s{}, *sun_aerosol{}, *sun_rgb[3]{}, *sky_request{}, *sun_request{}, *asked_sky{};
    std::uint64_t sky_samples{}, sun_samples{};
    bool resolve(const ToolTableObject* object, std::uint64_t texels) {
        if (!object || !object->field) return false;
        bool all = true;
        const auto get = [&](const char* name, double*& out, std::uint64_t need, std::uint64_t* have = nullptr) {
            std::uint64_t count{};
            const char* storage{};
            out = static_cast<double*>(object->field(object->host, name, &count, &storage));
            if (!out || !storage || std::string_view(storage) != "float64" || count < need) { out = nullptr; all = false; }
            if (have) *have = count;
        };
        get("mu", mu, texels); get("nu", nu, texels); get("s", s, texels); get("ray_m", ray, texels);
        get("mu_s", mu_s, 1); get("aerosol", aerosol, 1);
        const char* rgb[3]{"r", "g", "b"};
        for (int c = 0; c < 3; ++c) {
            get((std::string("scatter_") + rgb[c]).c_str(), scatter[c], texels);
            get((std::string("extinction_") + rgb[c]).c_str(), extinction[c], texels);
            get((std::string("ground_") + rgb[c]).c_str(), ground[c], texels);
            get((std::string("sun_") + rgb[c]).c_str(), sun_rgb[c], 3);
        }
        get("sun_mu_s", sun_mu_s, 3); get("sun_aerosol", sun_aerosol, 1);
        get("atmosphere_sky", asked_sky, sizeof(SkyState) / sizeof(double));
        get("heavens_sky_request", sky_request, 1); get("heavens_sun_request", sun_request, 1);
        return all;
    }
};

enum class AtmosphereStage { in, out };

class HeavensAtmosphere final : public ITool {
public:
    explicit HeavensAtmosphere(AtmosphereStage stage) : stage_(stage) {
        if (stage == AtmosphereStage::out) texture_ = std::make_unique<SkyTexture>();
    }
    const char* id_cstr() const noexcept override {
        return stage_ == AtmosphereStage::in ? "heavens_atmosphere_in" : "heavens_atmosphere_out";
    }
    const char* name_cstr() const noexcept override {
        return stage_ == AtmosphereStage::in ? "Heavens atmosphere in" : "Heavens atmosphere out";
    }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: the aerosol amount, the refill threshold and the view ray's steps (magic 'HATM', version 1).
    bool serialize(OutputArchive& out) const override {
        return setup_.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        AtmosphereSetup s;
        std::int32_t steps{};
        if (!house::open_settings(r, house::magic("HATM"), 1) || !r(s.aerosol)(s.threshold_deg)(steps).ok ||
            !std::isfinite(s.aerosol) || s.aerosol < 0. || !std::isfinite(s.threshold_deg) || s.threshold_deg < 0. ||
            steps < 1 || steps > 64)
            return false;
        s.view_steps = steps;
        setup_ = s;
        return true;
    }
    // in: 0 sky in. out: 0 sky out, 1 texture out, 2 sky to Phong, 3 texture to Phong.
    int32_t row_port_count() const override { return stage_ == AtmosphereStage::in ? 1 : 4; }
    ToolRowPort row_port(int32_t pin) const override {
        if (stage_ == AtmosphereStage::in) return {ToolPortKind::Argument, 0.f, .5f, "sky", std::uint32_t(sizeof(SkyState))};
        switch (pin) {
        case 0: return {ToolPortKind::Return, 1.f, .2f, "sky", std::uint32_t(sizeof(SkyState))};
        case 1: return {ToolPortKind::Return, 1.f, .4f, "texture", std::uint32_t(sizeof(SkyTexture))};
        case 2: return {ToolPortKind::Return, 1.f, .6f, "sky to objects", 8};
        default: return {ToolPortKind::Return, 1.f, .8f, "texture to objects", 8};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        const auto steps = std::uint64_t(std::max(1, setup_.view_steps));
        Fields f;
        if (!context.row_ports || !f.resolve(context.object, std::uint64_t(SkyTexture::height) * SkyTexture::width * steps))
            return;
        const auto& ports = *context.row_ports;
        if (stage_ == AtmosphereStage::out) {
            // The laws answered earlier in this very tick: read what they worked out for the sky asked of them.
            if (*f.sun_request != 0.) collect(f);
            publish(ports);
            return;
        }
        std::size_t used{};
        bool arrived = false;
        SkyState sky{};
        for (SkyState next{}; ports.consume(ports.host, 0, &next, sizeof(next), &used);)
            if (used == sizeof(next)) { sky = next; arrived = true; }
        if (!arrived) return;
        // The lighting body is the one the ephemeris lights the ground with: its direction is the light's,
        // reversed. Its colour is its transmittance through the air, relative to the zenith sun's. The scene's
        // sun of intensity 1 is the zenith sun at the ground (sample 0).
        const double elevation = std::asin(std::clamp(sky.sun[1], -1., 1.)) * 180. / std::numbers::pi;
        f.sun_mu_s[0] = 1.;
        f.sun_mu_s[1] = std::clamp(-sky.light[1], -1., 1.);
        f.sun_mu_s[2] = std::clamp(sky.sun[1], -1., 1.);
        *f.sun_aerosol = setup_.aerosol;
        *f.sun_request = 1.;
        std::memcpy(f.asked_sky, &sky, sizeof(sky));
        if (!filled_ || std::abs(elevation - filled_elevation_) >= setup_.threshold_deg) {
            filled_elevation_ = elevation;
            filled_ = true;
            request_texture(f, sky, steps);
        }
    }
private:
    // The sky law's per-sample inputs for every texel's view ray: the texel's mu and the angle to the sun (nu), at
    // each midpoint of its steps.
    void request_texture(Fields& f, const SkyState& sky, std::uint64_t steps) {
        const double mu_s = std::clamp(sky.sun[1], -1., 1.);
        const double sun_cos = std::sqrt(std::max(0., 1. - mu_s * mu_s));
        *f.mu_s = mu_s;
        *f.aerosol = setup_.aerosol;
        std::uint64_t k = 0;
        for (int row = 0; row < SkyTexture::height; ++row) {
            const double sv = -1. + 2. * (row + .5) / SkyTexture::height;
            const double mu = std::copysign(sv * sv, sv);
            const double view_cos = std::sqrt(std::max(0., 1. - mu * mu));
            for (int column = 0; column < SkyTexture::width; ++column) {
                const double phi = std::numbers::pi * (column + .5) / SkyTexture::width;
                const double nu = std::clamp(view_cos * sun_cos * std::cos(phi) + mu * mu_s, -1., 1.);
                for (std::uint64_t step = 0; step < steps; ++step, ++k) {
                    f.mu[k] = mu;
                    f.nu[k] = nu;
                    f.s[k] = (double(step) + .5) / double(steps);
                }
            }
        }
        *f.sky_request = 1.;
    }
    void publish(const ToolRowPortAccess& ports) {
        if (pending_sky_ && ports.can_publish(ports.host, 0, 1)) {
            ports.publish(ports.host, 0, &out_sky_, sizeof(out_sky_));
            publish_record(ports, 2, &out_sky_, sizeof(out_sky_));
            pending_sky_ = false;
        }
        if (pending_texture_ && ports.can_publish(ports.host, 1, 1)) {
            ports.publish(ports.host, 1, texture_.get(), sizeof(SkyTexture));
            publish_record(ports, 3, texture_.get(), sizeof(SkyTexture));
            pending_texture_ = false;
        }
    }
    void collect(Fields& f) {
        *f.sun_request = 0.;
        std::memcpy(&asked_sky_, f.asked_sky, sizeof(asked_sky_));
        const bool refill = *f.sky_request != 0.;
        std::array<double, 3> zenith{}, through{}, disk{};
        for (int c = 0; c < 3; ++c) { zenith[c] = f.sun_rgb[c][0]; through[c] = f.sun_rgb[c][1]; disk[c] = f.sun_rgb[c][2]; }
        out_sky_ = asked_sky_;
        for (int c = 0; c < 3; ++c) out_sky_.light_color[c] = zenith[c] > 0. ? through[c] / zenith[c] : 0.;
        pending_sky_ = true;
        if (!refill) return;
        *f.sky_request = 0.;
        fill(f, zenith, disk);
        pending_texture_ = true;
    }
    void fill(Fields& f, const std::array<double, 3>& zenith, const std::array<double, 3>& disk) {
        auto& t = *texture_;
        const double mu_s = std::clamp(asked_sky_.sun[1], -1., 1.);
        const std::uint64_t steps = std::uint64_t(std::max(1, setup_.view_steps));
        std::uint64_t k = 0;
        for (int row = 0; row < SkyTexture::height; ++row) {
            for (int column = 0; column < SkyTexture::width; ++column) {
                // The view ray's midpoint sum: each step's in-scattering attenuated by the optical depth to its
                // middle; then the ground, attenuated by the whole path.
                double radiance[3]{}, depth[3]{};
                double ground[3]{};
                for (std::uint64_t step = 0; step < steps; ++step, ++k) {
                    const double length = f.ray[k] / double(steps);
                    for (int c = 0; c < 3; ++c) {
                        const double extinction = f.extinction[c][k];
                        radiance[c] += std::exp(-(depth[c] + extinction * length / 2.)) * f.scatter[c][k] * length;
                        depth[c] += extinction * length;
                        ground[c] = f.ground[c][k];   // the law's ground term is the same at every step of the ray
                    }
                }
                for (int c = 0; c < 3; ++c) {
                    radiance[c] += std::exp(-depth[c]) * ground[c];
                    t.rgb[row][column][c] = zenith[c] > 0. ? float(std::numbers::pi * radiance[c] / zenith[c]) : 0.f;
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
        for (int c = 0; c < 3; ++c)
            t.sun_disk[c] = zenith[c] > 0. ? float(disk[c] / zenith[c] / sun_solid_angle) : 0.f;
        t.body_sine = mu_s;
        t.revision += 1.;
    }

    AtmosphereStage stage_;
    AtmosphereSetup setup_;
    std::unique_ptr<SkyTexture> texture_;
    SkyState asked_sky_{}, out_sky_{};
    double filled_elevation_{};
    bool filled_{}, pending_sky_{}, pending_texture_{};
};
}

ITool* make_heavens_atmosphere_in() { return new HeavensAtmosphere(AtmosphereStage::in); }
ITool* make_heavens_atmosphere_out() { return new HeavensAtmosphere(AtmosphereStage::out); }
}
