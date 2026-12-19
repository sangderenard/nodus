// build_cables: see house_build.h. Every cable the house declares, laid last, when every machine stands: each
// map_cable line is a port pair and its contract (and, for a plug the house pulls and reseats, its name), laid by
// Nodus by its ends' places and port names (nodus_headless_lay_cable) as the old MapMachine::lay_declared_cables did
// after its machines booted. The plug a named cable has is the wire itself: it is saved seated, and whoever pulls it
// finds it by its cable.
//
// map_edge lines are the map's crossings. The traversal canvas the compiler printed (laid by build_machines) already
// holds them as its edges; each line is checked against the edge of its number, as the old boot did: the places it
// joins must be the places the canvas joins, in that order.
#include "house_build.h"

#include <iomanip>
#include <stdexcept>
#include <string>
#include <iostream>
#include <vector>

namespace house_build {
namespace {

void check_crossings(HouseBuild& h) {
    if (!h.has("map_edge")) return;
    auto machine = h.lines_of("map_machine");
    if (machine.size() != 1) throw std::runtime_error("The map's crossings have no single map machine");
    std::string circuit;
    machine.front() >> std::quoted(circuit);
    NodusHeadlessGraph* holder = nullptr;
    const int table = nodus_headless_find_place(h.top, ("@" + circuit).c_str(), &holder);
    auto* canvas = table < 0 || !holder ? nullptr : nodus_headless_row_canvas(holder, table, 0);
    if (!canvas) throw std::runtime_error("The house has no map machine " + circuit);

    std::vector<std::string> places;
    for (auto& row : h.lines_of("map_place")) {
        std::string name;
        row >> std::quoted(name);
        places.push_back(std::move(name));
    }
    const auto place = [&](const std::string& name) {
        for (std::size_t i = 0; i < places.size(); ++i) if (places[i] == name) return static_cast<int>(i);
        throw std::runtime_error("Unknown map place " + name);
    };
    int index = 0;
    for (auto& row : h.lines_of("map_edge")) {
        std::string name, from, to;
        row >> std::quoted(name) >> std::quoted(from) >> std::quoted(to);
        if (!row) throw std::runtime_error("Invalid map crossing");
        GP_CanvasEdgeDesc edge{};
        int type = 0;
        if (!nodus_headless_get_edge(canvas, index, &edge, &type) || edge.a_module != place(from) || edge.b_module != place(to))
            throw std::runtime_error("Compiler-emitted traversal differs from " + name);
        ++index;
    }
    // The crossings are the edges from place to place; the map machine's own tables (its chip, its wires) add edges of
    // their own after the places, which are not crossings.
    const int places_count = static_cast<int>(places.size());
    int crossings = 0;
    for (int e = 0, n = nodus_headless_get_edge_count(canvas); e < n; ++e) {
        GP_CanvasEdgeDesc edge{};
        int type = 0;
        if (nodus_headless_get_edge(canvas, e, &edge, &type) && edge.a_module >= 0 && edge.a_module < places_count &&
            edge.b_module >= 0 && edge.b_module < places_count)
            ++crossings;
    }
    if (index != crossings) throw std::runtime_error("Compiled canvas does not match the map machine's traversal graph");
}

}  // namespace

void build_cables(HouseBuild& h) {
    check_crossings(h);
    // The House Clock is not laid by this build (build_timing.cpp): a cable with an end on its board waits for it, and is
    // listed, not laid.
    std::string clock;
    for (auto& r : h.lines_of("map_room_timing")) r >> std::quoted(clock);
    const auto on_clock = [&](const std::string& pair) {
        if (clock.empty()) return false;
        const std::string at = "@" + clock + ".";
        return pair.rfind(at, 0) == 0 || pair.find("> " + at) != std::string::npos;
    };
    // Every declared cable is tried; the ones refused are reported together, so one build shows them all.
    std::vector<std::string> refused;
    for (auto& row : h.lines_of("map_cable")) {
        std::string pair, contract, name;
        if (!(row >> std::quoted(pair) >> std::quoted(contract))) throw std::runtime_error("Invalid declared cable");
        if (row >> std::ws && !row.eof()) row >> std::quoted(name);
        if (on_clock(pair)) {
            std::cerr << "house build: waits for the House Clock, not laid: " << pair << "\n";
            continue;
        }
        try {
            h.cable(pair, contract);
        } catch (const std::exception& e) {
            refused.push_back(e.what());
        }
    }
    if (!refused.empty()) {
        std::string all = std::to_string(refused.size()) + " declared cables refused:";
        for (const auto& r : refused) all += "\n  " + r;
        throw std::runtime_error(all);
    }
}

}  // namespace house_build
