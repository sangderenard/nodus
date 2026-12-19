#pragma once
// The standard timing card standing alone as a gate (not in front of a board's chip). Each is two rows around the
// card's law in the gate's table: an `in` row that puts the clock on the table's fields (clock_seconds,
// opportunity_index, and for a clock reading sample_present = 1), then the CPU law row (cpu_fabric_dispatch, object
// mode) behind a flow_if on sample_present, then an `out` row that reads the law's run, due and give_back columns and
// puts the verdict on its pins. One reading is taken per turn; a second waits in the pin's FIFO for the next turn.
//  room card:   room_timing_in:  0 room clock in, 1 knob in (GateKnob); writes frequency_hz / gate_divisor.
//               room_timing_card: 0 turn out (Turn), 1 status out (GateStatus).
//  desk timer:  desk_timer_in:   0 room clock in; setting: the frequency (Hz) it starts at (magic 'DTMI').
//               desk_timer:      0 turn pulse out (one byte per granted turn), 1 status out (GateStatus).
//  render card: render_timing_in:  no pins; writes the wall clock's seconds and the tick as the reading.
//               render_timing_card: 0 frame request in, 1 frame request out (the newest, on a turn the gate runs).
//               A request is held, put to the gate the turn after it arrives (sample_present is set at the end of
//               the turn), and passed on at the end of the turn the gate grants.
#include "board_timing_card.h"
#include "row_settings.h"

#include <array>
#include <cstdint>

namespace studio::machines {
struct GateKnob { double frequency{};  /* >0: set the minimum gap's frequency */  double divisor_steps{}; };
struct GateStatus { double frequency{}, divisor{}; std::uint64_t grants{}, offers{}; };
struct Turn { double due{}, give_back{}, run{}; };
using FrameRequest = std::array<double,5>;   // the Phong board's request: width, height, redraw, sequence, feed

// The settings of the row "desk_timer_in": its saved bytes (magic 'DTMI' v1, the frequency in Hz it starts at).
struct DeskTimerInSettings {
    double frequency{};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, house::magic("DTMI"), 1) && w(frequency).ok;
    }
};

ITool* make_room_timing_in();       // row "room_timing_in": no settings
ITool* make_room_timing_card();     // row "room_timing_card": no settings
ITool* make_desk_timer_in();        // row "desk_timer_in": settings = the starting frequency
ITool* make_desk_timer();           // row "desk_timer": no settings
ITool* make_render_timing_in();     // row "render_timing_in": no settings
ITool* make_render_timing_card();   // row "render_timing_card": no settings
} // namespace studio::machines
