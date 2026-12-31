#pragma once
// room_projector: the off-axis projector of a room whose walls, ceiling and floor are screens. It draws the world the room
// shows from its occupant's own eye, and each wall's picture is that world seen from the eye through that wall, so the room
// seems to go on beyond it. The floor is real ground underfoot, so its picture is the ground the room stands over, seen
// straight down and fixed to the floor. It is a chip: its programs (shaders) are its settings, its ROM; the
// world comes to it on a cable, from a map server.
//
// Pins in, each an F64 tensor, the newest kept:
//   0 occupant   the eye x y z in the room (its middle, the pit's bottom), yaw, pitch
//   1 world      where the room stands in the world x z, the belt's speed x z, and the world's height at the pit's bottom
//   2 floor      rows*columns*4: height, stretch, 0, solid; rows along +x, columns along +z
//   3 levels     four numbers a picture: how much of it is there, its core's glow in the middle and at the rim, its glass's own white
//   4 geometry   one slice of the world's triangles: a row of its number, how many slices there are and how many triangles
//                in all, then for each triangle its three corners, its colour and 1 where it shines. Slices of other
//                numbers in all are another world, which takes the place of the last
//   5 sheet      a picture that plays on the walls, over the world: a U8 tensor [height, width, 4], or F64 numbers, its width and
//                height, two more, then four from 0 to 1 a point. Its top row comes first, and it goes once round the four walls,
//                from the corner at +x -z on to the right as seen from inside. Its fourth number is how much of it is there
// The table's fields backface, fresnel, seam and shadow, where it has them, are the picture's settings: how far the wall's back
// shows through a wall camera's view, how the side walls mirror, the light along the room's edges, and the occupant's shadow.
// Pin out: 6, one picture with every screen and wall camera in its own region, a U8 tensor [height, width, 4], top row first:
// one draw makes them all and one copy brings them out. A pass with no news draws nothing.
#include "row_settings.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {
struct RoomPicture {
    std::string name;
    std::int32_t mode{2}, surface{};               // 2: a screen's own picture, 1: the wide camera behind a wall
    std::uint32_t x{}, y{}, width{}, height{};     // its region of the picture, from the top left
    std::array<double,3> corner{}, across{}, down{}, into{};
};
struct RoomProjectorSettings {
    std::string world_vertex, world_fragment, screen_fragment;
    std::uint32_t slice{}, slices{};               // the triangles in a slice of the world, and the most slices of it
    double size{}, height{}, reach{};              // the room's side and height, the floor's highest
    std::uint32_t rows{}, columns{}, face{};       // the floor's samples; the pixels of a side of the world's cube
    std::uint32_t width{}, height_pixels{};        // the picture's
    std::vector<RoomPicture> pictures;
    bool valid() const {
        if (!slice || !slices || std::uint64_t(slice)*slices>(1u<<20) || size<=0. || height<=0. || rows<2 || columns<2 || rows>1024 || columns>1024 || face<16 ||
            face>4096 || width<1 || height_pixels<1 || width>8192 || height_pixels>8192 || pictures.empty() || pictures.size()>16) return false;
        for (const auto& p:pictures) if (p.width<1 || p.height<1 || p.x+p.width>width || p.y+p.height>height_pixels) return false;
        return true;
    }
    bool serialize(OutputArchive& o) const {
        house::Writer w{o};
        house::open_settings(w,house::magic("HRPJ"),1);
        w(world_vertex)(world_fragment)(screen_fragment)(slice)(slices)(size)(height)(reach)(rows)(columns)(face)(width)(height_pixels)(std::uint64_t(pictures.size()));
        for (const auto& p:pictures) w(p.name)(p.mode)(p.surface)(p.x)(p.y)(p.width)(p.height)(p.corner)(p.across)(p.down)(p.into);
        return w.ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        RoomProjectorSettings s;
        std::uint64_t count{};
        if (!house::open_settings(r,house::magic("HRPJ"),1) || !r(s.world_vertex)(s.world_fragment)(s.screen_fragment)(s.slice)(s.slices)
            (s.size)(s.height)(s.reach)(s.rows)(s.columns)(s.face)(s.width)(s.height_pixels)(count).ok || count>16) return false;
        s.pictures.resize(std::size_t(count));
        for (auto& p:s.pictures) r(p.name)(p.mode)(p.surface)(p.x)(p.y)(p.width)(p.height)(p.corner)(p.across)(p.down)(p.into);
        if (!r.ok || !s.valid()) return false;
        *this=std::move(s);
        return true;
    }
};
inline constexpr int room_projector_inputs=6;
ITool* make_room_projector();
} // namespace studio::machines
