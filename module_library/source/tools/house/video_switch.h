#pragma once
// The video matrix switch: routes its input feeds to its outputs by its selectors. It reads only its pins.
// A frame on every feed and output wire is pixels: one 8-byte token, the handle of a U8 [h,w,4] RGBA tensor, top row
// first (pixel_frame.h). The switch owns each handle it takes in, keeps the newest of each feed, and sends every
// output a copy of its source's frame when that frame is new or the route changed. An output set off sends nothing.
//  [0, sources) feeds in; [sources, sources+sinks) outputs; [sources+sinks, sources+2*sinks) selector steps in (int64);
//  then: TV DVI seated in (u8), cable orders in (VideoCableOrder), status out (VideoSwitchStatus),
//  still order in (int64: a feed), still out (a copy of that feed's newest frame, or 0 when it holds none: one answer per
//  order, in order, waking a sleeping camera first), Resident camera out (a copy of each new frame of feed 0 for HAL),
//  Phong routing out (U8 tensor, changed feed demand).
#include "slime_frame.h"
#include "house/row_settings.h"

#include <array>
#include <cstdint>

struct ITool;

namespace studio::machines {
inline constexpr int video_slime_feed = 3, video_tv_sink = 2;
struct VideoSwitchConfig {
    int sources{2}, sinks{2};
    bool dt_relay{};                    // the DT rack's relay: every frame leaves on the slime feed
    std::array<std::int64_t,3> selection{};
    bool tv_wireless{};  // the Lab TV takes the radio mast's programme
    // The settings of the "video_switch" row (magic 'HVSW', version 1): its feeds, outputs, relay and selection. One
    // definition: the row saves and reads through it, and the house build lays the row with it.
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HVSW"), 2) && w(sources)(sinks)(dt_relay)(selection)(tv_wireless).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        VideoSwitchConfig c;
        std::uint32_t tag{},version{};
        if (!r(tag)(version).ok || tag!=house::magic("HVSW") || (version!=1 && version!=2) ||
            !r(c.sources)(c.sinks)(c.dt_relay)(c.selection).ok ||
            c.sources < 1 || c.sources > 4 || c.sinks < 1 || c.sinks > 3)
            return false;
        if (version>=2 && !r(c.tv_wireless).ok) return false;
        *this = c;
        return true;
    }
};
struct VideoCableOrder {
    enum Kind : std::uint32_t { clear, cutoff };
    Kind kind{clear};
    std::int32_t feed{};
    std::uint64_t sequence{};           // unused: a pixel frame has no sequence; either kind empties the feed's held frame
};
struct VideoSwitchStatus {
    std::array<std::int64_t,3> selection{};
    std::array<std::uint64_t,4> inputs{};      // each feed's held frame (its arrival number; 0 none)
    std::array<std::uint64_t,3> delivered{};   // each output's last frame
};
// The row "video_switch", made with no arguments: its config is its saved setting (row_settings.h).
ITool* make_video_switch();
} // namespace studio::machines
