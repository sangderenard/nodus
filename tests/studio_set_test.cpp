// The photo desk's places: the camera sees the whole face square-on, the glare of a flat panel misses the lens, and the
// pose given takes each unit exactly there.
#include "house/studio_set.h"
#include <cstdio>
using namespace studio::machines::studio_set;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %d %s\n", __LINE__, #c); ++failures; } } while (0)
static bool near(double a, double b, double e = 1e-9) { return std::abs(a - b) < e; }

int main() {
    // Bright Studio as the house has it (floor 3.0 m, x 2.43 to 9.39, z -3.56 to 6.83; the stage at 5.55, 0.77).
    const Room room{3., 6.14, 2.6, 9.2, -3.4, 6.6, 5.55, .77, .75, 2.1, 1.1, 8.3, -2.4};
    const Lens lens{28., 200., 17.3, 13., .45};
    {   // a unit turned a quarter and carried to another place
        const Place built{{2., 0., 5.}, 30.}, to{{-1., .5, 7.}, 120.};
        const auto m = pose_between(built, to);
        const auto foot = moved(m, built.at);
        CHECK(near(foot[0], -1.) && near(foot[1], .5) && near(foot[2], 7.));
        const double a = built.yaw * degrees, b = to.yaw * degrees;     // what it faced, it faces by its new bearing
        const auto ahead = moved(m, {built.at[0] + std::sin(a), 0., built.at[2] + std::cos(a)});
        CHECK(near(ahead[0] - foot[0], std::sin(b)) && near(ahead[2] - foot[2], std::cos(b)));
        const auto same = pose_between(built, built);
        for (int i = 0; i < 16; ++i) CHECK(near(same[i], i % 5 == 0 ? 1. : 0.));
    }
    struct Case { const char* name; double w, h, depth, yaw; bool table; };
    for (const auto& k : {Case{"2U rack unit", .4826, .0889, .45, 90., true}, Case{"bench instrument", .32, .15, .4, 0., true},
                          Case{"rack, whole", .6, 2.0, .9, -37., false}, Case{"autoclave", 1.4, 1.9, 1.2, 180., false}}) {
        // The machine stands somewhere in the house with its face at the bearing given.
        Face face; face.middle = {{20., 4.1, -11.}, k.yaw}; face.width = k.w; face.height = k.h;
        const double a = k.yaw * degrees, c = std::abs(std::cos(a)), s = std::abs(std::sin(a));
        const Vec3 centre{20. - .5 * k.depth * std::sin(a), 4.1, -11. - .5 * k.depth * std::cos(a)};
        const double hx = .5 * (k.w * c + k.depth * s), hz = .5 * (k.w * s + k.depth * c);
        face.low = {centre[0] - hx, 4.1 - .5 * k.h, centre[2] - hz}; face.high = {centre[0] + hx, 4.1 + .5 * k.h, centre[2] + hz};
        const auto set = plan(room, lens, face);
        std::printf("%-17s %s %s, %.0f mm at %.2f m\n", k.name, set.why.c_str(), set.on_table ? "on the table" : "on the floor", set.focal_mm, set.distance);
        CHECK(set.why.empty() && set.on_table == k.table);
        if (!set.why.empty()) continue;
        if (k.table) {
            const auto floor = plan(room, lens, face, .06, false);
            CHECK(floor.why.empty() && !floor.on_table);
            CHECK(near(floor.table.at[0], room.aside_x) && near(floor.table.at[2], room.aside_z));
            const auto fill = forward_fill_place(room.floor, set.camera);
            CHECK(near(fill.at[0], set.camera.at[0]) && near(fill.at[2], set.camera.at[2] - .64));
            CHECK(fill.at[1] < set.camera.at[1] && fill.at[1] > room.floor);
        }
        const auto m = pose_between(face.middle, set.machine);
        CHECK(near(moved(m, face.low)[1], room.floor + (k.table ? room.table_height : 0.)));          // it stands, not floats
        // Every corner of the face is in the frame, and level with it: the camera is square to the face.
        double widest = 0., highest = 0.;
        for (int q = 0; q < 4; ++q) {
            const double u = (q & 1 ? .5 : -.5) * k.w, v = (q & 2 ? .5 : -.5) * k.h;
            const auto p = moved(m, {20. + u * std::cos(a), 4.1 + v, -11. - u * std::sin(a)});
            const double d = set.camera.at[2] - p[2];
            CHECK(near(d, set.distance, 1e-6));
            widest = std::max(widest, std::abs(p[0] - set.camera.at[0]) / d * set.focal_mm);
            highest = std::max(highest, std::abs(p[1] - set.camera.at[1]) / d * set.focal_mm);
        }
        CHECK(widest <= .5 * lens.gate_width_mm && highest <= .5 * lens.gate_height_mm);
        CHECK(set.camera.at[2] <= room.front + 1e-9 && set.focal_mm >= lens.shortest_mm && set.focal_mm <= lens.longest_mm + 1e-9);
        // A lamp's glare off the flat face, from any point of it, passes the lens by.
        for (const auto* l : {&set.lamp_left, &set.lamp_right}) {
            const double at = (l->at[0] * set.distance + set.camera.at[0] * (l->at[2] - set.machine.at[2])) / (set.distance + l->at[2] - set.machine.at[2]);
            CHECK(std::abs(at - set.machine.at[0]) > .5 * k.w);                                       // the mirror point is off the face
            const double to = l->yaw * degrees, dx = set.machine.at[0] - l->at[0], dz = set.machine.at[2] - l->at[2], n = std::hypot(dx, dz);
            CHECK(near(std::sin(to), dx / n) && near(std::cos(to), dz / n));                            // and it looks at the face
        }
    }
    Face tall; tall.middle = {{0., 2., 0.}, 0.}; tall.width = 1.; tall.height = 4.; tall.low = {-.5, 0., -1.}; tall.high = {.5, 4., 0.};
    CHECK(plan(room, lens, tall).why == "the machine is taller than the studio");
    std::printf("studio_set_test: %d failures\n", failures);
    return failures ? 1 : 0;
}
