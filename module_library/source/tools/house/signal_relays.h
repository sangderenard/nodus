#pragma once
// The Game I/O boards that carry a signal from one wire to another, and the terrain geometry fibers' boards. They
// hold no shell state: what they decide, they decide from their own pins and their build.
#include "row_settings.h"

#include <cstddef>
#include <cstdint>

struct ITool;

namespace studio::machines {
struct SignalRelay {
    enum Kind : std::uint32_t {
        pass,       // the signal as it came
        dispatch,   // Game events: a popup offer (signal kind `popup_kind`) answered with the first offered panel
        ai_route,   // the AI's walk command, marked for the Resident unless the receivers are swapped (pin 2)
        player_seat,  // the player's commands as the walker applied them, while the receivers are swapped, as WalkOrders for a seat of
                      // the map's register: whoever holds the controls also walks that seat's body
    };
    Kind kind{pass};
    std::uint32_t in_bytes{}, out_bytes{};
    std::uint32_t header_bytes{8};          // a Game I/O packet's header; its first byte is the signal's kind
    std::uint8_t popup_kind{3};
    std::uint32_t popup_none{};             // dispatch: the first panel that is not a panel
    bool resident_capable{};                // ai_route: the Resident has receivers to take the command
    // The row's settings as it saves them (magic 'HSRL', version 1): the one definition, used by the row and by the house build.
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HSRL"), 1) &&
               w(kind)(in_bytes)(out_bytes)(header_bytes)(popup_kind)(popup_none)(resident_capable).ok;
    }
};
// The row "signal_relay", made with no arguments; its setting is the SignalRelay config (default: pass, no bytes).
// Pins: 0 in, 1 out; ai_route and player_seat also 2 swapped (one byte, latest);
// player_seat also 3, the seat's receipts, and 4 its reins (six float64: what it has to walk with 0-1, how taut the lead it hangs
// on is 0-1 and which way x z, and where it faces x z).
// player_seat reads two fields of its table where it has them: `lead`, the eye of who holds the controls (five numbers, the last two
// its yaw and pitch), and `observation`, the seat's own (the eye, yaw, pitch, eye level, look). Whenever the first rests, the seat's
// body is turned to face the same way.
ITool* make_signal_relay();
// The terrain geometry fibers. A sender (receiver == false) fans the newest region out on pins 1-3; a receiver takes
// the newest on pin 0, sends it to the machine it serves on pin 1 (when `forward`) and reports it on pin 2.
// A region's revision is its first eight bytes.
// The row "terrain_relay", made with no arguments; its settings are bytes, receiver and forward (default 8, sender, false).
struct TerrainRelaySettings {
    std::uint32_t bytes{8};
    bool receiver{}, forward{};
    // The row's settings as it saves them (magic 'HTRL'): the one definition, used by the row and by the house build.
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HTRL"), 1) && w(bytes)(receiver)(forward).ok;
    }
};
ITool* make_terrain_relay();
} // namespace studio::machines
