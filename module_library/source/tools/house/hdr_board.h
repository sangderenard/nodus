// The exposure rack's HDR boards: the Exposure Normalizer and its two monitors. Each row owns its state and reads
// only its pins and its own table; the shell talks to them on the rack canvas's ports. Machine code: compiled with
// STUDIO_MACHINE_ROW.
#pragma once

#include "tool_api.h"
#include "house/row_settings.h"

#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>

struct ITool;

namespace studio::machines {

inline constexpr int hdr_monitor_width = 640, hdr_monitor_height = 360;

namespace hdr_display {
inline double scale(double exposure,double trim,double peak,bool manual) {
    return std::exp2(exposure+trim)/(manual ? 1. : std::max(1.,peak));
}
inline std::uint8_t encode(double linear) {
    const double srgb = linear < .0031308 ? linear*12.92 : 1.055*std::pow(linear,1./2.4)-.055;
    return static_cast<std::uint8_t>(std::lround(255*std::clamp(srgb,0.,1.)));
}
inline std::uint8_t sample(float value,double scale) {
    const double x = std::max(0.,value*scale);
    return encode(std::clamp((x*(2.51*x+.03))/(x*(2.43*x+.59)+.14),0.,1.));
}
}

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

// The HDR still capture's path (the still table, between its two contacts). One definition for the row that reads the
// receipt, the house build that lays the table, and the host that declares the exec row.
//  order contact -> still render row -> still save exec row -> receipt contact
// The render is drawing: a still job of the Phong raster row (the catalogue row that owns the OpenGL context and serves
// the PHONG_GL jobs), so it is a row of the graph, not a shell call. Saving the image to the user's disk is the one true
// system call: the exec row below, declared by the host in NODUS_EXEC_ROWS (include/exec_row.h) and bridged by the shell.
// The save row takes the rendered image's file bytes on its input and its program writes them to a new file in the host's
// still folder; its output is the receipt, which ends with still_success_text only when the file was written.
inline constexpr std::string_view still_success_text = "NODUS_STUDIO_STILL_COMPLETE";
inline constexpr const char* still_render_row = "phong_raster";      // the catalogue row id of the Phong raster row
inline constexpr const char* still_save_row = "exec.studio.still_save";
// The declaration block for the save row, in the NODUS_EXEC_ROWS form: the program (tools/still_save) and the folder the
// host keeps stills in. The program reads its input to the end, writes <folder>/studio-hdr-<stamp>.bmp and prints
// still_success_text.
inline std::string still_save_declaration(const std::string& program, const std::string& folder) {
    return std::string("row ") + still_save_row + "\n  name Studio still save\n  program " + program + "\n  argument " + folder +
           "\n  directory " + folder + "\n  most 1\n";
}

} // namespace studio::machines
