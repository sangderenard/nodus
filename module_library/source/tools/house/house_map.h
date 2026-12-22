#pragma once
// The House Map's register: the occupants (who, where, frozen, muted, banned), the map monitor's settings, the console
// front panel and the crossing the map's compiled chip takes next. It keeps them in its own MapState table.
//  pins [0, 12): the console's controls (int64 steps); 12: orders in (MapOrder); 13: state out (float64 tensor,
//  layout below); 14: the Resident's place out (ResidentPlace, when it changes); 15: the Resident's moves in (MapOrder); 16: the console state out (a copy of 13's tensor, for the console display).
//  17: presented playback moves (validated MapOrder::occupant from the native playback row), 18: independent actor
//  moves, 19: the local walker's accepted moves (MapOrder::occupant with the identity implicit in the map's local slot),
//  20: the Avatar Projector's own copy of the state (F64 tensor), 21: the data dish's own copy.
#include "row_settings.h"
#include "projectile_signals.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

struct ITool;

namespace studio::machines {
namespace map_console {
enum Action : std::int64_t {
    seek = 1, freeze, mute, ban, teleport, floor, follow, zoom, pan_left, pan_right, pan_up, pan_down, select
};
enum Flag : std::int64_t { frozen = 1, muted = 2, banned = 4, unconscious = 8 };
inline constexpr int pins = 12;
}
struct MapOrder {
    enum Kind : std::uint32_t {
        occupant,   // identity is at feet in room a (refused while banned or frozen; a new one takes a free slot)
        crossing,   // the walker crosses to place a by relationship b, outgoing c: the chip takes it if it is free
        place,      // the map stands at place a; b != 0 also resets the revision and the pending step
        console,    // console action a by value b
        seed,       // the local player is slot a; the monitor has b floors
    };
    Kind kind{occupant};
    std::uint32_t reserved{};
    std::int64_t a{}, b{}, c{};
    std::array<double,3> feet{};
    std::array<char,64> identity{};
};
// A use request resolved from native playback, before the map grants actor custody.
// It names the same accepted feet as the preceding occupant move. No client-provided eye enters this record.
struct MapUseCandidate {
    std::array<char,64> identity{};
    std::int64_t room{-1};
    std::array<double,3> feet{}, eye{}, direction{};
};
struct AdmittedUse {
    std::uint64_t actor{};
    std::array<double,3> eye{}, direction{};
};
// A map-authorized shot intent. The inventory, not the presentation client, decides
// which held weapon/ammunition can actually fire, and issues the ordinary projectile request.
struct AdmittedFire {
    std::uint64_t actor{};
    std::array<double,3> eye{}, direction{};
};
// A trigger pull from a native physical walker, rather than a recorded presentation.
// An empty identity denotes the map's authored local control slot; an authored actor names its seat.
struct LiveFireIntent {
    std::array<char,64> identity{};
    std::array<double,3> eye{}, direction{};
};
using LiveUseIntent=LiveFireIntent;
struct MapPlaybackEvent {
    enum Kind : std::uint64_t { present, use, trigger };
    Kind kind{present};
    MapUseCandidate frame{};
};
// The Resident's entry: present, flags, room, feet, and the tag of the last move from Walk / Collide it applied.
struct ResidentPlace {
    double present{}, flags{}, room{};
    std::array<double,3> feet{};
    double tag{};
    bool operator==(const ResidentPlace&) const = default;
};
namespace map_state {
enum : int {
    at, revision, step_pending, count, selected, seek, floor, floors, zoom, pan_x, pan_y, follow, capacity,
    identity_bytes, header
};
// Then for each slot: flags, room, feet x, y, z, then identity_bytes characters.
inline constexpr int slot_values = 5;
}
// The row "house_map", made with no arguments: its settings are the local player's slot, the occupant capacity and
// the identity bytes per occupant, authored avatar hit groups and learning subscribers (row_settings.h, 'HMAP' version 3),
// for whoever lays the row.
struct AvatarHitGroup {
    enum Zone : std::uint32_t { core, limb };
    std::uint64_t instance{}, actor{};
    double weight{};
    Zone zone{core};
    std::uint32_t reserved{};
};
struct HouseMapSettings {
    std::int64_t local{0};
    std::uint64_t capacity{8}, identity_bytes{64};
    std::vector<AvatarHitGroup> hit_groups;
    std::vector<std::string> learning_actors;
    bool circulation_enabled{};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("HMAP"), 4) || !w(local)(capacity)(identity_bytes).ok) return false;
        return w(hit_groups)(learning_actors)(circulation_enabled).ok;
    }
};
ITool* make_house_map();
} // namespace studio::machines

namespace studio::machines {
// The map console's display: the console monitor's pictures and uniforms, drawn from the House Map's state.
//  pin 0: the House Map's console state in (the F64 tensor of house_map.h's map_state layout);
//  pin 1: the overlay out (a pixel frame, monitor width x height: the people over the map);
//  pin 2: the roster out (a pixel frame, roster width x height; none when the monitor has no roster);
//  pin 3: the console view out (F64[6]: crop x y w h as fractions of the monitor, then the inset x y);
//  pin 4: the map player's pixel out (F64[2]: where the local player stands on the map image);
//  pin 5: the seek knob's pose out (a set of one PoseChange, pose_change.h: the Phong raster row's port 38), when the knob is set.
// Each leaves when it changed; a token leaves once (the raster takes it). The row "map_console_display", made with no
// arguments; its settings are the monitor (a MapConsoleSettings, the property file's monitor lines).
struct MapConsoleSettings {
    struct Level { double height{}, x{}, y{}, scale{}; std::array<double,4> tile{}; };
    std::int32_t width{}, height{}, roster_width{}, roster_height{};   // roster 0: no roster (the map player's pixel is used)
    std::int64_t local{};                                              // the local player's slot
    std::vector<Level> levels;
    std::vector<std::string> places;                                   // the map's places by index: the roster's room names
    // The monitor's seek knob (the property's monitor_knob_pose, and the monitor's "seek" control and normal): the pose it
    // turns (0: none), its centre and the axis it turns about. It turns seek x 15 degrees.
    std::int32_t knob_pose{};
    std::array<double,3> knob_center{}, knob_normal{0.,0.,1.};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HMCD"), 2) &&
               w(width)(height)(roster_width)(roster_height)(local)(levels)(places)(knob_pose)(knob_center)(knob_normal).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        MapConsoleSettings s;
        if (!house::open_settings(r, house::magic("HMCD"), 2) ||
            !r(s.width)(s.height)(s.roster_width)(s.roster_height)(s.local)(s.levels)(s.places)(s.knob_pose)(s.knob_center)(s.knob_normal).ok ||
            s.knob_pose < 0 ||
            s.width < 0 || s.height < 0 || s.width > 8192 || s.height > 8192 || s.roster_width < 0 || s.roster_height < 0 ||
            s.roster_width > 8192 || s.roster_height > 8192)
            return false;
        *this = std::move(s);
        return true;
    }
};
ITool* make_map_console_display();
} // namespace studio::machines
