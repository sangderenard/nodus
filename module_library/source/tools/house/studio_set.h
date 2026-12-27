#pragma once
// Where a photograph's machine, camera and lamps stand, for the photo desk. No tables here: a face and a room in, a place
// for each unit out, and the pose (a WalkEdit's matrix, column order) that takes a unit from its built place to that one.
//
// A control face is shot as a flat copy is: the camera square to the middle of the face, as far back as the room and the
// lens allow, so near and far edges look alike; a lamp on each side 45 degrees off the camera's line, so a flat panel
// sends its glare past the lens and not into it; both as far from the middle as the face is wide or more, so the light
// falls evenly. A machine too large for the table stands on the floor and the table goes aside.
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <string>
#include <vector>

namespace studio::machines::studio_set {

using Vec3 = std::array<double, 3>;
using Pose = std::array<double, 16>;
inline constexpr double degrees = std::numbers::pi / 180.;

// Yaw 0 looks along +z, growing toward +x: the bearing of what a unit faces.
struct Place { Vec3 at{}; double yaw{}; };

// Taken by its built place and turned about the vertical there, then set down at `to`.
inline Pose pose_between(const Place& built, const Place& to) {
    const double turn = (to.yaw - built.yaw) * degrees, c = std::cos(turn), s = std::sin(turn);
    const auto& b = built.at;
    return {c, 0., -s, 0., 0., 1., 0., 0., s, 0., c, 0.,
            to.at[0] - (c * b[0] + s * b[2]), to.at[1] - b[1], to.at[2] - (c * b[2] - s * b[0]), 1.};
}
inline Vec3 moved(const Pose& m, const Vec3& p) {
    Vec3 out{};
    for (int i = 0; i < 3; ++i) out[i] = m[i] * p[0] + m[4 + i] * p[1] + m[8 + i] * p[2] + m[12 + i];
    return out;
}

// A stand's mains cord on the floor, as built: from its outlet to the stand's foot in two straight runs that meet at an
// elbow. It pays out from the strip, so it keeps the shape it was laid in and only its size and bearing change.
struct Cord { Vec3 anchor{}, foot{}, elbow{}; };
// The pose that lays the run a..b on the run to_a..to_b: turned about the vertical, drawn out along itself
// (no thicker) and as steep.
inline Pose run_between(const Vec3& a, const Vec3& b, const Vec3& to_a, const Vec3& to_b) {
    const double x = b[0] - a[0], z = b[2] - a[2], tx = to_b[0] - to_a[0], tz = to_b[2] - to_a[2];
    const double was = std::max(std::hypot(x, z), 1e-9), is = std::max(std::hypot(tx, tz), 1e-9), k = is / was;
    const double ux = x / was, uz = z / was, vx = tx / is, vz = tz / is;
    const double xx = k * vx * ux + vz * uz, xz = k * vx * uz - vz * ux, zx = k * vz * ux - vx * uz, zz = k * vz * uz + vx * ux;
    const double rise = ((to_b[1] - to_a[1]) - (b[1] - a[1])) / was, yx = rise * ux, yz = rise * uz;
    return {xx, yx, zx, 0., 0., 1., 0., 0., xz, yz, zz, 0.,
            to_a[0] - xx * a[0] - xz * a[2], to_a[1] - a[1] - yx * a[0] - yz * a[2], to_a[2] - zx * a[0] - zz * a[2], 1.};
}
// The poses of the two runs once the foot has gone to `foot`. The elbow stays on the side it was built on while that is
// inside `low`..`high` (x, z), else it is on the other side. The second run rises to a foot that hangs, and never sinks.
inline std::array<Pose, 2> cord_poses(const Cord& c, Vec3 foot, const std::array<double, 2>& low, const std::array<double, 2>& high) {
    const double x = c.foot[0] - c.anchor[0], z = c.foot[2] - c.anchor[2], reach = std::max(x * x + z * z, 1e-12);
    const double ex = c.elbow[0] - c.anchor[0], ez = c.elbow[2] - c.anchor[2], tx = foot[0] - c.anchor[0], tz = foot[2] - c.anchor[2];
    const double along = (ex * x + ez * z) / reach, aside = (ez * x - ex * z) / reach;      // in shares of the whole run
    foot[1] = std::max(foot[1], c.foot[1]);
    Vec3 elbow{};
    for (const double side : {aside, -aside}) {
        elbow = {c.anchor[0] + along * tx - side * tz, c.elbow[1], c.anchor[2] + along * tz + side * tx};
        if (elbow[0] >= low[0] && elbow[0] <= high[0] && elbow[2] >= low[1] && elbow[2] <= high[1]) break;
    }
    return {run_between(c.anchor, c.elbow, c.anchor, elbow), run_between(c.elbow, c.foot, elbow, foot)};
}

// The studio: its floor, the middle of the paper, how far each way a unit may stand, and the table.
struct Room {
    double floor{}, ceiling{};
    double left{}, right{}, back{}, front{};   // what is free to stand in, the camera at the front looking to the back
    double stage_x{}, stage_z{};               // the middle of the set
    double table_height{}, table_width{}, table_depth{};
    double aside_x{}, aside_z{};               // where the table waits while a machine stands on the floor
};
struct Lens { double shortest_mm{}, longest_mm{}, gate_width_mm{}, gate_height_mm{}, nearest_m{}; };

inline Place forward_fill_place(double floor, const Place& camera) {
    return {{camera.at[0], std::max(floor + .48, camera.at[1] - .66), camera.at[2] - .64}, camera.yaw};
}

// The face to be shot: its middle, size and bearing on the machine where it stands now, and the machine's own box.
struct Face {
    Place middle;
    double width{}, height{};
    Vec3 low{}, high{};                        // the whole machine, as it stands now
};
struct Set {
    std::string why;                           // why there is no such photograph; empty when there is
    bool on_table{};
    Place machine, camera, lamp_left, lamp_right, table;   // the machine's by the middle of its face; the rest by their heads
    double focal_mm{}, distance{};
};

inline Set plan(const Room& room, const Lens& lens, const Face& face, double margin = .06, bool allow_table = true) {
    Set set;
    const auto refuse = [&](std::string why) { set.why = std::move(why); return set; };
    if (!(face.width > 0.) || !(face.height > 0.)) return refuse("the face has no size");
    // The machine turned until its face looks at the camera, along +z.
    const double turn = -face.middle.yaw * degrees, c = std::cos(turn), s = std::sin(turn);
    double x0 = 1e30, x1 = -1e30, z0 = 1e30, z1 = -1e30;
    for (int k = 0; k < 4; ++k) {
        const double x = (k & 1 ? face.high[0] : face.low[0]) - face.middle.at[0], z = (k & 2 ? face.high[2] : face.low[2]) - face.middle.at[2];
        x0 = std::min(x0, c * x + s * z); x1 = std::max(x1, c * x + s * z);
        z0 = std::min(z0, c * z - s * x); z1 = std::max(z1, c * z - s * x);
    }
    const double below = face.middle.at[1] - face.low[1], above = face.high[1] - face.middle.at[1];
    set.on_table = allow_table && x1 - x0 <= room.table_width && z1 - z0 <= room.table_depth &&
                   room.floor + room.table_height + below + above < room.ceiling;
    const double stand = room.floor + (set.on_table ? room.table_height : 0.), middle = stand + below;
    if (middle + above >= room.ceiling) return refuse("the machine is taller than the studio");
    // Its box is over the middle of the set, so the face stands before it.
    set.machine = {{room.stage_x - .5 * (x0 + x1), middle, room.stage_z - .5 * (z0 + z1)}, 0.};
    if (set.machine.at[0] + x0 < room.left || set.machine.at[0] + x1 > room.right || set.machine.at[2] + z0 < room.back)
        return refuse("the machine is larger than the studio's floor");
    set.table = set.on_table ? Place{{room.stage_x, room.floor, room.stage_z}, 0.} : Place{{room.aside_x, room.floor, room.aside_z}, 0.};
    // As far back as the room goes; the lens is then the longest that still holds the face with its margin.
    const double w = face.width * (1. + 2. * margin), h = face.height * (1. + 2. * margin);
    const double most = room.front - set.machine.at[2];
    const auto focal_at = [&](double d) { return d * std::min(lens.gate_width_mm / w, lens.gate_height_mm / h); };
    set.distance = std::min(most, lens.longest_mm / focal_at(1.));
    set.distance = std::max(set.distance, lens.nearest_m);
    if (set.distance > most) return refuse("the studio is not deep enough for this lens to focus");
    set.focal_mm = std::min(focal_at(set.distance), lens.longest_mm);
    if (set.focal_mm < lens.shortest_mm) return refuse("the face is too large for the shortest lens in this studio");
    set.camera = {{set.machine.at[0], middle, set.machine.at[2] + set.distance}, 180.};
    // The lamps, 45 degrees off, no nearer than the face's longer side and never over the machine's own sides.
    const double reach = std::max({1.2, 1.2 * std::max(face.width, face.height)}) * std::numbers::sqrt2 / 2.;
    const double left = std::min(reach, set.machine.at[0] - room.left), right = std::min(reach, room.right - set.machine.at[0]);
    const auto lamp = [&](double side, double off) {
        const double out = std::max(off, .5 * face.width + .2), z = set.machine.at[2] + out;
        return Place{{set.machine.at[0] + side * out, middle, z}, std::atan2(-side * out, -out) / degrees};
    };
    set.lamp_left = lamp(-1., left);
    set.lamp_right = lamp(1., right);
    for (const auto* l : {&set.lamp_left, &set.lamp_right})
        if (l->at[0] < room.left - 1e-9 || l->at[0] > room.right + 1e-9 || l->at[2] > room.front) return refuse("no room beside the face for the lamps");
    return set;
}

}  // namespace studio::machines::studio_set
