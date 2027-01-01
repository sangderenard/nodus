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
// HAVP v4 adds closed-loop physics-handler support (pins 4..8):
//   pin 4: physics poses in (F64 tensor, articulated_poses.size() * 16 column-major transforms)
//   pin 5: physics mesh in (U8 MeshUpdate or F64 [mesh_vertices, 6] pos+normal tensor)
//   pin 6: physics edits out (WalkEdit poses to walk_collide:edits / control_desk)
//   pin 7: mesh out (U8 MeshUpdate tensor to phong_raster port 28)
//   pin 8: physics feedback out (F64[8] walker receipt back to physics handler)
struct AvatarProjectorSettings {
    std::vector<std::int32_t> poses;
    // The authoritative guest roster, stored in variant-major slot order.
    std::vector<std::int32_t> guest_poses;
    // HAVP v4: articulated body/link pose IDs & optional skinned mesh slot for physics-handler loop.
    std::vector<std::int32_t> articulated_poses;
    std::uint32_t mesh_first{}, mesh_vertices{};
    bool has_physics_loop() const { return !articulated_poses.empty() || mesh_vertices > 0; }
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        const auto version = has_physics_loop() ? 4 : poses.empty() ? 1 : guest_poses.empty() ? 2 : 3;
        if (!house::open_settings(w, house::magic("HAVP"), version)) return false;
        if (version >= 2 && !w(poses).ok) return false;
        if (version >= 3 && !w(guest_poses).ok) return false;
        if (version >= 4 && !w(articulated_poses)(mesh_first)(mesh_vertices).ok) return false;
        return true;
    }
};
ITool* make_avatar_projector();   // Walk / Collide places it on the Resident's body pose
}
