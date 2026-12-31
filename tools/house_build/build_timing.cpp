// build_timing: see house_build.h. The timing cards, and the socketed boards they sit on.
//
// Declarations read: map_room_timing, map_desk_timing, map_desk_firmware, map_render_timing, map_socketed_board (and,
// to place and classify a board: map_blueprint, map_edit_clearance, map_heavens_clouds, map_dt_system, map_dt_video,
// map_compute_board).
//
// Every card is the same shape, the standard timing card (the packaged law table's one scalar law), as rows around the
// law in the card's table:
//     field_values | <clock in row> | flow_if(sample_present) | cpu_fabric_dispatch (the law) | flow_end | <gate row>
//   room card   (in the DT rack's canvas)   room_timing_in    | room_timing_card
//   desk timers (in the Blueprint Desk)     desk_timer_in     | desk_timer          (two: integrity, breakage)
//   render card (in the Phong board's rack) render_timing_in  | render_timing_card
//   board card  (a socketed board's table)  board_timing_clock| board_timing_card   (step field "dt")
// field_values first writes the card's authored starting values once, because a canvas carries a table's fields'
// layout and never their values.
//
// A socketed board is a table whose chip is fitted in play, so it is laid with its class and its gate rows and no chip:
//   bare socket   [field_values] | [timing card rows] | [field_mail report] | [work_gate] | [board_controls]
//   cabled socket Input x inputs | [field_values] | law_feed_write | law_feed_read | Output x outputs | tensor_returns
//                 (the chip row is between the two feed rows: laid there when the package has the chip's compiled product
//                 beside the socket's table, else fitted in play)
// A table of the board's identity already laid by another subsystem is left as it is.
//
// The House Clock is not laid here, and no wire to it: the clock pin of every card is left unwired (room_timing_in
// pin 0 "room_realtime", desk_timer_in pin 0 "room_realtime", board_timing_clock pin 0 "room clock"). Every other
// cable a card takes part in is a declared map_cable of build_cables, except the room card's turn to the DT table,
// laid here.
#include "house_build.h"
#include "../../tests/headless_rows.h"

#include "machine_table.h"
#include "law_feed_tools.h"
#include "turing_product_adopter.h"
#include "house/board_timing_card.h"
#include "house/field_mail.h"
#include "house/field_values.h"
#include "house/timing_gates.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <optional>
#include <cstdio>
#include <iomanip>
#include <iostream>
#include <set>

namespace house_build {

namespace {
using nodus::machine::LawStage;
using nodus::machine::MachineTable;
using studio::machines::FieldValue;

int rp(int row, int pin) { return GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE + pin; }

std::string quoted(std::istringstream& s) {
    std::string out;
    s >> std::quoted(out);
    return out;
}

// ---- places ------------------------------------------------------------------------------------------------------
// The table of this identity wherever the tree has it, and the canvas holding it; -1 when there is none.
int table_at(HouseBuild& h, const std::string& identity, NodusHeadlessGraph** held) {
    NodusHeadlessGraph* where = nullptr;
    const int t = nodus_headless_find_place(h.top, ("@" + identity).c_str(), &where);
    if (held) *held = where;
    return t;
}
// The canvas a table holds, when it holds one (a machine's holder).
NodusHeadlessGraph* canvas_of(NodusHeadlessGraph* graph, int table) {
    const int rows = nodus_headless_get_module_row_count(graph, table);
    for (int r = 0; r < rows; ++r)
        if (auto* inner = nodus_headless_row_canvas(graph, table, r)) return inner;
    return nullptr;
}
// A canvas of this identity wherever the tree has it, else a new machine canvas in `parent`.
NodusHeadlessGraph* canvas_at(HouseBuild& h, NodusHeadlessGraph* parent, const std::string& identity) {
    NodusHeadlessGraph* held = nullptr;
    const int t = table_at(h, identity, &held);
    if (t >= 0 && held)
        if (auto* inner = canvas_of(held, t)) return inner;
    return h.machine(parent, identity);
}

// ---- table classes and values ------------------------------------------------------------------------------------
std::vector<std::string> split_lines(const std::string& text) {
    std::vector<std::string> out;
    std::istringstream s(text);
    for (std::string line; std::getline(s, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) out.push_back(line);
    }
    return out;
}
std::string field_name(const std::string& line) {
    std::istringstream s(line);
    std::string key, name;
    s >> key;
    if (key != "field") return {};
    s >> std::quoted(name);
    return name;
}
bool has_field(const std::string& text, const std::string& name) {
    for (const auto& line : split_lines(text))
        if (field_name(line) == name) return true;
    return false;
}
// `base` with every field of `more` it does not already have, then each of `extra` (float64, one value) it lacks.
std::string with_fields(std::string base, const std::string& more, const std::vector<std::string>& extra = {}) {
    if (base.empty() || base.back() != '\n') base += "\n";
    std::set<std::string> have;
    for (const auto& line : split_lines(base))
        if (const auto n = field_name(line); !n.empty()) have.insert(n);
    for (const auto& line : split_lines(more))
        if (const auto n = field_name(line); !n.empty() && have.insert(n).second) base += line + "\n";
    for (const auto& n : extra)
        if (have.insert(n).second) base += "field " + n + " float64 1\n";
    return base;
}
// The card's authored starting values: `values` into every element, `vectors` from the first.
void add_values(studio::machines::FieldValuesSettings& out, const MachineTable& t) {
    std::set<std::string> seen;
    for (const auto& f : out.fields) seen.insert(f.field);
    for (const auto& [name, value] : t.values)
        if (seen.insert(name).second) out.fields.push_back({name, {value}, true});
    for (const auto& [name, list] : t.vectors) {
        auto at = std::find_if(out.fields.begin(), out.fields.end(), [&](const FieldValue& f) { return f.field == name; });
        if (at != out.fields.end()) out.fields.erase(at);
        out.fields.push_back({name, list, false});
    }
}

// ---- the packaged law ----------------------------------------------------------------------------------------------
MachineTable read_design(const HouseBuild& h, const std::string& product, const char* what) {
    MachineTable d;
    std::string error;
    if (!nodus::machine::read_machine_table(h.packaged(product).string(), d, &error) || d.frame != 1 || d.stages.size() != 1 ||
        d.stages.front().socketed || !d.stages.front().receipt.empty())
        throw std::runtime_error(std::string("Cannot read the placed ") + what + ": " + error);
    const auto& st = d.stages.front();
    if (st.batch != 1 || st.steps != 1) throw std::runtime_error(std::string("The ") + what + "'s gate is not scalar");
    return d;
}
// The law as a CPU law row over the table's fields: buffer i is the field named by its column (a `bind` renames the
// field an input reads).
Bytes law_bytes(const MachineTable& d, const LawStage& st) {
    nodus::gpu::CpuLawSettings law;
    law.id = "nodus.machine." + d.machine + "." + st.name;
    law.dll = st.dll;
    law.entry = st.entry;
    law.batch = st.batch;
    law.steps = st.steps;
    law.layout = {};
    law.layout.kind = nodus::gpu::CpuLawLayout::Kind::Law;
    const auto field = [&](const std::string& column) {
        const auto it = st.bind.find(column);
        return it == st.bind.end() ? column : it->second;
    };
    for (const auto& c : st.inputs) {
        law.layout.inputs.push_back(c.buffer);
        law.columns.push_back(field(c.name));
        if (c.role == "sample") law.layout.per_sample.push_back(c.buffer);
    }
    for (const auto& c : st.outputs) {
        law.layout.outputs.push_back(c.buffer);
        law.columns.push_back(c.name);
        law.layout.per_sample.push_back(c.buffer);
    }
    law.layout.state = st.state;
    law.lookups = st.lookups;
    if (!law.layout.valid()) throw std::runtime_error("The law layout of " + law.id + " is not valid");
    return saved(law);
}

// ---- boundary ports and wires ----------------------------------------------------------------------------------------
int boundary_port(NodusHeadlessGraph* canvas, const std::string& name, int direction) {
    const int port = nodus_headless_declare_canvas_port(canvas, name.c_str(), direction, 1);
    if (port < 0) throw std::runtime_error("Cannot declare the canvas port " + name);
    return port;
}
void wire(NodusHeadlessGraph* canvas, const GP_CanvasEdgeDesc& ends, int bytes, bool latest, int slots, const char* what) {
    const int edge = nodus_headless_add_edge(canvas, &ends, 0);
    const NodusHeadlessFifoConfig fifo{bytes, slots, latest ? slots : 0, -1, 2, 0, 0};
    if (edge < 0 || !nodus_headless_configure_edge_fifo(canvas, edge, &fifo))
        throw std::runtime_error(std::string("Cannot wire ") + what);
}

// ---- the standard timing card ------------------------------------------------------------------------------------------
struct Card {
    int values = -1, in = -1, law = -1, out = -1;
};
// The card's rows, in order, from the first row of the table. `values` are the authored starting values (the card's
// own and, on a board, the board's).
Card lay_card(HouseBuild& h, NodusHeadlessGraph* canvas, int table, const MachineTable& design, const std::string& in_row,
              const Bytes& in_settings, const std::string& out_row, const Bytes& out_settings,
              const studio::machines::FieldValuesSettings& values) {
    Card c;
    if (!values.fields.empty()) c.values = h.row(canvas, table, "field_values", saved(values));
    c.in = h.row(canvas, table, in_row, in_settings);
    h.flow(canvas, table, "flow_if", "sample_present", 1);
    c.law = h.row(canvas, table, "cpu_fabric_dispatch", law_bytes(design, design.stages.front()));
    h.flow(canvas, table, "flow_end");
    c.out = h.row(canvas, table, out_row, out_settings);
    return c;
}
// A card's own table in `canvas`: the packaged class plus the field the clock-in row sets.
int card_table(HouseBuild& h, NodusHeadlessGraph* canvas, const std::string& name, const MachineTable& design) {
    const int t = h.table(canvas, name);
    h.table_class(canvas, t, with_fields(with_fields(design.class_text, kPowerBoardFields), {}, {"sample_present"}));
    // A card is a board: its power board first; the card's rows (lay_card) follow it and run only powered.
    h.power_board(canvas, t, latch_settings(3, 1.0, 0.0, 1), {});
    return t;
}
studio::machines::FieldValuesSettings card_values(const MachineTable& design) {
    studio::machines::FieldValuesSettings v;
    add_values(v, design);
    return v;
}

// ---- room timing -------------------------------------------------------------------------------------------------------
// The room card sits in the DT rack's canvas (in the room's canvas), its turn out to the DT table's "room turn" pin;
// its knob and its status are the rack's ports. The House Clock's room clock is the card's pin 0 (unwired here).
void lay_room_timing(HouseBuild& h) {
    auto lines = h.lines_of("map_room_timing");
    if (lines.empty()) return;
    auto& s = lines.front();
    const auto clock_board = quoted(s), card = quoted(s), room = quoted(s), product = quoted(s);
    (void)clock_board;   // the House Clock's board: the House Clock's, not laid here
    if (card.empty() || room.empty() || product.empty()) throw std::runtime_error("Invalid room timing board placement");
    std::string rack_identity, dt_identity;
    for (auto& v : h.lines_of("map_dt_video")) rack_identity = quoted(v);
    for (auto& v : h.lines_of("map_dt_system")) dt_identity = quoted(v);
    if (rack_identity.empty() || dt_identity.empty()) throw std::runtime_error("The room timing card needs its placed DT rack");

    NodusHeadlessGraph* rack = nullptr;
    NodusHeadlessGraph* held = nullptr;
    if (const int t = table_at(h, rack_identity, &held); t >= 0 && held) rack = canvas_of(held, t);
    if (!rack) rack = canvas_at(h, canvas_at(h, h.house, room), rack_identity);

    const auto design = read_design(h, product, "room timing card");
    const int t = card_table(h, rack, card, design);
    const auto c = lay_card(h, rack, t, design, "room_timing_in", {}, "room_timing_card", {}, card_values(design));

    const int boundary = nodus_headless_canvas_root_module(rack);
    if (boundary < 0) throw std::runtime_error("Cannot expose the room timing card's ports");
    const int knob = boundary_port(rack, "room_gate_knob", 1);
    const int shown = boundary_port(rack, "room_gate_status", 0);
    wire(rack, {boundary, knob, t, rp(c.in, 1)}, sizeof(studio::machines::GateKnob), false, 8, "the room gate knob");
    wire(rack, {t, rp(c.out, 1), boundary, shown}, sizeof(studio::machines::GateStatus), true, 1, "the room gate status");

    // Its turns go to the DT table's "room turn" pin.
    NodusHeadlessGraph* dt_held = nullptr;
    if (table_at(h, dt_identity, &dt_held) < 0)
        throw std::runtime_error("The room timing card's turn goes to the DT table " + dt_identity +
                                 ", which build_compute lays");
    h.cable("@" + card + "." + std::to_string(c.out) + ":turn > @" + dt_identity + ".*:room turn", "bytes 24 slots 4");
}

// ---- desk timing -------------------------------------------------------------------------------------------------------
// The Blueprint Desk's two structural timers (integrity, breakage), each a card table in the desk's canvas whose status
// leaves on the desk's own port.
void lay_desk_timing(HouseBuild& h) {
    auto lines = h.lines_of("map_desk_timing");
    if (lines.empty()) return;
    if (h.lines_of("map_room_timing").empty()) throw std::runtime_error("Invalid Blueprint Desk timing card");
    std::string desk_owner;
    for (auto& b : h.lines_of("map_blueprint")) {
        const auto board = quoted(b);
        desk_owner = board.substr(0, board.rfind('/'));
    }
    if (desk_owner.empty()) throw std::runtime_error("The Blueprint Desk timers need the placed Blueprint Desk");
    auto* desk = canvas_at(h, h.house, desk_owner);
    const int boundary = nodus_headless_canvas_root_module(desk);
    if (boundary < 0) throw std::runtime_error("Cannot expose a Blueprint Desk timer's status");
    constexpr const char* statuses[] = {"structural_timer_status", "breakage_timer_status"};
    std::string product;
    for (auto& r : h.lines_of("map_room_timing")) { quoted(r); quoted(r); quoted(r); product = quoted(r); }
    const auto design = read_design(h, product, "room timing card");
    std::set<int> done;
    for (auto& s : lines) {
        std::string kind, board, room;
        double period = 0;
        s >> kind;
        if (kind != "integrity" && kind != "breakage") throw std::runtime_error("Invalid Blueprint Desk timing card");
        if (!(s >> std::quoted(board) >> std::quoted(room) >> period) || !(period > 0.) || !std::isfinite(period))
            throw std::runtime_error("Invalid Blueprint Desk timing period");
        const int index = kind == "breakage" ? 1 : 0;
        if (!done.insert(index).second) throw std::runtime_error("Duplicate Blueprint Desk timer " + kind);
        const int t = card_table(h, desk, board, design);
        const auto c = lay_card(h, desk, t, design, "desk_timer_in", saved(studio::machines::DeskTimerInSettings{1. / period}),
                                "desk_timer", {}, card_values(design));
        const int shown = boundary_port(desk, statuses[index], 0);
        wire(desk, {t, rp(c.out, 1), boundary, shown}, sizeof(studio::machines::GateStatus), true, 1, statuses[index]);
    }
    if (done.size() != 2) throw std::runtime_error("The Blueprint Desk needs both timers on its authored room clock");
}

// ---- render timing -----------------------------------------------------------------------------------------------------
// The render card sits beside the Phong board in its rack's canvas: the camera's frame orders come in, and a granted
// turn lets the newest through to the Phong board (those cables are the house's).
void lay_render_timing(HouseBuild& h) {
    auto lines = h.lines_of("map_render_timing");
    if (lines.empty()) return;
    auto& s = lines.front();
    const auto card = quoted(s), product = quoted(s);
    if (card.empty() || product.empty()) throw std::runtime_error("Invalid render timing card placement");
    std::string phong;
    for (auto& b : h.lines_of("map_compute_board")) {
        const auto board = quoted(b), tool = quoted(b);
        std::string lower = tool;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char ch) { return char(std::tolower(ch)); });
        if (lower.find("phong") != std::string::npos) { phong = board; break; }
    }
    NodusHeadlessGraph* canvas = nullptr;
    if (phong.empty() || table_at(h, phong, &canvas) < 0 || !canvas)
        throw std::runtime_error("The render timing card needs its placed Phong board");
    const auto design = read_design(h, product, "render timing card");
    const int t = card_table(h, canvas, card, design);
    lay_card(h, canvas, t, design, "render_timing_in", {}, "render_timing_card", {}, card_values(design));
}

// ---- socketed boards ---------------------------------------------------------------------------------------------------
bool self_powered_socket(const std::string& name) {
    return name.rfind("pond-", 0) == 0 || name.rfind("weather-", 0) == 0 || name.rfind("structure-", 0) == 0 ||
           name == "soil-wheelbarrow";
}
int tool_id_row(HouseBuild& h, const std::string& name, std::string& id) {
    auto& cached = h.tool_ids[name];
    if (cached.empty()) cached = headless_rows::build_named(name.c_str(), h.library);
    if (cached.empty()) throw std::runtime_error("The catalogue row " + name + " did not build");
    id = cached;
    return 0;
}

// The chip a package fits in a socket: the compiled product beside the socket's table, adopted. Its row's id, "" when the
// package has none and the socket is laid empty.
std::string fitted_chip(HouseBuild& h, const std::string& identity, const std::string& table) {
    const auto folder = h.packaged(table).parent_path() / "product";
    const auto receipt = folder / "nodus-row-tool-product.receipt";
    if (!std::filesystem::is_regular_file(receipt)) return {};
    char tool[1024]{}, source[4096]{};
    GP_TuringProductAdoptionReport adoption{};
    if (!gp_turing_product_loaded_tool(receipt.string().c_str(), tool, sizeof(tool)) &&
        !gp_turing_product_adopt_and_load(receipt.string().c_str(), NODUS_REPO_ROOT, h.built(folder).string().c_str(), &adoption,
                                          tool, sizeof(tool), source, sizeof(source)))
        throw std::runtime_error(identity + ": cannot adopt the chip in its socket");
    return tool;
}

// A cabled socket: an Input row per input socket, the feed write, [the chip `chip`], the feed read, an Output row per
// output. It waits until every input holds a packet.
void lay_cabled_socket(HouseBuild& h, NodusHeadlessGraph* canvas, const std::string& identity, const MachineTable& design,
                       const studio::machines::FieldValuesSettings& values, int trash_table, const std::string& chip) {
    const auto circuit = rocker_circuit(h, identity);   // on its machine's rear rocker, else always on
    if (circuit) {
        const auto name = identity + " mains";
        const int mains = h.table(canvas, name);
        h.table_class(canvas, mains, std::string("nodus.table-class.v1\nclass BoardMains\n") + kPowerBoardFields);
        h.machine_power_board(canvas, mains, name, on_mains(), {});
        if (!nodus_headless_set_module_empty_input(canvas, mains, 1)) throw std::runtime_error(identity + ": cannot clock its mains");
    }
    const int t = h.table(canvas, identity);
    h.table_class(canvas, t, with_fields(design.class_text, kPowerBoardFields));
    std::string write_id, read_id, values_id, latch_id, break_id, if_id, end_id, returns_id;
    tool_id_row(h, "law_feed_write", write_id);
    tool_id_row(h, "law_feed_read", read_id);
    tool_id_row(h, "power_latch", latch_id);
    tool_id_row(h, "flow_break", break_id);
    tool_id_row(h, "flow_if", if_id);
    tool_id_row(h, "flow_end", end_id);
    tool_id_row(h, "tensor_returns", returns_id);
    if (!values.fields.empty()) tool_id_row(h, "field_values", values_id);
    std::vector<GP_CanvasModuleRowDesc> rows;
    for (std::size_t k = 0; k < design.inputs.size(); ++k) rows.push_back({0, 0, 1, 0, nullptr});
    // The board's power board: latch | flow_break(powered) | flow_if(boot) | [starting values: its BIOS] | flow_end.
    const int latch_row = int(rows.size());
    rows.push_back({1, 0, 0, 1, latch_id.c_str()});
    rows.push_back({1, 0, 0, 1, break_id.c_str()});
    rows.push_back({1, 0, 0, 1, if_id.c_str()});
    int values_row = -1;
    if (!values_id.empty()) { values_row = int(rows.size()); rows.push_back({1, 0, 0, 1, values_id.c_str()}); }
    const int end_row = int(rows.size());
    rows.push_back({1, 0, 0, 1, end_id.c_str()});
    const int write_row = int(rows.size());
    rows.push_back({1, 0, 0, 1, write_id.c_str()});
    if (!chip.empty()) rows.push_back({1, 0, 0, 1, chip.c_str()});
    const int read_row = int(rows.size());
    rows.push_back({1, 0, 0, 1, read_id.c_str()});
    for (std::size_t k = 0; k < design.outputs.size(); ++k) rows.push_back({2, 0, 1, 0, nullptr});
    const int returns_row = int(rows.size());
    rows.push_back({1, 0, 0, 1, returns_id.c_str()});
    if (!nodus_headless_set_module_rows(canvas, t, rows.data(), int(rows.size())) ||
        !nodus_headless_set_module_stack_contract(canvas, t, 1) || !nodus_headless_set_module_empty_input(canvas, t, 1))
        throw std::runtime_error(identity + ": cannot lay the cabled socket's rows");
    const std::string prefix = "nodus.machine." + design.machine;
    nodus::gpu::LawFeedSettings write{prefix + ".feed.write", 0, 0, 1, std::uint32_t(design.frame), {}, {}};
    for (const auto& [socket, field] : design.inputs) write.columns.push_back(field);
    nodus::gpu::LawFeedSettings read{prefix + ".feed.read", 0, 0, 1, std::uint32_t(design.frame), {}, {}};
    for (const auto& [name, field] : design.outputs) read.columns.push_back(field);
    MemoryOutputArchive w, r;
    if (!nodus::gpu::law_feed_serialize(w, nodus::gpu::kLawFeedWriteMagic, write) ||
        !nodus::gpu::law_feed_serialize(r, nodus::gpu::kLawFeedReadMagic, read) ||
        !nodus_headless_set_row_state(canvas, t, write_row, w.bytes.data(), w.bytes.size()) ||
        !nodus_headless_set_row_state(canvas, t, read_row, r.bytes.data(), r.bytes.size()))
        throw std::runtime_error(identity + ": the cabled socket's feed rows refused their settings");
    // The latch sees its supply only when the board is asked, so one good reading is enough. A question asked in the dark
    // is lost, as it is by any board that is off.
    const Bytes power[] = {circuit ? latch_settings(0, 85., 60., 1) : latch_settings(3, 1.0, 0.0, 1), flow_state("powered", 0), flow_state("boot", 1), flow_state({}, 1)};
    for (int k = 0; k < 3; ++k)
        if (!nodus_headless_set_row_state(canvas, t, latch_row + k, power[k].data(), power[k].size()))
            throw std::runtime_error(identity + ": the power board refused its settings");
    if (!nodus_headless_set_row_state(canvas, t, end_row, power[3].data(), power[3].size()))
        throw std::runtime_error(identity + ": the power board refused its settings");
    if (values_row >= 0) {
        const auto b = saved(values);
        if (!nodus_headless_set_row_state(canvas, t, values_row, b.data(), b.size()))
            throw std::runtime_error(identity + ": the starting values refused their settings");
    }
    // A single rack trash table owns one unsized mint per return edge. Each
    // mint has its own returned port, so no competing inputs share a reader.
    const int trash_row = h.row(canvas, trash_table, "tensor_mint");
    const GP_CanvasEdgeDesc ends{t, rp(returns_row, 0), trash_table, rp(trash_row, 0)};
    const int returned = nodus_headless_add_edge(canvas, &ends, 0);
    const int slots = std::max(16, int(2 * (design.inputs.size() + design.outputs.size())));
    const NodusHeadlessFifoConfig fifo{8, slots, 0, nodus_headless_abstract_tensor_type_id(), 2, 16, 0};
    if (returned < 0 || !nodus_headless_configure_edge_fifo(canvas, returned, &fifo))
        throw std::runtime_error(identity + ": cannot cable the socket's tensor returns");
}

void lay_socketed_boards(HouseBuild& h) {
    auto lines = h.lines_of("map_socketed_board");
    if (lines.empty()) return;
    std::string desk_owner, edit_clearance, cloud_card;
    for (auto& b : h.lines_of("map_blueprint")) {
        const auto board = quoted(b);
        desk_owner = board.substr(0, board.rfind('/'));
    }
    for (auto& e : h.lines_of("map_edit_clearance")) edit_clearance = quoted(e);
    for (auto& c : h.lines_of("map_heavens_clouds")) { quoted(c); cloud_card = quoted(c); }
    std::string timing_product;
    for (auto& r : h.lines_of("map_room_timing")) { quoted(r); quoted(r); quoted(r); timing_product = quoted(r); }
    const bool desk_timed = !h.lines_of("map_desk_timing").empty();
    std::optional<MachineTable> card;
    const auto timing_design = [&]() -> const MachineTable& {
        if (!card) card = read_design(h, timing_product, "timing card");
        return *card;
    };

    std::set<std::string> seen;
    std::map<NodusHeadlessGraph*, int> packet_trash;
    for (auto& s : lines) {
        const auto identity = quoted(s), product = quoted(s);
        if (identity.empty() || product.empty()) throw std::runtime_error("Invalid socketed board package");
        if (!seen.insert(identity).second) throw std::runtime_error("Duplicate socketed board " + identity);
        if (table_at(h, identity, nullptr) >= 0) continue;   // laid by another subsystem
        const auto owner = identity.substr(0, identity.rfind('/'));
        const auto rack = owner.substr(0, owner.rfind('/'));
        auto* canvas = (!desk_owner.empty() && owner == desk_owner) ? canvas_at(h, h.house, desk_owner) : canvas_at(h, h.house, rack);

        MachineTable design;
        std::string error;
        if (!nodus::machine::read_machine_table(h.packaged(product).string(), design, &error))
            throw std::runtime_error(identity + ": " + error);
        if (design.stages.size() != 1 || !design.stages.front().socketed)
            throw std::runtime_error(identity + ": expected one chip socket");
        const bool edit = identity == edit_clearance;
        const bool cabled = edit || identity == cloud_card || !design.inputs.empty();

        studio::machines::FieldValuesSettings values;
        add_values(values, design);
        if (cabled) {
            auto it = packet_trash.find(canvas);
            if (it == packet_trash.end()) {
                const int trash = h.table(canvas, identity + "/packet_returns");
                h.table_class(canvas, trash, std::string("nodus.table-class.v1\nclass SocketPacketReturns\n") + kPowerBoardFields);
                h.power_board(canvas, trash, latch_settings(3, 1.0, 0.0, 1), {});
                it = packet_trash.emplace(canvas, trash).first;
            }
            const auto chip = fitted_chip(h, identity, product);
            if (edit && chip.empty())
                std::cerr << "house build: " << identity << " has no chip in its socket: the Room editor moves no wall\n";
            lay_cabled_socket(h, canvas, identity, design, values, it->second, chip);
            continue;
        }

        // A bare socket: its fields are its only pins.
        const bool timed = !edit && has_field(design.class_text, "dt");
        std::string class_text = design.class_text;
        if (timed) class_text = with_fields(class_text, timing_design().class_text, {"sample_present"});
        const int t = h.table(canvas, identity);
        h.table_class(canvas, t, with_fields(class_text, kPowerBoardFields));
        if (timed) add_values(values, timing_design());
        // The board's power board, its starting values as its BIOS; nothing after it runs unpowered.
        std::vector<std::pair<std::string, Bytes>> bios;
        if (!values.fields.empty()) bios.push_back({"field_values", saved(values)});
        h.power_board(canvas, t, latch_settings(3, 1.0, 0.0, 1), bios);
        if (timed) {
            const auto& d = timing_design();
            h.row(canvas, t, "board_timing_clock");
            h.flow(canvas, t, "flow_if", "sample_present", 1);
            h.row(canvas, t, "cpu_fabric_dispatch", law_bytes(d, d.stages.front()));
            h.flow(canvas, t, "flow_end");
            h.row(canvas, t, "board_timing_card", saved(studio::machines::BoardTimingCardSettings{"dt"}));
        }
        const int boundary = nodus_headless_canvas_root_module(canvas);
        if (!edit && self_powered_socket(design.machine)) {
            studio::machines::FieldMailSettings mail;
            for (const auto& [name, field] : design.outputs) mail.watches.push_back({field, 0, field});
            const int row = h.row(canvas, t, "field_mail", saved(mail));
            const int port = boundary_port(canvas, "report:" + identity, 0);
            wire(canvas, {t, rp(row, 2), boundary, port}, int(sizeof(studio::machines::FieldMail)), false, 32, "a board's report");
        }
        if (desk_timed && canvas_at(h, h.house, desk_owner) == canvas &&
            (design.machine == "structure-integrity" || design.machine == "structure-breakage")) {
            const int row = h.row(canvas, t, "work_gate");
            const int ask = boundary_port(canvas, "work:" + identity, 1);
            const int done = boundary_port(canvas, "worked:" + identity, 0);
            wire(canvas, {boundary, ask, t, rp(row, 0)}, int(sizeof(std::int32_t)), true, 1, "a board's work request");
            wire(canvas, {t, rp(row, 1), boundary, done}, int(sizeof(std::uint64_t)), true, 1, "a board's work count");
        }
        if (!edit) h.row(canvas, t, "board_controls");
    }
}
}  // namespace

std::string timing_product(const HouseBuild& h) {
    auto lines = h.lines_of("map_room_timing");
    if (lines.empty()) return {};
    auto& s = lines.front();
    quoted(s); quoted(s); quoted(s);
    return quoted(s);
}
std::string crystal_timing_product(const HouseBuild& h) {
    if (auto product = timing_product(h); !product.empty()) return product;
    if (auto chips = h.lines_of("map_chip_timing"); !chips.empty()) return quoted(chips.front());
    auto lines = h.lines_of("map_render_timing");
    if (lines.empty()) return {};
    quoted(lines.front());
    return quoted(lines.front());
}
double board_crystal(const HouseBuild& h, const std::string& board) {
    for (auto& line : h.lines_of("timing_crystal")) {
        const auto fitted = quoted(line);
        quoted(line);   // its reference on the board
        std::istringstream frequency(quoted(line));
        double hz{};
        std::string unit;
        if (fitted != board || !(frequency >> hz >> unit)) continue;
        if (unit == "MHz") hz *= 1e6;
        else if (unit == "kHz") hz *= 1e3;
        else if (unit != "Hz") continue;
        if (std::isfinite(hz) && hz > 0.) return hz;
    }
    return 0.;
}
std::string timing_law_prefix(const HouseBuild& h) {
    const auto product = timing_product(h);
    return product.empty() ? std::string() : "nodus.machine." + read_design(h, product, "timing card").machine + ".";
}
std::string timed_class(const HouseBuild& h, const std::string& product, const std::string& class_text) {
    return with_fields(class_text, read_design(h, product, "timing card").class_text, {"sample_present", "dt"});
}
void lay_timing_card(HouseBuild& h, NodusHeadlessGraph* canvas, int table, const std::string& product,
                     const std::string& step_field, double crystal_hz) {
    const auto d = read_design(h, product, "timing card");
    studio::machines::FieldValuesSettings values;
    add_values(values, d);
    if (!values.fields.empty()) h.row(canvas, table, "field_values", saved(values));
    h.row(canvas, table, "board_timing_clock", saved(studio::machines::BoardTimingClockSettings{crystal_hz}));
    h.flow(canvas, table, "flow_if", "sample_present", 1);
    h.row(canvas, table, "cpu_fabric_dispatch", law_bytes(d, d.stages.front()));
    h.flow(canvas, table, "flow_end");
    h.row(canvas, table, "board_timing_card", saved(studio::machines::BoardTimingCardSettings{step_field}));
}

void build_timing(HouseBuild& h) {
    lay_room_timing(h);
    lay_desk_timing(h);
    lay_render_timing(h);
    lay_socketed_boards(h);
    // map_desk_firmware names each structural board's factory chip (a receipt in the package). It is not laid here: the
    // socket stays bare and the chip is a pickup of the inventory (build_objects), fitted in play.
    for (auto& s : h.lines_of("map_desk_firmware")) {
        const auto board = quoted(s), firmware = quoted(s);
        if (board.empty() || firmware.empty() || table_at(h, board, nullptr) < 0)
            throw std::runtime_error("Invalid Blueprint Desk factory firmware");
    }
}

}  // namespace house_build
