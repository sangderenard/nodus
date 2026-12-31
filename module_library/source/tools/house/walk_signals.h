#pragma once
// What other machines and the shell's bridge send Walk / Collide to change its world: an edit on its wire.
#include "machine_signals.h"
#include "actor_access.h"
#include <array>
#include <cstring>
#include <type_traits>
#include <cstdint>

namespace studio::machines {
struct WalkEdit {
    enum Kind : std::uint32_t {
        pose,            // index: pose; values: the 16 floats of its matrix, column order
        terrain_bottom,  // values[0]: the dug ground's new floor
        actor,           // values: position x,y,z, yaw, pitch, eye level (a walker handed back)
        door,            // index: door; values: value, target, locked
        player_gate,     // values[0]: the player is frozen; values[1]: the player's motion goes to the Resident
        actor_admission, // index -1: local player; other indices: authored seats; values[0]: blocked
        keyed_seat, keyed_control, keyed_leave, // a map-admitted dynamic actor on the existing edit FIFO
        keyed_service,   // a ticketed Use, admitted by the same player's controller
    };
    Kind kind{pose};
    std::int32_t index{};
    std::int32_t reserved{};
    std::array<double,16> values{};
};
using WalkActorIdentity=std::array<char,64>;
struct KeyedActorSeat {
    WalkActorIdentity identity{};
    std::int64_t room{-1};
    std::array<double,3> eye{},direction{};
    std::uint64_t session{};
};
struct KeyedActorControl {
    WalkActorIdentity identity{};
    signals::PlayerControl control{};
};
struct KeyedActorService {
    WalkActorIdentity identity{};
    std::uint64_t session{};
    ActorAccess actor{};
    std::int64_t ticket{}, target{};
};
// Existing WalkEdit has a fixed-size payload and an explicit operation. The
// typed actor records fit in that payload without changing any physical pin.
template<class T> WalkEdit keyed_edit(WalkEdit::Kind kind,const T& value) {
    static_assert(std::is_trivially_copyable_v<T> && sizeof(T)<=sizeof(WalkEdit::values));
    WalkEdit edit{};edit.kind=kind;std::memcpy(edit.values.data(),&value,sizeof(value));return edit;
}
template<class T> T keyed_edit_value(const WalkEdit& edit) {
    static_assert(std::is_trivially_copyable_v<T> && sizeof(T)<=sizeof(WalkEdit::values));
    T value{};std::memcpy(&value,edit.values.data(),sizeof(value));return value;
}
static_assert(sizeof(KeyedActorSeat)==128 && sizeof(KeyedActorControl)==128);
// Walk / Collide's state wire, a float64 tensor: this header, then the poses (16 each), the doors (value, target,
// locked), the curtains (frame, target open, level, dial frame or -1, live revision), the geometry override, then
// for each curtain whose cloth changed: its index, its count, its positions.
namespace walk_state {
enum : int {
    position = 0, yaw = 3, pitch, eye_level, lean, velocity, vertical_velocity = 9, grounded, motion_revision,
    override_revision, minimum_y, vane_heading, poses, doors, curtains, overrides, cloths, ai_sequence, header
};
inline constexpr int door_values = 3, curtain_values = 5;
}
} // namespace studio::machines
