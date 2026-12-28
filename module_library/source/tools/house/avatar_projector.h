#pragma once
// The Avatar Projector: each Resident walk receipt in, the Resident's body pose out to Walk / Collide.
//  pin 0: receipt in (8 doubles: sequence, result, room, feet x,y,z, yaw, eye level); pin 1: pose edit out.
#include "row_settings.h"
#include <cstdint>
#include <vector>
struct ITool;

namespace studio::machines {
// Additional authored body poses indexed by MapState occupant slot. A zero
// entry leaves that slot to its existing pose source (such as the Resident).
// With these settings, pins 2 and 3 carry MapState and indexed WalkEdit poses.
struct AvatarProjectorSettings {
    std::vector<std::int32_t> poses;
    // The authoritative guest roster, stored in variant-major slot order.
    std::vector<std::int32_t> guest_poses;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        const auto version = poses.empty() ? 1 : guest_poses.empty() ? 2 : 3;
        return house::open_settings(w, house::magic("HAVP"), version) &&
            (version == 1 || w(poses).ok) && (version < 3 || w(guest_poses).ok);
    }
};
ITool* make_avatar_projector();   // Walk / Collide places it on the Resident's body pose
}
