#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace studio::machines {

// A point has equal minimum and maximum. A region must span one, two or three axes.
struct MapRegionBounds {
    std::array<double, 3> minimum{}, maximum{};

    int dimension() const {
        int rank = 0;
        for (std::size_t axis = 0; axis < minimum.size(); ++axis)
            rank += minimum[axis] != maximum[axis];
        return rank;
    }

    bool valid() const {
        for (std::size_t axis = 0; axis < minimum.size(); ++axis)
            if (!std::isfinite(minimum[axis]) || !std::isfinite(maximum[axis]) ||
                minimum[axis] > maximum[axis])
                return false;
        return true;
    }

    bool contains(const MapRegionBounds& shape) const {
        const int rank = dimension();
        if (rank == 1) {
            double radius = 0., squared = 0.;
            for (std::size_t axis = 0; axis < minimum.size(); ++axis) {
                const double half = .5 * (maximum[axis] - minimum[axis]);
                const double center = minimum[axis] + half;
                radius = std::max(radius, half);
                const double far = std::max(std::abs(shape.minimum[axis] - center),
                                            std::abs(shape.maximum[axis] - center));
                squared += far * far;
            }
            return squared <= radius * radius;
        }
        for (std::size_t axis = 0; axis < minimum.size(); ++axis) {
            if (rank == 2 && minimum[axis] == maximum[axis]) continue;
            if (minimum[axis] > shape.minimum[axis] || maximum[axis] < shape.maximum[axis]) return false;
        }
        return true;
    }

    bool encloses_region(const MapRegionBounds& shape) const {
        if (shape.dimension() == 2)
            for (std::size_t axis = 0; axis < minimum.size(); ++axis)
                if (shape.minimum[axis] == shape.maximum[axis] &&
                    (dimension() != 2 || minimum[axis] != maximum[axis])) return false;
        if (shape.dimension() == 1) {
            MapRegionBounds box = shape;
            double radius = 0.;
            for (std::size_t axis = 0; axis < minimum.size(); ++axis)
                radius = std::max(radius, .5 * (shape.maximum[axis] - shape.minimum[axis]));
            for (std::size_t axis = 0; axis < minimum.size(); ++axis) {
                const auto center = .5 * (shape.maximum[axis] + shape.minimum[axis]);
                box.minimum[axis] = center - radius;
                box.maximum[axis] = center + radius;
            }
            if (dimension() == 1) {
                double own_radius = 0., squared = 0.;
                for (std::size_t axis = 0; axis < minimum.size(); ++axis) {
                    own_radius = std::max(own_radius, .5 * (maximum[axis] - minimum[axis]));
                    const double delta = .5 * (maximum[axis] + minimum[axis] -
                                              shape.maximum[axis] - shape.minimum[axis]);
                    squared += delta * delta;
                }
                return std::sqrt(squared) + radius <= own_radius;
            }
            return contains(box);
        }
        return contains(shape);
    }

    bool strictly_contains(const MapRegionBounds& shape) const {
        return encloses_region(shape) && !shape.encloses_region(*this);
    }

    double coverage(const MapRegionBounds& shape) const {
        if (contains(shape)) return 1.;
        if (dimension() == 1) return 0.;
        double fraction = 1.;
        for (std::size_t axis = 0; axis < minimum.size(); ++axis) {
            if (dimension() == 2 && minimum[axis] == maximum[axis]) continue;
            const auto extent = shape.maximum[axis] - shape.minimum[axis];
            if (extent == 0.) {
                if (shape.minimum[axis] < minimum[axis] || shape.minimum[axis] > maximum[axis]) return 0.;
                continue;
            }
            const auto covered = std::min(maximum[axis], shape.maximum[axis]) -
                std::max(minimum[axis], shape.minimum[axis]);
            if (covered <= 0.) return 0.;
            fraction *= covered / extent;
        }
        return fraction;
    }
};

using MapRegions = std::vector<std::pair<std::string, MapRegionBounds>>;

inline std::vector<std::string> containing_map_regions(const MapRegions& regions, const MapRegionBounds& shape) {
    std::vector<std::string> result;
    for (const auto& [name, region] : regions)
        if (region.contains(shape)) result.push_back(name);
    return result;
}

// An innermost region owns the shape. Among equally specific regions the
// last authored definition wins, even if its name sorts before the others.
inline std::string map_region_parent(const MapRegions& regions, const MapRegionBounds& shape) {
    std::string parent;
    for (const auto& [name, candidate] : regions) {
        if (!candidate.contains(shape)) continue;
        if (std::any_of(regions.begin(), regions.end(), [&](const auto& other) {
                return other.second.contains(shape) && candidate.strictly_contains(other.second);
            }))
            continue;
        parent = name;
    }
    return parent;
}

inline std::string containing_region(const MapRegions& regions, const MapRegionBounds& shape) {
    std::vector<std::string> parents;
    parents.reserve(regions.size());
    for (const auto& [name, bounds] : regions) {
        MapRegions enclosing;
        for (const auto& candidate : regions)
            if (candidate.second.strictly_contains(bounds)) enclosing.push_back(candidate);
        parents.push_back(map_region_parent(enclosing, bounds));
    }

    // Resolve full containment across the whole tree before comparing partial
    // overlaps. Picking a sibling first can hide a tighter containing region
    // nested under the other sibling.
    std::string owner;
    std::size_t deepest = 0;
    for (std::size_t i = 0; i < regions.size(); ++i) {
        if (!regions[i].second.contains(shape)) continue;
        std::size_t depth = 1;
        for (auto parent = parents[i]; !parent.empty(); ++depth) {
            const auto found = std::find_if(regions.begin(), regions.end(),
                                            [&](const auto& region) { return region.first == parent; });
            parent = parents[std::distance(regions.begin(), found)];
        }
        if (depth >= deepest) {
            deepest = depth;
            owner = regions[i].first;
        }
    }
    for (;;) {
        double best = 0.;
        std::size_t matches = 0;
        std::string next;
        for (std::size_t i = 0; i < regions.size(); ++i) {
            if (parents[i] != owner) continue;
            const auto coverage = regions[i].second.coverage(shape);
            if (coverage == 0.) continue;
            ++matches;
            if (coverage >= best) {
                best = coverage;
                next = regions[i].first;
            }
        }
        if (best < 1. && matches < 2) return owner;
        owner = std::move(next);
    }
}

} // namespace studio::machines
