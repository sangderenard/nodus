#pragma once
// The Blueprint's display ("blueprint_display"): the picture on the Blueprint's screen. The old shell's update_blueprint,
// as a row of the Blueprint's machine: channel 0 shows the map slide (the projection BMP); channel 1 shows the reference
// library's selected card (its header, title, identity, room, details, the faceplate's controls laid out and numbered, and its
// drawing). It draws a pixel frame (U8 [height, width, 4], RGBA, top row first) whenever the transmitter's status (the
// channel and the selected card) or the slide changes, and sends it on its picture pin: the Phong raster row's port 22.
// Pins: 0 status in (BlueprintStatus, the transmitter's status copy, pin 6), 1 slide in (the BMP file's bytes, a U8 tensor
// from a file_source row), 2 picture out (pixel frame).
// Settings (magic 'HBPD', version 1): the screen's size, the reference library's folder (its cards' drawing BMPs are read
// once, when the row first runs), the cards (blueprint-library/cards.txt) and the faceplate controls (the property file's
// face_control lines) the card pages lay out.
#include "row_settings.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {
struct BlueprintCard {
    std::string title, identity, room, drawing;
    std::vector<std::string> details;
};
// One faceplate control as the card page draws it: its owner (the card's identity), its label, its place on its panel
// (centre, half sizes, the panel's right and up axes), the panel's own centre and half size, and whether it is on the rear.
struct BlueprintControl {
    std::string owner, label;
    std::array<double,3> center{}, right{}, up{}, panel_center{};
    std::array<double,2> half{}, panel_half{};
    std::uint8_t rear{};
};
struct BlueprintDisplaySettings {
    std::int32_t width{3840}, height{2160};
    std::string folder;                       // the reference library's folder (blueprint-library): the cards' drawings
    std::vector<BlueprintCard> cards;
    std::vector<BlueprintControl> controls;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w,house::magic("HBPD"),1) || !w(width)(height)(folder)(std::uint64_t(cards.size())).ok) return false;
        for (const auto& c : cards) w(c.title)(c.identity)(c.room)(c.drawing)(c.details);
        w(std::uint64_t(controls.size()));
        for (const auto& c : controls) w(c.owner)(c.label)(c.center)(c.right)(c.up)(c.panel_center)(c.half)(c.panel_half)(c.rear);
        return w.ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        BlueprintDisplaySettings s;
        std::uint64_t cards{}, controls{};
        if (!house::open_settings(r,house::magic("HBPD"),1) || !r(s.width)(s.height)(s.folder)(cards).ok ||
            s.width < 1 || s.height < 1 || s.width > 8192 || s.height > 8192 || cards > house::Reader::kMaxCount) return false;
        s.cards.resize(std::size_t(cards));
        for (auto& c : s.cards) r(c.title)(c.identity)(c.room)(c.drawing)(c.details);
        if (!r(controls).ok || controls > house::Reader::kMaxCount) return false;
        s.controls.resize(std::size_t(controls));
        for (auto& c : s.controls) r(c.owner)(c.label)(c.center)(c.right)(c.up)(c.panel_center)(c.half)(c.panel_half)(c.rear);
        if (!r.ok) return false;
        *this = std::move(s);
        return true;
    }
};
ITool* make_blueprint_display();   // the row "blueprint_display": settings = BlueprintDisplaySettings
} // namespace studio::machines
