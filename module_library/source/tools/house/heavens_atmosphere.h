#pragma once
// The heavens' atmosphere board: the sky's radiance over the dome, and the colour the sun's (or moon's) light has
// after its path through the air. Machine code: it reads only its pins; its two compiled SymPy laws run as CPU law rows in the same table
// (engine_toy/atmosphere.py: single scattering, Rayleigh, Mie and ozone over a spherical planet) on its own fields.
// The sky law is the view ray's integrand at one point; the board integrates it along each texel's ray, a midpoint
// sum of view_steps steps with the optical depth accumulated as it goes (atmosphere.radiance is the same sum).
//
// Two rows around the laws, all in ONE tick (see heavens_atmosphere.cpp for the fields and the gates):
//   heavens_atmosphere_in | flow_if heavens_sun_request | sun law | flow_end | flow_if heavens_sky_request |
//   sky law | flow_end | heavens_atmosphere_out
// heavens_atmosphere_in pins:   0 sky in         SkyState from the ephemeris board
// heavens_atmosphere_out pins:  0 sky out        the same SkyState with light_color set, on each sky in
//                               1 texture out    SkyTexture, when the lighting body's elevation has moved past the threshold
//                               2 sky to Phong   the same SkyState as 0, a U8 tensor, for the Phong board's draw
//                               3 texture to Phong  the same SkyTexture as 1, a U8 tensor
//
// The texture is in the sun's own frame, so it does not depend on the property's heading: its rows are the view
// direction's elevation sine mu (mu = sign(t) t^2, t from -1 to 1, so the horizon is finely sampled), its columns
// the azimuth between the view direction and the sun, 0 to 180 degrees (the sky is symmetric about the sun's
// vertical plane). Its values are radiance in the scene's light units: the law's radiance per unit of the sun's
// top-of-atmosphere irradiance, times pi (the scene's direct term has no 1/pi), over the sun's transmittance at
// the zenith (the scene's sun of intensity 1 is the zenith sun at the ground).
#include "row_settings.h"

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
struct AtmosphereSetup {
    double aerosol{1.};                      // the aerosol amount, in units of the reference model's
    double threshold_deg{.05};               // refill the texture when the body has moved this far in elevation
    int view_steps{8};                       // midpoint steps along each view ray (atmosphere.VIEW_STEPS)
    // The rows' settings as they save them (magic 'HATM'): the one definition, used by the rows and by the house build.
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        const std::int32_t steps = view_steps;
        return house::open_settings(w, house::magic("HATM"), 1) && w(aerosol)(threshold_deg)(steps).ok;
    }
};
// The rows "heavens_atmosphere_in" and "heavens_atmosphere_out"; their settings are an AtmosphereSetup (magic 'HATM').
ITool* make_heavens_atmosphere_in();
ITool* make_heavens_atmosphere_out();
}
