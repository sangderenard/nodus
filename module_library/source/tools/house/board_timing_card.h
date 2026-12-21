#pragma once
// A board's timing card: three rows ahead of the board's chip, in the board's table. Built in the machine target: they
// read only their pin (the board's room clock) and the table's own fields.
//   board_timing_clock  takes a clock reading off its pin (0, "room clock", ClockSample) into the table's fields
//                       clock_seconds and opportunity_index, and sets sample_present to 1 (else 0).
//                       A board with its own fitted crystal can instead derive its reference from the graph's tick
//                       seconds, the same game-time reference the House Clock receives.
//   (the card's law)    the CPU law row (cpu_fabric_dispatch, object mode) behind a flow_if on sample_present; its
//                       columns are clock_seconds, opportunity_index, ... run, elapsed (the law's own names), its
//                       state pairs carry the card's retained columns.
//   board_timing_card   a Break row: on a turn the law's run column grants, it writes elapsed (the clock's seconds
//                       since the board last ran) into the step field ("dt" on a socketed board, "period_s" on a panel
//                       card) and lets the chip run; any other turn skips the rest of the table. Settings: the step
//                       field name (magic 'BTCD').
// One reading is taken per turn; a second waits in the pin's FIFO for the next turn.
#include "row_settings.h"
#include "tool_api.h"

#include <cstdint>
#include <cstring>
#include <string>

struct ITool;

namespace studio::machines {
// A clock reading on the card's pin: the seconds of the board's room clock, and the turn it was offered on.
struct ClockSample { double seconds{}, opportunity{}; };
struct BoardTimingClockSettings {
    double crystal_hz{};  // zero: the board takes its reference from the external room clock pin
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (crystal_hz == 0.) return house::open_settings(w, house::magic("BTCK"), 1);
        return house::open_settings(w, house::magic("BTCK"), 2) && w(crystal_hz).ok;
    }
};

// A float64 field of the table's object holding at least `count` values, or null.
inline double* table_doubles(const ToolStackContext& context, const char* name, std::uint64_t count = 1) {
    if (!context.object || !context.object->field) return nullptr;
    std::uint64_t have{};
    const char* storage{};
    auto* data = context.object->field(context.object->host, name, &have, &storage);
    return data && storage && !std::strcmp(storage, "float64") && have >= count ? static_cast<double*>(data) : nullptr;
}

// The settings of the row "board_timing_card": its saved bytes (magic 'BTCD' v1, the step field's name).
struct BoardTimingCardSettings {
    std::string step_field = "dt";
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, house::magic("BTCD"), 1) && w(step_field).ok;
    }
};

ITool* make_board_timing_clock();   // row "board_timing_clock": no settings
ITool* make_board_timing_card();    // row "board_timing_card": settings = the step field's name
}
