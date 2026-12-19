#pragma once
// The DT rack's stateless slime rows. Each reads only its pins.
//  geometry: 0 core state in, 1 geometry out.
//  scene:    0 geometry in, 1 frame out (a U8 tensor of the geometry, to the Phong board's slime input, when its
//            revision is new), 2 geometry out (the newest, for whoever watches).
//  dvi:      0 rendered frame in, 1 DVI out, 2 VCR out (the newest frame on each jack).
//  video:    0 rendered frame in, 1 DT mixer out.
// The frames on dvi and video are pixels: the 8-byte handle of a U8 [h,w,4] RGBA tensor (pixel_frame.h). Each row owns the
// handle it takes in and either publishes it on or destroys it; dvi sends one jack a copy.
#include "slime_frame.h"
#include "tool_api.h"

// The rows "slime_geometry", "slime_scene", "slime_dvi", "slime_video", each made with no arguments; none has settings.
namespace studio::machines {
ITool* make_slime_geometry();
ITool* make_slime_scene();
ITool* make_slime_dvi();
ITool* make_slime_video();
} // namespace studio::machines
