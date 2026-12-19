#pragma once
// The DT rack's Slime Core and DT System boards. The core owns the strand, its drops and the particle scene and
// steps them by its seated law card; the DT System proposes each step's time from the core's measured speed. Each
// reads only its pins and its own table.
//  core: 0 controls in, 1 state out, 2 step in, 3 metrics out, 4 seated card in (SlimeCard), 5 status out.
//  dt:   0 controls in, 1 step out, 2 metrics in, 3 room turn in, 4 room clock in, 5 status out.
// Orders on a controls pin (SlimeCommand.dial): a dial index turns that dial by steps; dials.size() holds or lets
// go; +1 resets; +2 runs or pauses; +3 steps once while paused; +4 turns room scheduling on or off; +5+i sets dial i
// to the order's value (elapsed).
#include "slime_frame.h"
#include "tool_api.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace studio::machines {
namespace slime_names {
inline constexpr std::array slime_ports{"x","y","vx","vy","fill","size","length","pointer_x","pointer_y","held","drop",
    "dvx_dt","dvy_dt","dfill_dt","floor_y","break_length","drop_radius","reset_x","reset_y","reset_vx","reset_vy",
    "break_margin","drop_scale","drop_carry","reset_scale","reset_kick","refill_after_break",
    "reset_fill","drop_vx","drop_vy"};
inline constexpr std::array slime_dials{"initial_x","initial_y","initial_vx","initial_vy","initial_fill",
    "size","length","pointer_x","pointer_y","break_mode","break_margin","drop_scale","drop_carry",
    "reset_scale","reset_kick","refill_after_break","particle_scene","dt_window","dt_max_step"};
inline constexpr std::array slime_buttons{"hold","reset","run","step"};
inline constexpr std::size_t slime_original_ports=21, slime_original_dials=9, slime_event_inputs=6;
enum SlimeEventOutput : std::size_t {
    slime_reset_fill=slime_original_ports+slime_event_inputs, slime_drop_vx, slime_drop_vy
};
enum class SlimeBreakMode { disabled, reset_only, detach_drop };
inline constexpr std::array slime_break_modes{"Disabled", "Reset only", "Detach drop"};
inline constexpr std::array slime_scenes{"Strand", "Fan release", "Falling curtain", "Crosscurrent"};
inline constexpr std::size_t slime_limit_dial=slime_dials.size()-1, slime_window_dial=slime_limit_dial-1,
                      slime_scene_dial=slime_window_dial-1;
static_assert(slime_ports.size()==SL_COLUMNS);
struct SlimeCommand { double elapsed{}; int dial{-1}, steps{}; };
struct RoomClockSample { double seconds{}, opportunity{}; };
struct RoomTurn { double due{}, give_back{}, run{}; };
struct LawStep {
    std::uint64_t id{};
    double seconds{};
    bool begin{}, finish{}, initial_proposal{};
};
struct LawMetrics {
    std::uint64_t id{};
    double peak_speed{};
    bool advanced{}, reset{};
};

inline constexpr int slime_toggle_room_scheduling=int(slime_dials.size())+4, slime_set_dial=int(slime_dials.size())+5;
} // namespace slime_names
using namespace slime_names;

struct SlimeDial { double value{}, low{}, high{}, step{}; bool installed{}; };
using SlimeLaw = void (*)(void**, const std::int32_t*);
enum class SlimeCard : std::uint32_t { empty, scalar, batch };

struct SlimeCoreConfig {
    std::array<SlimeDial,slime_dials.size()> dials{};
    std::vector<std::string> order, batch_order;
    std::array<std::size_t,slime_ports.size()> port_indices{};
    SlimeLaw law{}, batch_law{};
    std::filesystem::path law_program;
    std::map<std::string,std::string> law_bind;
};

struct SlimeCoreStatus {
    std::array<double,slime_dials.size()> dials{};
    double fill{}, particle_x0{};
    std::uint64_t steps{}, splits{}, revision{};
    SlimeParticle strand;
    std::array<SlimeParticle,SlimeGeometry::drops> drops;
    std::uint32_t held{}, cloud{};
    SlimeCard card{SlimeCard::scalar};
    SlimeBreakMode mode{SlimeBreakMode::detach_drop};
};

struct DtRange { double low, high, step; };
struct DtConfig {
    std::filesystem::path program;
    double window{}, limit{};
    DtRange window_range{}, limit_range{};
};

struct DtStatus {
    double window{}, limit{}, next{}, last_step_s{};
    std::uint64_t clock_due{}, clock_returned{}, clock_runs{}, clock_offers{};
    std::uint32_t running{1}, room_scheduled{}, last_substeps{};
};

ITool* make_slime_core(const char* id, SlimeCoreConfig config);
ITool* make_dt_system(const char* id, DtConfig config);
} // namespace studio::machines
