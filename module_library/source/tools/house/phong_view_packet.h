#pragma once
// The Player Camera's view signal as the Phong board receives it: one F64 packet of feed, eye, direction, field,
// aspect, exposure, detail, filtered, occluded instances, optics, the camera's render revision, the visibility mask,
// the light passes, and a closing sequence number. The view rack encodes it (studio_view_rack.cpp); the board and the
// render job read it by this layout.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <span>

namespace studio::machines {
inline constexpr int phong_bake_feed = 4;
inline constexpr std::size_t phong_view_header = 26;
inline constexpr std::size_t phong_view_feed = 0, phong_view_eye = 1, phong_view_direction = 4, phong_view_fov = 7,
                             phong_view_aspect = 8, phong_view_exposure = 9, phong_view_visible = 24,
                             phong_view_passes = 25;
inline constexpr double phong_emissive_importance = -5.;   // the tag closing an emissive importance packet

// A well-formed view packet: finite, a known feed, and exactly as long as its mask and passes say.
inline bool phong_view_valid(std::span<const double> p) {
    if (p.size() < phong_view_header+1 || !std::all_of(p.begin(),p.end(),[](double v) { return std::isfinite(v); }))
        return false;
    const auto feed = p[phong_view_feed], visible = p[phong_view_visible], passes = p[phong_view_passes];
    return (feed == -1. || feed == 0. || feed == 1. || feed == phong_bake_feed) && visible >= 0 && passes >= 0 &&
           p.size() == phong_view_header+std::size_t(visible)+std::size_t(passes)+1;
}
} // namespace studio::machines
