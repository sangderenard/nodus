#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace studio {

enum class TerrainReceiver : std::size_t { pond, irrigation, soil, count };

struct TerrainClock {
    double interval{.125}, step{.125}, elapsed{};

    constexpr double advance(double seconds) {
        elapsed+=seconds;
        if (elapsed<interval) return 0.;
        elapsed-=interval;
        return step;
    }
};

// Inline FIFO record. Each delivery describes the complete region, so an evicted
// delivery cannot lose an edit. Cells are ordered by x, then z, then y.
struct TerrainGeometry {
    static constexpr std::size_t max_cells=3072;
    std::uint64_t revision{}, site{};
    std::array<double,3> origin{};
    double spacing{};
    std::array<std::uint32_t,3> dimensions{};
    std::uint32_t flags{};
    std::array<std::uint64_t,max_cells/64> solid{}, sealed{};

    constexpr std::size_t cells() const {
        return std::size_t(dimensions[0])*dimensions[1]*dimensions[2];
    }
    static constexpr bool contains(const std::array<std::uint64_t,max_cells/64>& mask,std::size_t cell) {
        return (mask[cell/64]>>(cell%64))&1;
    }
    static constexpr void set(std::array<std::uint64_t,max_cells/64>& mask,std::size_t cell) {
        mask[cell/64]|=std::uint64_t{1}<<(cell%64);
    }
};
static_assert(sizeof(TerrainGeometry)==832);

} // namespace studio
