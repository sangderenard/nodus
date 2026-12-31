#pragma once
// The House Map's register: the occupants (who, where, frozen, muted, banned), the map monitor's settings, the console
// front panel and the crossing the map's compiled chip takes next. It keeps them in its own MapState table.
//  pins [0, 12): the console's controls (int64 steps); 12: orders in (MapOrder); 13: state out (float64 tensor,
//  layout below); 14: the Resident's place out (ResidentPlace, when it changes); 15: the Resident's moves in (MapOrder); 16: the console state out (a copy of 13's tensor, for the console display).
//  17: presented playback moves (validated MapOrder::occupant from the native playback row), 18: independent actor
//  moves, 19: the local walker's accepted moves (MapOrder::occupant with the identity implicit in the map's local slot),
//  20: the Avatar Projector's own copy of the state (F64 tensor), 21: the data dish's own copy.
//  With live browser players, the last: the inventory orders of theirs (InventoryOrder: the slot a player chose, and what
//  a player who leaves carries put back).
#include "row_settings.h"
#include "actor_access.h"
#include "projectile_signals.h"
#include "walk_signals.h"
#include "pather_signals.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

struct ITool;

namespace studio::machines {
namespace map_console {
enum Action : std::int64_t {
    seek = 1, freeze, mute, ban, teleport, floor, follow, zoom, pan_left, pan_right, pan_up, pan_down, select
};
enum Flag : std::int64_t { frozen = 1, muted = 2, banned = 4, unconscious = 8, guest = 16 };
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
// An independent actor's completed physical movement, with the exact camera
// that observed it. The map supplies the admitted actor slot on its output.
struct MapActorMovement {
    MapOrder order{};
    std::array<double,3> eye{},direction{};
    std::uint64_t actor_slot{UINT64_MAX};
    std::uint64_t keyed{}; // 0 authored, 1 active live actor, 2 terminal physical seat
};
static_assert(sizeof(MapActorMovement)==184);
// Journey orders name an admitted session. The map supplies the position.
struct MapPlayerJourney {
    navigation::PlayerJourneySeat seat{};
    navigation::FpsDestination destination{};
};
// A use request resolved from native playback, before the map grants actor custody.
// It names the same accepted feet as the preceding occupant move. No client-provided eye enters this record.
struct MapUseCandidate {
    std::array<char,64> identity{};
    std::int64_t room{-1};
    std::array<double,3> feet{}, eye{}, direction{};
};
struct AdmittedUse {
    ActorAccess actor{};
    std::array<double,3> eye{}, direction{};
};
// A map-authorized shot intent. The inventory, not the presentation client, decides
// which held weapon/ammunition can actually fire, and issues the ordinary projectile request.
struct AdmittedFire {
    ActorAccess actor{};
    std::array<double,3> eye{}, direction{};
};
static_assert(sizeof(AdmittedUse)==56 && sizeof(AdmittedFire)==56);
// A trigger pull from a native physical walker, rather than a recorded presentation.
// An empty identity denotes the map's authored local control slot; an authored actor names its seat.
struct LiveFireIntent {
    std::array<char,64> identity{};
    std::array<double,3> eye{}, direction{};
};
using LiveUseIntent=LiveFireIntent;
struct MapPlaybackEvent {
    enum Kind : std::uint64_t { present, use, trigger, live_enter, live_control, live_leave, network_request, player_service };
    Kind kind{present};
    MapUseCandidate frame{};
};
// Only a request to use a particular part. The map identifies the admitted
// actor, Walk captures the ray, and Inventory decides what it actually hit.
struct MapPlayerService {
    navigation::PlayerJourneySeat seat{};
    std::int64_t ticket{}, target{};
};
inline MapPlaybackEvent map_service_event(const MapPlayerService& request) {
    MapPlaybackEvent event{};
    event.kind=MapPlaybackEvent::player_service;
    static_assert(sizeof(MapPlayerService)<=sizeof(MapUseCandidate));
    std::memcpy(&event.frame,&request,sizeof(request));
    return event;
}
inline MapPlayerService map_service(const MapPlaybackEvent& event) {
    MapPlayerService request{};
    std::memcpy(&request,&event.frame,sizeof(request));
    return request;
}
inline MapPlaybackEvent map_control_event(const KeyedActorControl& control,std::uint64_t session=0) {
    MapPlaybackEvent event{};event.kind=MapPlaybackEvent::live_control;
    static_assert(sizeof(KeyedActorControl)+sizeof(session)<=sizeof(MapUseCandidate));
    auto* payload=reinterpret_cast<std::byte*>(&event.frame);
    std::memcpy(payload,&control,sizeof(control));std::memcpy(payload+sizeof(control),&session,sizeof(session));return event;
}
inline KeyedActorControl map_control(const MapPlaybackEvent& event) {
    KeyedActorControl control{};std::memcpy(&control,&event.frame,sizeof(control));return control;
}
inline std::uint64_t map_control_session(const MapPlaybackEvent& event) {
    std::uint64_t session{};std::memcpy(&session,reinterpret_cast<const std::byte*>(&event.frame)+sizeof(KeyedActorControl),sizeof(session));return session;
}
struct MapLiveMode {
    enum SeatKind : std::uint64_t { legacy = 0, public_guest = 1, authenticated = 2 };
    WalkActorIdentity identity{};
    std::int64_t room{-1};
    std::array<double,3> eye{},direction{};
    std::uint64_t session{},return_ticket{};
    std::uint64_t seat_kind{};
};
inline MapPlaybackEvent map_mode_event(MapPlaybackEvent::Kind kind,const MapLiveMode& mode) {
    MapPlaybackEvent event{};event.kind=kind;static_assert(sizeof(MapLiveMode)<=sizeof(MapUseCandidate));
    std::memcpy(&event.frame,&mode,sizeof(mode));return event;
}
inline MapLiveMode map_mode(const MapPlaybackEvent& event){MapLiveMode mode{};std::memcpy(&mode,&event.frame,sizeof(mode));return mode;}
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
// Optional network-state-only trailer after all capacity slots: magic,
// version, count, then one record of slot, session low/high 32-bit limbs,
// keyed state, eye xyz and direction xyz. All fields are F64; the two
// limbs preserve the full session identity exactly. Other state pins
// retain the original tensor layout.
inline constexpr std::uint32_t network_camera_magic=0x31434d48;
inline constexpr int network_camera_header=3,network_camera_values=10;
// V2 adds free public and reserved places. V3 follows these with the number
// of active seats and (slot, session low, session high) for each. Camera
// observations follow the seats and may be absent, including on text maps.
inline constexpr int network_seat_header=6,network_seat_values=3;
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
    bool keyed_live_actors{};
    std::int64_t keyed_spawn_room{-1};
    std::array<double,3> keyed_spawn_eye{},keyed_spawn_direction{};
    bool retain_inventory_on_disconnect{};
    bool player_journeys{};
    // Absent on older saved maps. A fitted player machine supplies separate
    // guarantees for signed-in players and for the public.
    struct SeatLimits {
        std::uint32_t reserved{4}, public_seats{};
    };
    std::optional<SeatLimits> seat_limits;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if ((retain_inventory_on_disconnect || player_journeys || seat_limits) && !keyed_live_actors) return false;
        const auto version = seat_limits ? 8 : player_journeys ? 7 : retain_inventory_on_disconnect ? 6 : keyed_live_actors ? 5 : 4;
        if (!house::open_settings(w, house::magic("HMAP"), version) || !w(local)(capacity)(identity_bytes).ok) return false;
        if (!w(hit_groups)(learning_actors)(circulation_enabled).ok) return false;
        if (keyed_live_actors && !w(keyed_live_actors)(keyed_spawn_room)(keyed_spawn_eye)(keyed_spawn_direction).ok) return false;
        return (version < 6 || w(retain_inventory_on_disconnect).ok) &&
               (version < 7 || w(player_journeys).ok) &&
               (!seat_limits || w(seat_limits->reserved)(seat_limits->public_seats).ok);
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
