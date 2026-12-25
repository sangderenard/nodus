// The dyno desk's readout: a row in the dyno cell card's own table, after its chip. It draws the chip's `readings` field
// (engine_toy dyno_cell_chip.READOUT, in that order) and sends the picture on its wire. Machine code: compiled with
// STUDIO_MACHINE_ROW.
#pragma once

struct ITool;

namespace studio::machines {

// The readings, in dyno_cell_chip.READOUT's order.
enum class DynoReading : int {
    rpm, drum_rpm, torque_nm, absorbed_kw, rear_rpm, front_rpm, rear_torque_nm, front_torque_nm, rear_kw, front_kw,
    pull, peak_torque_nm, peak_torque_rpm, peak_kw, peak_kw_rpm, front_temperature_k, rear_temperature_k,
    hold_rpm, rear_brake_nm, front_brake_nm, throttle, throttle_rpm, gear, sync, running, count
};

// The row "dyno_readout", made with no arguments; no settings. Pin 0: screen out (a pixel frame, pixel_frame.h), sent when
// a reading changes and the wire has room.
ITool* make_dyno_readout();

} // namespace studio::machines
