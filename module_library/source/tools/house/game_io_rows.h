#pragma once
// The Antenna Driver's receiver and transmitter, the Joystick Reader and the Game I/O controller chip. Built in the machine target: none can
// see the shell, and none reads SDL. Each reads only its pins and its own table.
#include "row_settings.h"

#include <cstdint>

struct ITool;

namespace studio::machines {
inline constexpr char joystick_schema[]="nodus.table-class.v1\nclass JoystickReader\nfield select int64 1\n";
// The rows "sdl_input", "joystick_reader" and "game_controller" have no settings.
ITool* make_sdl_input();
// The transmitter carries one video wire through, newest frame first. The row "sdl_transmitter"; its setting is the
// wire's frame size in bytes.
ITool* make_sdl_transmitter();
// The transmitter's settings in its own format (magic 'HSDX', version 1): the wire's frame size in bytes.
struct SdlTransmitterSettings {
    std::uint32_t frame_bytes{1280u*720u*4u};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HSDX"),1) && w(frame_bytes).ok;
    }
};
ITool* make_joystick_reader();
ITool* make_game_controller();
}
