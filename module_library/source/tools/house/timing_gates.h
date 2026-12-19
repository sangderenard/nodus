#pragma once
// The standard timing card standing alone as a gate (not in front of a board's chip). Each reads only its pins and
// runs its compiled card law on its own fields.
//  room card:   0 room clock in, 1 turn out (RoomTurn), 2 knob in (GateKnob), 3 status out (GateStatus).
//  desk timer:  0 room clock in, 1 turn pulse out (one byte per granted turn), 2 status out (GateStatus).
//  render card: 0 frame request in, 1 frame request out (the newest, on a turn the wall clock grants).
#include "board_timing_card.h"

#include <array>
#include <cstdint>

namespace studio::machines {
struct GateKnob { double frequency{};  /* >0: set the minimum gap's frequency */  double divisor_steps{}; };
struct GateStatus { double frequency{}, divisor{}; std::uint64_t grants{}, offers{}; };
using FrameRequest = std::array<double,5>;   // the Phong board's request: width, height, redraw, sequence, feed

ITool* make_room_timing_card(const char* id, TimingCardLayout layout);
ITool* make_desk_timer(const char* id, TimingCardLayout layout, double frequency);
ITool* make_render_timing_card(const char* id, TimingCardLayout layout);
} // namespace studio::machines
