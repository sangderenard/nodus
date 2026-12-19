#pragma once
// The pond's fountain: its valve sequencer, the city branch to the jet, the float switch and its fill valve, and the
// pond's water level. Built in the machine target: it reads only its pins and writes only its wires.
//
// The simulation is the one the shell used to step, unchanged; only where its inputs come from and where its
// results go changed:
//   - its time is the pond room's clock, on a wire from the house clock, stepped an eighth of a second at a time;
//   - its four stages (valve aperture, pipe flow, level, float) are its compiled laws, or the card fitted in the
//     stage's slot, asked on cables: the stage's inputs out, the card's answer back, used on the next step (a card
//     answers what it was last asked);
//   - the float switch's contact drives the fill valve's coil, which follows it a step later;
//   - the game's hands (the city shutoff, the clock patch, cards fitted or pulled) arrive as orders, and so does
//     water the other pond systems (the terrain spill, the airlock) take from it or return;
//   - everything it knows goes out as one state on a wire, which the shell takes off its port to show and to save.
#include <array>
#include <cstdint>
#include <string>

struct ITool;

namespace studio::machines {

struct PondLaw {
    void (*call)(const double*, double*){};
    std::array<int,4> inputs{};          // the stage's value i goes to the law's input inputs[i]
    int columns{};                       // how many values the stage takes
    bool carded{};                       // the stage has a card slot, cabled to the fountain
};

struct PondSetup {
    std::array<PondLaw,4> laws;          // aperture, pipe flow, level, float
    double length{}, initial{}, capacity{}, area{}, angle{};
    double fill_length{}, fill_low{}, fill_high{};
    bool float_switch{}, fill_wired{};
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
ITool* make_pond_fountain(std::string id, PondSetup setup);

}
