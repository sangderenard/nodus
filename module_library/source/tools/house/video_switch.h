#pragma once
// The video matrix switch: routes its input feeds to its outputs by its selectors. It reads only its pins.
//  [0, sources) feeds in; [sources, sources+sinks) outputs; [sources+sinks, sources+2*sinks) selector steps in (int64);
//  then: TV DVI seated in (u8), cable orders in (VideoCableOrder), status out (VideoSwitchStatus).
#include "slime_frame.h"

#include <array>
#include <cstdint>

struct ITool;

namespace studio::machines {
inline constexpr int video_slime_feed = 3, video_tv_sink = 2;
struct VideoSwitchConfig {
    int sources{2}, sinks{2};
    bool dt_relay{};                    // the DT rack's relay: every frame leaves on the slime feed
    std::array<std::int64_t,3> selection{};
};
struct VideoCableOrder {
    enum Kind : std::uint32_t { clear, cutoff };
    Kind kind{clear};
    std::int32_t feed{};
    std::uint64_t sequence{};           // cutoff: frames at or before it on that feed are old (a reseated cable)
};
struct VideoSwitchStatus {
    std::array<std::int64_t,3> selection{};
    std::array<std::uint64_t,4> inputs{};      // each feed's held frame
    std::array<std::uint64_t,3> delivered{};   // each output's last frame
};
// The row "video_switch", made with no arguments: its config is its saved setting (row_settings.h).
ITool* make_video_switch();
} // namespace studio::machines
