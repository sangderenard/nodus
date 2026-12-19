#pragma once
// The heavens' ephemeris board: where the sun and the moon stand over the property, from its place on Earth (the
// weather vane's heading, latitude and longitude) and the moment (the real date at the game's start plus game time).
// Machine code: it reads only its pins; its compiled SymPy law (engine_toy/heavens.py) runs as the CPU law row in
// the same table, on the table object's fields.
//
// Pins:  0 game clock in    the house clock's game seconds (ClockSample)
//        1 vane in          VaneSettings, newest wins
//        2 shell clock in   the wall clock (NodusShellClock); its first reading is game second 0
//        3 sky out          SkyState, on each evaluation
//        4 sunlight out     the solar array's sunlight fraction (double), when it changes
//        5 weather in       SkyWeather: cloud cover and rain, from the cloud card until the cloud board exists
//        6 heading out      the vane's heading (double), when it changes: Walk / Collide turns the vane's cross
//        7 sky to Phong     the same SkyState as 3, a U8 tensor, for the Phong board's draw
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

struct ITool;

namespace studio::machines {
struct VaneSettings { double heading_deg{}, latitude_deg{}, longitude_deg{}; };
struct SkyWeather { double cloud_cover{}, rain_mm_h{}; };
struct SkyState {
    double days{};                          // the moment, days since J2000.0 (UT)
    double sun[3]{}, sun_elevation_deg{}, sun_azimuth_deg{}, sun_declination_deg{};
    double moon[3]{}, moon_elevation_deg{}, moon_azimuth_deg{}, moon_illuminated{};
    double local_sidereal_deg{};
    double latitude_deg{}, heading_deg{};   // the place the sky was worked out for (the vane's settings), for the stars
    double light[3]{};                      // the outdoor light's direction of travel (from the body toward the ground)
    double light_intensity{};               // the sun by day, the moon by night, zero below both horizons
    double light_color[3]{1., 1., 1.};      // the light's colour after the air, relative to the zenith sun's
                                            // (the atmosphere board sets it; white straight off the ephemeris)
    double sunlight_fraction{};             // the solar array's share of its rated sun
    double cloud_cover{}, rain_mm_h{};
    double revision{};
};
struct EphemerisSetup {
    VaneSettings vane{};
    double epoch_days{};                    // until the epoch pin speaks
    double period_s{.25};                   // at most one evaluation per this many game seconds
    double rated_sun_sine{1.};              // the sine of the sun elevation the solar array was rated under
};
// The row "heavens_ephemeris"; its settings are an EphemerisSetup (magic 'HEPH'). Its law runs as the CPU law row in
// its table, over the table object's fields named by the law's columns (see heavens_ephemeris.cpp).
ITool* make_heavens_ephemeris();
}
