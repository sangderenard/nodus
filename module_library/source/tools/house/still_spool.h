#pragma once
// The Phong renderer's still spool (owner, 2026-12-19: "spool right to the phong machine and make it provide results
// through the rj45 service as well"). The Phong renderer's RJ45 serves PUT /stills/spool (a still order) and GET
// /stills/result (the still). Its network board is a table of the Phong renderer machine:
//   still_spool -> frame_bmp -> tensor_clone -> nodus.file.write -> still_result
// still_spool takes its requesters' orders, one at a time, asks the Video Mixer for that feed's newest frame (the mixer's
// still_order and still pins) and puts the frame on the stack; frame_bmp makes it a BMP file's bytes; tensor_clone copies
// it; the file write row saves the copy into the house's stills folder (Nodus's own file handling); still_result sends the
// still itself back to the requester over its RJ45 cable. Which requester and serial a still belongs to goes from
// still_spool to still_result on a cable of the table's own (pending), in order.
#include "row_settings.h"

#include <cstdint>

struct ITool;

namespace studio::machines {
// A still order: the requester's serial, and the mixer feed (0 the Resident's camera, 1 studio, 2 map, 3 slime).
struct StillOrder { std::uint64_t serial{}; std::int64_t feed{}; };
// still_spool -> still_result, one per order taken, in order; none is set when the feed held no frame.
struct StillPending { std::int64_t requester{}; std::uint64_t serial{}; std::int64_t feed{}; std::int64_t none{}; };
// The result header, ahead of the still on the requester's cable: the order's serial and feed, and whether a still follows.
struct StillResult { std::uint64_t serial{}; std::int64_t feed{}; std::int64_t ok{}; };

// The settings of still_spool and still_result (magic 'HSSP', version 1): how many requesters (1 to 8).
struct StillSpoolSettings {
    std::int64_t requesters{1};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HSSP"),1) && w(requesters).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        StillSpoolSettings s;
        if (!house::open_settings(r,house::magic("HSSP"),1) || !r(s.requesters).ok || s.requesters < 1 || s.requesters > 8)
            return false;
        *this = s;
        return true;
    }
};
// still_spool pins: [0, n) spool_i in (StillOrder); n mixer_order out (int64); n+1 mixer_still in (frame handle, 0 none);
// n+2 pending out (StillPending).
ITool* make_still_spool();
// still_result pins: 0 pending in (StillPending); then per requester i: result_i out (StillResult) and still_i out (the
// still's BMP bytes, a U8 tensor handle, sent only when ok).
ITool* make_still_result();
// The row "frame_bmp": the pixel frame (U8 [h,w,4], RGBA, top row first) on top of the stack becomes a 32-bit BMP
// file's bytes (U8 [n]); it owns the frame and destroys it. Anything else on top is left alone.
ITool* make_frame_bmp();
} // namespace studio::machines
