#pragma once
// The house's MATERIAL LIBRARY: every material a part can be made of or coated with, its look (the Phong shader's own
// records: pbr, phong, enamel, texstack, and the inventory catalogue that names them) and its physics (engine_toy
// material_physics: structure, wear, friction, heat, electricity, emissivity, price, coat, fluid and aggregate
// profiles), and which material every object is made of, by the instance that draws it. Kept in its machine table's
// fields and built from catalogue rows of one duty each, like the records cabinet; the save of the table object is the
// library's file. Edited hot: a changed record or assignment goes to every raster that draws with it on its next turn.
//
// The rows (the machine's table, in this order; matlib_file and the file reads are BIOS rows, run as the machine comes on):
//   BIOS  matlib_file     the library's file: the fields' bytes as this row's saved settings (a canvas save keeps no
//                         field values), put back on the turn the machine comes on
//         file_source x7  pbr.f32, phong.f32, enamel.f32, texstack.f32, inventory-materials.txt, material-library.txt,
//                         material-assignments.bin: the package's files, read once as the machine comes on
//   work  matlib_load     pins 0..6 the seven files in: fills an empty library from them; a loaded one drops them
//         matlib_define   pin 0 MaterialDefine in, pin 1 MaterialReceipt out: a material's record changed, or a new material
//         matlib_assign   pin 0 MaterialAssign in, pin 1 MaterialReceipt out: what an object (instance) is made of, coat
//         matlib_wear     pin 0 MaterialWear in, pin 1 MaterialReceipt out: Archard wear on an object: the coat first,
//                         then the substrate; a coat worn through leaves the object its substrate
//         matlib_query    pin 0 MaterialQuery in, pin 1 MaterialAnswer out
//         matlib_publish  per raster (its settings: how many): pins 6k..6k+4 the five render tables, 6k+5 the instance
//                         materials (pairs of u32: instance, render material), each a U8 tensor, when they change
//
// THE FILES (the packager writes them beside the Phong tables):
//   material-library.txt  one line a material: "name" render substrate coat_m n numbers..., n = matlib_physics_floats.
//                         render is the material's row in the Phong tables (-1: not drawn by Phong, an optical glass);
//                         substrate the library index of what is under
//                         its coat (itself when it has none). The numbers: matlib_physics_layout.
//   material-assignments.bin  one MaterialAssignment (below, without its wear) a drawn instance, little-endian.
#include "row_settings.h"
#include "tool_api.h"

#include <cstdint>
#include <cstring>
#include <string>

namespace studio::machines {

// The physics floats of a material, in this order (engine_toy material_physics.PROFILE_FIELDS, FLUID_FIELDS,
// GRANULAR_FIELDS): 16 substance numbers, 16 coat numbers (zero without a coat), 1 coat thickness m, 10 fluid numbers,
// 11 granular numbers, then has_coat, has_fluid, has_granular (0/1), padding to 64.
inline constexpr std::size_t matlib_physics_floats = 64;
namespace matlib_physics_layout {
inline constexpr std::size_t density = 0, youngs = 1, yield = 2, ultimate = 3, elongation = 4, hardness_hb = 5,
                             wear_k = 6, friction = 7, conductivity = 8, specific_heat = 9, electrical = 10,
                             permittivity = 11, permeability = 12, loss_tangent = 13, emissivity = 14, price = 15,
                             coat = 16, coat_m = 32, fluid = 33, granular = 43, has_coat = 54, has_fluid = 55,
                             has_granular = 56;
}
inline constexpr std::size_t matlib_name_bytes = 64, matlib_tables = 4;   // pbr, phong, enamel, texstack

// An object's material: the drawn instance (its place in the package's instance list), its triangles, the library
// material, its coat's thickness now, its area, its volume (closed meshes; 0 when open) and what it has lost to wear.
struct MaterialAssignment {
    std::uint32_t instance{}, first{}, triangles{}, material{};
    double coat_m{}, area_m2{}, volume_m3{};
    double worn_coat_m3{}, worn_substrate_m3{}, worn_depth_m{};
};
inline constexpr std::size_t matlib_assignment_file_bytes = 4 * 4 + 3 * 8;   // the file's record: no wear yet

// Orders and answers. A material is named; the library finds it (or makes it, for a define of a new name).
struct MaterialDefine {
    std::int64_t ticket{};
    char name[matlib_name_bytes]{};
    std::uint32_t table{};          // 0 pbr, 1 phong, 2 enamel, 3 texstack (the render record); 4 physics; 5 new material
    std::uint32_t first{};          // the first float of the record to set
    std::uint32_t count{};          // how many (at most 32)
    std::uint32_t render{};         // table 5: the render record the new material draws with
    double values[32]{};
};
struct MaterialAssign {
    std::int64_t ticket{};
    std::uint32_t instance{};
    std::uint32_t reserved{};
    char name[matlib_name_bytes]{};
    double coat_m{};                // <0: the material's own coat thickness
};
struct MaterialWear {
    std::int64_t ticket{};
    std::uint32_t instance{};
    std::uint32_t reserved{};
    double load_n{}, sliding_m{}, contact_m2{};
};
struct MaterialQuery {
    std::int64_t ticket{};
    std::uint32_t by{};             // 0 by name, 1 by instance
    std::uint32_t instance{};
    char name[matlib_name_bytes]{};
};
// result: 0 done, 1 unknown material, 2 unknown instance, 3 refused (a bad record range or table), 4 the library is full,
// 5 the library is not loaded. cost: what the order's material costs (USD): an assignment's coat by area or its
// substance by volume. depth: wear's depth this order; coat_m the coat left; through 1 when the coat wore through.
struct MaterialReceipt {
    std::int64_t ticket{};
    std::uint32_t result{}, material{};
    double cost_usd{}, depth_m{}, coat_m{};
    std::uint32_t through{}, reserved{};
};
struct MaterialAnswer {
    std::int64_t ticket{};
    std::uint32_t result{}, material{}, render{}, substrate{};
    char name[matlib_name_bytes]{};
    double physics[matlib_physics_floats]{};
    MaterialAssignment assignment{};    // by instance
    double mass_kg{};                   // by instance: the substance's density by the volume, the coat's by area x thickness
};

// The table class: capacities from the builder.
struct MatlibShape {
    std::size_t materials{}, assignments{}, render_records{}, catalogue_bytes{};
    std::uint32_t stride[matlib_tables]{};
};
// header: 0 loaded, 1 render revision, 2 assignment revision, 3 materials, 4 assignments, 5 render records,
// 6..9 strides, 10 catalogue bytes, 11..12 reserved
inline constexpr std::size_t matlib_header_words = 16;
inline std::string matlib_class_text(const MatlibShape& s) {
    std::string t = "nodus.table-class.v1\nclass MaterialLibrary\nfield powered int64 1\nfield boot int64 1\n";
    t += "field header int64 " + std::to_string(matlib_header_words) + "\n";
    t += "field names uint8 " + std::to_string(s.materials * matlib_name_bytes) + "\n";
    t += "field links int64 " + std::to_string(s.materials * 2) + "\n";   // render record, substrate
    t += "field physics float64 " + std::to_string(s.materials * matlib_physics_floats) + "\n";
    static const char* const names[matlib_tables]{"pbr", "phong", "enamel", "texstack"};
    for (std::size_t k = 0; k < matlib_tables; ++k)
        t += std::string("field ") + names[k] + " float32 " + std::to_string(std::max<std::size_t>(1, s.render_records * s.stride[k])) + "\n";
    t += "field catalogue uint8 " + std::to_string(s.catalogue_bytes) + "\n";
    t += "field assignments uint8 " + std::to_string(s.assignments * sizeof(MaterialAssignment)) + "\n";
    return t;
}

struct MatlibPublishSettings {
    std::uint32_t rasters = 1;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, house::magic("MPUB"), 1) && w(rasters).ok;
    }
};
struct MatlibNoSettings {
    std::uint32_t tag{};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, tag, 1);
    }
};
struct MatlibFileSettings {
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, house::magic("MFIL"), 1) && w(std::uint64_t(0)).ok;
    }
};

ITool* make_matlib_file();
ITool* make_matlib_load();
ITool* make_matlib_define();
ITool* make_matlib_assign();
ITool* make_matlib_wear();
ITool* make_matlib_query();
ITool* make_matlib_publish();

} // namespace studio::machines
