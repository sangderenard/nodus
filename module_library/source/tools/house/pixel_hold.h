#pragma once
// A screen's input: holds the newest pixel frame it was given and passes it on. Pins: 0 frame in, 1 frame out (each the
// 8-byte handle of a U8 [h,w,4] RGBA tensor, top row first, pixel_frame.h). The row owns the handle it takes in: a newer
// frame replaces and destroys the held one; the held frame leaves once, when the out wire takes it. A token that is not a
// pixel frame is destroyed. The Lab TV's receiver is one: its DVI in is the picture the raster draws on the TV.
// The row "pixel_hold", made with no arguments; its settings are only its magic ('HPXH', version 1).
struct ITool;
namespace studio::machines {
ITool* make_pixel_hold();
} // namespace studio::machines
