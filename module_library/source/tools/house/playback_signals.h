#pragma once
#include <array>
#include <cstdint>
#include <type_traits>
#include <limits>

namespace studio::machines {
// Presented playback frame. The presentation client supplies only the authenticated identity,
// actual displayed frame and direction. The scene position is resolved from the native VCR archive.
struct PlaybackPresented {
    std::uint64_t take_ticket{}, frame_ordinal{}; // zero-based ordinal in the recorded movie
    std::array<double,3> direction{};
    std::array<char,64> identity{};
};
inline constexpr std::uint64_t playback_panorama_frame=std::numeric_limits<std::uint64_t>::max();
struct ArchiveNodeReference {
    std::uint64_t take_ticket{}, frame_ordinal{playback_panorama_frame};
};
static_assert(sizeof(ArchiveNodeReference)==16);
static_assert(sizeof(PlaybackPresented)==104 && std::is_trivially_copyable_v<PlaybackPresented>);
// A reliable click on a presented frame. `frame.direction` is the actual world ray
// through the clicked pixel, which need not be the camera's central direction.
struct PlaybackTrigger {
    PlaybackPresented frame{};
    std::array<char,32> calibre{};
};
static_assert(sizeof(PlaybackTrigger)==136 && std::is_trivially_copyable_v<PlaybackTrigger>);
// One ordered input FIFO for the displayed frame and subsequent click events.
// The legacy individual presentation and shot wires remain available on saved houses.
struct PlaybackEvent {
    enum Kind : std::uint32_t { present, use, trigger };
    Kind kind{present};
    std::uint32_t reserved{};
    PlaybackPresented frame{};
    std::array<char,32> calibre{};
};
static_assert(sizeof(PlaybackEvent)==144 && std::is_trivially_copyable_v<PlaybackEvent>);
} // namespace studio::machines
