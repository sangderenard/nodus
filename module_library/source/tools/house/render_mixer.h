#pragma once
// The renderer's mixer. One graphics worker draws everything, and one of its jobs is in real time: the live picture. The others are
// cut into parts and fitted in where that leaves room. This table says how: of the jobs that wait, the one with the least
// `priority` goes first; one with less than the live picture's goes before it. A job is given `part_ms` at a time, and only once
// the live view has stood still for `still_s`. A level sets its own with `map_render_job "<job>" <priority> <part_ms> <still_s>`.
#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>

namespace studio::machines {

enum class RenderJob : unsigned char { live, player_camera, studio_photograph, rack_photograph };
inline constexpr std::array<std::string_view, 4> render_jobs{"live picture", "player camera", "studio photographs", "rack photographs"};

struct RenderShare {
    double priority{}, part_ms{}, still_s{};
    bool operator==(const RenderShare&) const = default;
};
using RenderMixer = std::array<RenderShare, render_jobs.size()>;
inline constexpr RenderMixer render_mixer{{{0., 0., 0.}, {1., 25., 0.}, {2., 25., 0.}, {3., 25., 5.}}};

inline bool valid(const RenderMixer& mixer) {
    return std::ranges::all_of(mixer, [](const RenderShare& job) {
        return std::isfinite(job.priority) && job.part_ms >= 0. && job.part_ms <= 1e4 && job.still_s >= 0. && std::isfinite(job.still_s);
    });
}

}  // namespace studio::machines
