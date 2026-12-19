#pragma once
// The heavens' atmosphere board: the sky's radiance over the dome, and the colour the sun's (or moon's) light has
// after its path through the air. Machine code: it reads only its pins and runs its two compiled SymPy laws
// (engine_toy/atmosphere.py: single scattering, Rayleigh, Mie and ozone over a spherical planet) on its own fields.
// The sky law is the view ray's integrand at one point; the board integrates it along each texel's ray, a midpoint
// sum of view_steps steps with the optical depth accumulated as it goes (atmosphere.radiance is the same sum).
//
// Pins:  0 sky in        SkyState from the ephemeris board
//        1 sky out       the same SkyState with light_color set, on each sky in
//        2 texture out   SkyTexture, when the lighting body's elevation has moved past the board's threshold
//        3 sky to Phong  the same SkyState as 1, a U8 tensor, for the Phong board's draw
//        4 texture to Phong  the same SkyTexture as 2, a U8 tensor
//
// The texture is in the sun's own frame, so it does not depend on the property's heading: its rows are the view
// direction's elevation sine mu (mu = sign(t) t^2, t from -1 to 1, so the horizon is finely sampled), its columns
// the azimuth between the view direction and the sun, 0 to 180 degrees (the sky is symmetric about the sun's
// vertical plane). Its values are radiance in the scene's light units: the law's radiance per unit of the sun's
// top-of-atmosphere irradiance, times pi (the scene's direct term has no 1/pi), over the sun's transmittance at
// the zenith (the scene's sun of intensity 1 is the zenith sun at the ground).
#include <cstdint>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {
struct SkyTexture {
    static constexpr int width = 32, height = 64;
    double revision{};
    double body_sine{};                      // the sine of the elevation of the body the texture was filled for
    float sun_disk[3]{};                     // the sun disk's radiance, scene units (zero with the sun down)
    // The sky's irradiance (the sun's disc excluded) on a surface facing straight up and straight down, in the
    // scene's light units: what an unshadowed white surface facing that way reflects. The renderer lights a
    // surface by the mix of the two for its normal, times how much open sky is above it.
    float irradiance_up[3]{}, irradiance_down[3]{};
    float rgb[height][width][3]{};
};
struct AtmosphereLayout {
    using Law = void (*)(void**, const int32_t*);
    Law sky{}, sun{};
    std::vector<int> sky_buffer_slot, sun_buffer_slot;  // law buffer -> field slot, one field block per law
    int sky_slots{}, sun_slots{};
    int mu{-1}, mu_s{-1}, nu{-1}, aerosol{-1}, fraction{-1}, ray{-1};
    int scatter[3]{-1, -1, -1}, extinction[3]{-1, -1, -1}, ground[3]{-1, -1, -1};
    int sun_mu_s{-1}, sun_aerosol{-1}, sun_r{-1}, sun_g{-1}, sun_b{-1};
};
struct AtmosphereSetup {
    double aerosol{1.};                      // the aerosol amount, in units of the reference model's
    double threshold_deg{.05};               // refill the texture when the body has moved this far in elevation
    int view_steps{8};                       // midpoint steps along each view ray (atmosphere.VIEW_STEPS)
};
ITool* make_heavens_atmosphere(std::string id, AtmosphereLayout layout, AtmosphereSetup setup);
}
