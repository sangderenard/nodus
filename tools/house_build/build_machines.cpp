// build_machines: see house_build.h. The map: the House canvas, and in it the map machine (Walk / Collide's place
// graph, the traversal canvas the compiler printed for the house), with its MapState table and the placed map chip's
// compiled table adopted as its row. The old MapMachine::boot start (studio_map_machine.cpp) did this each time the
// shell started; here it is laid once.
//
// Declarations read: map_machine, map_place, map_spawn / map_seed, map_read (map_surface is the walker's own geometry
// and map_edge is checked against the traversal canvas by build_cables).
//
//   House (canvas, top)
//     <circuit> (canvas: the traversal canvas, one table per place, one edge per crossing)
//        <chip> table: power_latch | flow_break(powered) | flow_if(boot) | flow_end | the compiled MapState row
//        BIOS: none. MapState's start prep (its crossing lists and counts) is data of the table, written here.
#include "house_build.h"

#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace house_build {
namespace {

std::string read_text(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Cannot read " + path.string());
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// A table object's field, checked: its element count and storage class are the class's.
void* field(NodusHeadlessGraph* canvas, int table, const std::string& name, std::uint64_t count, const char* storage) {
    std::uint64_t have{};
    const char* kind{};
    auto* data = nodus_headless_module_object_field(canvas, table, name.c_str(), &have, &kind);
    if (!data || have != count || !kind || std::string(storage) != kind)
        throw std::runtime_error("The map table's field " + name + " is not laid out as its class says");
    return data;
}

}  // namespace

void build_map_machine(HouseBuild& h) {
    if (!h.has("map_machine")) return;

    std::string circuit, board, chip, topology, schema, receipt, ip, loopback;
    int service_port = 0;
    {
        auto lines = h.lines_of("map_machine");
        if (lines.size() != 1) throw std::runtime_error("The house declares more than one map machine");
        auto& row = lines.front();
        row >> std::quoted(circuit) >> std::quoted(board) >> std::quoted(chip) >> std::quoted(topology) >>
            std::quoted(schema) >> std::quoted(receipt) >> std::quoted(ip) >> service_port >> std::quoted(loopback);
        if (!row) throw std::runtime_error("Invalid placed map machine");
    }
    std::vector<std::string> places;
    for (auto& row : h.lines_of("map_place")) {
        std::string name;
        if (!(row >> std::quoted(name)) || name.empty()) throw std::runtime_error("Invalid map place");
        places.push_back(std::move(name));
    }
    const auto crossings = h.lines.count("map_edge");
    std::string spawn;
    for (const char* key : {"map_spawn", "map_seed"})
        for (auto& row : h.lines_of(key)) row >> std::quoted(spawn);
    // The one-plane player map has a real place and no crossing. Its traversal
    // must still match the authored topology and its spawn must name that place.
    const bool single_place = h.has("map_player_journeys") && places.size() == 1 && spawn == places.front();
    if (circuit.empty() || board.empty() || chip.empty() || topology.empty() || schema.empty() || receipt.empty() ||
        places.empty() || (!crossings && !single_place) || service_port <= 0 || loopback.empty() || !h.has("map_read"))
        throw std::runtime_error("Incomplete placed map machine");

    // The machine's canvas, and the traversal canvas the compiler printed united into it: the places and the crossings.
    auto* canvas = h.machine(h.house, circuit);
    if (!nodus_headless_union_file(canvas, h.packaged(topology).string().c_str()))
        throw std::runtime_error("Cannot lay the compiled traversal canvas " + topology);
    if (nodus_headless_get_module_count(canvas) != static_cast<int>(places.size()) ||
        nodus_headless_get_edge_count(canvas) != static_cast<int>(crossings))
        throw std::runtime_error("Compiled canvas does not match the map machine's traversal graph");
    for (std::size_t i = 0; i < places.size(); ++i) {
        nodus_headless_set_module_empty_input(canvas, static_cast<int>(i), 1);
        h.bind_place(canvas,static_cast<int>(i),places[i]);
        for (const auto& [name,bounds] : h.regions) {
            if (name != places[i]) continue;
            const auto place = static_cast<int>(i);
            h.table_class(canvas, place, "nodus.table-class.v1\nclass MapRegion\nfield minimum float64 3\nfield maximum float64 3\n");
            for (const auto& [key, point] : {std::pair{"minimum", &bounds.minimum}, std::pair{"maximum", &bounds.maximum}}) {
                std::uint64_t count{};
                const char* storage{};
                auto* target = nodus_headless_module_object_field(canvas, place, key, &count, &storage);
                if (!target || count != point->size() || !storage || std::string_view(storage) != "float64")
                    throw std::runtime_error("Invalid map region table " + name);
                std::memcpy(target, point->data(), sizeof(*point));
            }
        }
    }
    for (const auto& owner : h.machine_capsules) h.machine(h.place_parent(owner), owner);

    // The MapState table: the compiler's class, after the power board's fields.
    const auto table = h.table(canvas, circuit + "/" + chip);   // the chip's table on its machine: "<machine>/<chip>"
    {
        auto text = read_text(h.packaged(schema));
        std::erase(text, '\r');  // the package writes text files with Windows line ends
        std::istringstream in(text);
        std::string header, name, rest;
        std::getline(in, header);
        std::getline(in, name);
        std::getline(in, rest, '\0');
        if (header != "nodus.table-class.v1" || name.rfind("class ", 0) != 0)
            throw std::runtime_error("The map chip's class " + schema + " is not a table class");
        h.table_class(canvas, table, header + "\n" + name + "\n" + kPowerBoardFields + rest);
    }
    // The map is always on: it is the house's own walk graph, with no supply of its own to lose.
    h.power_board(canvas, table, latch_settings(3, 1.0, 0.0, 1), {});

    // The placed map chip: its compiled table, adopted as a row (the receipt names the product; its wrapper is built
    // into the product's own module library).
    {
        const auto product = h.packaged(receipt);
        const auto library = h.built(product.parent_path());
        GP_TuringProductAdoptionReport report{};
        char tool[1024]{}, source[4096]{};
        if (!gp_turing_product_adopt_and_load(product.string().c_str(), NODUS_REPO_ROOT, library.string().c_str(),
                                              &report, tool, sizeof(tool), source, sizeof(source)))
            throw std::runtime_error("Cannot adopt the placed map chip's compiled table " + receipt);
        if (nodus_headless_bind_plugin_tool(canvas, table, tool) < 0)
            throw std::runtime_error("Cannot bind MapState to its compiled chip");
    }

    // MapState's start: the crossings as the compiled traversal holds them, the counts, where the walker stands.
    const auto capacity = [&](const char* name) {
        std::uint64_t have{};
        const char* kind{};
        if (!nodus_headless_module_object_field(canvas, table, name, &have, &kind))
            throw std::runtime_error(std::string("The map table has no field ") + name);
        return have;
    };
    auto* sources = static_cast<std::int64_t*>(field(canvas, table, "sources", capacity("sources"), "int64"));
    auto* targets = static_cast<std::int64_t*>(field(canvas, table, "targets", capacity("targets"), "int64"));
    auto* relationships = static_cast<std::int64_t*>(field(canvas, table, "relationships", capacity("relationships"), "int64"));
    if (capacity("sources") < crossings || capacity("targets") < crossings || capacity("relationships") < crossings)
        throw std::runtime_error("House traversal count exceeds the compiled map table capacity");
    for (std::size_t i = 0; i < crossings; ++i) {
        GP_CanvasEdgeDesc edge{};
        int type = 0;
        if (!nodus_headless_get_edge(canvas, static_cast<int>(i), &edge, &type))
            throw std::runtime_error("Cannot read the traversal's crossing " + std::to_string(i));
        sources[i] = edge.a_module;
        targets[i] = edge.b_module;
        relationships[i] = static_cast<std::int64_t>(i);
    }
    *static_cast<std::int64_t*>(field(canvas, table, "edge_count", 1, "int64")) = static_cast<std::int64_t>(crossings);
    *static_cast<std::int64_t*>(field(canvas, table, "node_count", 1, "int64")) = static_cast<std::int64_t>(places.size());
    if (!spawn.empty()) {
        std::int64_t at = -1;
        for (std::size_t i = 0; i < places.size(); ++i) if (places[i] == spawn) at = static_cast<std::int64_t>(i);
        if (at < 0) throw std::runtime_error("The walker's spawn " + spawn + " is not a place of the map");
        *static_cast<std::int64_t*>(field(canvas, table, "at", 1, "int64")) = at;
    }
    // What the REST routes read are the chip's own fields.
    for (auto& row : h.lines_of("map_read")) {
        std::string path, column;
        row >> std::quoted(path) >> std::quoted(column);
        std::uint64_t have{};
        const char* kind{};
        if (!row || !nodus_headless_module_object_field(canvas, table, column.c_str(), &have, &kind))
            throw std::runtime_error("The map REST route " + path + " reads " + column + ", which the map chip lacks");
    }
}

void build_machines(HouseBuild& h) {
    h.house = h.machine(h.top, "House");
    build_map_machine(h);
}

}  // namespace house_build
