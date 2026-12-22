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
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HAVP"), poses.empty()?1:2) &&
            (poses.empty() || w(poses).ok);
    }
};
ITool* make_avatar_projector();   // Walk / Collide places it on the Resident's body pose
}
