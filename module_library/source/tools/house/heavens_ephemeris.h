#pragma once
// The heavens' ephemeris board: where the sun and the moon stand over the property, from its place on Earth (the
// weather vane's heading, latitude and longitude) and the moment (the real date at the game's start plus game time).
// Machine code: it reads only its pins; its compiled SymPy law (engine_toy/heavens.py) runs as the CPU law row in
// the same table, on the table object's fields. The board is two rows around the law, all in ONE tick:
//   table order:  heavens_ephemeris_in | flow_if (ephemeris_ask) | CPU law row | flow_end | heavens_ephemeris_out
// Table object fields (float64, one value each): the law's columns (see heavens_ephemeris.cpp) plus ephemeris_ask,
// ephemeris_cloud_cover, ephemeris_rain_mm_h.
//
// heavens_ephemeris_in pins:   0 game clock in  (ClockSample)   1 vane in (VaneSettings, newest wins)
//                              2 shell clock in (NodusShellClock; first reading sets the epoch, then optional live time)
//                              3 weather in     (SkyWeather: cloud cover and rain, from the cloud board)
// heavens_ephemeris_out pins:  0 sky out (SkyState, on each evaluation)   1 sunlight out (the solar array's sunlight
//                              fraction, double, when it changes)   2 heading out (the vane's heading, double, when
//                              it changes)   3 sky to Phong (the same SkyState, a U8 tensor)
#include "row_settings.h"
#include "board_timing_card.h"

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
// Readback from the same evaluation as the sky. The clock remains relative
// to the first wall-clock reading; days identifies the absolute UTC moment.
struct EnvironmentReading { SkyState sky{}; ClockSample clock{}; };
static_assert(sizeof(SkyState)==27*sizeof(double) && sizeof(EnvironmentReading)==29*sizeof(double));
struct EphemerisSetup {
    static constexpr double live_period_s=.25;
    VaneSettings vane{};
    double epoch_days{};                    // until the epoch pin speaks
    double period_s{live_period_s};                   // at most one evaluation per this many game seconds
    double rated_sun_sine{1.};              // the sine of the sun elevation the solar array was rated under
    std::uint8_t epoch_taken{};             // a saved first wall-clock reading is already authoritative
    double seconds{};                      // the last accepted game-clock sample
    SkyWeather weather{};                  // the cloud board's last accepted feedback
    double opportunity{};                  // the accepted clock sample's opportunity
    std::uint8_t follow_shell{};             // use live clock samples until an explicit game clock takes control
    std::uint8_t explicit_clock{};
    // The rows' settings as they save them (magic 'HEPH'): the one definition, used by the rows and by the house build.
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HEPH"), follow_shell?4:3) &&
            w(vane)(epoch_days)(period_s)(rated_sun_sine)(epoch_taken)(seconds)(weather)(opportunity).ok &&
            (!follow_shell || w(follow_shell)(explicit_clock).ok);
    }
};
// The rows "heavens_ephemeris_in" and "heavens_ephemeris_out"; their settings are an EphemerisSetup (magic 'HEPH').
ITool* make_heavens_ephemeris_in();
ITool* make_heavens_ephemeris_out();
}
