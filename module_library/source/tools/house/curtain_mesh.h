#pragma once
// A cloth curtain's mesh ("curtain_mesh"): the old studio_property_scene's live cloth (Scene::move_doors). The Walk row
// sends each driven curtain's cloth positions as it moves (pin 0: F64 [curtain, live revision, positions...], the
// walker's "curtain cloth" pin); this row turns them into the curtain's vertices (the front faces, then the back faces, each
// vertex lifted .0004 along its smoothed normal) and sends them as a mesh update on pin 1: the Phong raster row's port 28
// (u32 first vertex, u32 vertices, u64 revision, then six floats a vertex; the revision has its top bit set so a live cloth
// is never the same as a pose-track frame).
// Settings (magic 'HCMS', version 1): for each driven curtain, its index in the walker, the first vertex and vertex count
// of its placement, its nodes per leaf and its faces (triples of node indices).
#include "row_settings.h"

#include <cstdint>
#include <vector>

struct ITool;

namespace studio::machines {
struct CurtainMeshSetup {
    std::int32_t curtain{};
    std::uint32_t first{}, capacity{}, nodes_per_leaf{};
    std::vector<std::uint32_t> faces;
};
struct CurtainMeshSettings {
    std::vector<CurtainMeshSetup> curtains;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w,house::magic("HCMS"),1) || !w(std::uint64_t(curtains.size())).ok) return false;
        for (const auto& c : curtains) w(c.curtain)(c.first)(c.capacity)(c.nodes_per_leaf)(c.faces);
        return w.ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        CurtainMeshSettings s;
        std::uint64_t count{};
        if (!house::open_settings(r,house::magic("HCMS"),1) || !r(count).ok || count > house::Reader::kMaxCount) return false;
        s.curtains.resize(std::size_t(count));
        for (auto& c : s.curtains) {
            r(c.curtain)(c.first)(c.capacity)(c.nodes_per_leaf)(c.faces);
            if (!r.ok || c.nodes_per_leaf < 4 || c.nodes_per_leaf > 256 || c.faces.size()%3 || c.faces.size()*2 != c.capacity) return false;
            for (const auto f : c.faces) if (f >= c.nodes_per_leaf*2) return false;
        }
        if (!r.ok) return false;
        *this = std::move(s);
        return true;
    }
};
ITool* make_curtain_mesh();
} // namespace studio::machines
