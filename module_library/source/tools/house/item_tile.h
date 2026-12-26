#pragma once
// An item's picture over a tile of one colour, as large as fits it: the hotbar's and the carried page's.
#include "hotbar.h"
#include "pixel_canvas.h"

#include <algorithm>
#include <string>

namespace studio::machines {
inline void item_picture(PixelCanvas& c, const HotbarSettings& s, std::int64_t look, float x, float y, float w, float tall, PixelColor under) {
    if (look < 1) return;
    if (std::uint64_t(look) > s.names.size() || s.picture[std::size_t(look - 1)] < 0) {
        c.text(x + (w - PixelCanvas::text_width("Part")) / 2, y + tall / 2, "Part", 1, {214, 226, 224, 255});
        return;
    }
    const auto* from = &s.rgba[std::size_t(s.picture[std::size_t(look - 1)]) * s.picture_bytes()];
    const float fit = std::min(w / float(s.width), tall / float(s.height));
    PixelCanvas p(int(float(s.width) * fit), int(float(s.height) * fit));
    p.picture(from, int(s.width), int(s.height), 0, 0, float(p.width), float(p.height));
    const int px = int(x + (w - float(p.width)) / 2), py = int(y + (tall - float(p.height)) / 2);
    for (int j = 0; j < p.height; ++j)
        for (int i = 0; i < p.width; ++i) {
            const auto* v = &p.rgba[(std::size_t(j) * std::size_t(p.width) + std::size_t(i)) * 4];
            const auto mix = [&](int n, std::uint8_t b) { return std::uint8_t((v[n] * v[3] + b * (255 - v[3])) / 255); };
            if (v[3]) c.plot(px + i, py + j, {mix(0, under.r), mix(1, under.g), mix(2, under.b), 255});
        }
}
}  // namespace studio::machines
