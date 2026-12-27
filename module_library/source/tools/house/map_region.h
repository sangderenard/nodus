#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <string>
#include <vector>

namespace studio::machines {

// A point has equal minimum and maximum. A region must span one, two or three axes.
struct MapRegionBounds {
    std::array<double, 3> minimum{}, maximum{};

    bool valid() const {
        for (std::size_t axis = 0; axis < minimum.size(); ++axis)
            if (!std::isfinite(minimum[axis]) || !std::isfinite(maximum[axis]) ||
                minimum[axis] > maximum[axis])
                return false;
        return true;
    }

    bool contains(const MapRegionBounds& shape) const {
        for (std::size_t axis = 0; axis < minimum.size(); ++axis)
            if (minimum[axis] > shape.minimum[axis] || maximum[axis] < shape.maximum[axis]) return false;
        return true;
    }

    bool strictly_contains(const MapRegionBounds& shape) const {
        return contains(shape) && !shape.contains(*this);
    }
};

using MapRegions = std::map<std::string, MapRegionBounds>;

inline std::vector<std::string> containing_map_regions(const MapRegions& regions, const MapRegionBounds& shape) {
    std::vector<std::string> result;
    for (const auto& [name, region] : regions)
        if (region.contains(shape)) result.push_back(name);
    return result;
}

// A canvas has one owner. Overlapping peers can both contain a shape
// without either being its unique owner.
inline std::string map_region_parent(const MapRegions& regions, const MapRegionBounds& shape) {
    const auto containing = containing_map_regions(regions, shape);
    std::string parent;
    for (const auto& name : containing) {
        const auto& candidate = regions.at(name);
        if (std::any_of(containing.begin(), containing.end(), [&](const auto& other) {
                return candidate.strictly_contains(regions.at(other));
            }))
            continue;
        if (!parent.empty()) return {};
        parent = name;
    }
    return parent;
}

} // namespace studio::machines
