#pragma once
// The Antenna Driver's receiver and transmitter, the Joystick Reader and the Game I/O controller chip. Built in the machine target: none can
// see the shell, and none reads SDL. Each reads only its pins and its own table.
#include "row_settings.h"

#include <cstdint>

struct ITool;

namespace studio::machines {
inline constexpr int joystick_selector_port = 3;
inline constexpr char joystick_schema[]="nodus.table-class.v1\nclass JoystickReader\nfield select int64 1\n";
// The rows "sdl_input" and "joystick_reader" have no settings.
ITool* make_sdl_input();
// The transmitter carries one video wire through, newest frame first, as pixels: the 8-byte handle of a U8 [h,w,4] RGBA
// tensor in, the same on the shell's display port out. The row "sdl_transmitter".
ITool* make_sdl_transmitter();
// The transmitter's settings in its own format (magic 'HSDX', version 1): the old frame size in bytes, kept in the record
// and ignored (a frame carries its own size).
struct SdlTransmitterSettings {
    std::uint32_t frame_bytes{1280u*720u*4u};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HSDX"),1) && w(frame_bytes).ok;
    }
};
ITool* make_joystick_reader();
// The controller chip's settings (magic 'HGCT', version 2): the map's occupant whose number keys these are. Version 1 had
// none: the first occupant.
struct GameControllerSettings {
    std::uint64_t player{};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HGCT"),2) && w(player).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t tag{}, version{};
        if(!r(tag)(version).ok || tag!=house::magic("HGCT") || version<1 || version>2)return false;
        player=0;
        return version==1 || r(player).ok;
    }
};
ITool* make_game_controller();
}
