// Light and Light Controls on the compute rack: each row owns its state and reads only its pins and its own table.
// Machine code: compiled with STUDIO_MACHINE_ROW.
#pragma once

#include "house/row_settings.h"
#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

struct ITool;

namespace studio::machines {

inline constexpr int light_adjustment_count = 8;
using LightKnobs = std::array<double,light_adjustment_count>;
using LightServoLanes = std::array<double,16>;
enum LightSlot : int { light_slot_rate, light_slot_heat, light_slot_cooling, light_slot_diffusion, light_slot_contrast,
                       light_slot_gain, light_slot_hull, light_slot_refresh };
enum LightSourceCommand : std::int64_t { light_source_select, light_source_adjust, light_source_falloff,
                                         light_source_priority, light_source_group, light_source_all };
inline constexpr int light_source_commands = 6;

// Light Controls to Light, on the DB-25: the knob values and, at most, one source command.
struct LightPanelOut { LightKnobs chamber{}; std::int64_t command{-1}, steps{}; };
// The Ethernet route order and reply: correlation, address/route, port/actions.
using LightRoute = std::array<std::int64_t,3>;
// A hand on Light's limits: which (0 lights, 1 exposures) and steps (0 cycles).
struct LightLimitControl { std::int32_t which{}, steps{}; };

struct LightState {
    LightKnobs settings{};
    double phase{}, optical_load{};
    std::array<double,3> hull{};
    std::array<double,48> temperature{};
    std::int64_t jobs{}, hold{}, light_limit{}, exposure_limit{};
    std::int64_t selection[5]{};
    std::int32_t has_reply{};
    LightRoute reply{};
    std::uint64_t revision{};
};

struct LightConfig {
    std::uint32_t map_seed{};
    std::int64_t ethernet_address{};
    std::int64_t scene_limits{1}, exposure_limits{1};   // how many stops each has
    std::vector<std::pair<std::string,std::string>> sources;   // (profile, group), sorted
    std::array<std::vector<std::string>,2> source_lists;       // profiles, groups
    std::int32_t profile_width{}, profile_height{};            // the Light profile display's picture (0: none drawn)
    // The settings of "light_in" and "light_out" (magic 'LITE', version 2): the map seed, Ethernet address, stops, sources,
    // source lists and the profile display's size. One definition: the rows save and read through it, and the house build
    // lays them with it.
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w,house::magic("LITE"),2) ||
            !w(map_seed)(ethernet_address)(scene_limits)(exposure_limits)(std::uint64_t(sources.size())).ok)
            return false;
        for (const auto& source : sources) w(source.first)(source.second);
        return w(source_lists[0])(source_lists[1])(profile_width)(profile_height).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        LightConfig c;
        std::uint64_t count{};
        if (!house::open_settings(r,house::magic("LITE"),2) ||
            !r(c.map_seed)(c.ethernet_address)(c.scene_limits)(c.exposure_limits)(count).ok ||
            c.scene_limits < 1 || c.exposure_limits < 1 || count > 4096)
            return false;
        c.sources.resize(std::size_t(count));
        for (auto& source : c.sources) r(source.first)(source.second);
        if (!r(c.source_lists[0])(c.source_lists[1])(c.profile_width)(c.profile_height).ok || c.profile_width < 0 ||
            c.profile_height < 0 || c.profile_width > 8192 || c.profile_height > 8192) return false;
        if (!c.sources.empty() && (c.source_lists[0].empty() || c.source_lists[1].empty())) return false;
        *this = std::move(c);
        return true;
    }
};

// Rows "light_in" and "light_out" (settings 'LITE': map seed, Ethernet address, scene and exposure stops, sources, source
// lists). The thermal law is its own CPU law row between them, all in ONE tick:
//   light_in | flow_if thermal_ready | CPU law row | flow_end | light_out
// (48 steps of batch 1: per-sample columns temperature, thermal_neighbors, thermal_load, thermal_radius in; thermal_next
// out; thermal_dt, thermal_diffusion, thermal_cooling single values). light_in writes those fields and raises
// thermal_ready; light_out takes thermal_next into temperature the same tick, lowers thermal_ready, and publishes the
// state with those temperatures. Table object fields beyond the law's and the board's own: light_changed (float64, 1),
// light_mix_due (float64, 1), light_reply (int64, 4: has reply, then the route reply's three words).
// light_in pins: 0 ray in, 1 ray work out (tensors), 2 route order out, 3 route reply in, 4 panel in (LightPanelOut),
// 5 rate in (double), 6 hold in (uint8), 7 link in (uint8), 8 seed in (uint32), 9 limits in (LightLimitControl).
// light_out pins: 0 state out (LightState), 1 source mix out (F64 [3*sources] tensor, when it changes),
// 2 lighting out to the Phong board (U8 tensor: the LightState, then the source mix), when either changes,
// 3 sources out (a U8 tensor of "profile" "group" lines, the sources in order: the list the Phong raster row reads the mix
// against; sent once), 4 profile frame out (the Light profile display's picture, a pixel frame, drawn when the mix or the
// selection changes; none when the display's size is 0).
ITool* make_light_in();
ITool* make_light_out();

struct LightPanelTurn { std::int32_t channel{}, steps{}; };
struct LightPanelKnob { double low{}, high{1.}, initial{}, step{1.}; };
struct LightPanelConfig {
    std::array<LightPanelKnob,light_adjustment_count> knobs{};
    // The settings of "light_panel_in" and "light_panel_out" (magic 'LPAN', version 1): each knob's low, high, initial and
    // step. One definition: the rows save and read through it, and the house build lays them with it.
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w,house::magic("LPAN"),1)) return false;
        for (const auto& knob : knobs) w(knob.low)(knob.high)(knob.initial)(knob.step);
        return w.ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        LightPanelConfig c;
        if (!house::open_settings(r,house::magic("LPAN"),1)) return false;
        for (auto& knob : c.knobs) r(knob.low)(knob.high)(knob.initial)(knob.step);
        if (!r.ok) return false;
        for (const auto& knob : c.knobs)
            if (!(knob.low < knob.high) || knob.initial < knob.low || knob.initial > knob.high || !(knob.step > 0.))
                return false;
        *this = c;
        return true;
    }
};
// Rows "light_panel_in" and "light_panel_out" (settings 'LPAN': the knobs' travel). The servo law is its own CPU law
// row between them, all in ONE tick:
//   light_panel_in | flow_if servo_ready | CPU law row | flow_end | light_panel_out
// (8 steps of batch 1: per-sample columns servo_channel (knob number), position in; servo_next out; servo_dt and
// servo_lane_1_channel, servo_lane_1_value ... servo_lane_8_value single values). light_panel_in writes those fields
// and raises servo_ready; light_panel_out takes servo_next into position the same tick. One more table field:
// panel_changed (float64, 1), the in half's word that a knob moved.
// light_panel_in pins: 0 automation in (LightServoLanes), 1..8 knob positions in (double).
// light_panel_out pins: 0 out to Light (LightPanelOut), 1 positions out (LightKnobs), 2..7 source commands in (int64 steps).
ITool* make_light_panel_in();
ITool* make_light_panel_out();

} // namespace studio::machines
