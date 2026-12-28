// A board's controls: the last gate row of a socketed board's table. A hand on the board's knobs and switches, and
// a supply on its inlets, arrive as orders on its wire; on the board's turn it writes them into its own table's
// fields before the chip runs. A pulse stays set for one turn of the board. Machine code: STUDIO_MACHINE_ROW.
#pragma once

#include "row_settings.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {

struct BoardControl {
    enum Op : std::int32_t { set, add, cycle, pulse, fill };
    std::array<char,32> field{};   // the board's field
    std::int32_t index{}, op{};    // the element (fill: every element)
    double value{}, lo{}, hi{};    // add clamps to [lo, hi]; cycle steps by value modulo hi
};

// What the house's control desk carries: which board, and the control.
struct BoardControlOrder {
    std::int32_t board{};
    BoardControl control;
};

// The row "board_controls", made with no arguments; no settings. Pin 0: controls in (BoardControl).
ITool* make_board_controls();
// The row "control_desk", made with no arguments; its setting is the number of boards (default 1), in the row's own
// format (magic 'HCDK', version 1) for whoever lays the row.
struct ControlFace {
    int board{};
    std::string field;
    std::array<double,3> center{}, right{}, up{}, normal{};
    std::array<double,2> half{};
    int native_output{-1};
    std::vector<std::uint8_t> native_packet;
    int actor_offset{-1}; // byte offset of the native actor slot in a raw control record
    int pose{};           // the moving part it is on (0: one that stays); its place above is the part's as built
    bool guest_allowed{};
};
// A typed control wire carries the machine's own existing port record.
// The value -1 denotes a tensor of F64 values on the wire.
struct ControlDeskSettings {
    int boards{1};
    std::vector<ControlFace> faces;
    std::vector<int> native_outputs;
    std::uint64_t local_actor{};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (faces.empty()) return house::open_settings(w, house::magic("HCDK"), 1) && w(boards).ok;
        const auto version=std::any_of(faces.begin(),faces.end(),[](const auto& f){return f.guest_allowed;})?6u:
                           std::any_of(faces.begin(),faces.end(),[](const auto& f){return f.pose>0;})?5u:
                           std::any_of(faces.begin(),faces.end(),[](const auto& f){return f.actor_offset>=0;})?4u:
                           native_outputs.empty()?2u:3u;
        if (!house::open_settings(w, house::magic("HCDK"), version) || !w(boards)(std::uint64_t(faces.size())).ok)
            return false;
        for (const auto& face : faces) {
            w(face.board)(face.field)(face.center)(face.right)(face.up)(face.normal)(face.half);
            if (version>=3) w(face.native_output)(face.native_packet);
            if (version>=4) w(face.actor_offset);
            if (version>=5) w(face.pose);
            if (version>=6) w(std::uint8_t(face.guest_allowed));
        }
        if (version>=3) w(native_outputs);
        if (version>=4) w(local_actor);
        return w.ok;
    }
};
// The house's control desk. Pin 0: orders in (BoardControlOrder); pins 1..boards: each board's controls out.
// A desk with placed face controls also accepts the walker's aimed use ray and passes a ray that hits no control
// to the inventory, so a press triggers either a control or a pickup. "moved parts" takes the walker's own pose
// orders (WalkEdit::pose), so a control on a part that is moved is pressed where it now is.
ITool* make_control_desk();

// A board's work gate: the chip runs only on a turn after a work request has arrived (any int32 on pin 0); each
// run's count leaves on pin 1 (uint64), so whoever asked knows the answer on the card's outputs is fresh.
// The row "work_gate", made with no arguments; no settings.
ITool* make_work_gate();

} // namespace studio::machines
