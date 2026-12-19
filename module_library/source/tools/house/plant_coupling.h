#pragma once
// The estate plant's coupling: the row between the plant's engine chip and the estate backbone, on the plant's own
// board. Built in the machine target: it reads only its pins and its own board's fields.
//
// The plant is grid-tied: the city holds the backbone's voltage and frequency, and the plant's governor and voltage
// regulator deliver what it is dispatched, real and reactive power, once the head is running at the line's frequency.
// To the backbone that is a current injection at the plant pad-mount's 480Y/277 V winding, a Norton with no admittance:
// per phase I = conj(S/3 / V), from the volts the backbone sent the plant last (the one-frame tear every boundary has).
// What crosses the boundary is the load the head carries: the coupling writes it into the engine chip's demand fields,
// and Engine Sim negotiates it against the crank. Before the head is synchronized, or with no volts at the pad-mount,
// it injects nothing and the head runs unloaded.
//
// Islanded running (the recloser open, the plant holding the estate's voltage itself) is the strategy's to add: it
// needs the plant to be a voltage source, which this coupling is not.
#include "row_settings.h"

#include <cstdint>
#include <string>

struct ITool;

namespace studio::machines {
// What the plant is told to do: run or stop, and the real and reactive power to deliver (vars positive lagging, which
// is what an over-excited machine gives the line).
struct PlantDispatch { double start{}, p_w{}, q_var{}; };
// What the plant reports each turn the board runs.
struct PlantReading {
    double rpm{}, crank_angle_deg{}, running{}, phase_v{}, line_v{}, frequency_hz{};
    double output_w{}, output_var{}, fuel_frac{}, synchronized{}, port_v{}, injected_w{}, injected_var{};
};
struct PlantRating {
    double rated_w{}, rated_hz{60.}, rated_phase_v{};
    // The rating as the row saves it (magic 'HPCP', version 1), for whoever lays the row; read back in plant_coupling.cpp.
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HPCP"), 1) && w(rated_w)(rated_hz)(rated_phase_v).ok;
    }
};
// Pins: 0 the pad-mount's volts (BoundaryVolts), 1 dispatch (PlantDispatch); 2 the plant's Norton (BoundaryNorton),
// 3 its reading (PlantReading).
// The row "plant_coupling", made with no arguments: its PlantRating (rated watts, hertz, phase volts) is its saved setting.
ITool* make_plant_coupling();
}
