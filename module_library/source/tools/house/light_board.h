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
using LightLaw = void (*)(const double*, double*);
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
    LightLaw thermal{};
    std::array<std::size_t,7> input_slots{};
    bool expanded{};
    std::uint32_t map_seed{};
    std::int64_t ethernet_address{};
    std::int64_t scene_limits{}, exposure_limits{};   // how many stops each has
    std::vector<std::pair<std::string,std::string>> sources;   // (profile, group), sorted
    std::array<std::vector<std::string>,2> source_lists;       // profiles, groups
};

// Pins: 0 ray in, 1 ray work out (tensors), 2 route order out, 3 route reply in, 4 panel in (LightPanelOut),
// 5 rate in (double), 6 hold in (uint8), 7 link in (uint8), 8 seed in (uint32), 9 limits in (LightLimitControl),
// 10 state out (LightState), 11 source mix out (F64 [3*sources] tensor, when it changes),
// 12 lighting out to the Phong board (U8 tensor: the LightState, then the source mix), when either changes.
ITool* make_light(std::string id, LightConfig config);

struct LightPanelKnob { double low{}, high{}, initial{}, step{}; };
struct LightPanelConfig {
    LightLaw servo{};
    std::array<std::size_t,19> slots{};
    std::array<LightPanelKnob,light_adjustment_count> knobs{};
};
// Pins: 0 automation in (LightServoLanes), 1 out to Light (LightPanelOut), 2..9 knob positions in (double),
// 10..15 source commands in (int64 steps), 16 positions out (LightKnobs).
ITool* make_light_panel(std::string id, LightPanelConfig config);

} // namespace studio::machines
