#pragma once
// A door between two levels, for a body of the map's register whose pilot stays where he is. Its seat's three cables to the walker
// come through this row: orders, receipts, and what the body observes. It joins them to the walker of the level the body is in.
//
// A crossing is asked for in seven numbers (float64): which side, 0 here and 1 there; where the body is to stand there, x y z (eye);
// where the one it leaves is to stand, out of the way, x y z. Nothing is taken from this side before the other has answered:
//   1 the far walker is ordered to put its body in place; the seat's orders wait on their cable
//   2 its receipt comes: from now on the seat walks there, and the body here is put out of the way
// A level that refuses says so in the receipt, and the body stays. A link that is down gives none, so it stays too, and a door that is asked for the near side again forgets the crossing.
// Receipts name their order; about a crossing the last of the one level may come among the first of the other.
// The side it is on is told (one float64) whenever it changes.
// The row does not decide: the law on the door's board does (engine_toy portal_door.py).
#include <cstdint>

struct ITool;

namespace studio::machines {
inline constexpr std::int32_t seat_door_orders=0, seat_door_orders_out=1, seat_door_receipts_in=3, seat_door_observation_in=5,
    seat_door_receipts=7, seat_door_observation=8, seat_door_crossing=9, seat_door_side=10;   // the outs and ins of a side: +0 here, +1 there
// The row "seat_door", made with no arguments and without settings. Its side is saved with the canvas.
ITool* make_seat_door();
}
