#pragma once
// The inventory's part poses ("inventory_poses"): the old resolved_poses' first extra. A part in a hand (a panel cover: off
// its seat) is not in the room, so its pose is hidden. The row reads the inventory's state copy and sends the set of hidden
// poses as PoseChange records (pose_change.h) on its pin: the Phong raster row's port 36.
// Pins: 0 state in (the inventory's state tensor: items, actors, width, held_by[items], installed[items], ...), 1 raster poses out, 2 camera poses out.
// Settings (magic 'HIPS', v3): the authored base, mount variant and parent poses, plus bench origins.
#include "row_settings.h"

#include <array>
#include <cstdint>
#include <vector>

struct ITool;

namespace studio::machines {
struct InventoryPart {
    std::int32_t pose{-1};
    std::uint8_t panel_cover{}, output_item{};
    std::int32_t variant_pose{-1};
    std::int64_t variant_profile{-1}, variant_seat{-1}, parent{-1};
    std::uint8_t has_rest_origin{};
    std::array<double,3> rest_origin{};
};
struct InventoryPosesSettings {
    std::vector<InventoryPart> parts;
    std::uint8_t has_workbench{};
    std::array<double,3> workbench{};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w,house::magic("HIPS"),3) || !w(std::uint64_t(parts.size())).ok) return false;
        for (const auto& p : parts)
            w(p.pose)(p.panel_cover)(p.output_item)(p.variant_pose)(p.variant_profile)(p.variant_seat)(p.parent)
             (p.has_rest_origin)(p.rest_origin);
        w(has_workbench)(workbench);
        return w.ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        InventoryPosesSettings s;
        std::uint64_t count{};
        std::uint32_t magic{}, version{};
        if (!r(magic)(version)(count).ok || magic != house::magic("HIPS") || (version < 1 || version > 3) ||
            count > house::Reader::kMaxCount) return false;
        s.parts.resize(std::size_t(count));
        for (auto& p : s.parts) {
            r(p.pose)(p.panel_cover);
            if (version >= 2) r(p.output_item);
            if (version >= 3) r(p.variant_pose)(p.variant_profile)(p.variant_seat)(p.parent)(p.has_rest_origin)(p.rest_origin);
        }
        if (version >= 3) r(s.has_workbench)(s.workbench);
        if (!r.ok) return false;
        *this = std::move(s);
        return true;
    }
};
ITool* make_inventory_poses();
} // namespace studio::machines
