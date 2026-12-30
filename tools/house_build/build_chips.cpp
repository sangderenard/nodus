// build_chips: see house_build.h. Machines whose tables their package spells out: a chip program is a machine's fields,
// what its BIOS puts in them, and its rows in the order they run. A machine made this way needs no code of its own here.
//
// Declarations read:
//   map_chip_timing  "<timing card table>"                         the standard card's product (build_timing.cpp)
//   map_chip_machine "<unit>" "<board>" "<program>"                the unit as placed, its table's name, its program's file
//   map_chip_cable   "<board>" "<port>" "<board>" "<port>" <kind>  kind newest: a reader behind gets only the newest;
//                    every: each one; poses: the walker's pose edits. A board may also be "walker" or "raster"
//   map_chip_control "<control>" "<board>" "<field>" <op> <value> <lo> <hi>   what a press does to the board's field
//   timing_crystal   the crystal on each board
//
//   Chip machines (canvas)
//     <board>   power_switch | power board (BIOS: field_init) | timing card | board_controls | the program's rows
//
// A program, a line each (its doubles are in the file beside it, .f64):
//   field <name> <count>                    value <name> <offset> <count>          thread     (its table has a thread of its own)
//   in <field> ...    out <field> ...       if <field>    end
//   law "<receipt>" <column> <field> ...    python "<descriptor>"
//   poses <field> <pose> ...                port <name>
//   surface <first> <capacity> <lines> <even> <low x z> <high x z> <base> <bottom> <origin x y z>
//                                           port <mesh update> <even grid>
//   projector "<vertex>" "<fragment>" "<screen>" <slice> <slices> <size> <height> <reach> <rows> <columns> <face> <width>
//             <height>                      port <in> x5 <picture>     followed by its regions, a `region` line each:
//   region "<name>" <mode> <surface> <x> <y> <width> <height> <corner> <across> <down> <into>
#include "house_build.h"

#include "machine_table.h"

#include "house/board_controls.h"
#include "house/chip_rows.h"
#include "house/field_init.h"
#include "house/photo_order.h"
#include "house/room_projector.h"
#include "house/walk_collide.h"

#include <cstring>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <sstream>
#include <stdexcept>

namespace house_build {
std::map<std::string, ChipControl> chip_controls(const HouseBuild& h) {
    std::map<std::string, ChipControl> out;
    for (auto& line : h.lines_of("map_chip_control")) {
        std::string control, board, field;
        studio::machines::BoardControl press;
        line >> std::quoted(control) >> std::quoted(board) >> std::quoted(field) >> press.op >> press.value >> press.lo >> press.hi;
        if (!line || field.empty() || field.size() >= press.field.size()) throw std::runtime_error("Invalid chip control " + control);
        std::ranges::copy(field, press.field.begin());
        ChipControl made{board, std::vector<std::uint8_t>(sizeof(press))};
        std::memcpy(made.press.data(), &press, sizeof(press));
        out.emplace(control, std::move(made));
    }
    return out;
}

namespace {
using namespace studio::machines;

std::string text_of(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Cannot read " + path.string());
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::string python_tool(HouseBuild& h, const std::string& relative) {
    const auto descriptor = h.packaged(relative);
    GP_PythonRowDeploymentReport report{};
    char tool[1024]{}, error[2048]{};
    if (!nodus_headless_deploy_python_row(descriptor.string().c_str(), "best", nullptr, nullptr, nullptr, nullptr, NODUS_REPO_ROOT,
                                          (h.built(descriptor.parent_path()) / "module_library").string().c_str(), &report, tool,
                                          sizeof(tool), nullptr, 0, error, sizeof(error)))
        throw std::runtime_error("Cannot deploy the Python chip " + relative + ": " + error);
    h.tool_ids[tool] = tool;
    return tool;
}

std::string law_tool(HouseBuild& h, const std::string& relative) {
    // The library is named after the product's folder, whose name ends in what the product is: another build is another folder.
    // Only that end of it: the wrapper's own path below it is long, and a path has 260 characters.
    const auto receipt = h.packaged(relative);
    const auto law = receipt.parent_path().filename().string();
    nodus::machine::set_adoption_library((h.library / "products" / "laws" / law.substr(law.rfind('-') + 1)).string());
    std::string error;
    if (!nodus::machine::adopt_row_tool(receipt.string(), &error)) throw std::runtime_error(error);
    const auto id = nodus::machine::adopted_tool(receipt.string());
    h.tool_ids[id] = id;
    return id;
}

struct Port { int row{}; int pin{}; };
struct Laid { std::map<std::string, Port> ports; };

Laid lay_program(HouseBuild& h, NodusHeadlessGraph* canvas, const std::string& board, const std::string& file) {
    const auto path = h.packaged(file);
    std::istringstream program(text_of(path));
    const auto numbers = text_of(std::filesystem::path(path).replace_extension(".f64"));
    const auto timing = crystal_timing_product(h);
    const double crystal = board_crystal(h, board);
    if (timing.empty() || !(crystal > 0.)) throw std::runtime_error(board + ": no timing card or fitted crystal");

    std::string fields;
    FieldInitSettings bios;
    std::vector<std::istringstream> steps;
    bool own_thread = false;
    for (std::string line; std::getline(program, line);) {
        std::istringstream words(line);
        std::string key, name;
        if (!(words >> key)) continue;
        if (key == "field") {
            std::size_t count{};
            words >> name >> count;
            if (!words || !count) throw std::runtime_error(board + ": invalid field " + name);
            fields += "field " + name + " float64 " + std::to_string(count) + "\n";
        } else if (key == "value") {
            std::size_t offset{}, count{};
            words >> name >> offset >> count;
            if (!words || (offset + count) * sizeof(double) > numbers.size()) throw std::runtime_error(board + ": invalid value of " + name);
            bios.set_bytes(name, numbers.substr(offset * sizeof(double), count * sizeof(double)));
        } else if (key == "thread") own_thread = true;
        else steps.emplace_back(line);
    }
    const int table = h.table(canvas, board);
    h.table_class(canvas, table, timed_class(h, timing, std::string("nodus.table-class.v1\nclass ChipMachine\n") + kPowerBoardFields + fields));
    // Its rack's battery is on the switch's line side, so the switch is the only thing that turns it off.
    auto contact = switch_settings(true);
    const double battery_volts = 120.;
    std::memcpy(contact.data() + contact.size() - sizeof(double), &battery_volts, sizeof(double));
    h.row(canvas, table, "power_switch", contact);
    h.power_board(canvas, table, on_mains(), {{"field_init", saved(bios)}});
    h.cable("@" + board + ".power_switch:load > @" + board + ".power_latch:supply", "bytes 8 slots 2 keep 2 empty skip");
    lay_timing_card(h, canvas, table, timing, "elapsed", crystal);
    h.row(canvas, table, "board_controls");

    Laid out;
    const auto named = [&](std::istringstream& words, int row, int first = 0) {
        for (std::string name; words >> name; ++first)
            if (!out.ports.emplace(name, Port{row, first}).second) throw std::runtime_error(board + ": two ports named " + name);
    };
    for (std::size_t k = 0; k < steps.size(); ++k) {
        auto& words = steps[k];
        std::string key, name;
        words >> key;
        if (key == "in" || key == "out") {
            FieldTensorsSettings s;
            s.out = key == "out";
            for (std::string field; words >> field;) s.fields.push_back(field);
            const int row = h.row(canvas, table, "field_tensors", saved(s));
            for (std::size_t p = 0; p < s.fields.size(); ++p)
                if (!out.ports.emplace((s.out ? "out " : "in ") + s.fields[p], Port{row, int(p)}).second)
                    throw std::runtime_error(board + ": two ports of " + s.fields[p]);
        } else if (key == "packet") {
            FieldTensorsSettings s;
            s.out = true;
            s.fields.emplace_back();
            if (!(words >> s.fields[0] >> s.packet)) throw std::runtime_error(board + ": invalid packet");
            out.ports["out " + s.fields[0] + "_packet"] = {h.row(canvas, table, "field_tensors", saved(s)), 0};
        } else if (key == "if") {
            words >> name;
            h.flow(canvas, table, "flow_if", name, 1);
        } else if (key == "end") {
            h.flow(canvas, table, "flow_end");
        } else if (key == "law") {
            words >> std::quoted(name);
            std::map<std::string, std::string> bind;
            for (std::string column, field; words >> column >> field;) bind[column] = field;
            h.row(canvas, table, law_tool(h, name), nodus::machine::tool_fields(bind));
        } else if (key == "python") {
            words >> std::quoted(name);
            h.row(canvas, table, python_tool(h, name));
        } else if (key == "poses") {
            FieldPosesSettings s;
            words >> s.field;
            for (int pose; words >> pose;) s.poses.push_back(pose);
            words.clear();
            out.ports["out poses_out"] = {h.row(canvas, table, "field_poses", saved(s)), 0};
        } else if (key == "surface") {
            LatticeSurfaceSettings s;
            words >> s.first >> s.capacity >> s.lines >> s.even >> s.low[0] >> s.low[1] >> s.high[0] >> s.high[1] >> s.base >> s.bottom >>
                s.origin[0] >> s.origin[1] >> s.origin[2];
            if (!words || !s.valid()) throw std::runtime_error(board + ": invalid surface");
            const int row = h.row(canvas, table, "lattice_surface", saved(s));
            out.ports["out mesh_update"] = {row, 0};
            out.ports["out even_grid"] = {row, 1};
        } else if (key == "projector") {
            RoomProjectorSettings s;
            std::string vertex, fragment, screen;
            words >> std::quoted(vertex) >> std::quoted(fragment) >> std::quoted(screen) >> s.slice >> s.slices >> s.size >> s.height >> s.reach >>
                s.rows >> s.columns >> s.face >> s.width >> s.height_pixels;
            if (!words) throw std::runtime_error(board + ": invalid projector");
            s.world_vertex = text_of(h.packaged(vertex));
            s.world_fragment = text_of(h.packaged(fragment));
            s.screen_fragment = text_of(h.packaged(screen));
            for (; k + 1 < steps.size() && steps[k + 1].str().starts_with("region "); ++k) {
                RoomPicture p;
                auto& line = steps[k + 1];
                std::string word;
                line >> word >> std::quoted(p.name) >> p.mode >> p.surface >> p.x >> p.y >> p.width >> p.height;
                for (auto* v : {&p.corner, &p.across, &p.down, &p.into}) for (double& x : *v) line >> x;
                if (!line) throw std::runtime_error(board + ": invalid region " + p.name);
                s.pictures.push_back(std::move(p));
            }
            if (!s.valid()) throw std::runtime_error(board + ": the projector's regions do not fit its picture");
            const int row = h.row(canvas, table, "room_projector", saved(s));
            int pin = 0;
            for (const char* port : {"in occupant_eye", "in world", "in floor", "in levels", "in geometry", "out picture"}) out.ports[port] = {row, pin++};
        } else throw std::runtime_error(board + ": a chip program has no step " + key);
    }
    if (own_thread) h.own_clocks.push_back(board);
    return out;
}
}  // namespace

void build_chip_machines(HouseBuild& h) {
    if (!h.has("map_chip_machine")) return;
    auto* canvas = h.machine(h.top, "Chip machines");
    std::map<std::string, Laid> boards;
    for (auto& line : h.lines_of("map_chip_machine")) {
        std::string unit, board, program;
        if (!(line >> std::quoted(unit) >> std::quoted(board) >> std::quoted(program)) || boards.contains(board))
            throw std::runtime_error("Invalid chip machine " + unit);
        boards.emplace(board, lay_program(h, canvas, board, program));
    }
    std::string walker;
    for (auto& line : h.lines_of("map_walk_board")) line >> std::quoted(walker);
    const auto raster = h.raster_board();
    struct Cable { std::string from, out, to, in, kind; };
    std::vector<Cable> cables;
    std::map<std::pair<std::string, std::string>, int> readers;
    for (auto& line : h.lines_of("map_chip_cable")) {
        Cable c;
        if (!(line >> std::quoted(c.from) >> std::quoted(c.out) >> std::quoted(c.to) >> std::quoted(c.in) >> c.kind))
            throw std::runtime_error("Invalid chip cable");
        ++readers[{c.from, c.out}];
        cables.push_back(std::move(c));
    }
    // An end's place, row and port. The renderer's ports are numbers: what holds the picture, the floor's mesh, a panel's picture.
    const auto end = [&](const std::string& board, const std::string& port, bool out) -> std::array<std::string, 3> {
        if (board == "receivers") {        // the Game I/O's, whose plugs decide whom the player's commands walk
            std::string who, io;
            for (auto& line : h.lines_of("map_walk_ai")) line >> std::quoted(who) >> std::quoted(io);
            return {io, "signal_relay", port};
        }
        if (board == "walker") return {walker, "walk_collide", port};
        if (board == "raster")
            return {raster, "phong_raster", port == "claim" ? std::to_string(raster_claim_pin) : port == "mesh" ? "28" :
                    port.starts_with("panel ") ? std::to_string(raster_panel_pin + std::stoi(port.substr(6))) : port};
        const auto found = boards.find(board);
        const auto at = found == boards.end() ? decltype(found->second.ports.begin()){} : found->second.ports.find((out ? "out " : "in ") + port);
        if (found == boards.end() || at == found->second.ports.end()) throw std::runtime_error("No port " + port + " on " + board);
        return {board, std::to_string(at->second.row), std::to_string(at->second.pin)};
    };
    for (const auto& c : cables) {
        const auto from = end(c.from, c.out, true), to = end(c.to, c.in, false);
        if (from[0].empty() || to[0].empty()) throw std::runtime_error("The map has nothing to cable " + c.from + " to " + c.to + " with");
        if (readers[{c.from, c.out}] > 1) h.split(from[0], from[1], {from[2]}, 8, true, c.kind == "newest");
        const std::string contract = c.kind == "poses" ? "bytes " + std::to_string(sizeof(WalkEdit)) + " slots 256 empty skip"
                                   : c.kind == "newest" ? "bytes 8 slots 1 keep 1 type abstract-tensor empty skip"
                                   : c.kind == "every" ? "bytes 8 slots 8 type abstract-tensor empty skip"
                                   : c.kind.starts_with("packet:") ? "bytes " + c.kind.substr(7) + " slots 1 keep 1 empty skip" : "";
        if (contract.empty()) throw std::runtime_error("A chip cable is newest, every or poses, not " + c.kind);
        h.cable("@" + from[0] + "." + from[1] + ":" + from[2] + " > @" + to[0] + "." + to[1] + ":" + to[2], contract);
    }
}
}  // namespace house_build
