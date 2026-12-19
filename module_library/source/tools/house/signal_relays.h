#pragma once
// The Game I/O boards that carry a signal from one wire to another, and the terrain geometry fibers' boards. They
// hold no shell state: what they decide, they decide from their own pins and their build.
#include <cstddef>
#include <cstdint>

struct ITool;

namespace studio::machines {
struct SignalRelay {
    enum Kind : std::uint32_t {
        pass,       // the signal as it came
        dispatch,   // Game events: a popup offer (signal kind `popup_kind`) answered with the first offered panel
        ai_route,   // the AI's walk command, marked for the Resident unless the receivers are swapped (pin 2)
    };
    Kind kind{pass};
    std::uint32_t in_bytes{}, out_bytes{};
    std::uint32_t header_bytes{8};          // a Game I/O packet's header; its first byte is the signal's kind
    std::uint8_t popup_kind{3};
    std::uint32_t popup_none{};             // dispatch: the first panel that is not a panel
    bool resident_capable{};                // ai_route: the Resident has receivers to take the command
};
// The row "signal_relay", made with no arguments; its setting is the SignalRelay config (default: pass, no bytes).
// Pins: 0 in, 1 out; ai_route also 2 swapped (one byte, latest).
ITool* make_signal_relay();
// The terrain geometry fibers. A sender (receiver == false) fans the newest region out on pins 1-3; a receiver takes
// the newest on pin 0, sends it to the machine it serves on pin 1 (when `forward`) and reports it on pin 2.
// A region's revision is its first eight bytes.
// The row "terrain_relay", made with no arguments; its settings are bytes, receiver and forward (default 8, sender, false).
ITool* make_terrain_relay();
} // namespace studio::machines
