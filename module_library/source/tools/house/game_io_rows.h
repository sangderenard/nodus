#pragma once
// The Antenna Driver's receiver and transmitter, the Joystick Reader and the Game I/O controller chip. Built in the machine target: none can
// see the shell, and none reads SDL. Each reads only its pins and its own table.
struct ITool;

namespace studio::machines {
inline constexpr char joystick_schema[]="nodus.table-class.v1\nclass JoystickReader\nfield select int64 1\n";
// The rows "sdl_input", "joystick_reader" and "game_controller" have no settings.
ITool* make_sdl_input();
// The transmitter carries one video wire through, newest frame first. The row "sdl_transmitter"; its setting is the
// wire's frame size in bytes.
ITool* make_sdl_transmitter();
ITool* make_joystick_reader();
ITool* make_game_controller();
}
