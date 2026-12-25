#pragma once
// A place of the map to be pictured, as path_places names it and panorama_places takes it. A tensor of bytes holds the
// whole set, the most walked first; it replaces the set before it.
#include <array>
#include <cstdint>

namespace studio {
struct MapPlace {
    std::uint64_t ticket{};           // of the map, the room and the spot: the same place of the same map has it again
    std::int32_t room{-1},reserved{};
    std::array<double,3> eye{};
};
static_assert(sizeof(MapPlace)==40);
// Set in the ticket of every place the map chose for itself, never in one from a list.
inline constexpr std::uint64_t map_place_mark=1ull<<62;
}
