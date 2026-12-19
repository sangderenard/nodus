#pragma once
// The mark consumer: draws each new unit's marking as a decal picture, in its fabricator's method (engine_toy/manufacture.py
// MARKING), from the mark its fabricator's output row puts out (FabricatorMark). One duty: mark in, decal picture out.
//  pin 0 marks in (FabricatorMark), 1 decal descriptions out (DecalHeader), 2 decal pictures out (a pixel frame token, U8
//  [height, width, 4], RGBA top row first, transparent where nothing is marked; one per description, in the same order).
// The method is the machine's industry's: "fiber-laser-etch" the house logo and the unit code etched on metal; "silkscreen-legend"
// white legend and outline on a board; "top-marking" a chip's lines; "embossed-lettering" raised lettering of a printed part
// (a highlight and a shadow either side of the letters); "jacket-legend-and-sleeves" a cable's jacket legend and the two
// sleeves at its ends; "branded-mark" a wood brand burnt into the grain; "stamped-engine-number" the engine number struck
// into the casting; "rating-plate-qr" an assembled machine's plate: the unit's fields and a QR Code of its code;
// "vendor-label" a purchase's vendor label. A fabricator that does not mark (the brake keeps its stroke record instead)
// puts out no mark. The text is stb_easy_font's strokes (house/pixel_canvas.h), at the setting `scale`.
// The picture is not placed on the part here: the description carries the object it belongs to, and whoever draws the part
// applies the picture to it. The row "mark_decal", made with no arguments; settings (magic 'MDEC', version 1): MarkDecalSettings.
#include "fabricator_output.h"

#include <cstdint>

struct ITool;

namespace studio::machines {
struct DecalHeader {
    std::int64_t ticket{};
    std::uint64_t serial{};
    double made{};
    char strategy[32]{};
    char code[112]{};
    char object[128]{};
    std::int32_t width{}, height{};
};
struct MarkDecalSettings {
    std::int32_t scale{2};          // pixels to a stroke unit of the lettering (1 to 8)
    std::int32_t width{320};        // the decal's width in pixels (64 to 2048)
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, house::magic("MDEC"), 1) && w(scale)(width).ok;
    }
};
ITool* make_mark_decal();
} // namespace studio::machines
