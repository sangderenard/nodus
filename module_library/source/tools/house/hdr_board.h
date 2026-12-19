// The exposure rack's HDR boards: the Exposure Normalizer and its two monitors. Each row owns its state and reads
// only its pins and its own table; the shell talks to them on the rack canvas's ports. Machine code: compiled with
// STUDIO_MACHINE_ROW.
#pragma once

#include "tool_api.h"
#include "house/row_settings.h"

#include <array>
#include <cstdint>
#include <string>

struct ITool;

namespace studio::machines {

inline constexpr int hdr_monitor_width = 640, hdr_monitor_height = 360;

// What the camera measured for the next scene-linear image on the linear pin (peak < 0: the board measures it).
struct HdrExposure { double ev{}, peak{-1.}; };
// A hand on the board: manual toggles or sets (steps>0 on, <0 off, 0 toggles); trim adds steps quarter stops.
struct HdrControl { std::int32_t action{}; std::int32_t steps{}; enum : std::int32_t { manual, trim }; };
// The tone map's answer for the last image.
struct HdrResult { double peak{}, scale{}; };
// The board's settings and its still capture's progress (capture: 0 idle, 1 working, 2 done, -1 failed).
struct HdrState {
    double trim_ev{};
    std::int64_t manual{}, capture{};
    std::int32_t failed{};
    std::array<char,200> message{};
};
// A still's preview rendered for the board to normalize: a F32 [360,640,3] tensor and the camera's measure.
struct HdrStillPreview { std::uint64_t image{}; double peak{}, exposure{}; };
// The still's progress back to whoever asked: normalized (its peak and scale), then done (ok or not).
struct HdrStillEvent { std::int32_t kind{}; std::int32_t ok{}; double peak{}, scale{}; enum : std::int32_t { normalized, done }; };

// Normalizer pins: 0 linear in (tensor), 1 accumulator monitor out, 2 hdr monitor out (U8 tensors), 3 still order
// out, 4 still receipt in, 5 still order in (the request text as a U8 tensor), 6 exposure in, 7 controls in,
// 8 result out, 9 state out, 10 still preview in, 11 still events out.
// The row "hdr_normalizer", no settings.
ITool* make_hdr_normalizer();
// Monitor pins: 0 image in (U8 [360,640,3] tensor), 1 the same frame out, to the screen it lights.
// The row "hdr_monitor", no settings.
ITool* make_hdr_monitor();
// The still table's FIFO contacts: port 0 pushes an order tensor onto the table's stack, port 1 sends the stack's
// tensor out as the receipt.
// The row "still_contact"; its setting is the port (0 order, 1 receipt).
ITool* make_still_contact();
// Which contact a still_contact row is (magic 'HSTC', version 1): 0 order, 1 receipt. One definition: the row saves and
// reads through it, and the house build lays the row with it.
struct StillContactSettings {
    int port = 0;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HSTC"),1) && w(port).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        int p{};
        if (!house::open_settings(r,house::magic("HSTC"),1) || !r(p).ok || p < 0 || p > 1) return false;
        port = p;
        return true;
    }
};

} // namespace studio::machines
