#pragma once
// The rows that put a chip's program on cables. A chip is one table: its pins are the table's fields, its program (a
// Python row or a law row) reads and writes them, and these rows stand before and after it.
//
//   field_tensors   out=false: the newest tensor on pin k into field k; a field `<field k>_came`, where the table has one, is 1
//                   on the run it came and 0 on the others. out=true: field k out on pin k as an F64 tensor.
//                   A field named `clock` gets the seconds since the row's last run.
//   field_poses     a field of 16 numbers a pose out as the walker's pose edits (WalkEdit), each pose when it changes.
//   field_mesh      a field of vertices, six numbers each (place and normal), out as the mesh message of the part drawn from it,
//                   when it changes.
//   lattice_surface a height field on lines of its own, from the table's fields: the closed mesh the Phong raster draws (its
//                   port 28), and the same field on an even grid (height, stretch, 0, solid) for who draws it otherwise.
#include "row_settings.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {
struct FieldTensorsSettings {
    std::vector<std::string> fields;
    bool out{};
    std::string clock;
    // Not a tensor but the plain message of this many bytes: the field's float64s, a byte for each of its numbers
    // (1 where it is not 0), or an int32 for each.
    // On the way in, `skip` of its float64s come before the field's. A tensor skipped into may be longer than that and the
    // field, and may hold whole numbers.
    std::uint32_t packet{},skip{};
    bool serialize(OutputArchive& o) const {
        house::Writer w{o};
        return house::open_settings(w,house::magic("HFTN"),packet||skip?2:1) && w(fields)(std::uint8_t(out))(clock).ok && (!(packet||skip) || w(packet)(skip).ok);
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint8_t outward{};
        FieldTensorsSettings s;
        std::uint32_t magic{},version{};
        if (!r(magic)(version).ok || magic!=house::magic("HFTN") || version<1 || version>2 || !r(s.fields)(outward)(s.clock).ok || s.fields.size()>32) return false;
        if (version==2 && (!r(s.packet)(s.skip).ok || !(s.packet || s.skip && !outward) || s.packet>4096 || s.fields.size()!=1)) return false;
        s.out=outward!=0;
        *this=std::move(s);
        return true;
    }
};
struct FieldPosesSettings {
    std::string field;
    std::vector<std::int32_t> poses;   // the pose of each 16 numbers, in order
    bool serialize(OutputArchive& o) const {
        house::Writer w{o};
        return house::open_settings(w,house::magic("HFPO"),1) && w(field)(poses).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        FieldPosesSettings s;
        if (!house::open_settings(r,house::magic("HFPO"),1) || !r(s.field)(s.poses).ok) return false;
        for (const auto pose:s.poses) if (pose<1) return false;
        *this=std::move(s);
        return true;
    }
};
struct FieldMeshSettings {
    std::string field;
    std::uint32_t first{},vertices{};      // the drawn part's vertices in the package
    bool serialize(OutputArchive& o) const {
        house::Writer w{o};
        return house::open_settings(w,house::magic("HFMS"),1) && w(field)(first)(vertices).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        FieldMeshSettings s;
        if (!house::open_settings(r,house::magic("HFMS"),1) || !r(s.field)(s.first)(s.vertices).ok) return false;
        *this=std::move(s);
        return true;
    }
};
// The heights, their slopes and what is solid are lines*lines numbers, rows along +x at `lines_x` and columns along +z at
// `lines_z`; heights stand on `base`. What reaches past the window is cut off at its edge, where the skirt goes down to
// `bottom`. The mesh is in the drawn part's own frame, which stands at `origin` in the world.
struct LatticeSurfaceSettings {
    std::uint32_t first{}, capacity{}, lines{}, even{};
    std::array<double,2> low{}, high{};
    double base{}, bottom{};
    std::array<double,3> origin{};
    std::vector<std::string> fields{"height","slope_x","slope_z","lines_x","lines_z","solid_at"};
    static std::uint32_t vertices(std::uint32_t lines) { const auto n=lines-1; return 6*(n*n+4*n); }
    bool valid() const {
        return fields.size()==6 && lines>1 && lines<=256 && even>1 && even<=256 && capacity==vertices(lines) && low[0]<high[0] && low[1]<high[1] && bottom<=base;
    }
    bool serialize(OutputArchive& o) const {
        house::Writer w{o};
        return house::open_settings(w,house::magic("HLTS"),1) &&
            w(first)(capacity)(lines)(even)(low)(high)(base)(bottom)(origin)(fields).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        LatticeSurfaceSettings s;
        if (!house::open_settings(r,house::magic("HLTS"),1) ||
            !r(s.first)(s.capacity)(s.lines)(s.even)(s.low)(s.high)(s.base)(s.bottom)(s.origin)(s.fields).ok || !s.valid()) return false;
        *this=s;
        return true;
    }
};
// lattice_surface's pins: 0 mesh update out, 1 even grid out (F64, even*even*4).
ITool* make_field_tensors();
ITool* make_field_poses();
ITool* make_field_mesh();          // pin 0: mesh update out (the Phong raster's port 28)
ITool* make_lattice_surface();
} // namespace studio::machines
