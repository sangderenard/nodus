#pragma once
// The photo rack's control units (engine_toy/photo_control.py). A unit's card holds the row "photo_settings": it reads the
// unit's knobs and switches from its own table's fields, where board_controls puts them, and gives them as the shutter's
// text, a line each:
//   photo_setting <name> <json value>
// A control at its start mark gives null, and the camera decides that value. The CAMERA unit's card also holds the row
// "photo_settings_route": it sends every unit's lines to the camera its selector names. A camera keeps what it was last sent.
#include "row_settings.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {
struct PhotoControl {
    std::string field, name;               // the table's field (float64), and the setting's name in the photo's contract
    double start{};
    std::array<double, 2> stops{};         // its end stops: a knob turned past one stays at it
    std::uint8_t whole{};                  // a whole number
    std::vector<std::string> positions;    // a switch's JSON values, by position; none for a dial
};
// Magic 'HPCU', version 2.
struct PhotoSettingsSettings {
    std::vector<PhotoControl> controls;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("HPCU"), 2) || !w(std::uint64_t(controls.size())).ok) return false;
        for (const auto& c : controls) w(c.field)(c.name)(c.start)(c.stops)(c.whole)(c.positions);
        return w.ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint64_t count{};
        if (!house::open_settings(r, house::magic("HPCU"), 2) || !r(count).ok || count > 256) return false;
        std::vector<PhotoControl> read(static_cast<std::size_t>(count));
        for (auto& c : read) r(c.field)(c.name)(c.start)(c.stops)(c.whole)(c.positions);
        if (!r.ok) return false;
        controls = std::move(read);
        return true;
    }
};
// Pin 0: the lines out (U8 tensor), when one changes.
ITool* make_photo_settings();

// Magic 'HPCR', version 1.
struct PhotoSettingsRouteSettings {
    std::string field;                     // the selector: a camera, from 0
    std::int32_t units{1}, cameras{1};     // 1 to 8 each
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HPCR"), 1) && w(field)(units)(cameras).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        PhotoSettingsRouteSettings s;
        if (!house::open_settings(r, house::magic("HPCR"), 1) || !r(s.field)(s.units)(s.cameras).ok ||
            s.units < 1 || s.units > 8 || s.cameras < 1 || s.cameras > 8) return false;
        *this = std::move(s);
        return true;
    }
};
// Pins: [0, units) lines_i in; [units, units + cameras) camera_k out (U8 tensors).
ITool* make_photo_settings_route();
}  // namespace studio::machines
