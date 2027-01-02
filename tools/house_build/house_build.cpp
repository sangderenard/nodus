// nodus_house_build <scene file> <package folder> <module library root> <out canvas>
// See house_build.h.
#include "house_build.h"
#include "house/map_region.h"
#include "machine_table.h"
#include "port_split.h"
#include "../../tests/headless_rows.h"
#include "exec_row_registry.h"
#include "tool_registry.h"
#include "house/hdr_board.h"
#include "house/chicken_flock.h"
#include "house/house_power_core.h"
#include "cpu_fabric_dispatch_tool.h"
#include "plugin_versions.h"
#include <functional>
#include <regex>
#include <set>
#include <map>
#include <filesystem>
#include <cstdlib>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <chrono>
#include <iostream>
#include <iomanip>

namespace house_build {

namespace {
constexpr char kEmptyCanvas[] = "CANVAS V4\n1280 720 48\nOFFSET 0 0\n";
constexpr char kCanvasRow[] = "canvas_row";

Bytes nested_canvas(const std::string& contents) {
    MemoryOutputArchive out;
    const std::uint32_t header[] = {0x3152434E, 1};   // "NCR1" v1
    const std::uint64_t size = contents.size();
    out.write(header, sizeof(header));
    out.write(&size, sizeof(size));
    out.write(contents.data(), contents.size());
    return out.bytes;
}
}  // namespace

std::vector<std::istringstream> HouseBuild::lines_of(const std::string& key) const {
    std::vector<std::istringstream> out;
    auto [a, b] = lines.equal_range(key);
    for (; a != b; ++a) out.emplace_back(a->second);
    return out;
}

bool HouseBuild::pather_installed() const {
    for (auto& line : lines_of("map_chip")) {
        std::string kind,source;
        if (line>>std::quoted(kind)>>std::quoted(source) && kind=="nodus" && source=="pather") return true;
    }
    return false;
}

std::string HouseBuild::raster_board() const {
    std::string raster;
    bool phong = false;
    for (auto& line : lines_of("map_compute_board")) {
        std::string name, tool;
        line >> std::quoted(name) >> std::quoted(tool);
        phong = phong || tool.find("phong") != std::string::npos;
        if (raster.empty() && tool == "nodus.volunteer.work") raster = name;
    }
    return phong ? raster : std::string{};
}

void HouseBuild::read_places() {
    const auto bounds = [](std::istream& input, const std::string& name) {
        studio::machines::MapRegionBounds value;
        for (auto& component : value.minimum) input >> component;
        for (auto& component : value.maximum) input >> component;
        if (!input || !value.valid() || !(input >> std::ws).eof())
            throw std::runtime_error("Invalid map bounds for " + name);
        return value;
    };
    for (auto& line : lines_of("map_machine")) line >> std::quoted(map_identity);
    for (auto& line : lines_of("map_place")) {
        std::string name;
        if (!(line >> std::quoted(name)) || name.empty() || !placement_rooms.emplace(name,name).second)
            throw std::runtime_error("Invalid or duplicate map place " + name);
        if (!(line >> std::ws).eof()) {
            auto shape = bounds(line, name);
            if (!shape.dimension()) throw std::runtime_error("Empty map region " + name);
            regions.emplace_back(name, shape);
        }
    }
    for (auto& line : lines_of("map_placement_bounds")) {
        std::string owner;
        if (!(line >> std::quoted(owner)) || owner.empty() || owner == map_identity)
            throw std::runtime_error("Invalid map placement");
        const auto shape = bounds(line, owner);
        auto room = studio::machines::containing_region(regions, shape);
        if (room.empty() || !placement_rooms.emplace(owner,room).second)
            throw std::runtime_error("Unplaced or duplicate map object " + owner);
        placement_bounds.emplace_back(owner, shape);
    }
    // Geometry groups carry the exported home of placements like the fabricator rack.
    // Only inherit an owner's room when its placed groups agree.
    std::ifstream groups(packaged("blueprint-geometry-rooms.txt"));
    std::string group, room;
    std::map<std::string,std::string> owners;
    while (groups >> std::quoted(group) >> std::quoted(room)) {
        if (room=="photo_studio" && placement_rooms.contains("bright_studio")) room="bright_studio";
        const auto owner=group.substr(0,group.find('/'));
        auto [it,added]=owners.emplace(owner,room);
        if (!added && it->second!=room) it->second.clear();
    }
    for (const auto& [owner,home] : owners)
        if (placement_rooms.contains(home) && placement_rooms.at(home)==home) placement_rooms.emplace(owner,home);
    for (auto& line : lines_of("map_machine_capsule")) {
        std::string owner;
        if (!(line >> std::quoted(owner)) || owner.empty() || room_of(owner).empty() ||
            std::ranges::any_of(machine_capsules, [&](const auto& known) {
                return known == owner || known.starts_with(owner + "/") || owner.starts_with(known + "/");
            }))
            throw std::runtime_error("Invalid or overlapping machine capsule " + owner);
        machine_capsules.push_back(std::move(owner));
    }
}

void HouseBuild::bind_place(NodusHeadlessGraph* canvas, int module, const std::string& place) {
    GP_CanvasModuleDesc desc{};
    const auto id=map_identity+"/place/"+place;
    if (!nodus_headless_get_module_desc(canvas,module,&desc) ||
        (std::string(desc.label)!=place+" (house-place)" && std::string(desc.label)!=place) ||
        !nodus_headless_set_module_identity(canvas,module,id.c_str()) ||
        !nodus_headless_set_module_stack_contract(canvas,module,1))
        throw std::runtime_error("Traversal place does not match " + place);
    const int r=row(canvas,module,kCanvasRow,nested_canvas(kEmptyCanvas));
    if (!nodus_headless_row_canvas(canvas,module,r)) throw std::runtime_error("No canvas for " + id);
}

std::string HouseBuild::room_of(const std::string& name) const {
    const std::string* region = nullptr;
    std::size_t length = 0;
    for (const auto& [owner, place] : bounded_placement_rooms)
        if (owner.size() > length && (name == owner || name.starts_with(owner + "/"))) {
            region = &place;
            length = owner.size();
        }
    if (region) return *region;
    const auto it=placement_rooms.find(name.substr(0,name.find('/')));
    return it==placement_rooms.end() ? std::string{} : it->second;
}

NodusHeadlessGraph* HouseBuild::place_parent(const std::string& placement) const {
    for (const auto& owner : machine_capsules) {
        if (!placement.starts_with(owner + "/")) continue;
        NodusHeadlessGraph* parent = nullptr;
        const int table = nodus_headless_find_place(top, ("@" + owner).c_str(), &parent);
        if (parent && table >= 0)
            if (auto* child = nodus_headless_row_canvas(parent, table, 0)) return child;
        throw std::runtime_error("Missing machine capsule " + owner + " for " + placement);
    }
    const auto room=room_of(placement);
    if (room.empty()) return house; // house-wide infrastructure has no map placement
    NodusHeadlessGraph* map=nullptr;
    const auto id="@"+map_identity+"/place/"+room;
    const int t=nodus_headless_find_place(top,id.c_str(),&map);
    // The traversal already has its crossing input/output rows before the holder.
    if (map && t>=0)
        for (int r=0;r<nodus_headless_get_module_row_count(map,t);++r)
            if (auto* child=nodus_headless_row_canvas(map,t,r)) return child;
    throw std::runtime_error("Missing map place " + room + " for " + placement);
}

void HouseBuild::check_places() const {
    if (map_identity.empty()) return;
    const auto check=[&](auto&& self,NodusHeadlessGraph* g,const std::string& enclosing)->void {
        for (int t=0;t<nodus_headless_get_module_count(g);++t) {
            char id[1024]{};
            nodus_headless_module_identity(g,t,id,sizeof(id));
            const std::string name=id, prefix=map_identity+"/place/";
            // Object class tables are schemas in the register, not placements.
            GP_CanvasModuleRowInfo info{};
            char tool[512]{};
            const bool schema=nodus_headless_get_module_row(g,t,0,&info,tool,sizeof(tool)) &&
                              std::string_view(tool).starts_with("object_class");
            const auto room=schema?std::string{}:room_of(name);
            if (!room.empty() && room!=enclosing)
                throw std::runtime_error("Misplaced " + name + ": expected " + room + ", found " + enclosing);
            const auto next=name.starts_with(prefix)?name.substr(prefix.size()):enclosing;
            for (int r=0;r<nodus_headless_get_module_row_count(g,t);++r)
                if (auto* child=nodus_headless_row_canvas(g,t,r)) self(self,child,next);
        }
    };
    for (const auto& [owner,room]:placement_rooms) if (owner==room) place_parent(owner);
    check(check,top,{});
}

int HouseBuild::table(NodusHeadlessGraph* canvas, const std::string& name) {
    GP_CanvasModuleDesc desc{};
    const auto index = nodus_headless_get_module_count(canvas);
    desc.x = 28 + 450 * (index % 2);
    desc.y = 112 + 350 * (index / 2);
    desc.w = 420;
    desc.h = 320;
    std::snprintf(desc.label, sizeof(desc.label), "%s", name.c_str());
    const auto t = nodus_headless_add_module(canvas, &desc);
    char given[1024] = {};
    if (t < 0 || !nodus_headless_claim_module_identity(canvas, t, name.c_str(), given, static_cast<int32_t>(sizeof(given))) ||
        !nodus_headless_set_module_stack_contract(canvas, t, 1))
        throw std::runtime_error("Cannot lay the table " + name);
    if (name != given) std::cerr << "house build: the table " << name << " answers to " << given << "\n";
    return t;
}

std::string HouseBuild::identity(NodusHeadlessGraph* canvas, int table) const {
    char given[1024] = {};
    if (nodus_headless_module_identity(canvas, table, given, static_cast<int32_t>(sizeof(given))) <= 0)
        throw std::runtime_error("A table of the house has no identity");
    return given;
}

NodusHeadlessGraph* HouseBuild::machine(NodusHeadlessGraph* parent, const std::string& name, int* out_table,
                                        int* out_row, const std::string& canvas_text) {
    NodusHeadlessGraph* holder_canvas = nullptr;
    if (top) {
        const int found = nodus_headless_find_place(top, ("@" + name).c_str(), &holder_canvas);
        if (found >= 0 && holder_canvas) {
            const int rows = nodus_headless_get_module_row_count(holder_canvas, found);
            for (int r = 0; r < rows; ++r)
                if (auto* child = nodus_headless_row_canvas(holder_canvas, found, r)) {
                    if (out_table) *out_table = found;
                    if (out_row) *out_row = r;
                    return child;
                }
            throw std::runtime_error("The table " + name + " is laid already and is not a machine");
        }
    }
    if (parent==house) parent=place_parent(name);
    const int holder = table(parent, name);
    const int r = row(parent, holder, kCanvasRow, nested_canvas(canvas_text.empty() ? kEmptyCanvas : canvas_text));
    auto* child = nodus_headless_row_canvas(parent, holder, r);
    if (!child) throw std::runtime_error("Missing the canvas of " + name);
    if (out_table) *out_table = holder;
    if (out_row) *out_row = r;
    return child;
}

void find_tool_rows(NodusHeadlessGraph* graph, const std::string& tool_id, std::vector<FoundRow>& out) {
    const int tables = nodus_headless_get_module_count(graph);
    for (int module = 0; module < tables; ++module) {
        const int rows = nodus_headless_get_module_row_count(graph, module);
        for (int row = 0; row < rows; ++row) {
            GP_CanvasModuleRowInfo info{};
            char id[512]{};
            if (nodus_headless_get_module_row(graph, module, row, &info, id, sizeof(id)) && same_tool(tool_id, id))
                out.push_back({graph, module, row});
            if (auto* nested = nodus_headless_row_canvas(graph, module, row)) find_tool_rows(nested, tool_id, out);
        }
    }
}

void report_non_chips(HouseBuild& h) {
    std::set<std::string> chips, python_modules;   // declared chips: a Nodus chip's row tool, a Python chip's module
    for (auto& line : h.lines_of("map_chip")) {
        std::string kind, source;
        line >> std::quoted(kind) >> std::quoted(source);
        if (kind == "python") python_modules.insert(source.substr(0, source.find(':')));
        else if (!source.empty()) chips.insert(source);
    }
    // A board's power board (latch, its flow rows, the BIOS's field rows) and its timing card's rows.
    static const std::set<std::string> board_rows{"power_latch", "flow_if", "flow_end", "flow_break", "flow_loop",
                                                  "field_init", "field_values", "board_timing_clock", "board_timing_card"};
    const auto base = [](const std::string& id) { return id.substr(0, id.find("_ver_")); };
    // A compiled law row (cpu_fabric_dispatch) is a chip compiled from a board's law, or the board's timing card.
    const auto law_id = [](NodusHeadlessGraph* graph, int module, int row) {
        std::vector<std::uint8_t> state(1 << 16);
        std::size_t size = 0;
        nodus::gpu::CpuFabricDispatchTool law;
        if (!nodus_headless_get_row_state(graph, module, row, state.data(), state.size(), &size)) return std::string();
        state.resize(size);
        MemoryInputArchive in(state);
        return law.deserialize(in) ? law.settings().id : std::string();
    };
    const auto is_chip = [&](NodusHeadlessGraph* graph, int module, int row, const std::string& tool) {
        if (chips.count(tool)) return true;
        // A law chip: compiled from a board's law (a CPU law row, or the compiled table adopted as its chip).
        if (tool == "cpu_fabric_dispatch" || tool == "nodus.fabric.dispatch.cpu")
            return law_id(graph, module, row).rfind("nodus.machine.", 0) == 0;
        if (tool.rfind("compiled_table.", 0) == 0 || tool.rfind("imported.", 0) == 0) return true;
        if (tool.rfind("nodus.machine.", 0) == 0 && tool.find(".feed.") == std::string::npos) return true;
        for (const auto& m : python_modules)
            if (!m.empty() && tool.find(m) != std::string::npos) return true;
        return false;
    };
    std::map<std::string, int> removed;
    int unnamed = 0;
    const auto name_of = [&](NodusHeadlessGraph* graph, int module) {
        try { return h.identity(graph, module); }
        catch (const std::exception&) { ++unnamed; return "(table " + std::to_string(module) + " with no identity)"; }
    };
    int tables_cut = 0, rows_cut = 0;
    std::function<void(NodusHeadlessGraph*)> walk = [&](NodusHeadlessGraph* graph) {
        const int tables = nodus_headless_get_module_count(graph);
        for (int module = 0; module < tables; ++module) {
            std::vector<std::pair<int, std::string>> tools;   // Tool rows that are not canvas rows
            bool power = false;
            for (int row = 0, rows = nodus_headless_get_module_row_count(graph, module); row < rows; ++row) {
                GP_CanvasModuleRowInfo info{};
                char id[512]{};
                if (!nodus_headless_get_module_row(graph, module, row, &info, id, sizeof(id)) || info.kind != 1) continue;
                if (auto* nested = nodus_headless_row_canvas(graph, module, row)) { walk(nested); continue; }
                const auto tool = base(id);
                if (tool == "power_latch") power = true;
                tools.push_back({row, tool});
            }
            std::vector<std::pair<int, std::string>> cut;
            for (const auto& [row, tool] : tools) {
                if (board_rows.count(tool)) continue;
                // A socket's feed rows carry the cables to the chip fitted between them: the board's, not programming.
                if (tool.rfind("nodus.law.feed.", 0) == 0 ||
                    (tool.rfind("nodus.machine.", 0) == 0 && tool.find(".feed.") != std::string::npos)) continue;
                // An object's class table holds its state (a hammer, a chair): no programming.
                if (tool == "object_class") continue;
                // Programming exists only as a chip, and a chip runs only on a powered board.
                if (power && is_chip(graph, module, row, tool)) continue;
                cut.push_back({row, tool});
            }
            if (cut.empty()) continue;
            ++tables_cut;
            std::string names;
            for (auto it = cut.rbegin(); it != cut.rend(); ++it) {
                ++removed[it->second];
                ++rows_cut;
                names = it->second + (names.empty() ? "" : " ") + names;
            }
            std::fprintf(stderr, "house build: no representation in %s%s: %s\n", name_of(graph, module).c_str(),
                         power ? "" : " (no power board)", names.c_str());
        }
    };
    walk(h.top);
    std::fprintf(stderr, "house build: %d rows of programming are not a chip on a powered board, in %d tables (reported, not removed)\n",
                 rows_cut, tables_cut);
    for (const auto& [tool, n] : removed) std::fprintf(stderr, "house build:   %5d %s\n", n, tool.c_str());
    if (unnamed) std::fprintf(stderr, "house build: %d of those tables have no identity\n", unnamed);
}

std::string HouseBuild::tool_id(const std::string& name) {
    auto& id = tool_ids[name];
    if (id.empty()) id = headless_rows::build_named(name.c_str(), library);
    return id;
}

int HouseBuild::row(NodusHeadlessGraph* canvas, int t, const std::string& name, const Bytes& settings) {
    const auto id = tool_id(name);
    if (id.empty()) throw std::runtime_error("The catalogue row " + name + " did not build");
    const int r = nodus_headless_bind_plugin_tool(canvas, t, id.c_str());
    if (r < 0) throw std::runtime_error("Cannot put the row " + name + " in its table");
    if (!settings.empty() && !nodus_headless_set_row_state(canvas, t, r, settings.data(), settings.size()))
        throw std::runtime_error("The row " + name + " refused its settings");
    return r;
}

void HouseBuild::table_class(NodusHeadlessGraph* canvas, int t, const std::string& class_text) {
    std::string text = class_text;
    std::erase(text, '\r');  // class files from the package carry Windows line ends
    if (!nodus_headless_set_module_class(canvas, t, text.c_str()))
        throw std::runtime_error("A table refused its class");
}

namespace {
template <class T> void put(Bytes& b, const T& v) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
    b.insert(b.end(), p, p + sizeof(T));
}
}  // namespace

Bytes latch_settings(std::uint32_t mode, double on_volts, double off_volts, std::uint32_t good_turns, bool was_on) {
    if (mode > 3 || !(on_volts > off_volts) || off_volts < 0) throw std::runtime_error("Invalid power latch settings");
    Bytes b;   // power_latch.cpp: 'NPWL' v1, mode, on, off, good turns, latched, was on, good count, supply
    put(b, 0x4C57504Eu); put(b, 1u); put(b, mode); put(b, on_volts); put(b, off_volts); put(b, good_turns);
    put(b, 0u); put(b, was_on ? 1u : 0u); put(b, 0u); put(b, 0.0);
    return b;
}

Bytes on_mains() { return latch_settings(0, 85., 60., 2); }
// A power switch row's settings (power_switch.cpp: 'NPSW' v1): the rocker's position, and no volts yet.
Bytes switch_settings(bool closed, double initial_line) {
    Bytes b;
    const auto put = [&](const auto& v) {
        const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
        b.insert(b.end(), p, p + sizeof(v));
    };
    put(std::uint32_t(0x5753504Eu)); put(std::uint32_t(1)); put(std::uint32_t(closed)); put(initial_line);
    return b;
}

std::optional<bool> rear_rocker(const HouseBuild& h, const std::string& owner) {
    std::optional<bool> on;
    for (auto& line : h.lines_of("face_control")) {
        std::string placement, identity, label, machine, action;
        if (!(line >> std::quoted(placement) >> std::quoted(identity) >> std::quoted(label) >> std::quoted(machine) >>
              std::quoted(action)) || machine != "power" || placement != owner)
            continue;
        if (action != "on" && action != "off") throw std::runtime_error("Invalid rear rocker position on " + identity);
        on = on.value_or(true) && action == "on";   // a machine with two rockers is on only with both
    }
    return on;
}

std::string rocker_board(const HouseBuild& h, const std::string& owner) {
    if (h.has("house_power_kernel")) {
        for (auto& line : h.lines_of("map_compute_board")) {
            std::string board, tool, supply;
            if (line >> std::quoted(board) >> std::quoted(tool) >> supply && supply == "mains" &&
                board.substr(0, board.rfind('/')) == owner) return board;
        }
        for (auto& line : h.lines_of("map_material_library")) {
            std::string board;
            if (line >> std::quoted(board) && board.substr(0, board.rfind('/')) == owner) return board;
        }
    }
    for (auto& line : h.lines_of("map_blank_power")) {
        std::string floor, ups;
        if (line >> std::quoted(floor) >> std::quoted(ups) && owner == ups) return ups + "/Output switch";
    }
    for (auto& line : h.lines_of("map_bench_factory_power")) {
        std::string floor, ups, winder;
        if (!(line >> std::quoted(floor) >> std::quoted(ups) >> std::quoted(winder))) continue;
        if (owner == winder || owner == winder + "/chassis") return winder + "/Cable relaxer";
        if (owner == ups || owner == ups + "/chassis") return ups + "/Utility rocker";
    }
    if (owner.ends_with("/chassis")) {
        const auto instrument = owner.substr(0, owner.size() - std::string_view("/chassis").size());
        for (auto& line : h.lines_of("map_bench")) {
            std::string bench;
            if (line >> std::quoted(bench) && instrument.starts_with(bench + "/") &&
                nodus_headless_find_place(h.top, ("@" + instrument).c_str(), nullptr) >= 0)
                return instrument;
        }
    }
    // The lines whose first word is a mains-fed board that build_offices lays as a table of that same identity, and the
    // Resident, whose supply feeds its receiver's table.
    for (const char* key : {"map_sheet_motion", "map_panel_order", "map_assembler_job", "map_freight_board", "map_hal_panel", "map_resident_rack", "map_dyno_cell"})
        for (auto& line : h.lines_of(key)) {
            std::string board;
            if (!(line >> std::quoted(board))) continue;
            const auto slash = board.rfind('/');
            if (slash != std::string::npos && board.compare(0, slash, owner) == 0 && slash == owner.size())
                return std::string_view(key) == "map_resident_rack" ? board + ".nn_input" : board;
        }
    for (auto& line : h.lines_of("map_chip_machine")) {
        std::string unit, board;
        if (line >> std::quoted(unit) >> std::quoted(board) && unit == owner) return board;
    }
    // The creature view's switch: behind it is its own rack's battery (build_creature_view).
    for (auto& line : h.lines_of("map_creature_view")) {
        std::string rack, board;
        if (line >> std::quoted(rack) >> std::quoted(board) && board == owner + "/card") return board;
    }
    // A network player's rocker is on the board that plays: without it the network has nothing to answer.
    for (auto& line : h.lines_of("map_avatar_learning")) {
        std::string identity, carrier;
        if (line >> std::quoted(identity) >> std::quoted(carrier) && carrier.substr(0, carrier.rfind('/')) == owner)
            return carrier + "/game controls";
    }
    return {};
}

std::vector<RockerCircuit> rocker_circuits(const HouseBuild& h) {
    std::vector<RockerCircuit> circuits;
    const auto add = [&](const std::string& owner, const std::string& board, std::vector<std::string> tables) {
        if (const auto closed = rear_rocker(h, owner)) circuits.push_back({owner, board, std::move(tables), *closed});
    };
    const auto boards = [&](const char* key, const std::function<std::vector<std::string>(const std::string&)>& tables) {
        for (auto& line : h.lines_of(key)) {
            std::string board;
            if (line >> std::quoted(board) && board.rfind('/') != std::string::npos)
                add(board.substr(0, board.rfind('/')), board, tables(board));
        }
    };
    const auto itself = [](const std::string& board) { return std::vector{board}; };
    if (h.has("map_video_matrix")) boards("map_video_lab_tv", [](const auto& b) { return std::vector{b + " screen input"}; });
    // The Room edit card's own table runs only when it is asked something, so its rocker is on a table beside it.
    boards("map_edit_clearance", [](const auto& b) { return std::vector{b + " mains", b}; });
    boards("map_walk_ai", itself);
    boards("map_go_to", itself);
    if (h.has("map_av_dish")) boards("map_antenna_driver", itself);   // without a dish the mast is the player's own radio
    boards("map_photo_desk", [](const auto& b) { return std::vector{b, b + " album"}; });
    boards("map_photo_rack", itself);
    if (h.has("house_power_kernel")) {
        // Use the House's fitted rack outlets for the two view machines. A standalone venue can still supply its own.
        std::set<std::string> seated;
        for (auto& line : h.lines_of("house_power_rack_outlet")) {
            int index;
            std::string owner;
            if (line >> index >> std::quoted(owner)) seated.insert(std::move(owner));
        }
        // Fabricator-fitted compute boards take the strip's solved voltage through the chassis rocker.
        // Multiple boards in one chassis share that one switch and outlet.
        std::map<std::string, std::vector<std::string>> compute;
        const auto fit_compute = [&](const std::string& board, bool capture = false) {
            const auto owner = board.substr(0, board.rfind('/'));
            if (!seated.contains(owner) || !rear_rocker(h, owner))
                throw std::runtime_error(board + ": the compute board needs its fitted rack outlet and rear rocker");
            auto& tables = compute[owner];
            tables.push_back(board);
            if (capture) tables.push_back(board + " Still capture");
        };
        for (auto& line : h.lines_of("map_compute_board")) {
            std::string board, tool, supply;
            if (line >> std::quoted(board) >> std::quoted(tool) >> supply && supply == "mains")
                fit_compute(board, tool == "nodus.studio.hdr");
        }
        for (auto& line : h.lines_of("map_material_library")) {
            std::string board;
            if (line >> std::quoted(board) && seated.contains(board.substr(0, board.rfind('/')))) fit_compute(board);
        }
        for (auto& [owner, tables] : compute) {
            const auto first = tables.front();
            add(owner, first, std::move(tables));
        }
        for (auto& line : h.lines_of("map_view_rack")) {
            std::string camera, filter;
            if (!(line >> std::quoted(camera) >> std::quoted(filter))) continue;
            for (const auto& board : {camera, filter}) {
                const auto owner = board.substr(0, board.rfind('/'));
                if (!seated.contains(owner) || !rear_rocker(h, owner))
                    throw std::runtime_error(board + ": the House view board needs its fitted rack outlet and rear rocker");
                if (board == camera) add(owner, board, {board});
                else add(owner, board, {board, board + " visibility chip", "Emissive importance"});
            }
        }
    }
    boards("map_video_lab_vcr", [](const auto& b) {
        return std::vector{b + " mains", b + "/DVI", b + "/Capture", b + "/Refinement",
                           b + "/Remote decision", b + "/Places", b + "/Decision clock"};
    });
    for (auto& line : h.lines_of("map_fabricator")) {
        std::string owner;
        if (line >> std::quoted(owner) && rocker_board(h, owner).empty())
            add(owner, owner + "/output", {owner + "/output", owner + "/marks", owner + "/jobs"});
    }
    return circuits;
}

std::optional<RockerCircuit> rocker_circuit(const HouseBuild& h, const std::string& table) {
    for (auto& c : rocker_circuits(h))
        if (std::ranges::find(c.tables, table) != c.tables.end()) return c;
    return {};
}

int HouseBuild::machine_power_board(NodusHeadlessGraph* canvas, int t, const std::string& name, const Bytes& otherwise,
                                    const std::vector<std::pair<std::string, Bytes>>& bios) {
    const auto circuit = rocker_circuit(*this, name);
    if (!circuit) return power_board(canvas, t, otherwise, bios);
    const bool first = std::ranges::none_of(circuit->tables, [&](const auto& other) {
        NodusHeadlessGraph* where = nullptr;
        return other != name && nodus_headless_find_place(top, ("@" + other).c_str(), &where) >= 0;
    });
    if (first) row(canvas, t, "power_switch", switch_settings(circuit->closed));
    return power_board(canvas, t, on_mains(), bios);
}

std::string mains_source(HouseBuild& h, const std::string& board) {
    const auto port = studio::machines::HousePowerDelivery::port_for(board);
    const std::function<std::string(NodusHeadlessGraph*)> look = [&](NodusHeadlessGraph* graph) -> std::string {
        for (int t = 0; t < nodus_headless_get_module_count(graph); ++t)
            for (int r = 0; r < nodus_headless_get_module_row_count(graph, t); ++r)
                if (auto* nested = nodus_headless_row_canvas(graph, t, r)) {
                    for (int k = 0; k < nodus_headless_canvas_port_count(nested); ++k) {
                        char name[512]{};
                        int direction{}, contact{}, up{};
                        if (nodus_headless_canvas_port_at(nested, k, name, sizeof(name), &direction, &contact, &up) &&
                            direction == GP_CANVAS_PORT_OUT && port == name) return h.identity(graph, t);
                    }
                    if (auto source = look(nested); !source.empty()) return source;
                }
        return {};
    };
    return look(h.top);
}

void wire_rocker_circuits(HouseBuild& h) {
    const std::string volts = "bytes " + std::to_string(sizeof(double)) + " slots 2 keep 2 empty skip";
    for (const auto& c : rocker_circuits(h)) {
        std::vector<std::string> standing;
        for (const auto& table : c.tables) {
            NodusHeadlessGraph* where = nullptr;
            if (nodus_headless_find_place(h.top, ("@" + table).c_str(), &where) >= 0) standing.push_back(table);
        }
        if (standing.empty()) continue;   // a machine that has nothing of its own running
        const auto source = mains_source(h, c.board);
        if (source.empty()) throw std::runtime_error(c.owner + ": no placed mains supply for its rear rocker");
        const auto& first = standing.front();
        h.cable("@" + source + ".*:" + studio::machines::HousePowerDelivery::port_for(c.board) + " > @" + first + ".power_switch:line", volts);
        if (standing.size() > 1) h.split(first, "power_switch", {"load"}, sizeof(double), false, true);
        for (const auto& table : standing) h.cable("@" + first + ".power_switch:load > @" + table + ".power_latch:supply", volts);
        if (const auto paddle = h.paddles.find(c.owner); paddle != h.paddles.end())
            h.cable(paddle->second + " > @" + first + ".power_switch:paddle", "bytes " + std::to_string(sizeof(std::int32_t)) + " slots 8 empty skip");
    }
}

void carry_paddles(HouseBuild& h, Carry& c, bool restore) {
    const std::string key = "paddle ";
    if (!restore) for (const auto& [owner, port] : h.paddles) c.put(key + owner, port);
    else for (const auto& [name, port] : c.values) if (name.starts_with(key)) h.paddles[name.substr(key.size())] = port;
}

int HouseBuild::flow(NodusHeadlessGraph* canvas, int t, const std::string& kind, const std::string& condition,
                     std::uint32_t expect) {
    return row(canvas, t, kind, flow_state(condition, expect));
}

Bytes flow_state(const std::string& condition, std::uint32_t expect,
                 const std::vector<std::pair<std::string, std::string>>& initial_commits) {
    Bytes b;   // flow_row.h: 'NFLW' v1, condition, expect, case, loop, commits.
    put(b, 0x574C464Eu); put(b, 1u); put(b, std::uint32_t(condition.size()));
    b.insert(b.end(), condition.begin(), condition.end());
    put(b, expect); put(b, 0.0); put(b, 0u);
    put(b, std::uint32_t(initial_commits.size()));
    for (const auto& [destination, source] : initial_commits) {
        for (const auto* field : {&destination, &source}) {
            put(b, std::uint32_t(field->size()));
            b.insert(b.end(), field->begin(), field->end());
        }
    }
    put(b, 0u);  // No commits on the loop's back edge.
    return b;
}

int HouseBuild::power_board(NodusHeadlessGraph* canvas, int t, const Bytes& latch,
                            const std::vector<std::pair<std::string, Bytes>>& bios) {
    row(canvas, t, "power_latch", latch);
    flow(canvas, t, "flow_break", "powered", 0);
    flow(canvas, t, "flow_if", "boot", 1);
    for (const auto& [name, settings] : bios) row(canvas, t, name, settings);
    return flow(canvas, t, "flow_end") + 1;
}

namespace {
// A cable end "<place>.<row>:<port>" names its row by index or '*'; the builder names it by its tool's id. This turns the
// tool id into the row's index in the table at <place> (the first row of that tool), so the cable can be laid.
std::string numbered_end(NodusHeadlessGraph* top, HouseBuild& h, const std::string& end) {
    const auto at = end.find('@');
    const auto colon = end.rfind(':');
    const auto dot = colon == std::string::npos ? std::string::npos : end.rfind('.', colon);
    if (at == std::string::npos || dot == std::string::npos) return end;
    const std::string row_text = end.substr(dot + 1, colon - dot - 1);
    if (row_text.empty() || row_text == "*" || row_text == "stack" ||
        row_text.find_first_not_of("0123456789") == std::string::npos)
        return end;
    NodusHeadlessGraph* canvas = nullptr;
    const int table = nodus_headless_find_place(top, end.substr(at, dot - at).c_str(), &canvas);   // "@<identity>"
    if (table < 0 || !canvas) return end;
    // A catalogue row's name maps to its loaded tool's id (built from the row cache if this process has not built it).
    std::string tool;
    if (std::filesystem::is_regular_file(std::filesystem::path(NODUS_REPO_ROOT) / "module_library" / "source" / "tools" /
                                         (row_text + ".cpp")))
        tool = h.tool_id(row_text);
    const int rows = nodus_headless_get_module_row_count(canvas, table);
    for (int row = 0; row < rows; ++row) {
        GP_CanvasModuleRowInfo info{};
        char id[512]{};
        // A row's id is its loaded tool's id; the builder names it by its catalogue name, which maps to that id.
        if (nodus_headless_get_module_row(canvas, table, row, &info, id, sizeof(id)) &&
            (row_text == id || same_tool(tool, id)))
            return end.substr(0, dot + 1) + std::to_string(row) + end.substr(colon);
    }
    if (const auto held = h.job_rows.find({canvas, table, row_text}); held != h.job_rows.end())
        return end.substr(0, dot + 1) + std::to_string(held->second) + end.substr(colon);
    return end;
}
}  // namespace

void HouseBuild::cable(const std::string& pair, const std::string& contract) {
    int kind = 0;
    char error[512] = {};
    std::string laid = pair;
    const auto split = pair.find(" > ");
    if (split != std::string::npos && pair.starts_with('@')) {
        // Out of a port that is split: from the split's next output instead.
        const auto colon = pair.rfind(':', split);
        const auto dot = colon == std::string::npos ? colon : pair.rfind('.', colon);
        if (dot != std::string::npos) {
            const auto place = pair.substr(1, dot - 1), row = pair.substr(dot + 1, colon - dot - 1), port = pair.substr(colon + 1, split - colon - 1);
            for (auto [at, end] = splits.equal_range(place); at != end; ++at) {
                auto& s = at->second;
                if ((row != "*" && row != s.row) || !s.names.contains(port)) continue;
                if (s.used == 8) throw std::runtime_error("The split of " + pair.substr(0, split) + " has no output left");
                return cable("@" + s.table + ".port_split:" + std::to_string(++s.used) + pair.substr(split), contract);
            }
        }
    }
    if (split != std::string::npos)
        laid = numbered_end(top, *this, pair.substr(0, split)) + " > " + numbered_end(top, *this, pair.substr(split + 3));
    if (nodus_headless_lay_cable(top, laid.c_str(), contract.c_str(), &kind, error, sizeof(error)) < 0 && kind != 2)
        throw std::runtime_error("Cannot lay the cable " + pair + ": " + error);
}

void HouseBuild::split_table(NodusHeadlessGraph* canvas, const std::string& name, std::uint32_t bytes, bool tensors, bool newest) {
    const int t = table(canvas, name);
    row(canvas, t, "port_split", saved(PortSplitSettings{bytes, split_outputs, tensors, newest}));
    if (!nodus_headless_set_module_empty_input(canvas, t, 1)) throw std::runtime_error("Cannot clock " + name);
}
void HouseBuild::split(const std::string& place, const std::string& row, const std::vector<std::string>& names, std::uint32_t bytes,
                       bool tensors, bool newest) {
    for (auto [at, end] = splits.equal_range(place); at != end; ++at)
        if (at->second.row == row && !names.empty() && at->second.names.contains(names.front())) return;
    NodusHeadlessGraph* canvas = nullptr;
    if (names.empty() || nodus_headless_find_place(top, ("@" + place).c_str(), &canvas) < 0 || !canvas)
        throw std::runtime_error("No table " + place + " to split a port of");
    const auto name = place + "/split " + row + " " + names.front();
    split_table(canvas, name, bytes, tensors, newest);
    cable("@" + place + "." + row + ":" + names.front() + " > @" + name + ".port_split:0",
          "bytes " + std::to_string(bytes) + (newest ? " slots 2" : " slots 64") + (tensors ? " type abstract-tensor dtype 16" : "") + " empty skip");
    splits.emplace(place, Split{row, name, {names.begin(), names.end()}, 0});
}

void HouseBuild::report_doubled_cables() const {
    std::map<std::tuple<NodusHeadlessGraph*, int, int>, int> cables;
    const std::function<void(NodusHeadlessGraph*)> look = [&](NodusHeadlessGraph* g) {
        for (int e = 0; e < nodus_headless_get_edge_count(g); ++e) {
            GP_CanvasEdgeDesc d{};
            int32_t type = 0;
            if (nodus_headless_get_edge(g, e, &d, &type) && d.a_module >= 0) ++cables[{g, d.a_module, d.a_contact_idx}];
        }
        for (int m = 0; m < nodus_headless_get_module_count(g); ++m)
            for (int r = 0; r < nodus_headless_get_module_row_count(g, m); ++r)
                if (auto* child = nodus_headless_row_canvas(g, m, r)) look(child);
    };
    look(top);
    for (int w = 0; w < nodus_headless_wire_count(top); ++w) {
        NodusHeadlessGraph *a = nullptr, *b = nullptr;
        int32_t am = -1, ac = -1, bm = -1, bc = -1;
        if (nodus_headless_wire_ends(top, w, &a, &am, &ac, &b, &bm, &bc)) ++cables[{a, am, ac}];
    }
    for (const auto& [from, count] : cables) {
        const auto& [g, m, contact] = from;
        if (count < 2 || contact < GP_CANVAS_ROW_PORT_CONTACT_BASE) continue;
        char place[512]{};
        nodus_headless_place_of(g, m, place, sizeof(place));
        std::cerr << "house build: DOUBLED " << place << " contact " << contact << " has " << count
                  << " cables and only the first carries anything (HouseBuild::split)\n";
    }
}

}  // namespace house_build

namespace {

// The saved coop's cables were cut for the hens alone: every cable of whole poses out of the flock holds one round of all the bodies.
void hold_poses(NodusHeadlessGraph* canvas, int flock, std::uint64_t bodies) {
    const auto slots = static_cast<std::int32_t>(std::bit_ceil(bodies) * 2);
    for (int e = 0; e < nodus_headless_get_edge_count(canvas); ++e) {
        GP_CanvasEdgeDesc ends{};
        std::int32_t type{};
        NodusCableContract cable{};
        if (!nodus_headless_get_edge(canvas, e, &ends, &type) || ends.a_module != flock || !nodus_headless_get_edge_contract(canvas, e, &cable) ||
            cable.fifo.token_bytes != sizeof(studio::machines::WalkEdit) || (cable.fifo.slots >= slots && !cable.fifo.top_k)) continue;
        cable.fifo.slots = std::max<int>(cable.fifo.slots, slots);
        cable.fifo.top_k = 0;
        if (!nodus_headless_set_edge_contract(canvas, e, &cable)) throw std::runtime_error("Cannot widen the mounted flock's poses");
    }
}

void place_flock(house_build::HouseBuild& build) {
    // map_flock_bodies <first pose> <numbers in the world> <yard z> <yard drop>, then <count> <grown kg> <least kg> of each kind.
    studio::machines::ChickenFlockSettings life;
    for (auto& line : build.lines_of("map_flock_bodies")) {
        line >> life.others_pose >> life.world >> life.yard_z >> life.yard_drop;
        for (studio::machines::ChickenFlockSettings::Kind kind; line >> kind.count >> kind.stock >> kind.least;) life.others.push_back(kind);
        if (life.others.empty()) throw std::runtime_error("Invalid mounted flock bodies");
    }
    for (auto& placement : build.lines_of("map_flock_placement")) {
        std::string table;
        std::array<double, 3> origin{};
        if (!(placement >> std::quoted(table) >> origin[0] >> origin[1] >> origin[2]))
            throw std::runtime_error("Invalid mounted flock placement");
        NodusHeadlessGraph* canvas = nullptr;
        const int module = nodus_headless_find_place(build.top, ("@" + table).c_str(), &canvas);
        if (module < 0 || !canvas) throw std::runtime_error("Cannot find the mounted flock " + table);
        for (const char* tool : {"chicken_flock_in", "chicken_flock_out"}) {
            std::vector<house_build::FoundRow> rows;
            house_build::find_tool_rows(canvas, tool, rows);
            if (rows.size() != 1 || rows.front().graph != canvas || rows.front().table != module)
                throw std::runtime_error("Cannot find the mounted flock's " + std::string(tool));
            const auto row = rows.front().row;
            std::size_t size = 0;
            nodus_headless_get_row_state(canvas, module, row, nullptr, 0, &size);
            std::vector<std::uint8_t> bytes(size);
            if (!nodus_headless_get_row_state(canvas, module, row, bytes.data(), bytes.size(), &size))
                throw std::runtime_error("Cannot read the mounted flock placement");
            MemoryInputArchive data(bytes);
            studio::machines::ChickenFlockSettings settings;
            if (!settings.deserialize(data)) throw std::runtime_error("Invalid mounted flock settings");
            settings.origin = origin;
            if (std::string_view(tool) == "chicken_flock_out" && !life.others.empty()) {
                settings.others = life.others;
                settings.others_pose = life.others_pose;
                settings.world = life.world;
                settings.yard_z = life.yard_z;
                settings.yard_drop = life.yard_drop;
                if (!settings.valid()) throw std::runtime_error("The mounted flock's bodies are not its agents");
            }
            const auto state = house_build::saved(settings);
            if (!nodus_headless_set_row_state(canvas, module, row, state.data(), state.size()))
                throw std::runtime_error("Cannot place the mounted flock");
            if (std::string_view(tool) == "chicken_flock_out" && !life.others.empty()) hold_poses(canvas, module, settings.agents);
        }
    }
}

void save_map(NodusHeadlessGraph* map, const char* destination, const char* map_builder) {
    auto row_builder = std::filesystem::absolute(map_builder).parent_path() / "nodus_row_build";
#if defined(_WIN32)
    row_builder += ".exe";
#endif
    char why[512]{};
    if (nodus_headless_fuse_itself(map, NODUS_REPO_ROOT, row_builder.generic_string().c_str(), nullptr, why, sizeof(why)) < 0)
        throw std::runtime_error(std::string("Cannot configure automatic map fusing: ") + why);
    if (!nodus_headless_save_file(map, destination))
        throw std::runtime_error(std::string("Cannot save map ") + destination);
}

void mount_saved_objects(house_build::HouseBuild& build) {
    for (auto& mount : build.lines_of("map_mount_canvas")) {
        std::string name, file;
        if (!(mount >> std::quoted(name) >> std::quoted(file)) || name.empty() || file.empty())
            throw std::runtime_error("A mounted canvas needs a name and a saved file");
        if (nodus_headless_find_place(build.top, ("@" + name).c_str(), nullptr) >= 0)
            throw std::runtime_error("Duplicate mounted object " + name);
        const auto source = build.packaged(file);
        auto* child = build.machine(build.house, name);
        if (!nodus_headless_load_file(child, source.string().c_str()))
            throw std::runtime_error("Cannot mount " + source.string());
    }
}

void mount_in_saved_map(const char* map, const char* declaration, const char* destination) {
    namespace fs = std::filesystem;
    if (fs::exists(destination) || fs::exists(std::string(destination) + ".modules"))
        throw std::runtime_error("Mounting an object requires a new output canvas");
    const std::unique_ptr<NodusHeadlessGraph, decltype(&nodus_headless_destroy)>
        root(nodus_headless_create(), nodus_headless_destroy);
    if (!root || !nodus_headless_load_file(root.get(), map))
        throw std::runtime_error(std::string("Cannot load map ") + map);
    house_build::HouseBuild build;
    build.top = build.house = root.get();
    build.package = fs::absolute(declaration).parent_path();
    build.library = fs::path(NODUS_REPO_ROOT) / "module_library";
    build.home = fs::absolute(destination).parent_path();
    if (nodus_headless_find_place(root.get(), "@House", nullptr) >= 0)
        build.house = build.machine(root.get(), "House");
    std::ifstream input(declaration);
    if (!input) throw std::runtime_error(std::string("Cannot read ") + declaration);
    for (std::string line; std::getline(input, line);) {
        std::istringstream record(line);
        std::string key, value;
        if (!(record >> key)) continue;
        if (key != "map_mount_canvas" && key != "map_cable")
            throw std::runtime_error("Unexpected object mount declaration " + key);
        std::getline(record >> std::ws, value);
        build.lines.emplace(key, value);
        build.ordered.emplace_back(key, value);
    }
    if (!build.has("map_mount_canvas")) throw std::runtime_error("No object to mount");
    mount_saved_objects(build);
    for (auto& record : build.lines_of("map_cable")) {
        std::string pair, contract;
        if (!(record >> std::quoted(pair) >> std::quoted(contract)))
            throw std::runtime_error("Invalid object mount cable");
        build.cable(pair, contract);
    }
    if (!nodus_headless_save_file(root.get(), destination))
        throw std::runtime_error(std::string("Cannot save map ") + destination);
}

using studio::machines::MapRegionBounds;

MapRegionBounds read_region_bounds(std::istream& line) {
    MapRegionBounds bounds;
    for (double& coordinate : bounds.minimum) line >> coordinate;
    for (double& coordinate : bounds.maximum) line >> coordinate;
    if (!line || !bounds.valid() || !(line >> std::ws).eof())
        throw std::runtime_error("Invalid map bounds");
    return bounds;
}

void lay_blank_regions(house_build::HouseBuild& build) {
    if (!build.has("map_place")) return;
    build.read_places();
    auto* map = build.machine(build.house, build.map_identity);
    studio::machines::MapRegions regions;
    for (auto& line : build.lines_of("map_place")) {
        std::string name;
        line >> std::quoted(name);
        const auto bounds = read_region_bounds(line);
        if (bounds.minimum == bounds.maximum) throw std::runtime_error("A map region needs at least one extent");
        regions.emplace_back(name, bounds);
    }
    std::map<std::string, NodusHeadlessGraph*> placed;
    const auto lay = [&](auto&& self, const std::string& name) -> NodusHeadlessGraph* {
        if (const auto known = placed.find(name); known != placed.end()) return known->second;
        const auto& bounds = std::ranges::find(regions, name, &decltype(regions)::value_type::first)->second;
        studio::machines::MapRegions enclosing;
        for (const auto& [other, outer] : regions)
            if (outer.strictly_contains(bounds)) enclosing.emplace_back(other, outer);
        const auto parent = studio::machines::map_region_parent(enclosing, bounds);
        auto* canvas = parent.empty() ? map : self(self, parent);
        const int table = build.table(canvas, name);
        build.bind_place(canvas, table, name);
        build.table_class(canvas, table, "nodus.table-class.v1\nclass MapRegion\nfield minimum float64 3\nfield maximum float64 3\n");
        for (const auto& [field, point] : {std::pair{"minimum", &bounds.minimum}, std::pair{"maximum", &bounds.maximum}}) {
            std::uint64_t count{};
            const char* storage{};
            auto* target = nodus_headless_module_object_field(canvas, table, field, &count, &storage);
            if (!target || count != point->size() || !storage || std::string_view(storage) != "float64")
                throw std::runtime_error("Invalid map region table");
            std::memcpy(target, point->data(), sizeof(*point));
        }
        auto* child = nodus_headless_row_canvas(canvas, table, 0);
        if (!child) throw std::runtime_error("Cannot open map region " + name);
        placed.emplace(name, child);
        return child;
    };
    for (const auto& region : regions) lay(lay, region.first);
    for (auto& line : build.lines_of("map_placement_bounds")) {
        std::string owner;
        if (!(line >> std::quoted(owner)) || owner.empty() || owner == build.map_identity)
            throw std::runtime_error("Invalid bounded map placement");
        const auto bounds = read_region_bounds(line);
        const auto parent = studio::machines::containing_region(regions, bounds);
        if (!parent.empty() && !build.bounded_placement_rooms.emplace(owner, parent).second)
            throw std::runtime_error("Duplicate bounded map placement " + owner);
    }
}

void save_blank_map(house_build::HouseBuild& build, const char* destination, const char* map_builder) {
    // A map starts from the existing walker, with just the declarations this mode uses.
    static const std::set<std::string> keys{
        "map_machine", "map_walk_board", "physics", "input", "output", "surface",
        "poses", "minimum", "maximum", "camera", "controls", "box", "map_mount_canvas",
        "map_flock_placement", "map_flock_bodies", "map_native_head_peer", "map_blueprint", "map_view_rack", "map_compute_rack",
        "map_compute_board", "map_compute_worker", "map_compute_orders", "map_compute_fiber", "map_phong_target_fps",
        "map_record_geometry", "map_compute_cable_kernel", "map_compute_cable_meter",
        "map_cable", "map_joystick_reader", "map_av_dish", "map_video_matrix", "sun", "map_creature_view", "map_living", "map_plants", "map_plant_law", "map_plant_segment",
        "face_control", "door", "hinge", "cabinet_leaf",
        "map_graph_light", "map_running_services", "map_portal_door", "map_visitor_seat", "map_projectile_trigger_board", "map_level_camera", "map_level_shot",
        "map_machine_capsule", "map_chip_machine", "map_rack_strip", "map_chip_cable", "map_chip_control", "map_chip_timing", "timing_crystal",
        "map_occupancy", "map_occupant", "map_place", "map_surface", "map_edge", "map_chip",
        "map_spawn", "map_seed", "map_read", "map_placement_bounds",
        "map_player_journeys", "map_retain_player_inventory", "map_inventory_board", "map_player_seat_board",
        "map_player_rack", "map_player_permission",
        "map_object_class", "map_object", "map_object_store", "map_unit",
        "inventory_part", "inventory_portable", "inventory_worn", "map_item_release", "inventory_game_item",
        "inventory_chassis", "inventory_chassis_poses", "inventory_service", "inventory_fixed_service",
        "map_wired_head", "map_wired_hand_lead", "map_hidden_pose", "map_blank_service_rack", "map_blank_power", "map_developer_item", "map_developer_catalogue", "map_developer_slot", "map_stock_pile", "map_blank_rack_line", "panel_screen", "map_terminal", "terminal_widget", "map_bench", "map_phosphor", "map_bench_scalar", "map_face_photo", "map_render_job", "map_rack_photo", "map_photo_base", "map_photo_key", "map_photo_state", "map_bnc_stock", "map_bnc_jack", "map_bnc_mesh", "map_bench_factory_power",
    };
    for (const auto& [key, value] : build.ordered)
        if (!keys.contains(key)) throw std::runtime_error("Unexpected blank map declaration " + key);
    if (build.lines.count("surface") != 1 || build.lines.count("map_machine") != 1 ||
        build.lines.count("map_walk_board") != 1)
        throw std::runtime_error("A blank map needs one support surface and one Walk / Collide board");

    const bool wired = build.has("map_wired_head");
    if (!wired && build.has("map_wired_hand_lead"))
        throw std::runtime_error("Native hand ribbons require a wired head");
    if (wired && (build.lines.count("map_wired_head") != 1 || !build.has("map_native_head_peer") ||
                  !build.has("map_blank_service_rack") || build.has("map_av_dish")))
        throw std::runtime_error("A Blank wired head needs its fitted service rack and a native peer");
    if (build.has("map_blank_service_rack")) {
        std::set<std::string> fitted;
        for (auto& record : build.lines_of("map_placement_bounds")) {
            std::string machine;
            if (record >> std::quoted(machine)) fitted.insert(std::move(machine));
        }
        for (const char* key : {"map_compute_board", "map_video_matrix"}) {
            for (auto& record : build.lines_of(key)) {
                std::string machine;
                if (!(record >> std::quoted(machine)) || !fitted.contains(machine))
                    throw std::runtime_error("Blank render rack has no fitted machine for " + machine);
            }
        }
        if (wired) {
            auto readers = build.lines_of("map_joystick_reader");
            std::string reader, io;
            if (readers.size() != 1 || !(readers.front() >> std::quoted(reader) >> std::quoted(io)) ||
                !fitted.contains(reader.substr(0,reader.rfind('/'))) ||
                !fitted.contains(io.substr(0,io.rfind('/'))) || build.lines.count("map_video_matrix") != 1)
                throw std::runtime_error("A Blank wired head needs fitted Game I/O, Joystick Reader, and Video Mixer");
        }
        for (auto& record : build.lines_of("map_compute_fiber")) {
            std::string writer, reader, output, input, cable;
            int slots{};
            if (!(record >> std::quoted(writer) >> std::quoted(reader) >> slots >>
                  std::quoted(output) >> std::quoted(input) >> std::quoted(cable)) ||
                cable.empty() || !fitted.contains(cable.substr(0, cable.rfind('/'))))
                throw std::runtime_error("Blank render rack has no fitted fiber from " + writer + " to " + reader);
        }
    }

    const std::unique_ptr<NodusHeadlessGraph, decltype(&nodus_headless_destroy)>
        root(nodus_headless_create(), nodus_headless_destroy);
    if (!root) throw std::runtime_error("Cannot create the blank map canvas");
    build.top = build.house = root.get();
    const bool playable = build.has("map_native_head_peer");
    const bool player_state = build.has("map_player_journeys");
    if (player_state && (!build.has("map_occupancy") || !build.has("map_inventory_board") ||
                         !build.pather_installed()))
        throw std::runtime_error("Blank player journeys need the map register, inventory board and Pather");
    if (player_state) {
        if (!build.has("map_object_store") || !build.has("map_object_class") || !build.has("map_object"))
            throw std::runtime_error("A player map requires a fitted Object Library and registered instances");
        build.read_places();
        nodus::machine::set_adoption_library((build.library / "products" / "house" / "machine-tables").string());
        house_build::build_map_machine(build);
    }
    if (!player_state) lay_blank_regions(build);
    if (playable) house_build::build_blank_server_ring(build);
    if (playable) house_build::build_compute(build);
    house_build::build_walk(build);
    if (player_state && !playable) house_build::build_player_state(build);

    mount_saved_objects(build);
    place_flock(build);
    house_build::build_plants(build);
    if (playable) {
        house_build::build_benches(build);
        house_build::build_play_boundary(build);
        house_build::build_blank_power(build);      // before the machines that hang on its outlet
        house_build::build_running_services(build);
        house_build::build_portal_door(build);
        house_build::build_chip_machines(build);
        house_build::cable_equipment_poses(build);
        house_build::build_blank_graph_board(build);
        house_build::build_geometry_record(build);
        if (player_state) house_build::build_player_state(build);
        else house_build::build_blank_inventory(build);
        house_build::build_creature_view(build);
        house_build::wire_blank_power(build);
        house_build::build_cables(build);
        auto peer = std::filesystem::path(destination);
        peer.replace_extension(".head.canvas");
        house_build::build_device_peer(build, peer);
    } else if (player_state) {
        house_build::build_cables(build);
    }
    save_map(root.get(), destination, map_builder);
}

}  // namespace

int main(int argc, char** argv) {
    using namespace house_build;
    if (argc == 5 && std::string_view(argv[1]) == "--mount-object") {
        try {
            mount_in_saved_map(argv[2], argv[3], argv[4]);
            return 0;
        } catch (const std::exception& error) {
            std::fprintf(stderr, "object mount refused: %s\n", error.what());
            return 1;
        }
    }
    const std::string_view mode = argc == 6 ? argv[5] : "";
    if (argc != 5 && !(argc == 6 && (mode == "--network-head" || mode == "--blank-map" || mode == "--bench"))) {
        std::fprintf(stderr, "usage: nodus_house_build <scene file> <package folder> <module library root> <out canvas> [--network-head | --blank-map | --bench]\n");
        std::fprintf(stderr, "       nodus_house_build --mount-object <saved map> <mount declarations> <new canvas>\n");
        return 2;
    }
    try {
        HouseBuild h;
        h.package = argv[2];
        h.library = argv[3];
        h.home = std::filesystem::absolute(std::filesystem::path(argv[4])).parent_path();
        std::ifstream scene(argv[1]);
        if (!scene) throw std::runtime_error(std::string("Cannot read ") + argv[1]);
        for (std::string line; std::getline(scene, line);) {
            std::istringstream s(line);
            std::string key;
            if (!(s >> key) || (mode == "--blank-map" && key.starts_with('#'))) continue;
            std::string rest;
            std::getline(s >> std::ws, rest);
            h.lines.emplace(key, rest);
            h.ordered.emplace_back(key, rest);
        }
        if (mode == "--blank-map") {
            save_blank_map(h, argv[4], argv[0]);
            std::printf("blank map saved: %s\n", argv[4]);
            return 0;
        }
        if (mode == "--bench") {
            // Its benches alone: no map, no walker, a canvas for an instance of its own.
            const std::unique_ptr<NodusHeadlessGraph, decltype(&nodus_headless_destroy)> root(nodus_headless_create(), nodus_headless_destroy);
            if (!root || !h.has("map_bench")) throw std::runtime_error("No bench to lay");
            h.top = h.house = root.get();
            build_benches(h);
            if (!nodus_headless_save_file(root.get(), argv[4])) throw std::runtime_error(std::string("Cannot save ") + argv[4]);
            std::printf("bench saved: %s\n", argv[4]);
            return 0;
        }
        // The machine tables' row products are built under the module library too, not in the package.
        nodus::machine::set_adoption_library((h.library / "products" / "house" / "machine-tables").string());
        if(mode=="--network-head")h.lines.emplace("map_native_head_peer", "");
        const bool network_head=h.has("map_native_head_peer");
        auto peer_file=std::filesystem::path(argv[4]);
        peer_file.replace_extension(".head.canvas");
        // The device-only graph has its own shell service files and saved state.
        peer_file=peer_file.parent_path()/"native-head"/peer_file.filename();
        // The system calls the house's rows name are the host's exec rows (NODUS_EXEC_ROWS); the builder declares
        // them the way the game shell does, so the rows that name them can be laid. The still save's program is the
        // nodus_still_save beside this builder; the shell declares its own copy when it loads the canvas.
        {
            namespace fs = std::filesystem;
            const fs::path out_dir = fs::absolute(fs::path(argv[4])).parent_path();
            const fs::path here = fs::absolute(fs::path(argv[0])).parent_path();
            const fs::path program = here / "nodus_still_save.exe";
            const fs::path stills = out_dir / "stills";
            std::error_code error;
            fs::create_directories(stills, error);
            if (!fs::is_regular_file(program)) throw std::runtime_error("Missing " + program.string() + ": the still save row cannot be declared");
            const fs::path declared = out_dir / "exec-rows.txt";
            { std::ofstream out(declared, std::ios::binary | std::ios::trunc);
              out << studio::machines::still_save_declaration(program.generic_string(), stills.generic_string()); }
            _putenv_s("NODUS_EXEC_CORE_ROOTS", out_dir.string().c_str());
            _putenv_s("NODUS_EXEC_WORK_ROOTS", stills.string().c_str());
            std::string report;
            if (nodus::exec::register_declared_rows(declared.string(), tool_registry_global(), report) < 1)
                throw std::runtime_error("The still save row was not registered: " + report);
        }
        // The stages, each with the source file that is its code. After each one the canvas and the carry are saved as
        // a checkpoint keyed by the scene, the code of every stage so far and the sources of the rows that code names (a
        // saved canvas holds the rows as they were built then); a build resumes after the last checkpoint
        // whose key still holds, so a refusal costs only its own stage and those after it.
        namespace fs = std::filesystem;
        struct Stage { const char* name; void (*run)(HouseBuild&); const char* source; };
        const Stage stages[] = {
            {"machines", build_machines, "build_machines.cpp"},   {"compute", build_compute, "build_compute.cpp"},
            {"power", build_power, "build_power.cpp"},            {"outdoors", build_outdoors, "build_outdoors.cpp"},
            {"timing", build_timing, "build_timing.cpp"},         {"walk", build_walk, "build_walk.cpp"},
            {"offices", build_offices, "build_offices.cpp"},      {"objects", build_objects, "build_objects.cpp"},
            {"mounted objects", mount_saved_objects, "house_build.cpp"},
            {"fabricators", build_fabricators, "build_fabricators.cpp"}, {"records", build_records, "build_records.cpp"},
            {"benches", build_benches, "build_compute.cpp"},
            {"plants", build_plants, "build_compute.cpp"},
            {"outdoor cards", build_outdoors_cards, "build_outdoors.cpp"}, {"cables", build_cables, "build_cables.cpp"},
        };
        constexpr std::size_t count = std::size(stages);
        const auto read_all = [](const fs::path& p) {
            std::ifstream in(p, std::ios::binary);
            return std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        };
        const fs::path sources = fs::path(NODUS_REPO_ROOT) / "tools" / "house_build";
        const auto rows_named = [&](const std::string& code, const std::function<void(const fs::path&)>& take) {
            static const fs::path rows = fs::path(NODUS_REPO_ROOT) / "module_library" / "source" / "tools";
            static const std::regex word("\"([A-Za-z0-9_]+)\"");
            std::set<std::string> found;
            for (std::sregex_iterator m(code.begin(), code.end(), word), end; m != end; ++m)
                if (const auto row = rows / ((*m)[1].str() + ".cpp"); fs::is_regular_file(row)) found.insert(row.string());
            for (const auto& row : found) take(row);
        };
        std::vector<std::string> keys(count);
        {
            std::uint64_t key = 1469598103934665603ull;   // FNV-1a over the scene and the shared code, then each stage's
            const auto mix = [&](const std::string& text) {
                for (const char c : text) { key ^= static_cast<unsigned char>(c); key *= 1099511628211ull; }
                key ^= 0xff; key *= 1099511628211ull;
            };
            std::set<std::string> mixed;
            const auto mix_code = [&](const std::string& code) {
                mix(code);
                rows_named(code, [&](const fs::path& row) {
                    for (const auto& file : nodus::plugin_versions::sources_of(row, NODUS_REPO_ROOT, mixed)) mix(read_all(file));
                });
            };
            mix(read_all(argv[1]));
            if(network_head)mix("network-head");
            mix(read_all(h.packaged("blueprint-geometry-rooms.txt")));
            for (auto& mount : h.lines_of("map_mount_canvas")) {
                std::string name, file;
                if (!(mount >> std::quoted(name) >> std::quoted(file)))
                    throw std::runtime_error("A mounted canvas needs a name and a saved file");
                const auto source = h.packaged(file);
                if (!fs::is_regular_file(source)) throw std::runtime_error("Missing mounted object " + source.string());
                mix(read_all(source));
                const auto sidecar = fs::path(source.string() + ".modules");
                if (fs::is_directory(sidecar)) {
                    std::set<fs::path> files;
                    for (const auto& entry : fs::recursive_directory_iterator(sidecar))
                        if (entry.is_regular_file()) files.insert(entry.path());
                    for (const auto& asset : files) {
                        mix(fs::relative(asset, sidecar).generic_string());
                        mix(read_all(asset));
                    }
                }
            }
            // The chips compiled for the sockets are put into the package by themselves: one more or another one is another house.
            if (const fs::path chips = h.packaged("workbench/chips"); fs::is_directory(chips)) {
                std::set<fs::path> fitted;
                for (const auto& f : fs::recursive_directory_iterator(chips)) if (f.is_regular_file()) fitted.insert(f.path());
                for (const auto& f : fitted) { mix(fs::relative(f, chips).generic_string()); mix(read_all(f)); }
            }
            for (const char* shared : {"house_build.h", "house_build.cpp", "item_pictures.h", "policy_port.h", "terminal_layout.h"}) mix_code(read_all(sources / shared));
            for (std::size_t k = 0; k < count; ++k) {
                mix_code(read_all(sources / stages[k].source));
                char hex[24];
                std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(key));
                keys[k] = hex;
            }
        }
        h.read_places();
        // The rows the stages name (each by a string that is a row's file) are built first, all beside each other.
        {
            std::set<std::string> found;
            for (const auto& file : fs::directory_iterator(sources))
                rows_named(read_all(file.path()), [&](const fs::path& row) { found.insert(row.string()); });
            std::vector<const char*> names;
            for (const auto& f : found) names.push_back(f.c_str());
            std::printf("house build: %d of %zu rows built\n", nodus_headless_prepare_plugin_sources(names.data(), int32_t(names.size()), NODUS_REPO_ROOT), names.size());
            std::fflush(stdout);
        }
        const fs::path checkpoints = fs::path(std::string(argv[4]) + ".checkpoints");
        fs::create_directories(checkpoints);
        const auto checkpoint = [&](std::size_t k, const char* ext) {
            return checkpoints / (std::to_string(k) + "-" + std::string(stages[k].name) + ext);
        };
        const auto carry_all = [&](Carry& c, bool restore) {
            carry_power(h, c, restore);
            carry_outdoors(h, c, restore);
            carry_walk(h, c, restore);
            carry_paddles(h, c, restore);
            if (restore) {
                std::istringstream routes(c.text("split routes"));
                for (std::string place; routes >> std::quoted(place);) {
                    HouseBuild::Split route;
                    std::size_t count{};
                    if (!(routes >> std::quoted(route.row) >> std::quoted(route.table) >> route.used >> count))
                        throw std::runtime_error("Invalid saved splitter route for " + place);
                    for (std::size_t n = 0; n < count; ++n) {
                        std::string port;
                        if (!(routes >> std::quoted(port)))
                            throw std::runtime_error("Missing saved splitter port for " + place);
                        route.names.insert(std::move(port));
                    }
                    h.splits.emplace(std::move(place), std::move(route));
                }
            } else {
                std::ostringstream routes;
                for (const auto& [place, route] : h.splits) {
                    routes << std::quoted(place) << ' ' << std::quoted(route.row) << ' '
                           << std::quoted(route.table) << ' ' << route.used << ' ' << route.names.size();
                    for (const auto& port : route.names) routes << ' ' << std::quoted(port);
                    routes << '\n';
                }
                c.put("split routes", routes.str());
            }
        };
        // The saved house carries the key of everything it was laid from (<house>.key): the same key, nothing to lay.
        const fs::path house_key = fs::path(std::string(argv[4]) + ".key");
        if (fs::is_regular_file(argv[4]) && read_all(house_key) == keys[count - 1] &&
            (!network_head || fs::is_regular_file(peer_file))) {
            std::printf("house unchanged: %s\n", argv[4]);
            return 0;
        }
        fs::remove(house_key);
        std::size_t first = 0;
        for (std::size_t k = count; k-- > 0;) {
            if (read_all(checkpoint(k, ".key")) != keys[k] || !fs::is_regular_file(checkpoint(k, ".canvas"))) continue;
            h.top = nodus_headless_create();
            if (!h.top || !nodus_headless_load_file(h.top, checkpoint(k, ".canvas").string().c_str())) {
                if (h.top) nodus_headless_destroy(h.top);
                h.top = nullptr;
                std::fprintf(stderr, "house build: the checkpoint after %s did not load; trying an earlier one\n", stages[k].name);
                continue;
            }
            h.house = h.machine(h.top, "House");
            Carry c;
            std::istringstream lines(read_all(checkpoint(k, ".carry")));
            for (std::string key, value; lines >> std::quoted(key) >> std::quoted(value);) c.put(key, value);
            carry_all(c, true);
            first = k + 1;
            std::fprintf(stderr, "house build: resumed after %s\n", stages[k].name);
            break;
        }
        if (!h.top) {
            h.top = nodus_headless_create();
            if (!h.top) throw std::runtime_error("Cannot make the map");
        }
        for (std::size_t k = first; k < count; ++k) {
            const auto started = std::chrono::steady_clock::now();
            stages[k].run(h);
            if (k + 1 == count) break;   // the last stage's canvas is the saved house itself
            fs::remove(checkpoint(k, ".key"));
            if (!nodus_headless_save_file(h.top, checkpoint(k, ".canvas").string().c_str()))
                throw std::runtime_error(std::string("Cannot save the checkpoint after ") + stages[k].name);
            Carry c;
            carry_all(c, false);
            {
                std::ofstream out(checkpoint(k, ".carry"), std::ios::binary | std::ios::trunc);
                for (const auto& [key, value] : c.values) out << std::quoted(key) << ' ' << std::quoted(value) << '\n';
            }
            std::ofstream(checkpoint(k, ".key"), std::ios::binary | std::ios::trunc) << keys[k];
            std::fprintf(stderr, "house build: %s laid in %.0f s, checkpoint saved\n", stages[k].name,
                         std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
        }
        report_non_chips(h);
        save_map(h.top, argv[4], argv[0]);
        if(network_head) {
            fs::create_directories(peer_file.parent_path());
            build_device_peer(h,peer_file);
        }
        std::ofstream(house_key, std::ios::binary | std::ios::trunc) << keys[count - 1];
        nodus_headless_destroy(h.top);
        std::printf("house laid and saved: %s\n", argv[4]);
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "house build refused: %s\n", e.what());
        return 1;
    }
}
