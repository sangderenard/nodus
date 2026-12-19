#pragma once
// The Avatar Projector: each Resident walk receipt in, the Resident's body pose out to Walk / Collide.
//  pin 0: receipt in (8 doubles: sequence, result, room, feet x,y,z, yaw, eye level); pin 1: pose edit out.
struct ITool;

namespace studio::machines {
// The row "avatar_projector", made with no arguments; it has no settings.
ITool* make_avatar_projector();   // Walk / Collide places it on the Resident's body pose
}
