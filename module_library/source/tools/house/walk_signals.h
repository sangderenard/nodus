#pragma once
// What other machines and the shell's bridge send Walk / Collide to change its world: an edit on its wire.
#include <array>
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
    };
    Kind kind{pose};
    std::int32_t index{};
    std::int32_t reserved{};
    std::array<double,16> values{};
};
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
