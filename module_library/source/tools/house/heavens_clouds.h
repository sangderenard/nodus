#pragma once
// The heavens' cloud board: a cloud layer over the property, carried by the wind. Machine code: it reads only its
// pins; its compiled SymPy law (engine_toy/clouds.py) runs as the CPU law row in the same table.
//
// The field is the board's own: a fractal value noise in the house frame's ground plane, moved by the wind and slowly
// changing in game time. The roof station's cloud card (a cabled socket) says how much of the sky it covers and how
// much rain falls: the board asks it on its enable cable each quarter second of game time, and its answer comes back
// on its two output cables. Each time the clouds have moved, the board evaluates the law for every texel of its
// texture (where that view direction meets the layer) and for the sun's beam over the house.
//
// Two rows around the law, all in ONE tick (fields and gate in heavens_clouds.cpp):
//   heavens_clouds_in | flow_if heavens_cloud_request | CPU law row | flow_end | heavens_clouds_out
// heavens_clouds_in pins:   0 sky in         SkyState from the atmosphere board (the sun's direction, in the house frame)
//                           1 cover in       the cloud card's light loss (an f64 tensor of one value)
//                           2 rain in        the cloud card's rain, mm/h (the same)
//                           3 room clock     ClockSample: game time (the house clock's)
//                           4 sky out        the SkyState it was given, passed on to the sky port
//                           5 enable out     an f64 tensor of one value, 1, to the cloud card: the board's question
//                           6 sky to Phong   the same SkyState as 4, a U8 tensor, for the Phong board's draw
// heavens_clouds_out pins:  0 weather out    SkyWeather to the ephemeris: the sun's beam through the clouds over the
//                                            house, and the rain
//                           1 texture out    CloudTexture, when the clouds have moved
//                           2 garden weather SkyWeather to the garden
//                           3 texture to Phong  the same CloudTexture as 1, a U8 tensor
//
// The ephemeris dims the outdoor light and the solar array by the weather. The weather the law works out is on the
// out pins in the tick it was asked; it reaches the ephemeris by the cable that closes the sky -> clouds -> weather
// loop (a feedback edge between boards, not a wait on a law).
#include "row_settings.h"

#include <cstdint>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {
struct CloudTexture {
    // Rows by the view direction's elevation sine above the horizon (mu = t^2, t from 0 to 1), columns by its azimuth
    // in the house frame (atan2(z, x), 0 to 360 degrees). Per texel: the cloud's light from the sun per unit of the
    // sun's light (multiplied by the light's colour), its light from the sky per unit of the sky's irradiance on the
    // layer (multiplied by the sky's irradiance up), and what it lets through of the sky behind it.
    static constexpr int width = 128, height = 32;
    double revision{};
    // What the clouds pass down to a surface facing up, averaged over the sky by the cosine (a uniform texel
    // value x gives x): the share of the sky's light that gets through or is passed on (transmittance plus
    // ambient), and the sun's light the clouds scatter down (per unit of the sun's light, by the light's colour).
    // The outdoor sky light is the sky's irradiance up times the first, plus the light's colour times the second.
    float sky_through{1.f}, sun_scattered{};
    float texel[height][width][4]{};          // lit, ambient, transmittance, 0
};
struct CloudSetup {
    double base_m{1500.};                     // the layer's height above the house (clouds.BASE_M)
    double wind[2]{4., 1.5};                  // the wind at the layer, m/s, along the house frame's x and z
    double feature_m{2500.};                  // the largest cloud features' size
    double change_s{900.};                    // how long the field takes to change its shape
    double ask_s{.25};                        // how often the board asks the cloud card, game seconds
    double refill_s{.5};                      // how often the texture follows the wind, game seconds
    double fade_m{150000.};                   // distant clouds fade into the haze over this distance
    double seconds{};                        // the last accepted clock sample positions the cloud field
    double cover{}, rain{};                   // last accepted cloud-card inputs
    std::uint8_t have_cover{}, have_rain{};
    // The rows' settings as they save them (magic 'HCLD'): the one definition, used by the rows and by the house build.
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HCLD"), 2) && w(base_m)(wind[0])(wind[1])(feature_m)(change_s)(
            ask_s)(refill_s)(fade_m)(seconds)(cover)(rain)(have_cover)(have_rain).ok;
    }
};
// The rows "heavens_clouds_in" and "heavens_clouds_out"; their settings are a CloudSetup (magic 'HCLD').
ITool* make_heavens_clouds_in();
ITool* make_heavens_clouds_out();
}
