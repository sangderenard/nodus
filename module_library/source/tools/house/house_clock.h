#pragma once
// The House Clock: game time and every room's clock. Game time advances by the tick the clock is given; each room's
// clock is game time times the room's modifier (its rate knob, halved per room between it and the player when
// priority is on). It reads only its pins.
//  0 player place in (int64), 1 the room card's clock out, 2 room proximity out (an F64 tensor of distances),
//  3 structural timer's clock out, 4 breakage timer's clock out, 5 orders in (HouseClockOrder), 6 status out (an F64
//  tensor: game seconds, priority, player, reference (NaN: none), then each room's seconds, rate and distance),
//  7.. one pin per board timing card: the clock of the board's room (or game time).
#include "board_timing_card.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {
struct HouseClockConfig {
    std::vector<std::vector<std::size_t>> neighbors;   // the map's crossings, by place
    std::int64_t destination{-1}, desk_room{-1};        // the room card's room, the desk timers' room
    std::vector<std::int64_t> board_rooms;              // each board pin's room, -1: game time
    std::vector<std::string> board_names;               // each board pin's port: "clock <board>"
};
struct HouseClockOrder {
    enum Kind : std::uint32_t { rate, priority, advance, reference, release_reference, set_seconds };
    Kind kind{rate};
    std::int64_t room{-1};   // advance: -1 moves game time
    double value{};          // rate: a power of two to multiply by; advance and set_seconds: seconds; reference: seconds
};
inline constexpr int house_clock_board_pin = 7;
ITool* make_house_clock(const char* id, HouseClockConfig config);
} // namespace studio::machines

namespace studio::machines {
// The map's clock location: reads its own table's "at" (the player's place) and sends it on pin 0 when it changes.
ITool* make_clock_location(const char* id);
}
