#pragma once
// The estate's 12.47 kV backbone, one simulation bounded by transformers and the service point. Built in the machine
// target: it reads only its pins and writes only its wires.
//
// Its package (engine_toy/mv_backbone_model.py) is the backbone's lines, cables and transformers reduced exactly to
// its ports, and the compiled native solve of the port equations. Each boundary (the city at the service point, each
// transformer's secondary) sends the backbone its Norton equivalent on one wire, per phase, in the boundary's own
// volts and amps; the recloser sends whether it is closed. The backbone stamps them, solves, and sends each boundary
// its port voltages on its own wire. A source and a load are the same to it, a complex Norton pair, so reactive power
// crosses every boundary as well as real power.
//
// Each boundary input is a delayed input: the backbone solves with the newest Norton it holds, which is the one the
// boundary sent from the voltages of the backbone's previous solve. That tear between two simulations is the stated
// loss of one frame, and it is what lets a building's simulation and the backbone close their loop.
#include <complex>
#include <cstdint>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {
// One boundary phase's Norton (current positive into the backbone), and the volts it is given back, per phase.
struct BoundaryNorton {
    double admittance_re[3]{}, admittance_im[3]{}, current_re[3]{}, current_im[3]{};
};
struct BoundaryVolts {
    double re[3]{}, im[3]{};
};
// The backbone's revenue metering, from each solve: what the city delivers into the estate at the service point, what
// the boundaries' loads take (their admittances) and what their sources give (their currents), watts and vars.
struct BackboneMeter {
    double service_w{}, service_var{}, load_w{}, load_var{}, generation_w{}, generation_var{};
};

struct BackbonePort {
    std::string name, boundary;
    double scale = 1.;   // port volts = scale x the boundary's own volts (the winding's turns ratio)
};
struct BackbonePackage {
    double hz = 60.;
    std::vector<BackbonePort> ports;
    std::vector<std::complex<double>> admittance;   // ports x ports, row-major
    // the compiled solve (Y V = I on the real block form) is not called by the backbone: it is a law row of its own
    // (the CPU law row) in the backbone's table, running over the table object's fields named by `buffers`, in call
    // order, each at least `doubles` long. These say which law the backbone is set up for.
    std::string library, entry;
    std::vector<std::string> buffers;
    std::vector<std::size_t> doubles;
    std::vector<std::int32_t> extents;
    // the boundaries in pin order: "city" first, then the recloser, then each transformer
    std::vector<std::string> boundaries() const;
};

// Read the package's text (an authoring tool: the rows take the package as their saved settings).
bool read_backbone_package(const std::string& path, BackbonePackage& package, std::string* error);

// The city at the service point: its 12.47 kV source behind the impedance its short-circuit capacity and X/R state,
// sent to the backbone as its Norton on one wire, phases A B C at 0, -120 and +120 degrees. The city's own simulation
// (its tariff, its offers, what it takes and what it is pushed) grows here; the backbone only sees this pair.
// The row "city_service", made with no arguments: its line kV, short-circuit MVA and X/R are its saved settings.
ITool* make_city_service();

// The backbone is two rows of one table with the solve's law row between them (a flow If on "backbone_changed" may
// wrap the law row so it runs only when the inputs changed):
//   estate_backbone_in   Pins: one Norton input per boundary that has one (every boundary but the recloser), then the
//                        recloser's command (a double, nonzero closed). Writes the table object's fields: the law's
//                        buffers (package.buffers, zeroed, "matrix" and "rhs" filled), "backbone_changed",
//                        "recloser_open" (0 closed) and, per input boundary B, "norton_B" (float64[12]: admittance
//                        re[3] im[3], current re[3] im[3]) with "norton_B_have".
//   estate_backbone_out  Pins: one volts output per boundary, in boundaries() order, then the meter (BackboneMeter).
//                        Reads the solved "rhs" and the held nortons, publishes, clears "backbone_changed".
// Both rows' saved settings are the package (magic 'HEBB').
ITool* make_estate_backbone_in();
ITool* make_estate_backbone_out();
}
