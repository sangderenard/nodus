#pragma once
// The pond's fountain: its valve sequencer, the city branch to the jet, the float switch and its fill valve, and the
// pond's water level. Built in the machine target: it reads only its pins and writes only its wires.
//
// The simulation is the one the shell used to step, unchanged; only where its inputs come from and where its
// results go changed:
//   - its time is the pond room's clock, on a wire from the house clock, stepped an eighth of a second at a time;
//   - its four stages (valve aperture, pipe flow, level, float) are its compiled laws, each its own CPU law row in the
//     same table, on the table object's fields (PondLaw), or the card fitted in the stage's slot, asked on cables: the
//     stage's inputs out, the card's answer back, used on the next step (a card answers what it was last asked).
//     A step finishes inside ONE tick: the row sits at the top of a table flow_loop whose body is
//       pond_fountain | flow_break (pond_step_done) | flow_if pond_aperture_ask | aperture law | flow_end |
//       flow_if pond_flow_ask | flow law | flow_end | flow_if pond_float_ask | float law | flow_end |
//       flow_if pond_level_ask | level law | flow_end
//     Each pass the row reads the answer of the law that ran after it in the previous pass (lowering that stage's
//     ask flag), then writes the next stage's inputs and raises its flag: aperture, flow, float, fill flow (the flow
//     law again), level, in that order, so every answer is used in the tick it was asked. pond_step_done (float64,
//     1) is 1 whenever no step is in progress, which breaks the loop; pond_<stage>_ask (float64, 1) for aperture,
//     flow, level, float are the law rows' gates. A table without those fields does not step;
//   - the float switch's contact drives the fill valve's coil, which follows it a step later;
//   - the game's hands (the city shutoff, the clock patch, cards fitted or pulled) arrive as orders, and so does
//     water the other pond systems (the terrain spill, the airlock) take from it or return;
//   - everything it knows goes out as one state on a wire, which the shell takes off its port to show and to save.
#include "row_settings.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {

// A stage's compiled law runs as its own row (the CPU law row) in the fountain's table, on the table object's fields:
// the stage's value i is written to the field inputs[i], and its answer is read from the field output. The names are
// the law row's column names; the defaults are pond_<stage>_in<i> and pond_<stage>_out, <stage> being aperture, flow,
// level, float.
struct PondLaw {
    int columns{};                       // how many values the stage takes
    bool carded{};                       // the stage has a card slot, cabled to the fountain
    std::vector<std::string> inputs;     // the law's input columns, in the stage's value order
    std::string output;                  // the law's answer column
};

struct PondSetup {
    std::array<PondLaw,4> laws;          // aperture, pipe flow, level, float (see PondLaw)
    double length{}, initial{}, capacity{}, area{}, angle{};
    double fill_length{}, fill_low{}, fill_high{};
    bool float_switch{}, fill_wired{};
    // The row's settings as it saves them (magic 'PFTN'): the one definition, used by the row and by the house build.
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("PFTN"), 1)) return false;
        w(length)(initial)(capacity)(area)(angle)(fill_length)(fill_low)(fill_high)(std::uint8_t(float_switch))(
            std::uint8_t(fill_wired));
        for (const auto& law : laws) w(std::int32_t(law.columns))(std::uint8_t(law.carded))(law.inputs)(law.output);
        return w.ok;
    }
};

struct PondLevel { double liters{}, drawn{}; };   // the pond's level and the draws applied in total

struct PondState {
    double clock{}, liters{}, flow{}, fill_flow{}, phase{}, gate{}, aperture{};
    std::array<double,4> asked{};        // what the aperture card was last asked
    std::array<double,4> answered_question{};   // the question its answer in use answered
    double answered_aperture{};          // and that answer
    std::array<bool,4> card_used{};      // each stage's last value came from its card
    bool supply{true}, float_contact{}, save_due{};
    std::uint64_t answered{};            // the newest order applied
};

struct PondOrder {
    enum Kind : int { restore, supply, tone, fitted, draw, level };
    // restore: value = liters, supply, phase, float contact; supply: value[0]; tone: value[0] 0 local, 1 patched but
    // silent, 2 patched, value[1] hz; fitted: stage, value[0]; draw: value[0] litres added (negative: taken);
    // level: value[0] litres.
    int kind{}, stage{};
    std::array<double,4> value{};
    std::uint64_t ticket{};
};

// Its pins: 0 room clock, 1 orders, 2 state (PondState), 3 level out (PondLevel, to the ground under it), 4 draws in
// (double litres the ground takes, negative, or returns), then for each carded stage, in stage order, one output per
// value it takes and one input for the card's answer (one-value f64 tensors).
// Row "pond_fountain": no arguments; settings (magic PFTN) are the PondSetup: geometry scalars, flags, and per stage the
// card slot flag and the law row's column names.
ITool* make_pond_fountain();

}
