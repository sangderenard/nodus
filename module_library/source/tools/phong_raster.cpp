// phong_raster: the PHONG_GL draw as a catalogue row (house/phong_raster.h): its own offscreen OpenGL context, the Phong
// board's work tickets on the stack, frames on its video ports, and the HDR still. Settings: the Phong addresses, the
// package's geometry file and the still's default size.
#include "house/phong_raster.cpp"

HOUSE_ROW_PLUGIN(studio::machines::make_phong_raster())
