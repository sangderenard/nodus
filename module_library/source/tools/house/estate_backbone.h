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
#include "row_settings.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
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
    std::vector<std::string> boundaries() const {
        std::vector<std::string> order{"city", "recloser"};
        for (const auto& port : ports)
            if (std::ranges::find(order, port.boundary) == order.end()) order.push_back(port.boundary);
        return order;
    }
    // The package as the backbone rows save it (magic 'HEBB', version 1; both rows, estate_backbone_in and _out): hz,
    // ports, admittance, and the solve's library, entry, buffers, sizes and extents (the law row's, for whoever sets it
    // up). The one definition of the format, read back in estate_backbone.cpp.
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("HEBB"), 1) || !w(hz)(std::uint64_t(ports.size())).ok) return false;
        for (const auto& port : ports)
            if (!w(port.name)(port.boundary)(port.scale).ok) return false;
        w(std::uint64_t(admittance.size()));
        for (const auto& y : admittance) w(y.real())(y.imag());
        w(library)(entry)(buffers);
        w(std::uint64_t(doubles.size()));
        for (const auto n : doubles) w(std::uint64_t(n));
        return w(extents).ok;
    }
};

// Read the package's text (an authoring tool: the rows take the package as their saved settings).
inline bool read_backbone_package(const std::string& path, BackbonePackage& package, std::string* error) {
    const auto fail = [&](const std::string& why) {
        if (error) *error = path + ": " + why;
        return false;
    };
    std::ifstream in(path);
    if (!in) return fail("cannot open");
    std::string line;
    if (!std::getline(in, line) || line != "estate-mv-backbone-v1") return fail("not an estate backbone package");
    std::vector<std::tuple<int, int, double, double>> entries;
    while (std::getline(in, line)) {
        std::istringstream words(line);
        std::string key;
        words >> key;
        if (key == "hz") {
            words >> package.hz;
        } else if (key == "port") {
            int index{};
            BackbonePort port;
            words >> index >> port.name >> port.boundary >> port.scale;
            if (index != int(package.ports.size())) return fail("ports out of order");
            package.ports.push_back(std::move(port));
        } else if (key == "y") {
            int i{}, j{};
            double re{}, im{};
            words >> i >> j >> re >> im;
            entries.emplace_back(i, j, re, im);
        } else if (key == "solver") {
            words >> package.library >> package.entry;
        } else if (key == "buffer") {
            int slot{};
            std::string name;
            std::size_t count{};
            words >> slot >> name >> count;
            if (slot != int(package.buffers.size())) return fail("buffers out of order");
            package.buffers.push_back(name);
            package.doubles.push_back(count);
        } else if (key == "extent") {
            std::int32_t value{};
            words >> value;
            package.extents.push_back(value);
        }
        if (words.fail()) return fail("bad line: " + line);
    }
    const auto n = package.ports.size();
    if (!n) return fail("no ports");
    package.admittance.assign(n * n, {});
    for (const auto& [i, j, re, im] : entries) {
        if (i < 0 || j < 0 || std::size_t(i) >= n || std::size_t(j) >= n) return fail("admittance entry out of range");
        package.admittance[std::size_t(i) * n + std::size_t(j)] = {re, im};
    }
    for (const char* name : {"matrix", "rhs"})
        if (std::ranges::find(package.buffers, name) == package.buffers.end())
            return fail(std::string("the solve has no buffer ") + name);
    return true;
}

// The city at the service point: its 12.47 kV source behind the impedance its short-circuit capacity and X/R state,
// sent to the backbone as its Norton on one wire, phases A B C at 0, -120 and +120 degrees. The city's own simulation
// (its tariff, its offers, what it takes and what it is pushed) grows here; the backbone only sees this pair.
// The row "city_service", made with no arguments: its line kV, short-circuit MVA and X/R are its saved settings, in
// the row's own format (magic 'HCTY', version 1), for whoever lays the row.
struct CityServiceSettings {
    double line_kv = 12.47, short_circuit_mva = 100., x_over_r = 10.;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HCTY"), 1) && w(line_kv)(short_circuit_mva)(x_over_r).ok;
    }
};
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
