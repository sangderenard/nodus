#pragma once
// The slime's signals as they travel the DT rack: the core's state, the geometry the Phong board draws, and a video
// frame on a monitor wire. Plain data, shared by the shell and the machines.
#include "slime_particles.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <numbers>

namespace studio::machines {
using SlimeMat = std::array<float,16>;   // OpenGL column order, the scene's Mat

struct SlimeCloud {
    struct Point { float x{}, y{}, drop{}; };
    unsigned count{};
    std::array<Point,SLIME_PARTICLE_COUNT> points;
};

struct SlimeGeometry {
    static constexpr std::size_t body_rings = 40, cap_rings = 6, drops = 24;
    static constexpr std::size_t tube_rings = body_rings + 2*cap_rings;
    static constexpr int width = 640, height = 360;
    static constexpr double cap_angle(std::size_t from_pole) {
        return (cap_rings-from_pole)*std::numbers::pi/(2.*cap_rings);
    }
    std::uint64_t revision{};   // first: the Phong board reads a frame's revision from its first word
    std::array<SlimeMat,1+tube_rings+drops> poses{};
    SlimeCloud cloud;
};
static_assert(offsetof(SlimeGeometry,revision) == 0);

struct SlimeParticle { double x{}, y{}, vx{}, vy{}, radius{}; };
struct SlimeState {
    SlimeParticle strand;
    double rest_length{};
    std::array<SlimeParticle,SlimeGeometry::drops> drops;
    std::uint64_t revision{};
    SlimeCloud cloud;
};

// A frame on a video wire (the shell's VideoFrame).
struct VideoSignal { std::uint64_t sequence{}; std::uint32_t texture{}, width{}, height{}, feed{}; };

// The geometry the Slime Geometry board builds from a core state.
void slime_model(const SlimeState& sample, SlimeGeometry& result);
} // namespace studio::machines
