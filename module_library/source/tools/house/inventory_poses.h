#pragma once
// The inventory's part poses ("inventory_poses"): the old resolved_poses' first extra. A part in a hand (a panel cover: off
// its seat) is not in the room, so its pose is hidden. The row reads the inventory's state copy and sends the set of hidden
// poses as PoseChange records (pose_change.h) on its pin: the Phong raster row's port 36.
// Pins: 0 state in (the inventory's state tensor: items, actors, width, held_by[items], installed[items], ...), 1 poses out.
// Settings (magic 'HIPS', version 1): each part's pose (negative: none) and whether it is a panel cover.
#include "row_settings.h"

#include <cstdint>
#include <vector>

struct ITool;

namespace studio::machines {
struct InventoryPart { std::int32_t pose{-1}; std::uint8_t panel_cover{}; };
struct InventoryPosesSettings {
    std::vector<InventoryPart> parts;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w,house::magic("HIPS"),1) || !w(std::uint64_t(parts.size())).ok) return false;
        for (const auto& p : parts) w(p.pose)(p.panel_cover);
        return w.ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        InventoryPosesSettings s;
        std::uint64_t count{};
        if (!house::open_settings(r,house::magic("HIPS"),1) || !r(count).ok || count > house::Reader::kMaxCount) return false;
        s.parts.resize(std::size_t(count));
        for (auto& p : s.parts) r(p.pose)(p.panel_cover);
        if (!r.ok) return false;
        *this = std::move(s);
        return true;
    }
};
ITool* make_inventory_poses();
} // namespace studio::machines
