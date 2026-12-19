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
    if (index != nodus_headless_get_edge_count(canvas))
        throw std::runtime_error("Compiled canvas does not match the map machine's traversal graph");
}

}  // namespace

void build_cables(HouseBuild& h) {
    check_crossings(h);
    for (auto& row : h.lines_of("map_cable")) {
        std::string pair, contract, name;
        if (!(row >> std::quoted(pair) >> std::quoted(contract))) throw std::runtime_error("Invalid declared cable");
        if (row >> std::ws && !row.eof()) row >> std::quoted(name);
        h.cable(pair, contract);
    }
}

}  // namespace house_build
