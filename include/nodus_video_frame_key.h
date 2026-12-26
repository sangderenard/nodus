#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace nodus::video_profile {
// The packed frame transports these pixels unchanged. Sample across the whole
// image without reading a second copy or adding fields to the tensor protocol.
// Readers must reject ambiguous matches when a picture repeats.
inline std::uint64_t frame_key(std::span<const std::uint8_t> rgba, int width, int height) {
    if (rgba.empty()) return 0;
    std::uint64_t key = (std::uint64_t(width) << 32) | std::uint32_t(height);
    constexpr std::size_t samples = 256;
    for (std::size_t i = 0; i < samples; ++i) {
        const auto at = (rgba.size() / samples) * i + ((rgba.size() % samples) * i) / samples;
        key = (key ^ rgba[at]) * 1099511628211ull;
    }
    return key ? key : 1;
}
}
