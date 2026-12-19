// Light and Light Controls on the compute rack: each row owns its state and reads only its pins and its own table.
// Machine code: compiled with STUDIO_MACHINE_ROW.
#pragma once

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
};

// Row "light" (settings 'LITE': map seed, Ethernet address, scene and exposure stops, sources, source lists).
// The thermal law is its own CPU law row after it in the table, behind a flow_if on thermal_ready (48 steps of
// batch 1: per-sample columns temperature, thermal_neighbors, thermal_load, thermal_radius in; thermal_next out;
// thermal_dt, thermal_diffusion, thermal_cooling single values). The row writes those fields, and takes thermal_next
// into temperature at the start of its next turn, so its published state shows the temperatures one turn behind.
// Pins: 0 ray in, 1 ray work out (tensors), 2 route order out, 3 route reply in, 4 panel in (LightPanelOut),
// 5 rate in (double), 6 hold in (uint8), 7 link in (uint8), 8 seed in (uint32), 9 limits in (LightLimitControl),
// 10 state out (LightState), 11 source mix out (F64 [3*sources] tensor, when it changes),
// 12 lighting out to the Phong board (U8 tensor: the LightState, then the source mix), when either changes.
ITool* make_light();

struct LightPanelKnob { double low{}, high{1.}, initial{}, step{1.}; };
struct LightPanelConfig {
    std::array<LightPanelKnob,light_adjustment_count> knobs{};
};
// Row "light_panel" (settings 'LPAN': the knobs' travel). The servo law is its own CPU law row after it in the table,
// behind a flow_if on servo_ready (8 steps of batch 1: per-sample columns servo_channel (knob number), position in;
// servo_next out; servo_dt and servo_lane_1_channel, servo_lane_1_value ... servo_lane_8_value single values). The
// row writes those fields and takes servo_next into position at the start of its next turn.
// Pins: 0 automation in (LightServoLanes), 1 out to Light (LightPanelOut), 2..9 knob positions in (double),
// 10..15 source commands in (int64 steps), 16 positions out (LightKnobs).
ITool* make_light_panel();

} // namespace studio::machines
