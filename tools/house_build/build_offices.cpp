#include <iostream>
// build_offices: see house_build.h.
//
// The Blueprint and its projector, the chip programmer, the Fabricator Server's panel order card, the sheet motion
// cards, the printers' and the paper's Wi-Fi, the RestRoute service, the HAL panel, the Game events pair, the Joystick
// Reader and the Antenna Driver. Each reads the declarations it owns and lays what they name; nothing here runs the
// house. What each machine did once at start (loading its data into its fields, loading the map's files) is a BIOS row
// of its power board (field_init, file_source), so it runs on the turn the machine comes on.
//
// Machine names are the declarations' names, and the machine holding a board is the board's identity up to its last '/'
// (the old boot's way); a machine another subsystem laid is found by its identity and used, never made twice.
#include "house_build.h"
#include "photo_set.h"
#include "port_empty.h"
#include "port_split.h"
#include "ring_clock.h"

#include "house/blueprint_display.h"
#include "house/blueprint_rows.h"
#include "house/field_init.h"
#include "house/field_mail.h"
#include "house/file_source.h"
#include "house/game_io_rows.h"
#include "house/hal_model_service.h"
#include "house/hal_navigation.h"
#include "house/hal_panel.h"
#include "house/house_power_core.h"
#include "house/still_spool.h"
#include "house/machine_signals.h"
#include "house/rest_rows.h"
#include "house/signal_relays.h"
#include "house/house_map.h"
#include "house/heavens_clouds.h"
#include "house/heavens_atmosphere.h"
#include "house/heavens_ephemeris.h"
#include "house/phong_board.h"
#include "house/photo_order.h"
#include "house/face_photo.h"
#include "house/board_controls.h"
#include "house/vcr_capture.h"
#include "house/playback_signals.h"
#include "house/data_dish.h"
#include "house/browser_phong_preview_settings.h"
#include "house/sheet_job_memory.h"
#include "nodus_shell_contract.h"
#include "python_row_workflow.h"
#include "house/freight_lift.h"
#include "house/work_view.h"
#include "terminal_layout.h"
#include "house/go_to_view.h"
#include "item_pictures.h"
#include "stack_fan_settings.h"
#include "tcp_byte_stream_tool.h"
#include "policy_port.h"
#include "frame_tensor_packet_tool.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace house_build {
namespace {

namespace fs = std::filesystem;
using studio::machines::FieldInitSettings;

constexpr int contact(int row, int pin = 0) { return GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE + pin; }

NodusHeadlessFifoConfig fifo(int bytes, int slots, int keep = 0) { return {bytes, slots, keep, -1, 2, 0, 0}; }
// A wire of tensor handles (the signal wires, the DVI-D and Wi-Fi tensor wires): eight bytes a packet.
NodusHeadlessFifoConfig tensors(int slots) { return {8, slots, 0, nodus_headless_abstract_tensor_type_id(), 2, 16, 0}; }

std::string read_bytes(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Cannot read " + path.string());
    return std::string(std::istreambuf_iterator<char>(in), {});
}

std::string utf8(const fs::path& path) {
    const auto u = path.generic_u8string();
    return std::string(u.begin(), u.end());
}

// A line's next quoted word.
std::string word(std::istringstream& in, const char* what) {
    std::string s;
    if (!(in >> std::quoted(s))) throw std::runtime_error(std::string("Invalid declaration: ") + what);
    return s;
}
template <class T> T number(std::istringstream& in, const char* what) {
    T v{};
    if (!(in >> v)) throw std::runtime_error(std::string("Invalid declaration: ") + what);
    return v;
}
bool more(std::istringstream& in) { return (in >> std::ws) && !in.eof(); }

std::string owner_of(const std::string& board) {
    const auto slash = board.rfind('/');
    if (slash == std::string::npos) throw std::runtime_error(board + " names no machine (its identity has no '/')");
    return board.substr(0, slash);
}

// The class text of a table: a packaged class (or the given one) with the machine's power board fields after its name.
std::string with_power(std::string class_text) {
    std::erase(class_text, '\r');   // a packaged class file may have Windows line ends
    if (class_text.find("field powered ") != std::string::npos) return class_text;
    const auto first = class_text.find('\n');
    const auto second = first == std::string::npos ? first : class_text.find('\n', first + 1);
    if (second == std::string::npos || class_text.compare(0, first, "nodus.table-class.v1") != 0)
        throw std::runtime_error("A table class does not open with its identity");
    return class_text.substr(0, second + 1) + kPowerBoardFields + class_text.substr(second + 1);
}
std::string classed(const std::string& name, const std::string& fields = {}) {
    return "nodus.table-class.v1\nclass " + name + "\n" + kPowerBoardFields + fields;
}

// A machine with no power model of its own (the network, the Blueprint, the I/O boards): always on. A machine with a
// supply the house wires to its latch: on at 85 V, off below 60 V, after two turns of good supply.
Bytes always_on() { return latch_settings(3, 85., 60., 1); }

// A machine in a parent canvas, found by its identity when another subsystem laid it, else made.
struct Machine {
    NodusHeadlessGraph* canvas{};
    NodusHeadlessGraph* parent{};
    int holder{-1}, holder_row{-1};
};
int place_table(HouseBuild& h, const std::string& identity, NodusHeadlessGraph** canvas) {
    NodusHeadlessGraph* where = nullptr;
    const int t = nodus_headless_find_place(h.top, ("@" + identity).c_str(), &where);
    if (canvas) *canvas = where;
    return t;
}
Machine machine_of(HouseBuild& h, NodusHeadlessGraph* parent, const std::string& name) {
    NodusHeadlessGraph* where = nullptr;
    if (place_table(h, name, &where) >= 0) parent = where;
    else if (parent == h.house) parent = h.place_parent(name);
    int holder = -1, holder_row = -1;
    auto* child = h.machine(parent, name, &holder, &holder_row);
    return {child, parent, holder, holder_row};
}
// A table of a canvas by its identity: the one already there (another subsystem laid it), else a new one.
// `existing` is set when it was already there.
int table_of(HouseBuild& h, NodusHeadlessGraph* canvas, const std::string& identity, bool* existing = nullptr) {
    NodusHeadlessGraph* where = nullptr;
    const int t = place_table(h, identity, &where);
    if (existing) *existing = t >= 0;
    if (t < 0) return h.table(canvas, identity);
    if (where != canvas) throw std::runtime_error(identity + " is a table of another machine");
    return t;
}
// The canvas row takes up the canvas ports declared since its canvas was last handed out.
void refresh(const Machine& m) {
    if (m.parent && m.holder >= 0 && m.holder_row >= 0)
        nodus_headless_row_canvas(m.parent, m.holder, m.holder_row);
}

// The mains of `board`'s machine to the power board of the table `name`: to its switch when it has one, and from there to
// its latch; else to the latch.
void wire_mains(HouseBuild& h, const std::string& board, const std::string& name, bool rocker) {
    const auto port=studio::machines::HousePowerDelivery::port_for(board);
    const auto source=mains_source(h,board);
    if (source.empty()) throw std::runtime_error(board+": no placed mains supply");
    const auto place="@"+name;
    const std::string volts="bytes "+std::to_string(sizeof(double))+" slots 2 keep 2";
    h.cable("@"+source+".*:"+port+" > "+place+(rocker?".power_switch:line":".power_latch:supply"),volts);
    if (rocker) h.cable(place+".power_switch:load > "+place+".power_latch:supply",volts+" empty skip");
}
} // namespace

// The power board of `table` on the mains of `board`'s machine. That machine's rear rocker, when it has one, is a contact
// in series on this board: the mains come in on the switch and the latch has its supply past it. A machine with no
// rocker has its latch on the mains. `table` is `board` unless the machine's supply feeds a table of another name.
void mains_board(HouseBuild& h, NodusHeadlessGraph* canvas, int table, const std::string& board,
                 const std::vector<std::pair<std::string, Bytes>>& bios, const std::string& name) {
    const auto rocker=rear_rocker(h,owner_of(board));
    if (rocker) h.row(canvas,table,"power_switch",switch_settings(*rocker));
    h.power_board(canvas,table,on_mains(),bios);
    wire_mains(h,board,name.empty()?board:name,rocker.has_value());
}
namespace {
// The network players' boards are laid with their switches (build_compute) before the house has its power, so their mains
// are run here, once the power machines stand.
void wire_avatar_mains(HouseBuild& h) {
    for (auto& line : h.lines_of("map_avatar_learning")) {
        std::string identity, carrier;
        line >> std::quoted(identity) >> std::quoted(carrier);
        if (rear_rocker(h,owner_of(carrier))) wire_mains(h,carrier,carrier+"/game controls",true);
    }
}

void edge(NodusHeadlessGraph* canvas, int from, int from_contact, int to, int to_contact, const NodusHeadlessFifoConfig& config,
          const std::string& what) {
    const GP_CanvasEdgeDesc ends{from, from_contact, to, to_contact};
    const int e = nodus_headless_add_edge(canvas, &ends, 0);
    if (e < 0 || !nodus_headless_configure_edge_fifo(canvas, e, &config)) throw std::runtime_error("Cannot wire " + what);
}
// A canvas's own input port, wired to a table's contact.
void port_in(NodusHeadlessGraph* canvas, const std::string& name, int table, int table_contact,
             const NodusHeadlessFifoConfig& config) {
    const int p = nodus_headless_declare_canvas_port(canvas, name.c_str(), GP_CANVAS_PORT_IN, 1);
    if (p < 0) throw std::runtime_error("Cannot declare the port " + name);
    edge(canvas, nodus_headless_canvas_root_module(canvas), p, table, table_contact, config, name);
}
// A table's contact wired to a canvas's own output port.
void port_out(NodusHeadlessGraph* canvas, const std::string& name, int table, int table_contact,
              const NodusHeadlessFifoConfig& config) {
    const int p = nodus_headless_declare_canvas_port(canvas, name.c_str(), GP_CANVAS_PORT_OUT, 1);
    if (p < 0) throw std::runtime_error("Cannot declare the port " + name);
    edge(canvas, table, table_contact, nodus_headless_canvas_root_module(canvas), p, config, name);
}

// A python chip deployed from a packaged descriptor: its tool id. A card whose own build is kept apart from the others'
// (the Wi-Fi radios) takes its own module library.
std::string python_chip(HouseBuild& h, const std::string& relative, bool isolate = false) {
    static std::map<std::string, std::string> deployed;
    const auto descriptor = h.packaged(relative);
    auto& id = deployed[descriptor.string()];
    if (!id.empty()) return id;
    auto library = h.built(descriptor.parent_path()) / "module_library";
    if (isolate) library /= descriptor.filename();
    GP_PythonRowDeploymentReport report{};
    char tool[1024]{};
    if (!nodus_headless_deploy_python_row(descriptor.string().c_str(), "best", nullptr, nullptr, nullptr, nullptr, NODUS_REPO_ROOT,
                                          library.string().c_str(), &report, tool, sizeof(tool), nullptr, 0, nullptr, 0))
        throw std::runtime_error("Cannot deploy the Python chip " + relative);
    return id = tool;
}
int chip_row(NodusHeadlessGraph* canvas, int table, const std::string& tool_id) {
    const int r = nodus_headless_bind_plugin_tool(canvas, table, tool_id.c_str());
    if (r < 0) throw std::runtime_error("Cannot put the chip " + tool_id + " in its table");
    return r;
}

// A stack table's input and output: an Input row before every row and an Output row after (the shape a Python chip
// reads and writes its stack in). The rows keep their settings. Contact 0 is the table's input, contact 1 its output.
void wrap_stack_io(NodusHeadlessGraph* g, int table) {
    const int n = nodus_headless_get_module_row_count(g, table);
    struct Row { GP_CanvasModuleRowInfo info{}; std::string id; std::vector<std::uint8_t> state; };
    std::vector<Row> rows(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        auto& row = rows[static_cast<std::size_t>(i)];
        char id[1024]{};
        if (!nodus_headless_get_module_row(g, table, i, &row.info, id, sizeof(id))) throw std::runtime_error("Cannot read a row");
        row.id = id;
        std::size_t size = 0;
        row.state.assign(1 << 16, 0);
        if (!nodus_headless_get_row_state(g, table, i, row.state.data(), row.state.size(), &size) && size > row.state.size()) {
            row.state.assign(size, 0);
            nodus_headless_get_row_state(g, table, i, row.state.data(), row.state.size(), &size);
        }
        row.state.resize(size);
    }
    std::vector<GP_CanvasModuleRowDesc> descs;
    descs.push_back({0, 0, 1, 0, nullptr});
    for (const auto& row : rows) descs.push_back({row.info.kind, row.info.tool, row.info.attachment_count, row.info.tool_origin, row.id.c_str()});
    descs.push_back({2, 0, 1, 0, nullptr});
    if (!nodus_headless_set_module_rows(g, table, descs.data(), static_cast<std::int32_t>(descs.size())))
        throw std::runtime_error("Cannot give a table its input and output");
    for (int i = 0; i < n; ++i) {
        const auto& state = rows[static_cast<std::size_t>(i)].state;
        if (!state.empty() && !nodus_headless_set_row_state(g, table, i + 1, state.data(), state.size()))
            throw std::runtime_error("A row lost its settings");
    }
}

// A machine whose canvas is a saved canvas: its text becomes the nested canvas the machine's canvas row holds. (The
// canvas row's own saved form, 'NCR1' v1 and the canvas text; HouseBuild::machine takes only an empty one.)
Machine machine_from_canvas(HouseBuild& h, NodusHeadlessGraph* parent, const std::string& name, const std::string& canvas_text) {
    if (parent==h.house) parent=h.place_parent(name);
    const int holder = h.table(parent, name);
    MemoryOutputArchive out;
    const std::uint32_t header[] = {0x3152434E, 1};
    const std::uint64_t size = canvas_text.size();
    out.write(header, sizeof(header));
    out.write(&size, sizeof(size));
    out.write(canvas_text.data(), canvas_text.size());
    const int r = h.row(parent, holder, "canvas_row", out.bytes);
    Machine m{nodus_headless_row_canvas(parent, holder, r), parent, holder};
    if (!m.canvas) throw std::runtime_error("Missing the canvas of " + name);
    return m;
}

std::string cable_text(int bytes, int slots) { return "bytes " + std::to_string(bytes) + " slots " + std::to_string(slots); }

const char* const kRasterContract = "bytes 8 slots 2 type abstract-tensor dtype 16 empty skip";

// ---------------------------------------------------------------------------------------------------------------------
// The RestRoute service: a table of the routes' columns, the dispatcher over it, and a card table for each Ethernet card.
void lay_rest(HouseBuild& h) {
    auto services = h.lines_of("map_rest_service");
    if (services.empty()) {
        if (h.has("map_rest_route") || h.has("map_rest_wire")) throw std::runtime_error("A RestRoute with no service");
        return;
    }
    if (services.size() != 1) throw std::runtime_error("One RestRoute service only");
    const auto identity = word(services[0], "RestRoute identity");
    word(services[0], "RestRoute topology");   // the old stored table: the service table is laid here
    // (its native lookup library is not used: the dispatcher answers from the table's columns)

    struct Route { std::int64_t ip{}, port{}, local{}, actions{}; };
    std::vector<Route> routes;
    for (auto& line : h.lines_of("map_rest_route")) {
        Route r;
        r.ip = number<std::int64_t>(line, "RestRoute ip");
        r.port = number<std::int64_t>(line, "RestRoute port");
        r.local = number<std::int64_t>(line, "RestRoute local port");
        r.actions = number<std::int64_t>(line, "RestRoute actions");
        routes.push_back(r);
    }
    std::sort(routes.begin(), routes.end(), [](const Route& a, const Route& b) { return std::tie(a.ip, a.port) < std::tie(b.ip, b.port); });
    for (std::size_t i = 1; i < routes.size(); ++i)
        if (std::tie(routes[i - 1].ip, routes[i - 1].port) == std::tie(routes[i].ip, routes[i].port))
            throw std::runtime_error("Duplicate RestRoute address");

    struct Card { int request{}, reply{}; };
    std::map<std::string, Card> cards;
    for (auto& line : h.lines_of("map_rest_wire")) {
        const auto card = word(line, "RestRoute card");
        std::string direction;
        int slots{};
        if (!(line >> direction >> slots) || (direction != "request" && direction != "reply") || slots < 1)
            throw std::runtime_error("Invalid RestRoute FIFO");
        auto& capacity = direction == "request" ? cards[card].request : cards[card].reply;
        if (capacity) throw std::runtime_error("Duplicate RestRoute FIFO for " + card);
        capacity = slots;
    }
    if (cards.empty() || cards.size() * 2 > GP_CANVAS_ROW_PORT_STRIDE || routes.empty())
        throw std::runtime_error("Incomplete RestRoute service or too many Ethernet cards for one row");

    const auto machine = machine_of(h, h.house, identity);
    auto* canvas = machine.canvas;
    if (!nodus_headless_set_scheduler_mode(canvas, 1)) throw std::runtime_error("Cannot schedule the RestRoute canvas");

    // The service table: the routes' columns, loaded at start, then the dispatcher over them.
    const std::string service_name = identity + "/RestRoute";
    const int service = h.table(canvas, service_name);
    std::string fields;
    for (const char* name : {"game_ip", "game_port", "local_port", "action_count"})
        fields += std::string("field ") + name + " int64 " + std::to_string(routes.size()) + "\n";
    h.table_class(canvas, service, classed("RestRoute", fields));
    std::vector<std::int64_t> ip, port, local, actions;
    for (const auto& r : routes) { ip.push_back(r.ip); port.push_back(r.port); local.push_back(r.local); actions.push_back(r.actions); }
    FieldInitSettings columns;
    columns.set("game_ip", ip).set("game_port", port).set("local_port", local).set("action_count", actions);
    h.power_board(canvas, service, always_on(), {{"field_init", saved(columns)}});
    h.row(canvas, service, "rest_dispatch", saved(studio::machines::RestDispatchSettings{cards.size(), routes.size()}));

    int index = 0;
    for (const auto& [card, link] : cards) {
        if (!link.request || !link.reply) throw std::runtime_error("Missing RestRoute FIFO for " + card);
        // Named by the card, so the house's cables find them: "orders_<card>", "replies_<card>" (a port name has no spaces).
        const std::string table_name = identity + " route " + card;
        const int table = h.table(canvas, table_name);
        // The card's route is a board: powered like every other, nothing runs on it unpowered.
        h.table_class(canvas, table, classed("EthernetRoute", ""));
        h.power_board(canvas, table, always_on(), {});
        const int orders = h.row(canvas, table, "ethernet_orders");
        const auto order = studio::machines::RestOrder{}.size() * sizeof(std::int64_t);
        h.cable("@" + table_name + ".*:request > @" + service_name + ".*:request_" + std::to_string(index),
                cable_text(int(order), link.request));
        h.cable("@" + service_name + ".*:reply_" + std::to_string(index) + " > @" + table_name + ".*:reply",
                cable_text(int(order), link.reply));
        port_in(canvas, "orders_" + card, table, contact(orders, 0), fifo(int(order), link.request));
        port_out(canvas, "replies_" + card, table, contact(orders, 3), fifo(int(order), link.reply));
        ++index;
    }
    refresh(machine);
}

// ---------------------------------------------------------------------------------------------------------------------
// The Blueprint: its board with the LC transmitter and DVI-D output, the board that reads its map's files at start, the
// Walk / Collide LC receiver, and the ceiling projector's input (with its buffer board when it has one).
void lay_blueprint(HouseBuild& h) {
    auto lines = h.lines_of("map_blueprint");
    if (lines.empty()) {
        if (h.has("map_blueprint_video") || h.has("map_blueprint_video_buffer")) throw std::runtime_error("A projector with no Blueprint");
        return;
    }
    if (lines.size() != 1) throw std::runtime_error("One Blueprint only");
    const auto board = word(lines[0], "Blueprint board");
    word(lines[0], "Blueprint map");   // the map's identity: the manifest carries it, the Walk / Collide chip checks it

    std::int64_t cards = 0;
    studio::machines::BlueprintDisplaySettings display;
    {
        // The reference library: a card a line (title, identity, room, drawing, then its details, each quoted).
        std::istringstream library(read_bytes(h.packaged("blueprint-library/cards.txt")));
        for (std::string line; std::getline(library, line);) {
            if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
            ++cards;
            std::istringstream fields(line);
            auto& card = display.cards.emplace_back();
            if (!(fields >> std::quoted(card.title) >> std::quoted(card.identity) >> std::quoted(card.room) >> std::quoted(card.drawing)))
                throw std::runtime_error("Invalid Blueprint reference card");
            for (std::string detail; fields >> std::quoted(detail);) card.details.push_back(detail);
        }
        if (!cards) throw std::runtime_error("Empty Blueprint reference library");
    }
    const bool video = h.has("map_blueprint_video");
    const auto desk = machine_of(h, h.house, owner_of(board));

    // The board that reads the map's files at start and sends them to the transmitter's three file pins.
    const std::string files_name = board + " map files";
    const int files = h.table(desk.canvas, files_name);
    h.table_class(desk.canvas, files, classed("BlueprintFiles"));
    using studio::machines::FileSourceSettings;
    h.power_board(desk.canvas, files, always_on(),
                  {{"file_source", saved(FileSourceSettings{utf8(h.packaged("blueprint-map.txt"))})},
                   {"file_source", saved(FileSourceSettings{utf8(h.packaged("geometry.f32"))})},
                   {"file_source", saved(FileSourceSettings{utf8(h.packaged("blueprint-projection.bmp"))})}});

    // The Blueprint's board: the transmitter, the DVI-D output.
    const int table = h.table(desk.canvas, board);
    h.table_class(desk.canvas, table, classed("BlueprintState",
        "field channel int64 1\nfield reference int64 1\nfield cards int64 1\nfield control int64 1\n"
        "field revision int64 1\nfield published int64 1\nfield wall int64 1\n"));
    h.power_board(desk.canvas, table, always_on(), {});
    const int tx = h.row(desk.canvas, table, "blueprint_publish", saved(studio::machines::BlueprintPublishSettings{cards}));
    const int video_tx = video ? h.row(desk.canvas, table, "blueprint_video_tx") : -1;
    // The files, rows 3 to 5 of their board (after its latch, break and if), to the transmitter's manifest, mesh and slide.
    const auto tensor_wire = "bytes 8 slots 2 type abstract-tensor dtype 16";
    h.cable("@" + files_name + ".3:file > @" + board + "." + std::to_string(tx) + ":manifest", tensor_wire);
    // The mesh: its file row to the board's mesh fan, a clone row and a multi-port output (owner, 2026-12-19: "clone row
    // followed by a multi port output"), each port cabled straight to a machine that takes the mesh: the transmitter,
    // and every Geometry Filter (on its camera's canvas: a direct wire). Each reader owns the tensor it is sent.
    {
        std::vector<FoundRow> filters;
        const auto filter_tool = h.tool_id("rack_filter");
        if (filter_tool.empty()) throw std::runtime_error("The row rack_filter did not build");
        find_tool_rows(h.top, filter_tool, filters);
        if(h.has("map_projectile_ray_product")) {
            const auto projectile_tool=h.tool_id("projectile_geometry");
            if(projectile_tool.empty())throw std::runtime_error("The posed projectile geometry row did not build");
            find_tool_rows(h.top,projectile_tool,filters);
        }
        const auto ports = static_cast<std::uint32_t>(1 + filters.size());
        const auto fan_name = board + " mesh fan";
        const int fan = h.table(desk.canvas, fan_name);
        h.table_class(desk.canvas, fan, classed("MeshFan"));
        const auto clone_id = h.tool_id("tensor_clone"), out_id = h.tool_id("stack_out");
        const auto latch_id = h.tool_id("power_latch"), break_id = h.tool_id("flow_break"), if_id = h.tool_id("flow_if"),
                   end_id = h.tool_id("flow_end");
        if (clone_id.empty() || out_id.empty()) throw std::runtime_error("The mesh fan's rows did not build");
        // A powered board: Input | latch | flow_break(powered) | flow_if(boot) | flow_end | [clone] | the outputs.
        std::vector<GP_CanvasModuleRowDesc> descs{{0, 0, 1, 0, nullptr}, {1, 0, 0, 1, latch_id.c_str()},
                                                  {1, 0, 0, 1, break_id.c_str()}, {1, 0, 0, 1, if_id.c_str()},
                                                  {1, 0, 0, 1, end_id.c_str()}};
        if (ports > 1) descs.push_back({1, 0, 0, 1, clone_id.c_str()});
        descs.push_back({1, 0, 0, 1, out_id.c_str()});
        if (!nodus_headless_set_module_rows(desk.canvas, fan, descs.data(), static_cast<int>(descs.size())) ||
            !nodus_headless_set_module_stack_contract(desk.canvas, fan, 1) ||
            !nodus_headless_set_module_empty_input(desk.canvas, fan, 1))
            throw std::runtime_error("Cannot lay the Blueprint's mesh fan");
        const auto set = [&](int row, const Bytes& settings) {
            if (!nodus_headless_set_row_state(desk.canvas, fan, row, settings.data(), settings.size()))
                throw std::runtime_error("The mesh fan refused its settings");
        };
        set(1, always_on());
        set(2, flow_state("powered", 0));
        set(3, flow_state("boot", 1));
        set(4, flow_state({}, 1));
        if (ports > 1) set(5, saved(TensorCloneSettings{ports - 1}));
        set(ports > 1 ? 6 : 5, saved(StackOutSettings{ports}));
        const auto fan_place = "@" + h.identity(desk.canvas, fan);
        h.cable("@" + files_name + ".4:file > " + fan_place + ".io:0", tensor_wire);
        h.cable(fan_place + ".*:out0 > @" + board + "." + std::to_string(tx) + ":mesh", tensor_wire);
        for (std::size_t k = 0; k < filters.size(); ++k)
            h.cable(fan_place + ".*:out" + std::to_string(k + 1) + " > @" + h.identity(filters[k].graph, filters[k].table) +
                        ".*:mesh", tensor_wire);
    }
    h.cable("@" + files_name + ".5:file > @" + board + "." + std::to_string(tx) + ":slide", tensor_wire);
    // The panel's presses in and its status out. (The fiber to the receiver is the house's cable, map_cable.)
    port_in(desk.canvas, "blueprint_press", table, contact(tx, 1), fifo(8, 32));
    port_out(desk.canvas, "blueprint_status", table, contact(tx, 2), fifo(int(sizeof(studio::machines::BlueprintStatus)), 2, 2));

    // The Blueprint's screen: its display row draws the slide (channel 0) or the selected reference card (channel 1) from the
    // transmitter's status, on a table of its own with its own copy of the slide file; the picture is the Phong raster row's
    // port 22. The screen's size is the property's blueprint_screen; the faceplate controls the card pages lay out are its
    // face_control lines.
    if (auto screen = h.lines_of("blueprint_screen"); !screen.empty()) {
        int material{};
        screen[0] >> material >> display.width >> display.height;
        if (!screen[0] || display.width < 1 || display.height < 1) throw std::runtime_error("Invalid Blueprint screen");
        display.folder = utf8(h.packaged("blueprint-library"));
        for (auto& line : h.lines_of("face_control")) {
            studio::machines::BlueprintControl control;
            std::string identity, machine, action;
            int drag{};
            line >> std::quoted(control.owner) >> std::quoted(identity) >> std::quoted(control.label) >> std::quoted(machine) >>
                std::quoted(action) >> drag;
            std::array<double, 3>* vectors[]{&control.center, &control.right, &control.up};
            for (auto* v : vectors) line >> (*v)[0] >> (*v)[1] >> (*v)[2];
            std::array<double, 3> normal{};
            line >> normal[0] >> normal[1] >> normal[2] >> control.half[0] >> control.half[1];
            if (!line) throw std::runtime_error("Invalid faceplate control " + identity);
            int rear{};
            if (more(line)) {
                line >> rear >> control.panel_center[0] >> control.panel_center[1] >> control.panel_center[2] >> control.panel_half[0] >>
                    control.panel_half[1];
                if (!line) throw std::runtime_error("Invalid faceplate control panel " + identity);
            }
            control.rear = std::uint8_t(rear != 0);
            display.controls.push_back(std::move(control));
        }
        const std::string display_name = board + " display";
        const int shown = h.table(desk.canvas, display_name);
        h.table_class(desk.canvas, shown, classed("BlueprintDisplay"));
        h.power_board(desk.canvas, shown, always_on(), {});
        h.row(desk.canvas, shown, "blueprint_display", saved(display));
        const int slide_files = h.table(desk.canvas, board + " display slide");
        h.table_class(desk.canvas, slide_files, classed("BlueprintDisplaySlide"));
        h.power_board(desk.canvas, slide_files, always_on(),
                      {{"file_source", saved(FileSourceSettings{utf8(h.packaged("blueprint-projection.bmp"))})}});
        const auto tensor_wire = "bytes 8 slots 2 type abstract-tensor dtype 16";
        h.cable("@" + board + ".blueprint_publish:6 > @" + display_name + ".blueprint_display:0", "bytes " + std::to_string(sizeof(studio::machines::BlueprintStatus)) + " slots 2 keep 2 on_change 1");
        h.cable("@" + board + " display slide.3:file > @" + display_name + ".blueprint_display:1", tensor_wire);
        if (const auto raster = h.raster_board(); !raster.empty())
            h.cable("@" + display_name + ".blueprint_display:2 > @" + raster + ".phong_raster:22", kRasterContract);
    }

    // Walk / Collide's LC receiver, on the walker's machine, and the fiber's deliveries out to its view.
    auto machines = h.lines_of("map_walk_board");
    if (machines.empty()) throw std::runtime_error("The Blueprint needs the Walk / Collide map machine");
    const auto walker = machine_of(h, h.house, owner_of(word(machines[0], "walk board")));
    const int receiver = h.table(walker.canvas, "Walk / Collide LC receiver");
    h.table_class(walker.canvas, receiver, classed("LCReceiver"));
    h.power_board(walker.canvas, receiver, always_on(), {});
    const int rx = h.row(walker.canvas, receiver, "blueprint_receive");
    port_out(walker.canvas, "blueprint_delivery", receiver, contact(rx, 1), tensors(8));
    refresh(walker);

    if (video) {
        auto projector_lines = h.lines_of("map_blueprint_video");
        const auto projector = word(projector_lines[0], "projector board");
        const auto owner = machine_of(h, h.house, owner_of(projector));
        const int input = h.table(owner.canvas, projector);
        h.table_class(owner.canvas, input, classed("ProjectorInput"));
        h.power_board(owner.canvas, input, always_on(), {});
        const int projector_rx = h.row(owner.canvas, input, "blueprint_video_rx");
        // The shell's picture for the Blueprint's screen in; the projector's picture out to the shell's view.
        port_in(desk.canvas, "blueprint_video", table, contact(video_tx, 1), tensors(2));
        port_out(owner.canvas, "projector_picture", input, contact(projector_rx, 1), tensors(2));
        // The live picture through the projector: the matrix's projector output in on "live_video", out on "live_frame"
        // to the Phong board's screen (both ends are the house's cables, map_cable), a frame (24 bytes) two deep.
        {
            const int in = nodus_headless_declare_canvas_port(owner.canvas, "live_video", GP_CANVAS_PORT_IN, 1);
            const int out = nodus_headless_declare_canvas_port(owner.canvas, "live_frame", GP_CANVAS_PORT_OUT, 1);
            if (in < 0 || out < 0) throw std::runtime_error("Cannot declare the projector's live video ports");
            const int lens = nodus_headless_canvas_root_module(owner.canvas);
            edge(owner.canvas, lens, in, lens, out, fifo(24, 2), "the projector's live picture");
        }
        for (auto& line : h.lines_of("map_blueprint_video_buffer")) {
            const auto buffer_board = word(line, "buffer board");
            const int slots = number<int>(line, "buffer slots");
            if (buffer_board.empty() || slots < 1) throw std::runtime_error("Invalid projector video buffer board");
            if (buffer_board.rfind(owner_of(projector) + "/", 0) != 0)
                throw std::runtime_error("The projector's video buffer is not on the projector's machine");
            // The buffer is a machine of its own: a lossless edge of `slots` frames from its in port to its out port.
            const auto buffer = machine_of(h, owner.canvas, buffer_board);
            const int in = nodus_headless_declare_canvas_port(buffer.canvas, "frame_in", GP_CANVAS_PORT_IN, 1);
            const int out = nodus_headless_declare_canvas_port(buffer.canvas, "frame_out", GP_CANVAS_PORT_OUT, 1);
            if (in < 0 || out < 0) throw std::runtime_error("Cannot declare the projector buffer's ports");
            const int root = nodus_headless_canvas_root_module(buffer.canvas);
            edge(buffer.canvas, root, in, root, out, tensors(slots), "the projector's video buffer");
            refresh(buffer);
            // The buffer into the projector's input. (The DVI-D cable into the buffer is the house's cable, map_cable.)
            edge(owner.canvas, buffer.holder, contact(0, 1), input, contact(projector_rx, 0), tensors(4),
                 "the projector buffer to its input");
        }
        refresh(owner);
    }
    refresh(desk);
}

// ---------------------------------------------------------------------------------------------------------------------
// The chip programmer: its saved canvas, with its LINK port, in the house. (Its contract pair, its Turing compile host
// and its notebooks are the process's, not the canvas's: see the report.)
void lay_programmer(HouseBuild& h) {
    auto lines = h.lines_of("map_programmer");
    if (lines.empty()) return;
    if (lines.size() != 1) throw std::runtime_error("One placed chip programmer only");
    const auto board = word(lines[0], "programmer board");
    const auto topology = word(lines[0], "programmer canvas");
    // Its market and worker rows are the process's contract pair of its prefix: acquired before its canvas loads, so
    // they are made; the house canvas records the pair (CONTRACT_PAIR), and a load acquires it again.
    const auto prefix = word(lines[0], "programmer prefix");
    int capacity = 0;
    uint64_t loan = 0;
    if (!(lines[0] >> capacity >> loan) || capacity < 1 || !loan ||
        !nodus_headless_acquire_contract_pair_with_loan(prefix.c_str(), capacity, loan))
        throw std::runtime_error("Cannot acquire the chip programmer's contract pair " + prefix);
    machine_from_canvas(h, h.house, board, read_bytes(h.packaged(topology)));
}

// ---------------------------------------------------------------------------------------------------------------------
// The Fabricator Server's panel order card: a Python chip on a class table, its manifest loaded at start, and a mail slot
// for the shell's posts and the reply mailboxes.
void lay_assembler_job(HouseBuild& h, NodusHeadlessGraph* server, int server_table, int server_mail,
                       std::istringstream& declaration) {
    const auto board = word(declaration, "assembler board");
    const auto schema = word(declaration, "assembler class");
    const auto phy = word(declaration, "assembler PHY");
    const auto unpack = word(declaration, "assembler register inputs");
    const auto firmware = word(declaration, "assembler firmware");
    const auto pack = word(declaration, "assembler register outputs");
    const auto owner = owner_of(board);
    const auto station = machine_of(h, h.house, owner);
    const auto unpack_id = h.tool_id("stack_unpack");
    const auto pack_id = h.tool_id("stack_pack");
    if (h.tool_id("canvas_row").empty()) throw std::runtime_error("The assembler has no canvas row");
    if (h.tool_id("ring_controller").empty()) throw std::runtime_error("The assembler has no ring controller");
    const auto ring_name = owner + "/ibm-ring";
    const int ring = nodus_headless_add_rack(station.canvas, ring_name.c_str(), 2, unpack_id.c_str(),
                                           "nodus.canvas_row", pack_id.c_str());
    if (ring < 0) throw std::runtime_error("Cannot create the assembler's IBM ring table");
    if (!nodus_headless_set_module_empty_input(station.canvas, ring, 1))
        throw std::runtime_error("Cannot clock the assembler's IBM ring table");

    // The first two rows of a rack are RING IN and unpack. Its clock and assembler are the next two canvas rows.
    const auto open_station = [&](int row) {
        static constexpr char empty[] = "CANVAS V4\n1280 720 48\nOFFSET 0 0\n";
        const std::uint32_t header[] = {0x3152434E, 1};
        const std::uint64_t size = sizeof(empty) - 1;
        Bytes state(sizeof(header) + sizeof(size) + size);
        std::memcpy(state.data(), header, sizeof(header));
        std::memcpy(state.data() + sizeof(header), &size, sizeof(size));
        std::memcpy(state.data() + sizeof(header) + sizeof(size), empty, size);
        if (!nodus_headless_set_row_state(station.canvas, ring, row, state.data(), state.size()))
            throw std::runtime_error("Cannot open a station on " + ring_name);
        auto* held = nodus_headless_row_canvas(station.canvas, ring, row);
        if (!held) throw std::runtime_error("Missing a station canvas on " + ring_name);
        return held;
    };
    auto* clock = open_station(2);
    auto* machine = open_station(3);
    const auto ring_board = [&](NodusHeadlessGraph* held, const std::string& name, const char* tool) {
        const int table = h.table(held, name);
        const auto id = h.tool_id(tool);
        const GP_CanvasModuleRowDesc sequence[] = {{0, 0, 1, 0, nullptr}, {1, 0, 0, 1, unpack_id.c_str()},
            {1, 0, 0, 1, id.c_str()}, {1, 0, 0, 1, pack_id.c_str()}, {2, 0, 1, 0, nullptr}};
        if (id.empty() || !nodus_headless_set_module_rows(held, table, sequence, std::size(sequence)))
            throw std::runtime_error("Cannot fit " + name);
        port_in(held, "ring_in", table, 0, tensors(8));
        port_out(held, "ring_out", table, 1, tensors(8));
        return table;
    };
    const int clock_table = ring_board(clock, owner + "/ring clock", "ring_clock");
    port_in(clock, "contracts", clock_table, contact(2), tensors(8));
    const int timing_table = ring_board(machine, owner + "/ring timing", "ring_timing");
    const int table = h.table(machine, board);
    h.table_class(machine, table, with_power(read_bytes(h.packaged(schema))));
    mains_board(h, machine, table, board, {});
    const int gate = h.row(machine, table, "timing_gate");
    edge(machine, timing_table, contact(2), table, contact(gate), fifo(sizeof(nodus::ring_clock::Contract), 8),
         owner + " timing ribbon");
    const int root = nodus_headless_canvas_root_module(machine);
    const auto hook_wire = [&](const char* name, int module, int out, int in) {
        const int port = nodus_headless_declare_canvas_port(machine, name, GP_CANVAS_PORT_HOOK, 0);
        if (port < 0) throw std::runtime_error("Cannot declare the assembler's timing hook");
        edge(machine, module, out, root, port, tensors(8), name);
        edge(machine, root, port, module, in, tensors(8), name);
    };
    hook_wire("timing_hooks", timing_table, contact(2, 1), contact(2, 2));
    hook_wire("gate_hooks", table, contact(gate, 1), contact(gate, 2));

    studio::machines::FieldMailSettings ethernet;
    ethernet.packets.push_back({"assembler_reply", "assembler_reply"});
    const int jack = h.row(machine, table, "field_mail", saved(ethernet));
    for (const auto& descriptor : {phy, unpack, firmware, pack})
        chip_row(machine, table, python_chip(h, descriptor));
    nodus_headless_row_canvas(station.canvas, ring, 2);
    nodus_headless_row_canvas(station.canvas, ring, 3);
    refresh(station);
    const auto frames = fifo(sizeof(studio::machines::FieldMail), 4);
    char error[512]{};
    if (nodus_headless_connect_across(server, server_table, contact(server_mail, 2),
            machine, table, contact(jack, 0), "assembler.net.receive", &frames, error, sizeof(error)) < 0
        || nodus_headless_connect_across(machine, table, contact(jack, 2),
            server, server_table, contact(server_mail, 0), "assembler.net.transmit", &frames, error, sizeof(error)) < 0)
        throw std::runtime_error("Cannot connect the assembler's Ethernet jack: " + std::string(error));
}

void lay_panel_order(HouseBuild& h) {
    auto lines = h.lines_of("map_panel_order");
    if (lines.empty()) return;
    if (lines.size() != 1) throw std::runtime_error("One Fabricator Server panel order card only");
    const auto board = word(lines[0], "panel order board");
    const auto schema = word(lines[0], "panel order class");
    const auto descriptor = word(lines[0], "panel order descriptor");
    const auto manifest = word(lines[0], "panel order manifest");
    const auto machine = machine_of(h, h.house, owner_of(board));
    auto* canvas = machine.canvas;
    const int table = h.table(canvas, board);
    const auto class_text = with_power(read_bytes(h.packaged(schema)));
    h.table_class(canvas, table, class_text);
    FieldInitSettings start;
    start.set_bytes("manifest", read_bytes(h.packaged(manifest)), 0, true);
    mains_board(h, canvas, table, board, {{"field_init", saved(start)}});
    chip_row(canvas, table, python_chip(h, descriptor));
    // Its mail slot, a row after the server: posts and pickup marks in, the reply mailboxes out.
    const int mail = h.row(canvas, table, "field_mail", saved(studio::machines::FieldMailSettings{{"reply", "stock_reply"}, {}, {}}));
    port_in(canvas, "server_mail", table, contact(mail, 0), fifo(int(sizeof(studio::machines::FieldMail)), 32));
    port_out(canvas, "server_reports", table, contact(mail, 1), fifo(int(sizeof(studio::machines::FieldReport)), 32));
    auto assembler = h.lines_of("map_assembler_job");
    if (assembler.size() > 1) throw std::runtime_error("One assembler on this Fabricator Server");
    if (!assembler.empty()) {
        studio::machines::FieldMailSettings ethernet;
        ethernet.packets.push_back({"assembler_request", "assembler_line"});
        const int server_jack = h.row(canvas, table, "field_mail", saved(ethernet));
        lay_assembler_job(h, canvas, table, server_jack, assembler.front());
    }
    // A separate FIFO preserves orders under backpressure and gives the cabinet its own physical cable.
    // Old order-card packages have no arrivals field and remain loadable.
    if (class_text.find("field stock_arrivals ") != std::string::npos) {
        const int arrivals = h.row(canvas, table, "field_mail", saved(studio::machines::FieldMailSettings{{"stock_arrivals"}, {}}));
        port_out(canvas, "stock_arrivals", table, contact(arrivals, 1), fifo(int(sizeof(studio::machines::FieldReport)), 16));
    }
    refresh(machine);
}

// ---------------------------------------------------------------------------------------------------------------------
// The sheet motion cards (the cutters, the folders, the bench printer): each a Python chip on a class table, its first
// job's tapes and counts loaded at start, a mail slot, and the cutters' completed covers on wires to the folders.
void lay_sheet_motion(HouseBuild& h) {
    struct Phase { std::string name, tape; double duration{}; std::vector<double> origin; };
    struct Job { std::string name, label; double stock{}; int filament{}; std::vector<Phase> phases; };
    struct Card { std::string schema, descriptor, source; double stock{}; int filament{}; std::vector<Job> jobs; };
    std::map<std::string, Card> cards;
    std::vector<std::string> order;
    for (auto& line : h.lines_of("map_sheet_motion")) {
        const auto identity = word(line, "sheet motion board");
        Card card;
        card.schema = word(line, "sheet motion class");
        card.descriptor = word(line, "sheet motion descriptor");
        if (more(line)) {
            card.source = word(line, "sheet stock source");
            card.stock = number<double>(line, "sheet stock");
            if (card.stock < 0) throw std::runtime_error("Invalid sheet stock source " + identity);
        }
        if (more(line)) {
            card.filament = number<int>(line, "printer spool");
            if (card.filament < 0) throw std::runtime_error("Invalid printer spool on " + identity);
        }
        card.jobs.push_back(card.source.empty() ? Job{"cover", "Tone generator cover", card.stock, 0, {}}
                                                : Job{"fold", "Fold cover", card.stock, 0, {}});
        if (identity.empty() || !cards.emplace(identity, std::move(card)).second)
            throw std::runtime_error("Invalid placed sheet motion card " + identity);
        order.push_back(identity);
    }
    for (auto& line : h.lines_of("map_sheet_job")) {
        const auto identity = word(line, "sheet job board");
        const auto slot = number<std::size_t>(line, "sheet job slot");
        Job job;
        job.name = word(line, "sheet job name");
        job.label = word(line, "sheet job label");
        job.stock = number<double>(line, "sheet job stock");
        if (job.name.empty() || job.label.empty() || job.stock < 0) throw std::runtime_error("Invalid prepared sheet job");
        if (more(line)) job.filament = number<int>(line, "sheet job filament");
        auto& jobs = cards.at(identity).jobs;
        if (slot == 0 && jobs.size() == 1 && jobs.front().phases.empty()) jobs.front() = std::move(job);
        else if (slot == jobs.size()) jobs.push_back(std::move(job));
        else throw std::runtime_error("Invalid prepared sheet job slot");
    }
    for (auto& line : h.lines_of("map_sheet_phase")) {
        const auto identity = word(line, "sheet phase board");
        Phase phase;
        phase.name = word(line, "sheet phase name");
        phase.tape = word(line, "sheet phase tape");
        phase.duration = number<double>(line, "sheet phase duration");
        const auto axes = number<unsigned>(line, "sheet phase axes");
        if (!std::isfinite(phase.duration) || phase.duration < 0. || axes < 1 || axes > 16)
            throw std::runtime_error("Invalid prepared sheet motion phase");
        for (unsigned i = 0; i < axes; ++i) phase.origin.push_back(number<double>(line, "sheet axis origin"));
        std::size_t slot = 0;
        if (more(line)) slot = number<std::size_t>(line, "sheet phase job slot");
        cards.at(identity).jobs.at(slot).phases.push_back(std::move(phase));
    }

    struct Laid { Machine machine; int table{}, mail{}; };
    std::map<std::string, Laid> laid;
    // This is the same product declaration used by build_fabricators to lay the registered cover-blank wire.
    // Only legacy packages which lack that product retain the aggregate completion-count feed.
    std::map<std::string,std::map<std::string,std::string>> job_products;
    for (auto& line : h.lines_of("map_job_product")) {
        const auto machine=word(line,"job machine"), job=word(line,"job name");
        job_products[machine][job]=word(line,"job product");
    }
    const auto registered_blank=[&](const std::string& source) {
        return !source.empty() && job_products[source.substr(0,source.rfind('/'))]["cover"]=="sheet/cover-blank";
    };
    // The motion boards use the same standard timing law as the render card. Their own fitted crystals
    // receive the graph's game-time reference instead of the render gate's wall-time reference.
    const auto timing=crystal_timing_product(h);
    for (const auto& board : order) {
        auto& card = cards.at(board);
        if (card.jobs.empty() || (!card.source.empty() && (card.source == board || !cards.contains(card.source))))
            throw std::runtime_error("Invalid prepared job for " + board);
        std::set<std::string> names;
        std::vector<double> stock, costs;
        for (const auto& job : card.jobs) {
            if (job.phases.empty() || job.phases.size() > 2 || !names.insert(job.name).second)
                throw std::runtime_error("Invalid sheet job " + job.name + " on " + board);
            if (job.phases.size() == 2 && job.phases[1].origin != job.phases[0].origin)
                throw std::runtime_error("Prepared program does not fit " + board);
            stock.push_back(job.stock);
            costs.push_back(job.filament);
        }
        if (card.filament && std::any_of(costs.begin(), costs.end(), [](double c) { return c <= 0; }))
            throw std::runtime_error("A print has no material charge on " + board);

        const auto machine = machine_of(h, h.house, owner_of(board));
        auto* canvas = machine.canvas;
        const int table = h.table(canvas, board);
        const double crystal=board_crystal(h,board);
        if (timing.empty() || !(crystal>0.)) throw std::runtime_error(board+": no timing-card product or fitted crystal");
        h.table_class(canvas, table, timed_class(h,timing,with_power(read_bytes(h.packaged(card.schema)))));
        // Loaded at start: the first job's tapes and origin, and the stock and material counts.
        FieldInitSettings start;
        const auto& first = card.jobs.front();
        start.set_bytes("tape", read_bytes(h.packaged(first.phases[0].tape)), 0, true);
        start.set_bytes("next_tape", first.phases.size() > 1 ? read_bytes(h.packaged(first.phases[1].tape)) : std::string(), 0, true);
        start.set("base", first.phases[0].origin).set("pos", first.phases[0].origin);
        if (card.filament) {
            start.set("consumption", costs);
            start.set_one<std::int32_t>("filament", card.filament);
        } else {
            start.set("available", stock);
        }
        mains_board(h, canvas, table, board, {{"field_init", saved(start)}});
        lay_timing_card(h,canvas,table,timing,"period_s",crystal);
        h.row(canvas,table,"board_controls");
        // The selector on the motion chip changes the job-memory address. Lay the corresponding programs on
        // its memory chip; the single-job brake already has its program loaded by the BIOS.
        if (card.jobs.size()>1) {
            studio::machines::SheetJobMemorySettings memory;
            for (const auto& job : card.jobs) {
                const bool external=job.name=="custom";
                memory.jobs.push_back({
                    external?std::string():read_bytes(h.packaged(job.phases[0].tape)),
                    !external && job.phases.size()>1?read_bytes(h.packaged(job.phases[1].tape)):std::string(),
                    job.phases[0].origin,external});
            }
            h.row(canvas,table,"sheet_job_memory",saved(memory));
        }
        chip_row(canvas, table, python_chip(h, card.descriptor));
        // A cutter watches its completed covers for the cards that fold them.
        studio::machines::FieldMailSettings mail_settings;
        for (const auto& [other, folder] : cards)
            if (folder.source == board && !registered_blank(folder.source)) {
                const auto slot = std::find_if(card.jobs.begin(), card.jobs.end(), [](const Job& j) { return j.name == "cover"; });
                if (slot == card.jobs.end()) throw std::runtime_error("Unknown sheet job cover on " + board);
                mail_settings.watches.push_back({"completed", std::size_t(slot - card.jobs.begin()), "available"});
            }
        const int mail = h.row(canvas, table, "field_mail", saved(mail_settings));
        port_in(canvas, "mail:" + board, table, contact(mail, 0), fifo(int(sizeof(studio::machines::FieldMail)), 64));
        refresh(machine);
        laid[board] = {machine, table, mail};
    }
    // The cutters' completed covers, on wires from their mail slots to the folders'.
    for (const auto& board : order) {
        const auto& card = cards.at(board);
        if (card.source.empty() || registered_blank(card.source)) continue;
        h.cable("@" + card.source + ".*:watched > @" + board + ".*:watched in",
                cable_text(int(sizeof(studio::machines::FieldMail)), 8));
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// A printer's (or the office paper's) Wi-Fi: two radio cards, and the office laser card behind the second, in one canvas.
struct Wifi {
    int slots{};
    std::vector<std::string> plugs;
    std::vector<std::pair<std::string, std::string>> boards;
    std::string laser_owner, laser_descriptor;
    int separator_pad{};
};
Wifi read_wifi(HouseBuild& h, const std::string& key, const std::string& board_key, const std::string& laser_key) {
    Wifi wifi;
    for (auto& line : h.lines_of(key)) {
        wifi.slots = number<int>(line, "Wi-Fi slots");
        wifi.plugs.push_back(word(line, "Wi-Fi peer cable"));
    }
    for (auto& line : h.lines_of(board_key)) {
        auto board = word(line, "Wi-Fi card");
        wifi.boards.emplace_back(std::move(board), word(line, "Wi-Fi card package"));
    }
    if (!laser_key.empty())
        for (auto& line : h.lines_of(laser_key)) {
            wifi.laser_owner = word(line, "office laser owner");
            wifi.laser_descriptor = word(line, "office laser package");
            if (more(line)) wifi.separator_pad = number<int>(line, "separator pad");
        }
    return wifi;
}
void lay_wifi(HouseBuild& h, const Wifi& wifi, const std::string& label) {
    if (wifi.boards.empty()) return;
    if (wifi.boards.size() != 2 || wifi.slots < 1 || wifi.plugs.size() != 1)
        throw std::runtime_error("The printer Wi-Fi pair needs two radios and the switch peer cable");
    const auto machine = machine_of(h, h.place_parent(wifi.boards[0].first), label);
    auto* destination=h.place_parent(wifi.boards[1].first);
    const auto remote=destination==machine.parent?machine:machine_of(h,destination,label+"/receiver");
    auto* canvas = machine.canvas;
    if (!nodus_headless_set_scheduler_mode(canvas, 1)) throw std::runtime_error("Cannot configure the printer Wi-Fi canvas");
    std::array<int, 2> radios{};
    for (std::size_t i = 0; i < radios.size(); ++i) {
        auto* canvas=i?remote.canvas:machine.canvas;
        const auto& [board, descriptor] = wifi.boards[i];
        // The radio is a card seated on its board (the printer's motion board, the rack's Wi-Fi board, which carries
        // both pairs' radios): its table is "<board>/<chip>", the chip named by its descriptor (chip.<name>.pyrow).
        auto chip = std::filesystem::path(descriptor).filename().string();
        if (chip.rfind("chip.", 0) == 0) chip = chip.substr(5);
        if (const auto dot = chip.rfind(".pyrow"); dot != std::string::npos) chip = chip.substr(0, dot);
        const int table = h.table(canvas, board + "/" + chip);
        h.table_class(canvas, table, classed("WifiRadio"));
        h.power_board(canvas, table, always_on(), {});
        chip_row(canvas, table, python_chip(h, descriptor, true));
        if (!nodus_headless_set_module_empty_input(canvas, table, 1)) throw std::runtime_error("Cannot mount the printer Wi-Fi card on " + board);
        wrap_stack_io(canvas, table);
        radios[i] = table;
    }
    int reply = radios[1];
    if (!wifi.laser_descriptor.empty()) {
        auto* canvas=remote.canvas;
        const int laser = h.table(canvas, wifi.laser_owner + "/laser-engine");
        FieldInitSettings start;
        if (wifi.separator_pad) {
            h.table_class(canvas, laser, classed("OfficeLaser", "field paper_feed int64 3\n"));
            start.set("paper_feed", std::vector<std::int64_t>{500, 0, 0});
        } else {
            h.table_class(canvas, laser, classed("OfficeLaser"));
        }
        h.power_board(canvas, laser, always_on(), {{"field_init", saved(start)}});
        chip_row(canvas, laser, python_chip(h, wifi.laser_descriptor, true));
        if (!nodus_headless_set_module_empty_input(canvas, laser, 1)) throw std::runtime_error("Cannot mount the office laser card");
        wrap_stack_io(canvas, laser);
        edge(canvas, radios[1], 1, laser, 0, tensors(wifi.slots), "the radio to the office laser");
        reply = laser;
    }
    port_in(canvas, "printer-order", radios[0], 0, tensors(wifi.slots));
    if (remote.canvas==canvas) edge(canvas, radios[0], 1, radios[1], 0, tensors(wifi.slots), "the printer Wi-Fi radio link");
    else {
        char why[512]{};
        const auto fifo=tensors(wifi.slots);
        if (nodus_headless_connect_across(canvas,radios[0],1,remote.canvas,radios[1],0,label.c_str(),&fifo,why,sizeof(why))<0)
            throw std::runtime_error("Cannot connect the printer radios: "+std::string(why));
    }
    port_out(remote.canvas, "printer-received", reply, 1, tensors(wifi.slots));
    refresh(remote);
    refresh(machine);
}

// ---------------------------------------------------------------------------------------------------------------------
// The HAL source panel's frame multiplexer, and the Resident's NN input board on the other end of its DB-25.
void lay_hal(HouseBuild& h) {
    auto panels = h.lines_of("map_hal_panel");
    if (panels.empty()) return;
    if (panels.size() != 1) throw std::runtime_error("One HAL panel only");
    const auto board = word(panels[0], "HAL board");
    const auto socket = word(panels[0], "HAL socket");
    auto rack = h.lines_of("map_resident_rack");
    if (rack.empty()) throw std::runtime_error("The HAL panel needs the Resident rack");
    const auto resident = word(rack[0], "Resident board");

    constexpr std::array keys{"video", "control", "geometry", "ethernet", "fiber", "clear", "mode"};
    constexpr std::array sources{"hal_video", "hal_control", "hal_geometry", "hal_ethernet", "hal_fiber"};
    studio::machines::HalMuxSettings mux;
    std::optional<studio::machines::HalModelSettings> model;
    if (auto declarations=h.lines_of("map_hal_model_service"); !declarations.empty()) {
        if (declarations.size()!=1 || word(declarations.front(),"HAL model board")!=board)
            throw std::runtime_error("The HAL model service needs the HAL panel");
        auto& line=declarations.front();
        studio::machines::HalModelSettings settings;
        settings.python=word(line,"HAL model Python");
        settings.runner=word(line,"HAL model runner");
        settings.llama=word(line,"HAL llama server");
        settings.model_directory=word(line,"HAL model storage");
        settings.state_directory=word(line,"HAL state directory");
        settings.hermes_home=word(line,"HAL Hermes home");
        settings.account=word(line,"HAL account");
        settings.device=word(line,"HAL device");
        settings.port=number<std::uint32_t>(line,"HAL model port");
        settings.context=number<std::uint32_t>(line,"HAL model context");
        if (settings.port<=1024 || settings.port>65535 || !settings.context || !(line>>std::ws).eof())
            throw std::runtime_error("Invalid HAL model service settings");
        model=std::move(settings);
        mux.model_supply=true;
    }
    mux.lamps.fill(-1);
    mux.pins = {{{0., 0., 1.}, {120., 1., .5}, {1., 0., 0.}, {40., 1., .5}, {0., 0., 1.}, {40., 1., .5}, {0., 1., 0.}}};
    std::set<std::string> lit;
    for (auto& line : h.lines_of("map_hal_led")) {
        const auto key = word(line, "HAL lamp");
        const auto encoding = word(line, "HAL lamp encoding");
        const auto at = std::find(keys.begin(), keys.end(), key);
        if ((encoding != "rgb" && encoding != "hsl") || at == keys.end() || !lit.insert(key).second)
            throw std::runtime_error("Invalid HAL lamp");
        mux.lamps[std::size_t(at - keys.begin())] = encoding == "hsl" ? 1 : 0;
    }

    const auto panel_machine=machine_of(h,h.house,owner_of(board));
    const auto resident_machine=machine_of(h,h.house,owner_of(resident));
    auto* panel_canvas=panel_machine.canvas;
    auto* resident_canvas=resident_machine.canvas;
    const int sender = h.table(panel_canvas, board);
    h.table_class(panel_canvas, sender, classed("HalPanel"));
    // HAL's rear rocker decides whether its model service has power (the owner: the llama server is off by default,
    // by the rocker starting OFF). A package whose HAL has no rocker would lay it on its mains, silently on: refuse it.
    if (!rear_rocker(h, owner_of(board)))
        throw std::runtime_error("HAL's machine " + owner_of(board) +
                                 " has no rear rocker in the package (a face_control of machine \"power\")");
    mains_board(h, panel_canvas, sender, board, {});   // HAL's rocker starts OFF: no supply, no model
    const int frame_mux = h.row(panel_canvas, sender, "hal_mux", saved(mux));
    nodus_headless_set_module_empty_input(panel_canvas, sender, 1);
    const int target = h.table(resident_canvas, resident + ".nn_input");
    h.table_class(resident_canvas, target, classed("HalNnInput"));
    mains_board(h, resident_canvas, target, resident, {}, resident + ".nn_input");
    const int receiver = h.row(resident_canvas, target, "hal_receiver");
    nodus_headless_set_module_empty_input(resident_canvas, target, 1);

    port_in(panel_canvas, "hal_led_pins", sender, contact(frame_mux, 7), fifo(int(sizeof(studio::machines::HalLampPins)), 2));
    port_in(panel_canvas, "hal_keys", sender, contact(frame_mux, 0), fifo(int(sizeof(std::int64_t)), 2));
    // The video source is the Resident's camera, straight from the Video Mixer (its resident_camera pin); the others are
    // the panel's canvas ports.
    const auto tensor_wire = "bytes 8 slots 2 type abstract-tensor dtype 16";
    std::string mixer_switch;
    for (auto& line : h.lines_of("map_video_matrix")) mixer_switch = word(line, "video matrix board") + "/Video matrix board";
    if (!mixer_switch.empty()) h.cable("@" + mixer_switch + ".*:resident_camera > @" + board + ".hal_mux:1", tensor_wire);
    for (int i = 1; i < 5; ++i)
        port_in(panel_canvas, sources[std::size_t(i)], sender, contact(frame_mux, 1 + i), fifo(int(sizeof(studio::machines::HalSource)), 2));
    // HAL's still orders (keys 7 to 10) over its RJ45 to the Phong renderer's still spool (PUT /stills/spool), as its
    // requester 0; the result and the still come back over the same Ethernet (GET /stills/result).
    {
        std::vector<FoundRow> spools;
        if (const auto spool_id = h.tool_id("still_spool"); !spool_id.empty()) find_tool_rows(h.top, spool_id, spools);
        if (spools.size() == 1) {
            const auto spool = "@" + h.identity(spools[0].graph, spools[0].table);
            const auto rj45 = [](std::size_t bytes, const char* more = "") {
                return "bytes " + std::to_string(bytes) + " slots 4 medium ethernet" + more;
            };
            h.cable("@" + board + ".hal_mux:11 > " + spool + ".*:spool_0", rj45(sizeof(studio::machines::StillOrder)));
            h.cable(spool + ".*:result_0 > @" + board + ".hal_mux:12", rj45(sizeof(studio::machines::StillResult)));
            h.cable(spool + ".*:still_0 > @" + board + ".hal_mux:13", rj45(8, " type abstract-tensor dtype 16"));
        }
    }
    auto inventories=h.lines_of("map_inventory_board");
    if(inventories.size()!=1)throw std::runtime_error("HAL requires the inventory socket roster");
    std::optional<std::uint64_t> socket_index;
    std::uint64_t part_index=0;
    for(auto& part:h.lines_of("inventory_part")) {
        if(word(part,"inventory part")==socket)socket_index=part_index;
        ++part_index;
    }
    if(!socket_index)throw std::runtime_error("HAL socket is absent from inventory");
    const auto supply_board=board+"/physical supply";
    const int monitor=h.table(panel_canvas,supply_board);
    h.table_class(panel_canvas,monitor,classed("HalPhysicalSupply"));
    h.power_board(panel_canvas,monitor,always_on(),{});
    h.row(panel_canvas,monitor,"hal_supply",saved(studio::machines::HalSupplySettings{*socket_index}));
    const auto supply="@"+supply_board+".hal_supply:";
    h.cable("@"+board+".power_latch:power_good > "+supply+"HAL power good","bytes 4 slots 2 keep 1 empty skip");
    h.cable("@"+resident+".nn_input.power_latch:power_good > "+supply+"Resident power good","bytes 4 slots 2 keep 1 empty skip");
    h.cable("@"+board+".hal_mux:DB25 seated > "+supply+"DB25 seated","bytes 4 slots 2 keep 1 empty skip");
    // The objects stage connects its inventory once that board has been laid.
    const auto supply_wire="bytes "+std::to_string(sizeof(studio::machines::HalSupply))+" slots 4 empty skip";
    const auto supply_sample="bytes "+std::to_string(sizeof(studio::machines::HalSupply))+" slots 1 keep 1 empty skip";
    h.cable(supply+"panel supply > @"+board+".hal_mux:8",supply_sample);
    h.cable(supply+"receiver supply > @"+resident+".nn_input.hal_receiver:1",supply_sample);
    nodus_headless_set_module_empty_input(panel_canvas,monitor,1);
    if(h.pather_installed()) {
        auto walkers=h.lines_of("map_walk_board");
        if(walkers.empty())throw std::runtime_error("HAL navigation needs Walk / Collide");
        const auto walk=word(walkers.front(),"Walk / Collide board");
        const auto pather="@"+walk.substr(0,walk.rfind('.'))+".pather.pather:";
        const auto walker="@"+walk+".walk_collide:";
        const auto text_board=board+"/text navigation";
        const int navigation=h.table(panel_canvas,text_board);
        h.table_class(panel_canvas,navigation,classed("HalNavigation"));
        h.power_board(panel_canvas,navigation,always_on(),{});
        h.row(panel_canvas,navigation,"hal_navigation");
        const auto text="@"+text_board+".hal_navigation:";
        const auto observation="bytes "+std::to_string(sizeof(studio::navigation::ResidentNavigationReport))+" slots 4 empty skip";
        h.cable(pather+"Resident report > "+text+"Resident navigation",observation);
        h.cable(pather+"Resident decisions > "+text+"Resident decisions","bytes "+std::to_string(sizeof(studio::navigation::Decisions))+" slots 2 keep 1 empty skip");
        h.cable(text+"journey request > "+pather+"Resident journey request","bytes "+std::to_string(sizeof(studio::navigation::JourneyRequest))+" slots 4 empty skip");
        h.cable(pather+"Resident journey plan > "+walker+"Resident journey plan","bytes 8 slots 1 type abstract-tensor empty skip");
        h.cable(supply+"navigation supply > "+text+"HAL supply",supply_wire);
        h.cable(supply+"pather supply > "+pather+"Resident journey supply",supply_wire);
        nodus_headless_set_module_empty_input(panel_canvas,navigation,1);
    }
    port_out(panel_canvas, "hal_status", sender, contact(frame_mux, 9), fifo(int(sizeof(studio::machines::HalStatus)), 4, 4));
    port_out(resident_canvas, "hal_received", target, contact(receiver, 2), fifo(int(sizeof(studio::machines::HalPacket)), 4, 4));
    if (model) {
        // The model supervisor must receive the panel's power-off event
        // while the model is running. Its actual run permission is the
        // same HalSupply as the other HAL panel work, and an explicit load.
        const auto model_board=board+".model_service";
        const int service=h.table(panel_canvas,model_board);
        h.table_class(panel_canvas,service,classed("HalModelService"));
        h.power_board(panel_canvas,service,always_on(),{});
        const int service_row=h.row(panel_canvas,service,"hal_model_service",saved(*model));
        if(!h.has("map_data_dish")) {
            port_in(panel_canvas,"hal_model_order",service,contact(service_row,1),
                    fifo(int(sizeof(studio::machines::HalModelOrder)),4));
            port_out(panel_canvas,"hal_model_status",service,contact(service_row,2),
                     fifo(int(sizeof(studio::machines::HalModelStatus)),8));
        }
        h.cable(supply+"model supply > @"+model_board+".hal_model_service:HAL supply",supply_wire);
        // Keep polling the child from the graph's ordinary ticks even if
        // neither independent input has a new packet. No graph wait or
        // nested step is involved.
        for (const int pin:{0,1})
            if (!nodus_headless_set_port_empty(panel_canvas,service,contact(service_row,pin),nodus::kPortEmptySkip))
                throw std::runtime_error("Cannot set HAL model service readiness");
    }
    // The panel's lamps are the Phong raster row's key lamps (its port 26).
    if (const auto raster = h.raster_board(); !raster.empty())
        h.cable("@" + board + ".hal_mux:10 > @" + raster + ".phong_raster:26", kRasterContract);
    // The panel's DB25 lead to the NN receiver is the house's cable (map_cable).
    refresh(panel_machine);
    refresh(resident_machine);
}

// ---------------------------------------------------------------------------------------------------------------------
// Game events: the controllers' relay and the events' dispatcher, a pair of signal relays in a canvas of their own.
constexpr unsigned game_packet_bytes = 8 + 128;   // a Game I/O packet: its 8-byte header and an SDL3 event (128 bytes)
constexpr std::uint32_t game_popup_none = 18;     // the shell's GamePopup::none: the first panel that is not a panel

// The station contacts and the HPU share the controller's powered table.
// Only a dispatch, an active trip or a release needs a Python evaluation.
void lay_freight(HouseBuild& h) {
    auto cards=h.lines_of("map_freight_board");
    if (cards.empty()) return;
    auto walkers=h.lines_of("map_walk_board");
    if (walkers.empty() || cards.size()!=1) throw std::runtime_error("Invalid freight lift controller");
    const auto walk=word(walkers.front(),"walk board");
    const auto board=word(cards.front(),"freight board");
    const auto machine=machine_of(h,h.house,owner_of(board));
    auto* canvas=machine.canvas;
    const int table=h.table(canvas,board);
    auto cls=with_power(read_bytes(h.packaged("freight-lift/controller.class.txt")));
    cls+="\nfield cycle float64 1\nfield initialized float64 1\nfield order float64 1\nfield gate float64 1\n";
    h.table_class(canvas,table,cls);
    mains_board(h,canvas,table,board,{});
    h.row(canvas,table,"freight_control_in");
    h.flow(canvas,table,"flow_if","cycle",1);
    chip_row(canvas,table,python_chip(h,"freight-lift/controller.pyrow"));
    h.flow(canvas,table,"flow_end");
    h.row(canvas,table,"freight_control_out");
    h.cable("@"+walk+".walk_collide:lift buttons > @"+board+".freight_control_in:station",
            "bytes "+std::to_string(sizeof(studio::freight::Request))+" slots 8 empty skip");
    h.cable("@"+board+".freight_control_out:car > @"+walk+".walk_collide:lift car",
            "bytes "+std::to_string(sizeof(studio::freight::State))+" slots 1 keep 1 empty skip");
    refresh(machine);
}

void lay_game_events(HouseBuild& h) {
    auto lines = h.lines_of("map_game_io");
    if (lines.empty()) return;
    if (lines.size() != 1) throw std::runtime_error("One Game I/O part only");
    const auto part = word(lines[0], "Game I/O part");
    const auto machine = machine_of(h, h.place_parent(part), "Game events");
    auto* canvas = machine.canvas;
    if (!nodus_headless_set_scheduler_mode(canvas, 1)) throw std::runtime_error("Cannot schedule the Game events canvas");
    const auto relay = [&](studio::machines::SignalRelay::Kind kind) {
        studio::machines::SignalRelay r{kind, game_packet_bytes, game_packet_bytes, 8, 3, game_popup_none};
        return saved(r);
    };
    const int controllers = h.table(canvas, part);
    const int pass = h.row(canvas, controllers, "signal_relay", relay(studio::machines::SignalRelay::pass));
    const int events = h.table(canvas, "Game events dispatch");
    const int dispatch = h.row(canvas, events, "signal_relay", relay(studio::machines::SignalRelay::dispatch));
    const auto packet = fifo(int(game_packet_bytes), 4);
    port_in(canvas, "source", controllers, contact(pass, 0), packet);
    edge(canvas, controllers, contact(pass, 1), events, contact(dispatch, 0), packet, "the Game events relays");
    port_out(canvas, "target", events, contact(dispatch, 1), packet);
    refresh(machine);
}

// ---------------------------------------------------------------------------------------------------------------------
std::string wired_head_input(HouseBuild& h) {
    auto readers = h.lines_of("map_joystick_reader");
    if (readers.size() != 1) throw std::runtime_error("A wired head needs one Game I/O board");
    word(readers.front(), "Joystick Reader board");
    return word(readers.front(), "Game I/O board");
}

std::string wired_head_display(HouseBuild& h) {
    auto matrices = h.lines_of("map_video_matrix");
    if (matrices.size() != 1) throw std::runtime_error("A wired head needs one Video Mixer");
    return word(matrices.front(), "Video Mixer");
}

// The player input chips and, where fitted, the radio path.
void lay_player_controls(HouseBuild& h) {
    auto readers = h.lines_of("map_joystick_reader");
    auto antennas = h.lines_of("map_antenna_driver");
    auto dishes = h.lines_of("map_av_dish");
    const bool wired = h.has("map_wired_head");
    if (readers.empty() && antennas.empty() && dishes.empty()) return;
    if (dishes.size()>1 || antennas.size()>1) throw std::runtime_error("Expected one A/V dish and radio mast");
    auto machines = h.lines_of("map_walk_board");
    if (machines.empty()) throw std::runtime_error("The player's controls need the Walk / Collide map machine");
    const auto board = word(machines[0], "walk board");
    const auto map_machine = machine_of(h, h.house, owner_of(board));
    const auto walker = h.has("map_go_to")
        ? machine_of(h, map_machine.canvas, board + "/Go To connector")
        : map_machine;
    auto* canvas = walker.canvas;
    std::string mast,antenna;
    if (!antennas.empty()) mast = word(antennas[0], "Radio mast board");
    if (!dishes.empty()) antenna=word(dishes[0],"A/V dish board");
    else antenna=mast;  // older packages put SDL on the mast
    const auto radio=antenna.empty()?walker:machine_of(h,h.house,owner_of(antenna));
    if (!dishes.empty() && !mast.empty()) {
        const auto transmitter=machine_of(h,h.house,owner_of(mast));
        const int table=h.table(transmitter.canvas,mast);
        h.table_class(transmitter.canvas,table,classed("RadioBroadcast"));
        h.machine_power_board(transmitter.canvas,table,mast,always_on(),{});
        const int row=h.row(transmitter.canvas,table,"radio_broadcast");
        if (!nodus_headless_set_port_empty(transmitter.canvas,table,contact(row,0),nodus::kPortEmptyWait) ||
            !nodus_headless_set_port_empty(transmitter.canvas,table,contact(row,1),nodus::kPortEmptyWait) ||
            !nodus_headless_set_module_exec_mode(transmitter.canvas,table,3))
            throw std::runtime_error("Cannot schedule the in-game radio transmitter");
        refresh(transmitter);
        for(auto& tv:h.lines_of("map_video_lab_tv")) {
            const auto name=word(tv,"Lab TV board");
            auto matrices=h.lines_of("map_video_matrix");
            if(matrices.empty())throw std::runtime_error("Radio TV needs its video matrix");
            const auto matrix=word(matrices.front(),"Video matrix board");
            constexpr const char* signal="bytes 8 slots 2 type abstract-tensor dtype 16";
            h.cable("@"+matrix+".*:tv_video > @"+mast+".radio_broadcast:programme video",std::string(signal)+" empty wait medium dvi");
            h.cable("@"+mast+".radio_broadcast:radio video > @"+name+" screen input.pixel_hold:0",std::string(signal)+" empty skip medium radio");
        }
    }

    if (!readers.empty()) {
        const auto reader_board = word(readers[0], "Joystick Reader board");
        const auto io_board = word(readers[0], "Game I/O board");
        auto walk = h.lines_of("map_walk_board");
        if (walk.empty()) throw std::runtime_error("The Joystick Reader needs the Walk / Collide board");
        const auto walk_board = word(walk[0], "Walk / Collide board");
        const auto reader_machine = wired ? machine_of(h,h.place_parent(reader_board),owner_of(reader_board)) : walker;
        const auto io_machine = wired ? machine_of(h,h.place_parent(io_board),owner_of(io_board)) : walker;
        auto* io_canvas = io_machine.canvas;
        const int reader = h.table(reader_machine.canvas, reader_board);
        h.table_class(reader_machine.canvas, reader, with_power(studio::machines::joystick_schema));
        FieldInitSettings select;
        select.set_one<std::int64_t>("select", 1);
        h.power_board(reader_machine.canvas, reader, always_on(), {{"field_init", saved(select)}});
        const int reader_row=h.row(reader_machine.canvas, reader, "joystick_reader");
        const auto photos = board_photos(h, reader_board, [](const std::string& field) { return field=="select"; });
        if (!photos.states.empty()) h.row(reader_machine.canvas, reader, "board_controls", saved(photos));
        if (!nodus_headless_set_port_empty(reader_machine.canvas, reader,
                contact(reader_row, studio::machines::joystick_selector_port), nodus::kPortEmptySkip))
            throw std::runtime_error("Cannot set the PAD selector's optional input");
        // The controller chip shares the Game I/O AI receiver's board when it names the same one.
        bool shared = false;
        const int io = table_of(h, io_canvas, io_board, &shared);
        if (!shared) {
            h.table_class(io_canvas, io, classed("GameIo"));
            h.power_board(io_canvas, io, always_on(), {});
        }
        studio::machines::GameControllerSettings controller;
        std::uint64_t occupant{};
        for(auto& line:h.lines_of("map_occupant")) {
            std::string identity,room;
            bool local{};
            if(line>>std::quoted(identity)>>std::quoted(room)>>local&&local)controller.player=occupant;
            ++occupant;
        }
        const int controller_row=h.row(io_canvas, io, "game_controller", saved(controller));
        auto camera=h.lines_of("map_view_rack");
        if(!camera.empty()) {
            if(!h.has("map_native_head_peer"))port_in(io_canvas,nodus_shell_wheel,io,contact(controller_row,5),fifo(sizeof(double),8));
            if(!nodus_headless_set_port_empty(io_canvas,io,contact(controller_row,5),nodus::kPortEmptySkip))
                throw std::runtime_error("Cannot set optional wheel input");
            h.cable("@"+io_board+".game_controller:player lens > @"+word(camera.front(),"camera")+".rack_camera:player lens",
                    cable_text(sizeof(studio::signals::LensAdjustment),4)+" empty skip");
        }
        if (h.pather_installed()) {
            const auto pather=walk_board.substr(0,walk_board.rfind('.'))+".pather";
            h.cable("@"+io_board+".game_controller:show signs > @"+pather+".pather:show signs",
                    "bytes 1 slots 1 keep 1 empty skip");
        }

        // The Antenna Driver's receiver: its own table, Free, so it runs whenever a dump reaches it. Its one input is the
        // shell contract's input port; its four wires go to the boards that plug into them.
        const std::string sdl_name = wired ? io_board + "/wired input" :
            antenna.empty() ? std::string("SDL Input") : antenna + "/receiver";
        auto* canvas=wired ? io_canvas : radio.canvas;
        const int sdl = h.table(canvas, sdl_name);
        h.table_class(canvas, sdl, classed(wired?"WiredHeadInput":dishes.empty()?"AntennaReceiver":"AvDishReceiver"));
        h.power_board(canvas, sdl, always_on(), {});
        const int sdl_row = h.row(canvas, sdl, "sdl_input");
        if(!h.has("map_native_head_peer"))
            port_in(canvas, nodus_shell_input_v2, sdl, contact(sdl_row, 5), fifo(int(sizeof(NodusShellInputV2)), 2));
        if (!nodus_headless_set_port_empty(canvas, sdl, contact(sdl_row, 5), nodus::kPortEmptyWait))
            throw std::runtime_error("Cannot set the SDL receiver's input contract");
        if (!nodus_headless_set_module_exec_mode(canvas, sdl, 3)) throw std::runtime_error("Cannot run the SDL Input table Free");
        const auto keys = cable_text(int(sizeof(studio::signals::KeySet)), 2);
        const auto hand = cable_text(int(sizeof(studio::signals::MouseSample)), 2);
        const auto pad = cable_text(int(sizeof(studio::signals::PadState)), 2);
        const auto control = cable_text(int(sizeof(studio::signals::PlayerControl)), 2);
        h.cable("@" + sdl_name + ".*:keyboard > @" + io_board + ".*:input A keyboard", keys);
        h.cable("@" + sdl_name + ".*:mouse sample > @" + io_board + ".*:mouse sample", hand+" empty skip");
        h.cable("@" + sdl_name + ".*:pad 1 > @" + reader_board + ".*:pad 1", pad);
        h.cable("@" + sdl_name + ".*:pad 2 > @" + reader_board + ".*:pad 2", pad);
        h.cable("@" + reader_board + ".*:control > @" + io_board + ".*:input B", control);
        h.cable("@" + io_board + ".*:control > @" + walk_board + ".*:player control", control);
        if (wired) {
            refresh(reader_machine);
            refresh(io_machine);
        }
    }

    if (!antenna.empty()) {
        // The Antenna Driver's transmitter, beside its receiver: the video mixer's window wire in (the house's cable),
        // the newest frame out on the shell contract's display port.
        auto* canvas=radio.canvas;
        const int table = h.table(canvas, antenna + "/transmitter");
        h.table_class(canvas, table, classed(dishes.empty()?"AntennaTransmitter":"AvDishTransmitter"));
        h.power_board(canvas, table, always_on(), {});
        const int row = h.row(canvas, table, "sdl_transmitter",
                              saved(studio::machines::SdlTransmitterSettings{std::uint32_t(sizeof(NodusShellFrame))}));
        if(!h.has("map_native_head_peer"))
            port_out(canvas, nodus_shell_display, table, contact(row, 1),
                     NodusHeadlessFifoConfig{8, 2, 0, nodus_headless_abstract_tensor_type_id(), 2, 16, 0});
        // The house's video matrix's window output (its first sink) to the transmitter's video input: a DVI cable.
        for (auto& line : h.lines_of("map_video_matrix")) {
            const auto mixer = word(line, "video matrix board");
            h.cable("@" + mixer + ".*:window_video > @" + antenna + "/transmitter.*:video",
                    "bytes 8 slots 2 type abstract-tensor dtype 16 medium dvi");
            if (!nodus_headless_set_port_empty(canvas, table, contact(row, 1), nodus::kPortEmptyWait) ||
                !nodus_headless_set_port_empty(canvas, table, contact(row, 0), nodus::kPortEmptyWait) ||
                !nodus_headless_set_module_exec_mode(canvas, table, 3))
                throw std::runtime_error("Cannot set the Free transmitter's video input contract");
        }
    }
    refresh(radio);
    refresh(walker);
}

// Local native device peers retain the same system port records. Video and audio use the
// existing tensor packet codec so neither a tensor handle nor a process address crosses the wire.
constexpr std::uint16_t head_input_port=18810,head_display_info_port=18811,head_display_port=18812,
                        head_pointer_port=18813,head_audio_port=18814,head_wheel_port=18815,head_aim_port=18817,head_hotbar_port=18818;
// Two rows on one port leave one of them without a listener, and nothing says so until somebody plays: refuse to build.
constexpr bool distinct_ports(std::initializer_list<std::uint16_t> ports) {
    for(auto a=ports.begin();a!=ports.end();++a)for(auto b=a+1;b!=ports.end();++b)if(*a==*b)return false;
    return true;
}
static_assert(distinct_ports({head_input_port,head_display_info_port,head_display_port,head_pointer_port,head_audio_port,
                              head_wheel_port,head_aim_port,head_hotbar_port,page_policy.port,head_policy.port,solver_policy.port}),
              "two of the head's streams share a port");
constexpr std::uint64_t head_packet_limit=64u*1024u*1024u;
constexpr std::uint16_t head_carried_port=18819;
constexpr std::uint16_t head_work_readout_port=18824;
constexpr std::uint16_t head_photo_control_port=18822;
constexpr std::uint16_t head_photo_pose_port=18823;
constexpr std::uint16_t head_camera_menu_port=18820;
constexpr std::uint16_t head_go_to_port=18821;
constexpr std::uint16_t head_service_port=18825;     // which service the window is to be joined to next
constexpr std::uint16_t head_terminal_port=18826;
static_assert(distinct_ports({head_terminal_port,head_service_port,head_go_to_port,head_work_readout_port,head_photo_control_port,head_photo_pose_port,
                              head_carried_port,head_camera_menu_port,head_input_port,head_display_info_port,head_display_port,head_pointer_port,head_audio_port,
                              head_wheel_port,head_aim_port,head_hotbar_port,page_policy.port,head_policy.port,solver_policy.port}),
              "two of the native head device streams share a port");

std::uint16_t device_port(HouseBuild& h, std::uint16_t port) {
    auto lines = h.lines_of("map_native_head_peer");
    if (lines.empty() || !more(lines.front())) return port;
    const int first = number<int>(lines.front(), "native device base port");
    if (first < 1024 || first > 65535 - (head_terminal_port - head_input_port) || more(lines.front()))
        throw std::runtime_error("Invalid native device base port");
    return static_cast<std::uint16_t>(first + (port - head_input_port));
}

struct HeadRow {int table, row;};
HeadRow head_stream(HouseBuild& h,NodusHeadlessGraph* canvas,const std::string& name,std::uint16_t port,
                    int bytes,bool outgoing,bool dial,bool broadcast=false,bool release=false,int back=0,   // back: bytes of a record the other way
                    std::uint32_t waiting=0) {   // records that may wait to go out; 0 is the usual
    nodus::net::TcpByteStreamConfig config;
    config.id="tcp_byte_stream";config.port=port;config.dial=dial;config.reconnectable=true;
    config.maximum_frame_bytes=bytes<0?head_packet_limit:std::uint64_t(bytes);
    config.pending_frames=waiting?waiting:!outgoing&&bytes>0?16:2;   // small records from the head: a late tick catches up at once
    config.broadcast_readers=broadcast?4:0;
    config.zero_on_disconnect=release;
    config.send_bytes=outgoing?bytes:back;config.receive_bytes=outgoing?back:bytes;
    if(dial)config.service_port=device_port(h,head_input_port);
    const int table=h.table(canvas,name);
    h.table_class(canvas,table,classed("DevicePeerStream"));
    h.power_board(canvas,table,always_on(),{});
    const int row=h.row(canvas,table,"tcp_byte_stream",saved(config));
    if(!nodus_headless_set_module_empty_input(canvas,table,1))throw std::runtime_error("Cannot clock "+name);
    return {table,row};
}

HeadRow head_codec(HouseBuild& h,NodusHeadlessGraph* canvas,const std::string& name,bool decode,bool video) {
    using Codec=nodus::gpu::FrameTensorPacketTool;
    const int table=h.table(canvas,name);
    h.table_class(canvas,table,classed("DevicePeerPacket"));
    h.power_board(canvas,table,always_on(),{});
    const int row=h.row(canvas,table,"frame_tensor_packet",saved(Codec(video?2:0,0,head_packet_limit,
                                                                 decode?Codec::Mode::decode:Codec::Mode::encode)));
    return {table,row};
}

std::vector<studio::machines::WorkControl> read_work_controls(HouseBuild& h, bool declared_actions_only = false) {
    using namespace studio::machines;
    std::vector<WorkControl> controls;
    for(auto& line:h.lines_of("face_control")) {
        WorkControl c;
        std::string identity,machine,action;
        bool drag{};
        std::array<double,6> plane{};
        if(!(line>>std::quoted(c.machine)>>std::quoted(identity)>>std::quoted(c.label)>>std::quoted(machine)>>std::quoted(action)>>drag))continue;
        if (declared_actions_only && (machine.empty() || action.empty())) continue;
        for(auto& v:c.center)line>>v;
        for(auto& v:plane)line>>v;
        for(auto& v:c.normal)line>>v;
        for(auto& v:c.half)line>>v;
        if(!line)continue;
        if(c.label.empty())c.label=identity;
        c.drag=drag;
        c.identity=identity;
        controls.push_back(std::move(c));
    }
    return controls;
}

struct WorkStation {
    studio::machines::WorkControl glass;
    std::string side, screen_source;
};
std::optional<WorkStation> work_station(HouseBuild& h) {
    auto records = h.lines_of("map_face_photo");
    if (records.empty()) return {};
    WorkStation station;
    std::string screen;
    if (records.size() != 1 || !(records.front() >> std::quoted(station.glass.machine) >>
                                 std::quoted(station.side) >> std::quoted(screen)))
        throw std::runtime_error("Invalid rack photograph");
    if (screen.empty()) return station;      // a rack with no screen on its face
    for (auto& line : h.lines_of("panel_screen")) {
        std::string identity;
        line >> std::quoted(identity);
        if (identity != screen) continue;
        std::array<double, 3> right{}, up{};
        for (auto& v : station.glass.center) line >> v;
        for (auto& v : right) line >> v;
        for (auto& v : up) line >> v;
        for (auto& v : station.glass.half) line >> v;
        int width{}, height{};
        if (!(line >> width >> height >> std::quoted(station.screen_source)) || !station.screen_source.starts_with('@'))
            throw std::runtime_error("The rack photograph has no live screen");
        station.glass.normal = {right[1]*up[2]-right[2]*up[1], right[2]*up[0]-right[0]*up[2], right[0]*up[1]-right[1]*up[0]};
        return station;
    }
    throw std::runtime_error("Cannot find rack photograph screen " + screen);
}

std::pair<studio::machines::FacePhotoShot, studio::machines::PhotoOrder>
frame_work_photo(const studio::machines::PhotoSubject& frame, double farthest, double scale) {
    using namespace studio::machines;
    FacePhotoShot shot;
    const auto copy = [](auto& destination, const std::string& in) {
        std::copy_n(in.begin(), std::min(in.size(), destination.size() - 1), destination.begin());
    };
    copy(shot.print.name, frame.name);
    copy(shot.print.title, frame.title);
    copy(shot.print.side, frame.side);
    shot.print.yaw = frame.yaw;
    shot.print.middle = frame.middle;
    const auto wide = 2.2 * frame.half[0], tall = 2.2 * frame.half[1];
    const auto density = scale * std::min(8000., double(photo_largest) / std::max(wide, tall));
    PhotoOrder order;
    order.width = std::max(16, int(std::lround(wide * density)));
    order.height = std::max(16, int(std::lround(tall * density)));
    shot.print.distance = std::min(std::max(wide, tall), farthest);
    shot.print.scale = tall / order.height;
    order.vertical_fov = 2. * std::atan(.5 * tall / shot.print.distance) * 180. / std::numbers::pi;
    const auto facing = face_out(frame.yaw);
    for (std::size_t i = 0; i < 3; ++i) {
        order.eye[i] = frame.middle[i] + facing[i] * shot.print.distance;
        order.direction[i] = -facing[i];
    }
    return {std::move(shot), std::move(order)};
}

void queue_work_photo(HouseBuild& h, studio::machines::FacePhotoSettings& photo, studio::machines::FacePhotoShot shot,
                      studio::machines::PhotoOrder order, const std::vector<studio::machines::WorkControl>* placed = nullptr) {
    using namespace studio::machines;
    order.job = RenderJob::rack_photograph;
    order.ticket = photo.shots.size() + 1;
    const auto start = photo.shots.size();
    const std::string name(shot.print.name.data());
    std::map<int,std::array<double,16>> base(order.stands.begin(), order.stands.end());
    for (auto& line : h.lines_of("map_photo_base"))
        for (int pose{}; line >> pose;) {
            auto& transform=base[pose];
            transform[15]=1.;
        }
    order.stands.assign(base.begin(),base.end());
    for (auto& line : h.lines_of("map_photo_key")) {
        FacePhotoShot layer;
        WorkControl footprint;
        footprint.machine=name;
        footprint.normal=face_out(shot.print.yaw);
        std::string identity;
        int count{};
        if (!(line >> std::quoted(identity) >> layer.patch.key)) throw std::runtime_error("Invalid photo key");
        if (placed) {
            const auto control = std::ranges::find(*placed, identity, &WorkControl::identity);
            if (control == placed->end() || (name != control->machine && !control->machine.starts_with(name + "/")) ||
                dot(footprint.normal, control->normal) <= .98) continue;
            footprint.machine = control->machine;
            footprint.normal = control->normal;
        }
        for (auto& v : footprint.center) line >> v;
        for (auto& v : footprint.half) line >> v;
        if (!(line >> count) || count<1 || count>100) throw std::runtime_error("Invalid photo key poses for "+identity);
        auto transforms=base;
        while (count--) {
            int pose{};
            if (!(line >> pose) || pose<=0) throw std::runtime_error("Invalid photo key pose for "+identity);
            for (auto& v : transforms[pose]) line >> v;
        }
        if (!line) throw std::runtime_error("Incomplete photo key for "+identity);
        const auto box=work_box(shot.print,order.width,order.height,footprint);
        if (!box) throw std::runtime_error("Photo key is outside the sensor: "+identity);
        // Keep every exposure in the original sensor coordinates. The LCD slots
        // already have disjoint extents, so round their boundaries consistently.
        const auto [x,y,hw,hh]=*box;
        const auto bound=[](double v,int size) { return std::clamp(int(std::lround(v*size)),0,size); };
        const int left=bound(x-hw,order.width), top=bound(y-hh,order.height);
        const int right=bound(x+hw,order.width), bottom=bound(y+hh,order.height);
        if (right<=left || bottom<=top) throw std::runtime_error("Empty photo key crop for "+identity);
        auto exposure=order;
        exposure.ticket=2+photo.shots.size();
        exposure.window=PhotoWindow{left,top,right-left,bottom-top};
        exposure.stands.assign(transforms.begin(),transforms.end());
        layer.patch.photo=shot.print.name;
        layer.patch.side=shot.print.side;
        std::copy_n(identity.begin(), std::min(identity.size(), layer.patch.layer.size() - 1), layer.patch.layer.begin());
        layer.patch.sequence=exposure.ticket;
        layer.patch.x=left; layer.patch.y=top;
        layer.request=encode_photo_order(exposure);
        photo.shots.push_back(std::move(layer));
    }
    shot.request = encode_photo_order(order);
    photo.shots.insert(photo.shots.begin() + start, std::move(shot));
}

studio::machines::FacePhotoSettings house_work_photos(HouseBuild& h, double scale) {
    using namespace studio::machines;
    FacePhotoSettings photo;
    std::set<std::string> racks;
    for (auto& line : h.lines_of("rack_binder")) racks.insert(word(line, "fitted rack"));
    if (racks.empty()) return photo;

    // House authoring already gives every fitted rack and control face its own subject and working side.
    // An elevation covers its units. A separate station gets its own shot when it has a declared control on that side.
    std::vector<PhotoSubject> elevations, stations;
    for (auto& line : h.lines_of("photo_subject")) {
        PhotoSubject face;
        if (!(line >> std::quoted(face.name) >> std::quoted(face.title) >> std::quoted(face.side) >> face.yaw))
            throw std::runtime_error("Invalid House photograph subject");
        for (auto& value : face.middle) line >> value;
        for (auto& value : face.half) line >> value;
        for (auto* bounds : {&face.low, &face.high})
            for (auto& value : *bounds) line >> value;
        std::size_t runs{};
        if (!(line >> runs) || !runs || runs > 100000 || face.half[0] <= 0 || face.half[1] <= 0)
            throw std::runtime_error("Invalid House photograph framing: " + face.name);
        face.parts.resize(runs);
        for (auto& [first,count] : face.parts)
            if (!(line >> first >> count) || !count) throw std::runtime_error("Invalid photo parts for " + face.name);
        // Older packages have the elevations but no record of the side a player can walk up to.
        line >> std::ws;
        if (line.eof()) continue;
        std::string standing_room;
        if (!(line >> std::quoted(standing_room)))
            throw std::runtime_error("Missing working side for " + face.name + " " + face.side);
        if (standing_room.empty()) continue;
        auto& subjects = racks.contains(face.name) ? elevations : stations;
        subjects.push_back(std::move(face));
    }

    const auto controls = read_work_controls(h, true);
    PhotoDeskSettings desk;
    if (h.has("photo_room") && h.has("photo_lens") && h.has("studio_set")) {
        read_photo_set(h, desk);
        const auto camera = std::ranges::find(desk.units, "camera_head", &PhotoUnit::name);
        if (camera == desk.units.end()) throw std::runtime_error("Missing studio camera placement");
        desk.eye = camera->at;
        desk.direction = {std::sin(camera->yaw*studio_set::degrees), 0., std::cos(camera->yaw*studio_set::degrees)};
    }
    std::set<std::string> filenames;
    const auto queue = [&](const PhotoSubject& face) {
        // A work camera stands at the face, inside an ordinary House aisle.
        auto [shot, order] = frame_work_photo(face, work_reach * .5, scale);
        // Borrow the product set for the exposure. The print keeps the
        // original working face, with the distance of the studio camera.
        if (!desk.units.empty() && racks.contains(face.name)) {
            const auto& r = desk.room;
            const studio_set::Room room{r[0],r[1],r[2],r[3],r[4],r[5],r[6],r[7],r[8],r[9],r[10],r[11],r[12]};
            const auto& l = desk.lens;
            const studio_set::Lens lens{l[0],l[1],l[2],l[3],l[4]};
            const studio_set::Face side{{face.middle,face.yaw},2.*face.half[0],2.*face.half[1],face.low,face.high};
            // These are floor-standing racks, even when their footprint
            // fits the product table. Raising the cabinet can put the top
            // controls behind the overhead fixture in the camera's rays.
            const auto set = studio_set::plan(room,lens,side,.05,false);
            if (set.why.empty()) {
                std::map<int,studio_set::Pose> stands;
                for (const auto& u : desk.units) stands[u.pose] = PhotoSet::kAsBuilt;
                for (const auto& c : desk.cords) for (int pose : c.poses) stands[pose] = PhotoSet::kAsBuilt;
                PhotoSet setup{desk,stands};
                // The head and plate come down for a floor exposure. Leaving
                // the tall tripod under the lowered lens puts the centre
                // column across the photograph. The desk's normal parking
                // spot is also on the rack camera's axis, between it and
                // the subject. Park the legs opposite the stowed table.
                setup.arrange(room,set,nullptr,true);
                const auto* tripod = setup.unit("camera");
                if (!tripod) throw std::runtime_error("Missing studio camera tripod");
                const auto clear = room.aside_x > room.stage_x ? room.left : room.right;
                const studio_set::Place parked{{(clear+room.stage_x)*.5,room.floor,room.aside_z},tripod->yaw};
                setup.move("camera",studio_set::pose_between({tripod->at,tripod->yaw},parked));
                order.stands.assign(stands.begin(),stands.end());
                order.studio = {room.left,room.floor,room.back,room.right,room.ceiling,room.front};
                order.subject = studio_set::pose_between(side.middle,set.machine);
                order.parts = face.parts;
                order.eye = set.camera.at;
                order.direction = {0.,0.,-1.};
                order.studio_phong = true;
                order.vertical_fov = 2.*std::atan(.5*shot.print.scale*order.height/set.distance)/studio_set::degrees;
                shot.print.distance = set.distance;
            } else std::cerr << "[work photos] in place " << face.name << ": " << set.why << "\n";
        }
        // Some machines have more than one working plane with the same authored side.
        // Keep each distinct on the shelf. The mapper uses the print's own yaw and centre.
        for (int k = 2; !filenames.insert(photo_file_name(shot.print.name.data(), shot.print.side.data())).second; ++k) {
            const auto side = face.side + "-" + std::to_string(k);
            if (side.size() >= shot.print.side.size()) throw std::runtime_error("Work photograph side too long: " + side);
            shot.print.side.fill(0);
            std::ranges::copy(side, shot.print.side.begin());
        }
        queue_work_photo(h, photo, std::move(shot), std::move(order), &controls);
    };
    // Photograph the busiest working elevations first. A base can be read
    // while the camera is still exposing the individual pointer positions.
    const auto dials = [&](const PhotoSubject& face) {
        return std::ranges::count_if(controls, [&](const WorkControl& control) {
            return control.drag && control.machine.starts_with(face.name + "/") &&
                   dot(face_out(face.yaw), control.normal) > .98;
        });
    };
    std::stable_sort(elevations.begin(), elevations.end(), [&](const auto& a, const auto& b) {
        return dials(a) > dials(b);
    });
    for (const auto& face : elevations) if (dials(face)) queue(face);
    for (const auto& face : stations) {
        const auto out = face_out(face.yaw);
        const bool in_rack = std::ranges::any_of(elevations, [&](const auto& rack) {
            return face.name.starts_with(rack.name + "/") && dot(out, face_out(rack.yaw)) > .98;
        });
        if (!in_rack && std::ranges::any_of(controls, [&](const auto& control) {
                return control.machine == face.name && dot(out, control.normal) > .98;
            }))
            queue(face);
    }
    for (const auto& face : elevations) if (!dials(face)) queue(face);
    return photo;
}

studio::machines::FacePhotoSettings level_work_photos(HouseBuild& h, const WorkStation& station, double scale) {
    using namespace studio::machines;
    std::ifstream scene(h.packaged("studio-property.sdl.txt"));
    FacePhotoSettings photo;
    const auto stacks = h.lines_of("map_rack_photo");
    std::string stack;
    std::set<std::string> members;           // the faces of the stack, when its record names them; otherwise every chassis in it
    if (!stacks.empty()) {
        std::istringstream record(stacks.front().str());
        if (stacks.size() != 1 || !(record >> std::quoted(stack)) ||
            stack.empty() || !station.glass.machine.starts_with(stack + "/"))
            throw std::runtime_error("Invalid assembly for the rack photograph");
        for (std::string face; record >> std::quoted(face);) members.insert(face);
    }
    struct Face {
        std::string name, title;
        Spot middle{}, low{}, high{};
        std::array<double, 2> half{};
        double yaw{};
    };
    std::optional<Face> subject_face;
    std::vector<Face> faces;
    std::string line;
    while (std::getline(scene, line)) {
        if (!line.starts_with("photo_subject ")) continue;
        std::istringstream subject(line.substr(14));
        Face face;
        std::string side;
        if (!(subject >> std::quoted(face.name) >> std::quoted(face.title) >> std::quoted(side)) ||
            side != station.side) continue;
        const bool primary = face.name == station.glass.machine;
        if (!primary && (stack.empty() || !face.name.starts_with(stack + "/") ||
                         !(members.empty() ? face.name.ends_with("/chassis") : members.contains(face.name))))
            continue;
        if (!(subject >> face.yaw >> face.middle[0] >> face.middle[1] >> face.middle[2] >>
                        face.half[0] >> face.half[1]) || face.half[0] <= 0 || face.half[1] <= 0)
            throw std::runtime_error("Invalid rack photograph framing");
        if (!stack.empty()) {
            for (auto& v : face.low) subject >> v;
            for (auto& v : face.high) subject >> v;
            if (!subject) throw std::runtime_error("Missing bounds for " + face.name);
        }
        if (primary) subject_face = face;
        else faces.push_back(std::move(face));
    }
    if (!subject_face) throw std::runtime_error("No authored faceplate for " + station.glass.machine);
    auto& frame = *subject_face;
    const auto right = face_right(frame.yaw), facing = face_out(frame.yaw);
    if (!stack.empty()) {
        const auto touches = [](const Face& a, const Face& b) {
            constexpr double contact_tolerance = .001;
            for (std::size_t axis = 0; axis < 3; ++axis)
                if (a.high[axis] + contact_tolerance < b.low[axis] ||
                    b.high[axis] + contact_tolerance < a.low[axis]) return false;
            return true;
        };
        std::vector<Face> touching{frame};
        for (std::size_t i = 0; i < touching.size(); ++i) {
            for (auto it = faces.begin(); it != faces.end();) {
                if (dot(facing, face_out(it->yaw)) > .98 && touches(touching[i], *it)) {
                    touching.push_back(std::move(*it));
                    it = faces.erase(it);
                } else ++it;
            }
        }
        if (touching.size() > 1) {
            double left = dot(right, frame.middle) - frame.half[0], rightmost = left + 2 * frame.half[0];
            double bottom = frame.middle[1] - frame.half[1], top = bottom + 2 * frame.half[1];
            double front = dot(facing, frame.middle);
            for (const auto& face : touching) {
                const double x = dot(right, face.middle);
                left = std::min(left, x - face.half[0]);
                rightmost = std::max(rightmost, x + face.half[0]);
                bottom = std::min(bottom, face.middle[1] - face.half[1]);
                top = std::max(top, face.middle[1] + face.half[1]);
                front = std::max(front, dot(facing, face.middle));
            }
            const double x = (left + rightmost) * .5;
            frame.middle = {right[0] * x + facing[0] * front, (bottom + top) * .5,
                            right[2] * x + facing[2] * front};
            frame.half = {(rightmost - left) * .5, (top - bottom) * .5};
            frame.name = frame.title = stack;
        }
    }
    FacePhotoShot shot;
    const auto copy = [](auto& destination, const std::string& in) {
        std::copy_n(in.begin(), std::min(in.size(), destination.size() - 1), destination.begin());
    };
    copy(shot.print.name, frame.name);
    copy(shot.print.title, frame.title);
    copy(shot.print.side, station.side);
    shot.print.yaw = frame.yaw;
    shot.print.middle = frame.middle;
    const auto wide = 2.2 * frame.half[0], tall = 2.2 * frame.half[1];
    const auto density = scale * std::min(8000., 8192. / std::max(wide, tall));
    PhotoOrder order;
    order.width = std::max(16, int(std::lround(wide * density)));
    order.height = std::max(16, int(std::lround(tall * density)));
    shot.print.distance = std::max(wide, tall);
    shot.print.scale = tall / order.height;
    order.vertical_fov = 2. * std::atan(.5 * tall / shot.print.distance) * 180. / std::numbers::pi;
    order.ticket = 1;
    order.job = RenderJob::rack_photograph;
    for (std::size_t i = 0; i < 3; ++i) {
        order.eye[i] = frame.middle[i] + facing[i] * shot.print.distance;
        order.direction[i] = -facing[i];
    }
    std::map<int,std::array<double,16>> base;
    for (auto& line : h.lines_of("map_photo_base"))
        for (int pose{}; line >> pose;) {
            auto& transform=base[pose];
            transform[15]=1.;
        }
    order.stands.assign(base.begin(),base.end());
    for (auto& line : h.lines_of("map_photo_key")) {
        FacePhotoShot layer;
        WorkControl footprint;
        footprint.machine=frame.name;
        footprint.normal=facing;
        std::string identity;
        int count{};
        if (!(line >> std::quoted(identity) >> layer.patch.key)) throw std::runtime_error("Invalid photo key");
        for (auto& v : footprint.center) line >> v;
        for (auto& v : footprint.half) line >> v;
        if (!(line >> count) || count<1 || count>100) throw std::runtime_error("Invalid photo key poses for "+identity);
        auto transforms=base;
        while (count--) {
            int pose{};
            if (!(line >> pose) || pose<=0) throw std::runtime_error("Invalid photo key pose for "+identity);
            for (auto& v : transforms[pose]) line >> v;
        }
        if (!line) throw std::runtime_error("Incomplete photo key for "+identity);
        const auto box=work_box(shot.print,order.width,order.height,footprint);
        if (!box) throw std::runtime_error("Photo key is outside the sensor: "+identity);
        // Keep every exposure in the original sensor coordinates. The LCD slots
        // already have disjoint extents, so round their boundaries consistently.
        const auto [x,y,hw,hh]=*box;
        const auto bound=[](double v,int size) { return std::clamp(int(std::lround(v*size)),0,size); };
        const int left=bound(x-hw,order.width), top=bound(y-hh,order.height);
        const int right=bound(x+hw,order.width), bottom=bound(y+hh,order.height);
        if (right<=left || bottom<=top) throw std::runtime_error("Empty photo key crop for "+identity);
        auto exposure=order;
        exposure.ticket=2+photo.shots.size();
        exposure.window=PhotoWindow{left,top,right-left,bottom-top};
        exposure.stands.assign(transforms.begin(),transforms.end());
        layer.patch.photo=shot.print.name;
        layer.patch.side=shot.print.side;
        copy(layer.patch.layer,identity);
        layer.patch.sequence=exposure.ticket;
        layer.patch.x=left; layer.patch.y=top;
        layer.request=encode_photo_order(exposure);
        photo.shots.push_back(std::move(layer));
    }
    shot.request = encode_photo_order(order);
    photo.shots.push_back(std::move(shot));

    return photo;
}

// Expose disjoint pointers together. The album still receives the original
// layers, sensor coordinates and individual file numbers, one per detent.
void group_work_exposures(studio::machines::FacePhotoSettings& photo) {
    using namespace studio::machines;
    struct Group {
        PhotoOrder order;
        std::vector<PhotoCut> cuts;
        std::set<int> changed;
    };
    std::vector<FacePhotoShot> plan;
    for (std::size_t at = 0; at < photo.shots.size();) {
        auto& base = photo.shots[at++];
        if (base.patch.sequence) throw std::runtime_error("Work exposure without a face");
        const auto original = decode_photo_order(base.request).value();
        plan.push_back(std::move(base));
        std::vector<Group> groups;
        while (at < photo.shots.size() && photo.shots[at].patch.sequence) {
            auto& shot = photo.shots[at++];
            auto order = decode_photo_order(shot.request).value();
            const auto w = order.window.value();
            std::vector<std::pair<int,studio_set::Pose>> changes;
            for (const auto& item : order.stands)
                if (std::ranges::find(original.stands,item)==original.stands.end()) changes.push_back(item);
            const auto fits = [&](const Group& group) {
                for (const auto& item : changes) if (group.changed.contains(item.first)) return false;
                for (const auto& c : group.cuts)
                    if (c.patch.layer == shot.patch.layer ||
                        (c.patch.x < w.x+w.width && c.patch.x+c.width > w.x &&
                         c.patch.y < w.y+w.height && c.patch.y+c.height > w.y)) return false;
                return true;
            };
            auto next = std::ranges::find_if(groups,fits);
            if (next == groups.end()) {
                groups.push_back({original,{},{}});
                next = groups.end()-1;
                // Meter the same full sensor area as the base. A tight window
                // meters just the dials, which leaves bright rectangular seams.
                // The face camera cuts the individual prints after exposure.
                next->order.ticket = order.ticket;
            }
            next->cuts.push_back({shot.patch,w.width,w.height});
            for (const auto& item : changes) {
                next->changed.insert(item.first);
                auto& stands = next->order.stands;
                const auto previous = std::ranges::find_if(stands,[&](const auto& v){return v.first==item.first;});
                if (previous == stands.end()) stands.push_back(item);
                else *previous = item;
            }
        }
        for (auto& group : groups) {
            auto& shot = plan.emplace_back();
            shot.request = encode_photo_order(group.order);
            shot.patch = group.cuts.front().patch;
            shot.cuts = std::move(group.cuts);
        }
    }
    photo.shots = std::move(plan);
}

void lay_work_station(HouseBuild& h, NodusHeadlessGraph* canvas) {
    using namespace studio::machines;
    const auto station = work_station(h);
    // Bound the actual PNGs, not one full sensor per pointer or a product of
    // unrelated detents. png_image.h uses one fixed Huffman block (at most
    // nine bits per filtered byte). Reserve space for headers and the shelf's
    // full control map on base prints. Product photographs are independent.
    std::uint64_t quota_mib = 256;
    if (const char* setting = std::getenv("NODUS_WORK_PHOTO_MIB")) {
        std::istringstream value(setting);
        if (!(value >> quota_mib) || !value.eof() || !quota_mib || quota_mib > (UINT64_MAX >> 20))
            throw std::runtime_error("Invalid NODUS_WORK_PHOTO_MIB");
    }
    const auto quota = quota_mib << 20;
    double scale = 1.;
    FacePhotoSettings photo;
    for (;;) {
        photo = station ? level_work_photos(h, *station, scale) : house_work_photos(h, scale);
        if (photo.shots.empty()) return;
        std::uint64_t fixed{}, pixels{}, bases{};
        for (const auto& shot : photo.shots) {
            const auto order = decode_photo_order(shot.request);
            if (!order) throw std::runtime_error("Invalid work photograph order");
            const auto crop = order->window.value_or(PhotoWindow{0,0,order->width,order->height});
            pixels += ((3ull * crop.width + 1) * crop.height * 9 + 7) / 8;
            fixed += 1024;
            if (!shot.patch.sequence) { fixed += 65536; ++bases; }
        }
        std::cerr << "[work photos] " << bases << " bases, " << photo.shots.size()-bases
                  << " crops, scale " << scale << ", estimated maximum " << fixed+pixels
                  << " bytes, quota " << quota << " bytes\n";
        if (fixed + pixels <= quota) break;
        if (fixed >= quota || scale * photo_largest <= 16.)
            throw std::runtime_error("Work photo quota cannot hold all face and control records");
        scale *= .995 * std::sqrt(double(quota-fixed)/double(pixels));
    }
    const auto raster = h.raster_board();
    const auto make = [&](const std::string& name, const std::string& tool, const Bytes& settings) {
        const int table = h.table(canvas, name);
        h.power_board(canvas, table, always_on(), {});
        h.row(canvas, table, tool, settings);
        return table;
    };
    const auto folder = (h.home / "photos").u8string();
    if (!station || photo.shots.size()>1) {
        photo.album.assign(folder.begin(),folder.end());
        const auto version=fs::last_write_time(h.packaged("studio-property.sdl.txt")).time_since_epoch();
        photo.revision=std::to_string(version.count())+"-"+std::to_string(photo.shots.size());
        if (scale != 1.) photo.revision += "-" + std::to_string(quota_mib);
    }
    if (!station) {
        group_work_exposures(photo);
        // The shelf accepts only numeric revision components.
        photo.revision += "-" + std::to_string(photo.shots.size());
        // Changes to the real set or grouped poses require a new album
        // even when the number and dimensions of the files are unchanged.
        std::uint64_t revision = 1469598103934665603ull;
        for (const auto& shot : photo.shots)
            for (const auto v : std::as_bytes(std::span(shot.request))) {
                revision ^= std::to_integer<std::uint8_t>(v);
                revision *= 1099511628211ull;
            }
        photo.revision += "-" + std::to_string(revision);
        std::cerr << "[work photos] " << photo.shots.size() << " separate exposures after grouping\n";
    }
    make("Rack face camera", "face_photo", saved(photo));
    const int album=make("Rack photo album", "photo_album", saved(PhotoAlbumSettings{{folder.begin(), folder.end()}, read_work_controls(h),photo.revision}));
    if (!nodus_headless_set_module_exec_mode(canvas,album,3))
        throw std::runtime_error("Cannot run the rack photo album on its own");
    constexpr auto image = "bytes 8 slots 2 type abstract-tensor dtype 16 empty skip";
    // "any", as the renderer's own work is: it runs for either, so a photograph goes on where no live picture is asked for.
    h.cable("@Rack face camera.face_photo:shutter > @" + raster + ".phong_raster:" + std::to_string(raster_photo_order_pin),
            "bytes 8 slots 1 type abstract-tensor dtype 16 empty any");
    h.cable("@" + raster + ".phong_raster:" + std::to_string(raster_photo_pin) + " > @Rack face camera.face_photo:photo",
            "bytes " + std::to_string(sizeof(PhotoTaken)) + " slots 2 empty skip");
    h.cable("@Rack face camera.face_photo:print > @Rack photo album.photo_album:prints",
            "bytes " + std::to_string(sizeof(PhotoPrint)) + " slots 2 empty any");
    if (photo.shots.size()>1)
        h.cable("@Rack face camera.face_photo:pose patch > @Rack photo album.photo_album:pose patch",
                "bytes " + std::to_string(sizeof(PhotoPatch)) + " slots 4 empty any");

    if (station && !station->screen_source.empty()) {
        const auto colon = station->screen_source.rfind(':');
        const auto dot = station->screen_source.rfind('.', colon);
        if (colon == std::string::npos || dot == std::string::npos)
            throw std::runtime_error("Invalid rack readout source");
        h.split(station->screen_source.substr(1, dot - 1), station->screen_source.substr(dot + 1, colon - dot - 1),
                {station->screen_source.substr(colon + 1)}, 8, true, true);
        head_codec(h, canvas, "Native readout packet", false, false);
        head_stream(h, canvas, "Native readout", device_port(h, head_work_readout_port), -1, true, false, true);
        h.cable(station->screen_source + " > @Native readout packet.frame_tensor_packet:tensor in", image);
        h.cable("@Native readout packet.frame_tensor_packet:tensor out > @Native readout.tcp_byte_stream:send", image);
    }
}

std::string go_to_board(HouseBuild& h) {
    auto boards=h.lines_of("map_go_to");
    if (boards.empty()) return {};
    if (boards.size()!=1 || !h.pather_installed() || !h.has("map_native_head_peer"))
        throw std::runtime_error("Go To requires one fitted board with a PATHER and a native head");
    const auto board=word(boards.front(),"Go To board");
    const auto revision=word(boards.front(),"Go To fabrication revision");
    if (revision.size()!=64 || revision.find_first_not_of("0123456789abcdef")!=std::string::npos)
        throw std::runtime_error("Go To board needs its Fabricator revision");
    return board;
}

void lay_go_to(HouseBuild& h,NodusHeadlessGraph* head,const std::string& board) {
    using namespace studio::navigation;
    const auto owner=owner_of(board);
    if (!rear_rocker(h,owner)) throw std::runtime_error("Go To needs its fitted mains rocker");
    const auto machine=machine_of(h,h.house,owner);
    const int table=h.table(machine.canvas,board);
    h.table_class(machine.canvas,table,classed("GoTo"));
    h.machine_power_board(machine.canvas,table,board,on_mains(),{});
    const int firmware=h.row(machine.canvas,table,"go_to");
    for (const int pin:{0,2,4,6})
        if (!nodus_headless_set_port_empty(machine.canvas,table,contact(firmware,pin),nodus::kPortEmptySkip))
            throw std::runtime_error("Cannot clock the fitted Go To board");
    if (!nodus_headless_set_module_empty_input(machine.canvas,table,1))
        throw std::runtime_error("Cannot clock the fitted Go To board");
    refresh(machine);

    auto walkers=h.lines_of("map_walk_board");
    if (walkers.size()!=1) throw std::runtime_error("Go To needs one Walk / Collide board");
    const auto walk=word(walkers.front(),"Walk / Collide board");
    const auto pather="@"+walk.substr(0,walk.rfind('.'))+".pather.pather:";
    const auto connector="@"+walk+"/Go To connector.0:";
    const auto go="@"+board+".go_to:";
    constexpr auto tensor="bytes 8 slots 1 type abstract-tensor empty skip";
    const auto position=cable_text(sizeof(Position),1)+" keep 1 empty skip medium fiber";
    const auto order=cable_text(sizeof(FpsDestination),1)+" empty skip medium fiber";
    const auto receipt=cable_text(sizeof(JourneyResult),1)+" empty skip medium fiber";
    head_stream(h,head,"Native head Go To",device_port(h,head_go_to_port),sizeof(JourneyResult),true,false,
                false,false,sizeof(FpsDestination));
    const std::string link="@Native head Go To.tcp_byte_stream:";
    h.cable(link+"receive > "+go+"select",order);
    h.cable(go+"order > "+pather+"FPS destination",order);
    h.cable(connector+"fps_position > "+go+"position",position);
    h.cable(go+"observation > "+pather+"FPS navigation",position);
    h.cable(pather+"FPS route > "+go+"plan",std::string(tensor)+" medium fiber");
    h.cable(go+"route > "+connector+"fps_route",std::string(tensor)+" medium fiber");
    h.cable(connector+"fps_result > "+go+"arrival",receipt);
    h.cable(go+"status > "+link+"send",receipt);
}

TerminalLayout installed_terminals(HouseBuild& house) {
    if(!house.has("map_walk_board") || house.raster_board().empty()) return {};
    return terminal_layout(house.lines_of("panel_screen"),house.lines_of("map_terminal"),house.lines_of("terminal_widget"));
}

void lay_terminals(HouseBuild& h,NodusHeadlessGraph* canvas,const std::string& walker) {
    using namespace studio::machines;
    const auto layout=installed_terminals(h);
    if(layout.settings.screens.empty()) return;
    const auto raster="@"+h.raster_board()+".phong_raster:";
    head_stream(h,canvas,"Native terminal",device_port(h,head_terminal_port),-1,true,false,false,true,sizeof(TerminalInput),2);
    const int table=h.table(canvas,"Terminal switch");
    h.power_board(canvas,table,always_on(),{});
    const int row=h.row(canvas,table,"terminal_switch",saved(layout.settings));
    if(!nodus_headless_set_module_empty_input(canvas,table,1)) throw std::runtime_error("Cannot clock the terminal switch");
    const std::string route="@Terminal switch.terminal_switch:";
    h.cable("@Native terminal.tcp_byte_stream:receive > "+route+"input",cable_text(sizeof(TerminalInput),16)+" empty skip");
    h.cable("@"+walker+".walk_collide:control aim > "+route+"aim",cable_text(sizeof(InventoryPickupRay),1)+" keep 1 empty skip");
    static_assert(raster_terminal_frame<GP_CANVAS_ROW_PORT_STRIDE);
    h.cable(raster+"glass frames > "+route+"glass frames",cable_text(sizeof(TerminalGlass),16)+" empty skip");
    h.cable(route+"terminal picture > @Native terminal.tcp_byte_stream:send","bytes 8 slots 2 type abstract-tensor dtype 16 empty skip");
    std::string desk;
    if(auto lines=h.lines_of("map_photo_desk"); !lines.empty()) lines.front()>>std::quoted(desk);
    for(int k=0;k<int(layout.settings.screens.size());++k) {
        const auto& s=layout.settings.screens[k];
        const auto app=layout.applications.find(s.feed);
        // lay_panel_screens connects the desk's return path once the board exists.
        if(app!=layout.applications.end() && app->second=="photo_desk" && !desk.empty()) continue;
        port_out(canvas,"house.terminal_input/"+s.glass,table,contact(row,3+k),fifo(sizeof(TerminalDelivery),1,1));
    }
}

void lay_head_transport(HouseBuild& h,NodusHeadlessGraph* canvas) {
    if (const auto board=go_to_board(h); !board.empty()) lay_go_to(h,canvas,board);
    auto dishes=h.lines_of("map_av_dish");
    auto masts=h.lines_of("map_antenna_driver");
    const bool wired = h.has("map_wired_head");
    if (!wired && dishes.empty() && masts.empty()) throw std::runtime_error("Native device peer needs an A/V antenna");
    const auto av = wired ? std::string{} : word(dishes.empty() ? masts.front() : dishes.front(), "A/V antenna");
    const auto io = wired ? wired_head_input(h) : std::string{};
    const auto input = wired ? machine_of(h, h.place_parent(io), owner_of(io)) : Machine{};
    head_stream(h, wired ? input.canvas : canvas, "Native head input", device_port(h, head_input_port),
                sizeof(NodusShellInputV2), false, false, false, true);
    if (h.has("map_inventory_camera") && h.has("map_studio_spectral_photo"))
        head_stream(h,canvas,"Native head camera menu",device_port(h,head_camera_menu_port),
                    sizeof(studio::machines::PlayerCameraMenu),true,false,false);
    const auto receiver = wired ? io + "/wired input" : av + "/receiver";
    if (!wired)
        h.cable("@Native head input.tcp_byte_stream:receive > @"+receiver+".sdl_input:shell input v2",
            cable_text(sizeof(NodusShellInputV2),16)+" empty wait");
    if (h.has("map_walk_board") && h.has("map_joystick_reader"))
        head_stream(h,canvas,"Native head photo controls",device_port(h,head_photo_control_port),
                    sizeof(studio::machines::PhotoControlUse),false,false);
    head_stream(h,canvas,"Native head display info",device_port(h,head_display_info_port),sizeof(NodusShellDisplayInfo),false,false,false,true);
    auto cameras=h.lines_of("map_view_rack");
    if(cameras.empty())throw std::runtime_error("Native device peer needs a camera");
    h.cable("@Native head display info.tcp_byte_stream:receive > @"+word(cameras.front(),"camera")+".rack_camera:10",
            cable_text(sizeof(NodusShellDisplayInfo),2));
    auto readers=h.lines_of("map_joystick_reader");
    if(!readers.empty()) {
        word(readers.front(),"Joystick Reader board");
        const auto io=word(readers.front(),"Game I/O board");
        head_stream(h,wired ? input.canvas : canvas,"Native head wheel",device_port(h,head_wheel_port),
                    sizeof(double),false,false);
        if (!wired)
            h.cable("@Native head wheel.tcp_byte_stream:receive > @"+io+".game_controller:wheel",cable_text(sizeof(double),8)+" empty skip");
    }
    // Another service's first port, from a machine of the map that sends its visitors on (build_chips "window").
    head_stream(h,canvas,"Native head service",device_port(h,head_service_port),sizeof(std::int32_t),true,false);
    head_stream(h,canvas,"Native head pointer",device_port(h,head_pointer_port),sizeof(NodusShellPointer),true,false,true);
    lay_work_station(h, canvas);
    if (h.has("map_photo_state")) {
        // Each board says one layer's state a turn. Every one of them counts, so they queue: a broadcast keeps only the last.
        head_stream(h,canvas,"Native equipment pose",device_port(h,head_photo_pose_port),
                    sizeof(studio::machines::PhotoVisualState),true,false,false,false,0,64);
    }
    // Where the player stands and looks, for the head's work view; the newest.
    if(auto walkers=h.lines_of("map_walk_board");!walkers.empty()) {
        const auto walker=word(walkers.front(),"walk board");
        h.split(walker,"walk_collide",{"control aim"},sizeof(studio::machines::InventoryPickupRay),false,true);
        lay_terminals(h,canvas,walker);
        head_stream(h,canvas,"Native head aim",device_port(h,head_aim_port),sizeof(studio::machines::InventoryPickupRay),true,false,true);
        h.cable("@"+walker+".walk_collide:control aim > @Native head aim.tcp_byte_stream:send",
                "bytes "+std::to_string(sizeof(studio::machines::InventoryPickupRay))+" slots 1 keep 1 empty skip");
    }
    // The head's hotbar (house/hotbar.h) says whose slots it watches, and gets them; a head that goes watches nobody (0).
    // The inventory, laid later, cables it (build_objects).
    if(h.has("map_inventory_board"))
        head_stream(h,canvas,"Native head hotbar",device_port(h,head_hotbar_port),sizeof(studio::machines::HotbarSlots),true,false,false,true,sizeof(std::int64_t));
    // The head's page of what the player carries (house/carried_view.h): the belongings out, its orders in; cabled there too.
    if(h.has("map_inventory_board")) {
        head_codec(h,canvas,"Native head carried packet",false,false);
        head_stream(h,canvas,"Native head carried",device_port(h,head_carried_port),-1,true,false,false,false,sizeof(studio::machines::InventoryOrder));
        h.cable("@Native head carried packet.frame_tensor_packet:tensor out > @Native head carried.tcp_byte_stream:send",
                "bytes 8 slots 1 keep 1 type abstract-tensor empty skip");
    }
    const char* tensor="bytes 8 slots 2 type abstract-tensor";
    const auto mixer = wired ? wired_head_display(h) : std::string{};
    const auto display = wired ? machine_of(h,h.place_parent(mixer),mixer) : Machine{};
    auto* display_canvas = wired ? display.canvas : canvas;
    head_codec(h,display_canvas,"Native head display packet",false,true);
    head_stream(h,display_canvas,"Native head display",device_port(h,head_display_port),-1,true,false,true);
    const auto picture = wired ? "@"+mixer+".*:window_video" : "@"+av+"/transmitter.sdl_transmitter:sdl video";
    h.cable(picture+" > @Native head display packet.frame_tensor_packet:tensor in",tensor);
    h.cable("@Native head display packet.frame_tensor_packet:tensor out > @Native head display.tcp_byte_stream:send",tensor);
    NodusHeadlessGraph* audio_canvas=nullptr;
    if(nodus_headless_find_place(h.top,"@Game audio out board",&audio_canvas)>=0) {
        head_codec(h,canvas,"Native head audio packet",false,false);
        head_stream(h,canvas,"Native head audio",device_port(h,head_audio_port),-1,true,false,true);
        h.cable("@Game audio out board.game_audio_out:shell audio > @Native head audio packet.frame_tensor_packet:tensor in",tensor);
        h.cable("@Native head audio packet.frame_tensor_packet:tensor out > @Native head audio.tcp_byte_stream:send",tensor);
    }
    if (wired) {
        refresh(input);
        refresh(display);
    }
}

void lay_data_dish(HouseBuild& h) {
    using namespace studio::machines;
    auto dishes=h.lines_of("map_data_dish");
    if (dishes.empty()) {
        if(h.has("map_native_head_peer"))throw std::runtime_error("Native device peer needs a data dish");
        return;
    }
    if (dishes.size()!=1) throw std::runtime_error("Expected one data dish");
    const auto name=word(dishes.front(),"Data dish board");
    const auto machine=machine_of(h,h.house,owner_of(name));
    auto* canvas=machine.canvas;
    const int table=h.table(canvas,name);
    h.table_class(canvas,table,classed("DataDish"));
    h.power_board(canvas,table,always_on(),{});
    const bool record_geometry = h.has("map_record_geometry");
    const GeometryArchiveSettings geometry_archive{
        (h.has("map_video_lab_vcr") || record_geometry) ? (h.home/"geometry-log").generic_string() : std::string{},
        geometry_archive_segment_mib, geometry_archive_retain_mib, record_geometry};
    const int row=h.row(canvas,table,"data_dish",saved(geometry_archive));
    // Each advertised network port is an ordinary powered TCP byte-stream
    // row in the physical data dish. The wire's native FIFO owns readiness.
    struct NetworkPort { std::string name; int port, bytes, slots; bool outgoing; };
    std::vector<NetworkPort> network;
    const auto lane=[&](const std::string& label,int bytes,int slots,bool outgoing,const std::string& endpoint,int keep=0) {
        nodus::net::TcpByteStreamConfig config;
        config.id="tcp_byte_stream";
        config.port=std::uint16_t(18770+network.size());
        config.maximum_frame_bytes=bytes<0?64u*1024u*1024u:std::size_t(bytes);
        config.pending_frames=std::size_t(slots);
        if(outgoing)config.send_bytes=bytes;else config.receive_bytes=bytes;
        const auto board=name+"/network/"+label;
        const int socket=h.table(canvas,board);
        h.table_class(canvas,socket,classed("DataDishNetwork"));
        h.power_board(canvas,socket,always_on(),{});
        h.row(canvas,socket,"tcp_byte_stream",saved(config));
        const auto address="@"+board+".tcp_byte_stream:";
        const auto contract=bytes<0?"bytes 8 slots "+std::to_string(slots)+" keep "+std::to_string(keep)+" type abstract-tensor dtype 16 empty skip":
            "bytes "+std::to_string(bytes)+" slots "+std::to_string(slots)+" keep "+std::to_string(keep)+" empty skip";
        // No endpoint: a machine laid later cables it.
        if(!endpoint.empty())h.cable(outgoing ? endpoint+" > "+address+"send" : address+"receive > "+endpoint,contract);
        if(!nodus_headless_set_module_empty_input(canvas,socket,1))throw std::runtime_error("Cannot clock native network port "+label);
        network.push_back({label,config.port,bytes,slots,outgoing});
    };
    const auto dish="@"+name+".data_dish:";
    if(h.has("map_projectile_clock_settings")) {
        std::vector<FoundRow> clocks;
        find_tool_rows(h.top,h.tool_id("projectile_clock"),clocks);
        if(clocks.size()!=1)throw std::runtime_error("Ballistic clock needs its archived geometry source");
        h.cable(dish+"source geometry reference > @"+
                h.identity(clocks[0].graph,clocks[0].table)+".*:source geometry reference",
                "bytes "+std::to_string(sizeof(RecordedGeometryReference))+" slots 1 keep 1 empty skip");
        std::vector<FoundRow> shots;
        find_tool_rows(h.top,h.tool_id("projectile_geometry"),shots);
        if(shots.size()==1) {
            const auto shot="@"+h.identity(shots[0].graph,shots[0].table)+".*:";
            h.cable(shot+"geometry request > "+dish+"shot geometry request","bytes 16 slots 1 empty skip");
            h.cable(dish+"shot geometry > "+shot+"geometry","bytes 8 slots 1 type abstract-tensor dtype 16 empty skip");
        }
    }
    if(std::vector<FoundRow> recorders;h.has("map_video_lab_vcr")) {
        find_tool_rows(h.top,h.tool_id("vcr_capture"),recorders);
        if(recorders.size()==1)h.cable("@"+h.identity(recorders[0].graph,recorders[0].table)+".*:keep geometry > "+dish+"keep geometry",
                                       "bytes 16 slots 4 empty skip");
    }
    if(h.has("map_occupancy")) {
        lane("map_order",sizeof(MapOrder),256,false,dish+"0");
        head_codec(h,canvas,"Map state packet",false,false);
        lane("data_map_state",-1,4,true,"@Map state packet.frame_tensor_packet:tensor out");
    }
    if(h.has("map_video_console_buffer")) {
        auto matrices=h.lines_of("map_video_matrix");
        if(matrices.size()!=1)throw std::runtime_error("Expected one video matrix for the map image");
        const auto matrix=word(matrices.front(),"Video matrix board");
        head_codec(h,canvas,"Map image packet",false,true);
        h.cable("@"+matrix+"/Video matrix board.video_switch:map frame > @Map image packet.frame_tensor_packet:tensor in",
                "bytes 8 slots 2 type abstract-tensor dtype 16 empty skip");
        lane("data_map_frame",-1,2,true,"@Map image packet.frame_tensor_packet:tensor out");
    }
    if(h.has("map_heavens")) {
        const auto clocks=name+"/network/environment_clock split";
        h.split_table(canvas,clocks,sizeof(ClockSample),false,false);
        lane("environment_clock",sizeof(ClockSample),4,false,"@"+clocks+".port_split:0");
        h.cable("@"+clocks+".port_split:1 > @Heavens.heavens_ephemeris_in:0","bytes "+std::to_string(sizeof(ClockSample))+" slots 4 empty skip");
        if(h.has("map_heavens_clouds") && h.has("map_heavens_atmosphere"))
            h.cable("@"+clocks+".port_split:2 > @Heavens clouds.heavens_clouds_in:3",
                    "bytes "+std::to_string(sizeof(ClockSample))+" slots 4 empty skip");
        const std::string weather="@Heavens.heavens_ephemeris_out:environment state";
        for(auto& declaration:h.lines_of("map_chicken_flock")) {
            std::string carrier;
            if(!(declaration>>std::quoted(carrier)))throw std::runtime_error("Invalid chicken flock carrier");
            h.split("Heavens","heavens_ephemeris_out",{"environment state"},sizeof(EnvironmentReading),false,true);
            h.cable(weather+" > @"+carrier+"/flock controls.chicken_flock_in:environment",
                    "bytes "+std::to_string(sizeof(EnvironmentReading))+" slots 2 keep 1 empty skip");
        }
        lane("environment_state",sizeof(EnvironmentReading),1,true,weather,1);
    }
    if(h.has("map_video_lab_vcr")){
        lane("remote_decision",sizeof(studio::navigation::JourneyRequest),4,false,dish+"2");
        lane("remote_result",sizeof(RemoteDecisionResult),4,true,dish+"5");
        lane("recording_progress",sizeof(VcrReceipt),1,true,dish+"7",1);
        if(!h.raster_board().empty())
            lane("data_bake_camera",sizeof(RecordedCameraPose),4,true,dish+"9",1);
        for(auto& recording:h.lines_of("map_video_lab_vcr")) {
            const auto recorder=word(recording,"Lab VCR board");
            const auto session="@"+recorder+"/Remote decision.remote_session:";
            lane("backbone_decision",sizeof(studio::navigation::JourneyRequest),4,false,session+"11");
            lane("object_decision",sizeof(studio::navigation::ObjectJourneyRequest),4,false,session+"16");
            h.cable("@"+name+".data_dish:decision out > "+session+"decision request",
                    "bytes "+std::to_string(sizeof(studio::navigation::JourneyRequest))+" slots 4 empty skip");
            h.cable(session+"decision result > @"+name+".data_dish:result in",
                    "bytes "+std::to_string(sizeof(RemoteDecisionResult))+" slots 4 empty skip");
            h.cable(session+"recording progress > @"+name+".data_dish:progress in",
                    "bytes "+std::to_string(sizeof(VcrReceipt))+" slots 1 keep 1 empty skip");
        }
    }
    if(h.has("map_video_lab_vcr") && h.has("map_occupancy") && h.pather_installed()){
        auto declaration=h.lines_of("map_walk_board");
        if(declaration.empty())throw std::runtime_error("Playback presentation needs the native player owner");
        const auto board=word(declaration.front(),"Walk / Collide board");
        const auto playback=board.substr(0,board.rfind('.'))+".playback_presented";
        lane("playback_events",sizeof(PlaybackEvent),64,false,"@"+playback+".playback_presented:events");
        const auto pather="@"+board.substr(0,board.rfind('.'))+".pather.pather:";
        lane("journey_decisions",sizeof(studio::navigation::Decisions),1,true,pather+"7",1);
        lane("room_decision_query",sizeof(studio::navigation::DecisionQuery),8,false,pather+"8");
        lane("room_decision_answer",sizeof(studio::navigation::DecisionAnswer),8,true,pather+"9");
    }
    if(auto panels=h.lines_of("map_hal_panel"); !panels.empty()) {
        const auto panel=word(panels.front(),"HAL board");
        if(h.pather_installed()) {
            const auto text="@"+panel+"/text navigation.hal_navigation:";
            lane("hal_navigation_order",sizeof(studio::machines::HalNavigationOrder),4,false,text+"text order");
            lane("hal_navigation_reply",sizeof(studio::machines::HalNavigationReply),4,true,text+"text reply");
        }
        if(h.has("map_hal_model_service")) {
            const auto endpoint="@"+panel+".model_service.hal_model_service:";
            lane("hal_model_order",sizeof(studio::machines::HalModelOrder),4,false,endpoint+"1");
            lane("hal_model_status",sizeof(studio::machines::HalModelStatus),8,true,endpoint+"2");
        }
    }
    if(const auto raster=h.raster_board();!raster.empty()){
        // The gateway can be closed or stuck. This wire then keeps its newest packets instead of refusing more: refusing
        // would reach back through the dish and the raster to the Phong board and stop the player's picture
        // (tests/phong_stuck_reader_test.cpp). The gateway starts again at the dish's next keyframe, within five seconds.
        lane("data_geometry",-1,64,true,dish+"11",64);
        h.cable("@"+raster+".phong_raster:geometry feed > @"+name+".data_dish:geometry in",
                "bytes 8 slots 4 type abstract-tensor dtype 16 empty skip");
        if(h.has("map_video_lab_vcr"))
            h.cable("@"+raster+".phong_raster:bake camera feed > @"+name+".data_dish:bake camera in",
                    "bytes "+std::to_string(sizeof(RecordedCameraPose))+" slots 4 empty skip");
    }
    for(auto& rack_line:h.lines_of("map_compute_rack")) {
        const auto rack=word(rack_line,"Compute rack");
        const auto worker=rack+"/Browser preview worker",source=rack+"/Browser preview source";
        NodusHeadlessGraph* held=nullptr;
        if(nodus_headless_find_place(h.top,("@"+worker).c_str(),&held)<0)continue;
        const bool live=h.has("map_occupancy")&&h.has("map_avatar_pose")&&h.has("map_walk_board")&&h.has("map_joystick_reader")&&h.pather_installed();
        if(live) {
            // The browser asks for the whole geometry at a sequence and the dish answers from memory.
            h.cable("@"+source+".browser_phong_preview_source:live geometry request > "+dish+"live geometry request","bytes 16 slots 1 empty skip");
            h.cable(dish+"live geometry > @"+source+".browser_phong_preview_source:live geometry","bytes 8 slots 1 type abstract-tensor dtype 16 empty skip");
        }
        if(live)h.cable(dish+"browser geometry reference > @"+source+".browser_phong_preview_source:live geometry reference","bytes 16 slots 1 keep 1 empty skip");
        lane("browser_preview_join",live?sizeof(BrowserLiveJoin):sizeof(BrowserPreviewJoin),4,false,"@"+worker+".browser_phong_preview_host:browser join");
        lane("browser_preview_grant",sizeof(BrowserPreviewGrant),4,true,"@"+worker+".browser_phong_preview_host:browser grant");
        head_codec(h,canvas,"Browser preview packet",false,true);
        h.cable("@"+source+".browser_phong_preview_source:browser preview frame > @Browser preview packet.frame_tensor_packet:tensor in",
                "bytes 8 slots 2 type abstract-tensor dtype 16 empty skip");
        lane("browser_preview_frame",-1,2,true,"@Browser preview packet.frame_tensor_packet:tensor out");
    }
    if(h.has("map_avatar_circulation_law"))
        lane("avatar_health",32,32,true,"@clinical_lab/avatar_rack/Circulation.avatar_circulation:health observation",32);
    // The sky's picture and the clouds', for the live page's sky and the light it gives; each the newest.
    if(h.has("map_heavens") && h.has("map_heavens_atmosphere")) {
        lane("sky_texture",sizeof(SkyTexture),1,true,"@Heavens atmosphere.heavens_atmosphere_out:1",1);
        if(h.has("map_heavens_clouds"))
            lane("cloud_texture",sizeof(CloudTexture),1,true,"@Heavens clouds.heavens_clouds_out:1",1);
    }
    // The Phong machine's switches, for the live page to draw with the shader the house has chosen; the newest.
    for(auto& line:h.lines_of("map_compute_board")) {
        std::string board,chip;
        line>>std::quoted(board)>>std::quoted(chip);
        if(chip=="nodus.studio.phong.raster")
            lane("phong_panel",sizeof(PhongPanelState),1,true,"@"+board+".phong_panel:panel",1);
    }
    // What each player carries, for the live page to show its own player's; a gateway that comes asks for it again. The
    // inventory, laid later, cables both (build_objects).
    if(h.has("map_inventory_board")&&h.has("map_occupancy")) {
        head_codec(h,canvas,"Belongings packet",false,false);
        lane("data_belongings",-1,1,true,"@Belongings packet.frame_tensor_packet:tensor out",1);
        lane("belongings_ask",sizeof(studio::machines::InventoryOrder),4,false,{});
        write_items(h);
    }
    // The port's capacity is checked independently for each service by its row.
    // A periodic geometry keyframe is a normal graph turn, even if no input moved.
    for(int pin=0;pin<16;++pin)
        if(!nodus_headless_set_port_empty(canvas,table,contact(row,pin),nodus::kPortEmptySkip))
            throw std::runtime_error("Cannot set data dish port scheduling");
    if(!nodus_headless_set_module_empty_input(canvas,table,1))throw std::runtime_error("Cannot clock the data dish");
    std::ofstream manifest(h.home/"data-ports.json",std::ios::trunc);
    manifest<<"{\"ports\":[";
    for(std::size_t i=0;i<network.size();++i) {
        const auto& service=network[i];
        if(i)manifest<<',';
        manifest<<"{\"name\":"<<std::quoted(service.name)<<",\"port\":"<<service.port<<",\"bytes\":"<<service.bytes
                <<",\"slots\":"<<service.slots<<",\"outgoing\":"<<(service.outgoing?"true":"false")<<'}';
    }
    manifest<<"]}\n";
    if(!manifest)throw std::runtime_error("Cannot save native data dish port directory");
    if(h.has("map_native_head_peer")) {
        lay_head_transport(h,canvas);
    }
    refresh(machine);
    for(const auto& link:{page_policy,head_policy,solver_policy}) {
        if(link.port==head_policy.port&&!h.has("map_native_head_peer"))continue;
        const int policy=h.table(h.top,link.table);
        h.table_class(h.top,policy,classed("DataDishNetwork"));
        h.power_board(h.top,policy,always_on(),{});
        connect_policy_port(h.top,policy,h.row(h.top,policy,"tcp_byte_stream",saved(policy_stream_config(link))),link);
    }
}

// The player's hotbar over the head's picture, under the views that take the whole head: laid before them.
void lay_hotbar(HouseBuild& house,HouseBuild& peer,NodusHeadlessGraph* canvas) {
    using namespace studio::machines;
    const auto tool=peer.tool_id("hotbar");
    if(tool.empty()||!house.has("map_inventory_board"))return;
    const auto link=head_stream(peer,canvas,"Device hotbar",device_port(house,head_hotbar_port),sizeof(HotbarSlots),false,true,false,false,sizeof(std::int64_t));
    const auto [bar,row]=lay_row(canvas,"Hotbar",tool.c_str(),saved(hotbar_settings(house)));
    lay_between(canvas,bar,row,{{nodus_shell_display,0,3,false}});
    lay_cable(canvas,{link.table,contact(link.row,1),bar,row_contact(row,1)},fifo(sizeof(HotbarSlots),2));
    lay_cable(canvas,{link.table,contact(link.row,2),bar,row_contact(row,2)},fifo(sizeof(std::int32_t),4));
    lay_cable(canvas,{bar,row_contact(row,4),link.table,contact(link.row,0)},fifo(sizeof(std::int64_t),2));
    if (house.has("map_inventory_camera") && house.has("map_studio_spectral_photo")) {
        const auto menu = head_stream(peer,canvas,"Device camera menu",device_port(house,head_camera_menu_port),
                                      sizeof(PlayerCameraMenu),false,true);
        lay_cable(canvas,{menu.table,contact(menu.row,1),bar,row_contact(row,5)},fifo(sizeof(PlayerCameraMenu),2));
    }
    if (!nodus_headless_set_port_empty(canvas,bar,row_contact(row,5),nodus::kPortEmptySkip))
        throw std::runtime_error("Cannot clock the camera menu");
    for(int pin=0;pin<3;++pin)
        if(!nodus_headless_set_port_empty(canvas,bar,row_contact(row,pin),nodus::kPortEmptySkip))throw std::runtime_error("Cannot clock the hotbar");
    if(!nodus_headless_set_port_empty(canvas,link.table,contact(link.row,0),nodus::kPortEmptySkip)||!nodus_headless_set_module_empty_input(canvas,bar,1))
        throw std::runtime_error("Cannot clock the hotbar");
}

// The page of what the player carries, over the whole head: outside the work view, which sees no key while it is open.
void lay_carried_view(HouseBuild& house,HouseBuild& peer,NodusHeadlessGraph* canvas) {
    using namespace studio::machines;
    const auto tool=peer.tool_id("carried_view");
    if(tool.empty()||!house.has("map_inventory_board"))return;
    const auto link=head_stream(peer,canvas,"Device carried",device_port(house,head_carried_port),-1,false,true,false,false,sizeof(InventoryOrder));
    const auto decode=head_codec(peer,canvas,"Device carried packet",true,false);
    const NodusHeadlessFifoConfig tensors{8,2,0,nodus_headless_abstract_tensor_type_id(),2,0,0};
    edge(canvas,link.table,contact(link.row,1),decode.table,contact(decode.row,0),tensors,"carried packet");
    const auto [view,row]=lay_row(canvas,"Carried things",tool.c_str(),saved(hotbar_settings(house)));
    lay_view_between(canvas,view,row);
    lay_cable(canvas,{decode.table,contact(decode.row,1),view,row_contact(row,5)},tensors);
    lay_cable(canvas,{view,row_contact(row,11),link.table,contact(link.row,0)},fifo(sizeof(InventoryOrder),8));
    lay_cable(canvas,{link.table,contact(link.row,2),view,row_contact(row,12)},fifo(sizeof(std::int32_t),4));
    if(!nodus_headless_set_port_empty(canvas,view,row_contact(row,12),nodus::kPortEmptySkip)||
       !nodus_headless_set_port_empty(canvas,link.table,contact(link.row,0),nodus::kPortEmptySkip))
        throw std::runtime_error("Cannot clock the carried page");
}

void lay_go_to_view(HouseBuild& house,HouseBuild& peer,NodusHeadlessGraph* canvas) {
    using namespace studio::machines;
    using namespace studio::navigation;
    if (go_to_board(house).empty()) return;
    const auto tool=peer.tool_id("go_to_view");
    if (tool.empty()) throw std::runtime_error("Go To needs its native FPS view");
    GoToViewSettings menu;
    std::map<std::string,int> rooms;
    for (auto& line:house.lines_of("map_place")) {
        auto name=word(line,"Go To map node");
        const auto number=int(rooms.size());
        if (!rooms.emplace(name,number).second) throw std::runtime_error("Duplicate Go To map node");
        std::replace(name.begin(),name.end(),'_',' ');
        menu.names.push_back(std::move(name));
        menu.addresses.push_back({number,-1});
    }
    int object=0;
    for (auto& line:house.lines_of("photo_subject")) {
        const int number=object++;
        const auto name=word(line,"Go To object");
        const auto title=word(line,"Go To object title");
        const auto side=word(line,"Go To object side");
        double skipped{};
        for (int i=0;i<12;++i) line>>skipped;
        std::size_t runs{};
        if (!(line>>runs)) throw std::runtime_error("Invalid Go To object "+name);
        for (std::size_t i=0; i<2*runs && line; ++i) line>>skipped;
        std::string room;
        if (!(line>>std::quoted(room)) || !rooms.contains(room)) continue;
        const int place=rooms.at(room);
        const auto label=title+" / "+side+" / "+menu.names[place];
        menu.names.push_back(label);
        menu.addresses.push_back({place,number});
    }
    const auto stream=head_stream(peer,canvas,"Device Go To",device_port(house,head_go_to_port),sizeof(JourneyResult),
                                  false,true,false,false,sizeof(FpsDestination));
    const auto [view,row]=lay_row(canvas,"Go To controls",tool.c_str(),saved(menu));
    lay_view_between(canvas,view,row);
    lay_cable(canvas,{stream.table,contact(stream.row,1),view,row_contact(row,5)},fifo(sizeof(JourneyResult),2));
    lay_cable(canvas,{view,row_contact(row,11),stream.table,contact(stream.row,0)},fifo(sizeof(FpsDestination),1));
    lay_cable(canvas,{stream.table,contact(stream.row,2),view,row_contact(row,12)},fifo(sizeof(std::int32_t),4));
    if (!nodus_headless_set_port_empty(canvas,view,row_contact(row,12),nodus::kPortEmptySkip) ||
        !nodus_headless_set_port_empty(canvas,stream.table,contact(stream.row,0),nodus::kPortEmptySkip))
        throw std::runtime_error("Cannot clock the Go To controls");
}

// The head's work view, its shelf of photographs, and the stream that says where the player stands (house/work_view.h).
void lay_terminal_view(HouseBuild& house,HouseBuild& peer,NodusHeadlessGraph* canvas) {
    using namespace studio::machines;
    const auto layout=installed_terminals(house);
    if(layout.settings.screens.empty()) return;
    const auto stream=head_stream(peer,canvas,"Device terminal",device_port(house,head_terminal_port),-1,false,true,false,false,sizeof(TerminalInput),16);
    const auto aim=head_stream(peer,canvas,"Device terminal aim",device_port(house,head_aim_port),sizeof(InventoryPickupRay),false,true);
    const auto [view,row]=lay_row(canvas,"Terminal view",peer.tool_id("terminal_view").c_str(),saved(layout.settings));
    lay_view_between(canvas,view,row);
    lay_cable(canvas,{aim.table,contact(aim.row,1),view,row_contact(row,5)},fifo(sizeof(InventoryPickupRay),2));
    lay_cable(canvas,{view,row_contact(row,11),stream.table,contact(stream.row,0)},fifo(sizeof(TerminalInput),16));
    lay_cable(canvas,{stream.table,contact(stream.row,1),view,row_contact(row,12)},tensors(2));
    lay_cable(canvas,{stream.table,contact(stream.row,2),view,row_contact(row,14)},fifo(sizeof(std::int32_t),2));
    port_out(canvas,nodus_shell_keyboard_focus,view,row_contact(row,13),fifo(sizeof(std::int32_t),4));
    for(int pin:{12,14})
        if(!nodus_headless_set_port_empty(canvas,view,row_contact(row,pin),nodus::kPortEmptySkip))
            throw std::runtime_error("Cannot clock the terminal view");
}

void lay_work_view(HouseBuild& house,HouseBuild& peer,NodusHeadlessGraph* canvas) {
    using namespace studio::machines;
    const auto tool=peer.tool_id("work_view"),shelf_tool=peer.tool_id("photo_shelf");
    if(tool.empty()||shelf_tool.empty()||!house.has("map_walk_board"))return;
    WorkViewSettings settings;
    if (const auto station = work_station(house); station && !station->screen_source.empty()) settings.readout = station->glass;
    for(auto& line:house.lines_of("controls")) {
        double move{},run{},jump{},look{};
        if(line>>move>>run>>jump>>look&&look>0)settings.sensitivity=look;
    }
    settings.controls=read_work_controls(house);
    const auto aim=head_stream(peer,canvas,"Device aim",device_port(house,head_aim_port),sizeof(InventoryPickupRay),false,true);
    const auto [view,row]=lay_row(canvas,"Work view",tool.c_str(),saved(settings));
    const auto folder=(house.home/"photos").u8string();
    const auto [shelf,reader]=lay_row(canvas,"Photo shelf",shelf_tool.c_str(),saved(PhotoAlbumSettings{{folder.begin(),folder.end()}}));
    lay_view_between(canvas,view,row);
    // Send signed gestures to the aimed control desk on either kind of native head.
    if (house.has("map_joystick_reader")) {
        const auto action=head_stream(peer,canvas,"Device photo controls",device_port(house,head_photo_control_port),
                                      sizeof(PhotoControlUse),true,true);
        lay_cable(canvas,{view,row_contact(row,14),action.table,contact(action.row,0)},fifo(sizeof(PhotoControlUse),8));
    }
    lay_cable(canvas,{aim.table,contact(aim.row,1),view,row_contact(row,5)},fifo(sizeof(InventoryPickupRay),2));
    lay_cable(canvas,{view,row_contact(row,11),shelf,row_contact(reader,0)},fifo(sizeof(PhotoAsk),2));
    lay_cable(canvas,{shelf,row_contact(reader,1),view,row_contact(row,12)},fifo(sizeof(PhotoWorkPrint),2));
    lay_cable(canvas,{shelf,row_contact(reader,2),view,row_contact(row,15)},fifo(sizeof(PhotoPatch),32));
    if (!nodus_headless_set_port_empty(canvas,view,row_contact(row,15),nodus::kPortEmptySkip))
        throw std::runtime_error("Cannot clock the pose patches");
    if (settings.readout) {
        const auto stream = head_stream(peer, canvas, "Device readout", device_port(house, head_work_readout_port), -1, false, true);
        const auto unpack = head_codec(peer, canvas, "Device readout packet", true, false);
        auto frames = tensors(2);
        frames.top_k = 1;
        edge(canvas, stream.table, contact(stream.row, 1), unpack.table, contact(unpack.row, 0), frames, "rack readout packet");
        lay_cable(canvas, {unpack.table, contact(unpack.row, 1), view, row_contact(row, 13)}, frames);
        if (!nodus_headless_set_port_empty(canvas, view, row_contact(row, 13), nodus::kPortEmptySkip))
            throw std::runtime_error("Cannot clock the rack readout");
    }
    if (house.has("map_photo_state")) {
        const auto state=head_stream(peer,canvas,"Device equipment pose",device_port(house,head_photo_pose_port),
                                    sizeof(PhotoVisualState),false,true);
        lay_cable(canvas,{state.table,contact(state.row,1),view,row_contact(row,16)},fifo(sizeof(PhotoVisualState),16));
        if (!nodus_headless_set_port_empty(canvas,view,row_contact(row,16),nodus::kPortEmptySkip))
            throw std::runtime_error("Cannot clock the equipment pose state");
    }
    if(!nodus_headless_set_port_empty(canvas,view,row_contact(row,12),nodus::kPortEmptySkip)||
       !nodus_headless_set_port_empty(canvas,shelf,row_contact(reader,0),nodus::kPortEmptyAny)||
       !nodus_headless_set_module_empty_input(canvas,shelf,1)||!nodus_headless_set_module_exec_mode(canvas,shelf,3))
        throw std::runtime_error("Cannot clock the work view");
}

}  // namespace

void wire_native_head_hand(HouseBuild& h, const std::string& control_board) {
    if (!h.has("map_native_head_peer") || !h.has("map_wired_head")) return;
    auto dishes=h.lines_of("map_av_dish"), masts=h.lines_of("map_antenna_driver");
    const bool wired = h.has("map_wired_head");
    if (!wired && dishes.empty() && masts.empty()) throw std::runtime_error("Native device peer needs an A/V antenna");
    const auto receiver = wired ? wired_head_input(h) + "/wired input" :
        word(dishes.empty()?masts.front():dishes.front(),"A/V antenna") + "/receiver";
    const bool through_desk = !control_board.empty();
    auto leads=h.lines_of("map_wired_hand_lead");
    if (!leads.empty()) {
        if (!through_desk || leads.size()!=2)
            throw std::runtime_error("Native hand ribbons require the fitted Automator and two leads");
        const auto game=owner_of(wired_head_input(h))+"/";
        const auto automator=owner_of(control_board)+"/";
        std::set<std::string> directions;
        for (auto& line : leads) {
            const auto direction=word(line,"native hand lead");
            const auto from=word(line,"native hand originating connector");
            const auto to=word(line,"native hand receiving connector");
            if (!directions.insert(direction).second ||
                !((direction=="device" && from.starts_with(game) && to.starts_with(automator)) ||
                  (direction=="admitted" && from.starts_with(automator) && to.starts_with(game))))
                throw std::runtime_error("Native hand ribbon does not connect the fitted Game I/O and Automator");
        }
    }
    const std::string desk = "@" + control_board + ".control_desk:";
    std::string input="@Native head input.tcp_byte_stream:receive";
    const auto input_wire=cable_text(sizeof(NodusShellInputV2),16);
    if (through_desk) {
        h.cable(input+" > "+desk+"device input",input_wire+" empty skip");
        input=desk+"player input";
        h.cable("@Native head photo controls.tcp_byte_stream:receive > "+desk+"photo controls",
                cable_text(sizeof(studio::machines::PhotoControlUse),8)+" empty skip");
    }
    h.cable(input+" > @"+receiver+".sdl_input:shell input v2",input_wire+" empty wait");
    auto readers=h.lines_of("map_joystick_reader");
    if (readers.empty()) return;
    word(readers.front(),"Joystick Reader board");
    const auto io=word(readers.front(),"Game I/O board");
    std::string wheel="@Native head wheel.tcp_byte_stream:receive";
    const auto wheel_wire=cable_text(sizeof(double),8)+" empty skip";
    if (through_desk) {
        h.cable(wheel+" > "+desk+"device wheel",wheel_wire);
        wheel=desk+"player wheel";
    }
    h.cable(wheel+" > @"+io+".game_controller:wheel",wheel_wire);
}

// Every board whose fields the rack's photograph follows, once those boards stand.
void cable_equipment_poses(HouseBuild& h) {
    std::set<std::string> machines;
    for (auto& line : h.lines_of("map_photo_state")) machines.insert(word(line,"equipment pose machine"));
    for (const auto& machine : machines)
        h.cable("@"+machine+".board_controls:equipment pose > @Native equipment pose.tcp_byte_stream:send",
                cable_text(sizeof(studio::machines::PhotoVisualState),16));
}

void build_play_boundary(HouseBuild& h) {
    lay_player_controls(h);
    auto racks = h.lines_of("map_blank_service_rack");
    std::string server;
    if (!racks.empty()) racks.front() >> std::quoted(server);
    lay_head_transport(h, server.empty() ? h.top : h.place_parent(server));
}

static std::string blank_server_name(HouseBuild& h) {
    auto racks = h.lines_of("map_blank_service_rack");
    if (racks.empty()) return {};
    std::string server_name;
    if (racks.size() != 1 || !(racks.front() >> std::quoted(server_name)) || server_name.empty())
        throw std::runtime_error("The graph board needs its rack server");
    return server_name;
}

void build_blank_server_ring(HouseBuild& h) {
    const auto server_name = blank_server_name(h);
    if (server_name.empty()) return;
    std::string ups_name;
    for (auto& line : h.lines_of("map_blank_power")) {
        std::string floor, ups, descriptor, manifest;
        double rated{};
        if (line >> std::quoted(floor) >> std::quoted(ups) >> std::quoted(descriptor) >> rated) {
            if (descriptor.ends_with(".txt") || (line >> std::quoted(manifest))) ups_name = ups;
        }
    }
    const auto unpack = h.tool_id("stack_unpack"), pack = h.tool_id("stack_pack");
    const auto holder = h.tool_id("canvas_row");
    if (unpack.empty() || pack.empty() || holder.empty() || h.tool_id("ring_controller").empty())
        throw std::runtime_error("Cannot build the minimum rack IBM ring rows");
    auto* region = h.place_parent(server_name);
    if (!nodus_headless_set_scheduler_mode(h.top, 1) || !nodus_headless_set_scheduler_mode(region, 1))
        throw std::runtime_error("Cannot schedule the IBM ring");
    const int stations = ups_name.empty() ? 1 : 2;
    const int rack = nodus_headless_add_rack(region, "minimum-rack-ring", stations, unpack.c_str(), holder.c_str(), pack.c_str());
    if (rack < 0 || !nodus_headless_set_module_identity(region, rack, server_name.c_str()))
        throw std::runtime_error("Cannot lay the IBM ring and its server station");
    constexpr int station_row = 2, ups_row = 3;
    const int controller_row = station_row + stations;
    static constexpr char empty[] = "CANVAS V4\n1280 720 48\nOFFSET 0 0\n";
    MemoryOutputArchive station;
    const std::uint32_t canvas_header[]{0x3152434E, 1};
    const std::uint64_t bytes = sizeof(empty) - 1;
    station.write(canvas_header, sizeof(canvas_header));
    station.write(&bytes, sizeof(bytes));
    station.write(empty, bytes);
    const std::uint64_t address = nodus_headless_row_address(region, rack, station_row);
    MemoryOutputArchive controller;
    const std::uint32_t controller_header[]{0x31544352, 2};
    controller.write(controller_header, sizeof(controller_header));
    controller.write(&rack, sizeof(rack));
    controller.write(&address, sizeof(address));
    if (!address || !nodus_headless_set_row_state(region, rack, station_row, station.bytes.data(), station.bytes.size()) ||
        !nodus_headless_set_row_state(region, rack, controller_row, controller.bytes.data(), controller.bytes.size()) ||
        !nodus_headless_row_canvas(region, rack, station_row) ||
        !nodus_headless_set_module_empty_input(region, rack, 1) ||
        !nodus_headless_set_port_empty(region, rack, contact(controller_row, 1), nodus::kPortEmptySkip))
        throw std::runtime_error("Cannot start the IBM ring controller");
    lay_cable(region, {rack, 1, rack, 0}, tensors(8));
    if (ups_name.empty()) return;
    if (!nodus_headless_set_row_state(region, rack, ups_row, station.bytes.data(), station.bytes.size()))
        throw std::runtime_error("Cannot seat the UPS on the rack's IBM bus");
    auto* device = nodus_headless_row_canvas(region, rack, ups_row);
    if (!device) throw std::runtime_error("Cannot open the UPS IBM station");
    const int table = h.table(device, ups_name + "/Stack card");
    const auto card = h.tool_id("ring_card");
    const GP_CanvasModuleRowDesc rows[] = {{0, 0, 1, 0, nullptr}, {1, 0, 0, 1, unpack.c_str()},
        {1, 0, 0, 1, card.c_str()}, {1, 0, 0, 1, pack.c_str()}, {2, 0, 1, 0, nullptr}};
    if (card.empty() || !nodus_headless_set_module_rows(device, table, rows, std::size(rows)))
        throw std::runtime_error("Cannot lay the UPS IBM circuit");
    port_in(device, "ring_in", table, 0, tensors(8));
    port_out(device, "ring_out", table, 1, tensors(8));
}

// The Map Server's ring controller asks the map's own canvas, which knows every cabinet and room, in place of the rack's:
// the graph a head looks at is the whole map's. One table on the top canvas carries the requests, one the answers.
static void ask_the_map(HouseBuild& h, const std::string& server_name) {
    NodusHeadlessGraph* region = nullptr;
    const int rack = nodus_headless_find_place(h.top, ("@" + server_name).c_str(), &region);
    if (rack < 0 || !region) throw std::runtime_error("The map's graph requests need the rack's ring");
    const int controller = nodus_headless_get_module_row_count(region, rack) - 3;
    for (int e = nodus_headless_get_edge_count(region) - 1; e >= 0; --e) {
        GP_CanvasEdgeDesc d{};
        int type = 0;
        if (!nodus_headless_get_edge(region, e, &d, &type)) continue;
        const bool ask = d.a_module == rack && d.a_contact_idx == contact(controller, 0);
        const bool answer = d.b_module == rack && d.b_contact_idx == contact(controller, 1);
        if ((ask || answer) && !nodus_headless_remove_edge(region, e))
            throw std::runtime_error("Cannot take the ring controller off the rack's canvas");
    }
    const std::string asks = "Map graph request", answers = "Map graph answer";
    const std::string frames = "bytes 8 slots 8 type abstract-tensor dtype 16 empty skip";
    for (const auto& name : {asks, answers}) h.split_table(h.top, name, sizeof(std::uint64_t), true, false);
    h.cable("@" + server_name + ".ring_controller:hooks > @" + asks + ".port_split:0", frames);
    h.cable("@" + answers + ".port_split:1 > @" + server_name + ".ring_controller:results", frames);
    const int port = nodus_headless_declare_canvas_port(h.top, head_policy.hook, GP_CANVAS_PORT_HOOK, 0);
    const int root = nodus_headless_canvas_root_module(h.top);
    const int ask = nodus_headless_find_place(h.top, ("@" + asks).c_str(), nullptr);
    const int answer = nodus_headless_find_place(h.top, ("@" + answers).c_str(), nullptr);
    if (port < 0 || root < 0 || ask < 0 || answer < 0) throw std::runtime_error("The map has no hook for its graph");
    lay_cable(h.top, {ask, contact(0, 1), root, port}, tensors(8));
    lay_cable(h.top, {root, port, answer, contact(0, 0)}, tensors(8));
    if (!nodus_headless_set_port_empty(h.top, answer, contact(0, 0), nodus::kPortEmptySkip))
        throw std::runtime_error("Cannot clock the map's graph answers");
}

void build_blank_graph_board(HouseBuild& h) {
    const auto server_name = blank_server_name(h);
    if (server_name.empty()) return;
    ask_the_map(h, server_name);
    auto* region = h.place_parent(server_name);
    int holder = -1, holder_row = -1;
    auto* server = h.machine(region, server_name, &holder, &holder_row);
    auto link = head_policy;
    link.port = device_port(h, link.port);
    const int table = h.table(server, server_name + "/Graph board");
    h.table_class(server, table, classed("GraphBoard"));
    h.power_board(server, table, always_on(), {});
    const int stream = h.row(server, table, "tcp_byte_stream", saved(policy_stream_config(link)));
    if (!nodus_headless_set_port_empty(server, table, contact(stream, 0), nodus::kPortEmptySkip) ||
        !nodus_headless_set_module_empty_input(server, table, 1))
        throw std::runtime_error("Cannot clock the graph board");
    const int stack = h.table(server, server_name + "/Stack card");
    const auto unpack = h.tool_id("stack_unpack"), card = h.tool_id("ring_card"), pack = h.tool_id("stack_pack");
    const GP_CanvasModuleRowDesc rows[] = {{0, 0, 1, 0, nullptr}, {1, 0, 0, 1, unpack.c_str()},
        {1, 0, 0, 1, card.c_str()}, {1, 0, 0, 1, pack.c_str()}, {2, 0, 1, 0, nullptr}};
    const int controller_row = nodus_headless_get_module_row_count(region, holder) - 3;
    const std::uint64_t controller = nodus_headless_row_address(region, holder, controller_row);
    const std::uint32_t header[]{0x31444352, 2};
    MemoryOutputArchive card_state;
    card_state.write(header, sizeof(header));
    card_state.write(&controller, sizeof(controller));
    if (card.empty() || !controller || !nodus_headless_set_module_rows(server, stack, rows, std::size(rows)) ||
        !nodus_headless_set_row_state(server, stack, 2, card_state.bytes.data(), card_state.bytes.size()) ||
        !nodus_headless_set_module_empty_input(server, stack, 1) ||
        !nodus_headless_set_port_empty(server, stack, 0, nodus::kPortEmptySkip) ||
        !nodus_headless_set_port_empty(server, stack, contact(2, 0), nodus::kPortEmptySkip))
        throw std::runtime_error("Cannot seat the graph board's IBM stack card");
    const auto frames = tensors(8);
    port_in(server, "ring_in", stack, 0, frames);
    port_out(server, "ring_out", stack, 1, frames);
    edge(server, table, contact(stream, 1), stack, contact(2, 0), frames, "Graph request to IBM stack card");
    edge(server, stack, contact(2, 1), table, contact(stream, 0), frames, "Graph reply from IBM stack card");
    nodus_headless_row_canvas(region, holder, holder_row);
}

static void lay_floor_ups(HouseBuild& h, const std::string& floor, const std::string& ups, const std::string& descriptor,
                          const std::string& manifest, double rated_w) {
    const bool compiled = descriptor.ends_with(".txt");
    const bool installed_cards = compiled || !manifest.empty();

    const auto clock = [](NodusHeadlessGraph* canvas, int table, const std::string& name) {
        if (!nodus_headless_set_module_empty_input(canvas, table, 1))
            throw std::runtime_error("Cannot clock " + name);
    };
    auto* cabinet = h.machine(h.top, ups);
    auto* floor_region = h.place_parent(floor);
    const int inlet = h.table(floor_region, floor);
    h.row(floor_region, inlet, "power_switch", switch_settings(true, 120.));
    clock(floor_region, inlet, floor);
    h.split(floor, "power_switch", {"load"}, sizeof(double), false, true);      // more than the cabinet may hang on the outlet

    const std::string board = ups + (installed_cards ? "/Simulation board" : "/Power board");
    const std::string output = ups + "/Output switch";
    const int power = h.table(cabinet, board);
    h.table_class(cabinet, power, "nodus.table-class.v1\nclass BlankRackUPS\n"
        "field line_v float64 1\nfield rack_v float64 1\nfield period_s float64 1\n"
        "field rated_load_w float64 1\nfield output_v float64 1\n"
        + std::string(compiled ? "field firmware_started int64 1\nfield firmware_state float64 128\n"
                              : "field state uint8 8192\n")
        + std::string(manifest.empty() ? "" : "field chip_manifest uint8 4096\n"));
    FieldInitSettings rating;
    rating.set_one("rated_load_w", rated_w);
    if (!manifest.empty()) {
        const auto path = utf8(h.packaged(manifest));
        if (path.size() >= 4096 || !fs::is_regular_file(h.packaged(manifest)))
            throw std::runtime_error("Cannot locate the UPS simulation board's native chip manifest");
        rating.set_bytes("chip_manifest", path, 0, true);
    }
    h.row(cabinet, power, "field_init", saved(rating));
    h.row(cabinet, power, "ups_power_ports");
    if (compiled) {
        const auto path = h.packaged(descriptor);
        if (!fs::is_regular_file(path)) throw std::runtime_error("Missing compiled UPS simulation card");
        MemoryOutputArchive settings;
        const std::uint32_t header[]{0x43535055, 1}; // UPSC
        settings.write(header, sizeof(header));
        const auto text = utf8(path);
        const std::uint64_t length = text.size();
        settings.write(&length, sizeof(length));
        settings.write(text.data(), text.size());
        h.row(cabinet, power, "board_controls");               // its front buttons (build_objects.cpp, "ups")
        h.row(cabinet, power, "ups_simulation", settings.bytes);
    } else {
        chip_row(cabinet, power, python_chip(h, descriptor));
    }
    clock(cabinet, power, board);
    const int switch_table = h.table(cabinet, output);
    h.row(cabinet, switch_table, "power_switch", switch_settings(true));
    clock(cabinet, switch_table, output);

    const std::string volts = "bytes 8 slots 2 keep 2 empty skip";
    auto line = "@" + floor + ".power_switch:load";
    if (installed_cards) {
        const auto utility = ups + "/Utility rocker";
        const int rocker = h.table(cabinet, utility);
        h.row(cabinet, rocker, "power_switch", switch_settings(rear_rocker(h, ups).value_or(true)));
        clock(cabinet, rocker, utility);
        h.cable(line + " > @" + utility + ".power_switch:line", volts);
        line = "@" + utility + ".power_switch:load";

        const auto name = ups + "/Power board";
        const int control = h.table(cabinet, name);
        h.table_class(cabinet, control, classed("UpsPowerBoard", "field crystal_hz float64 1\n"));
        FieldInitSettings bios;
        bios.set_one("crystal_hz", 16'000'000.);
        h.power_board(cabinet, control, on_mains(), {{"field_init", saved(bios)}});
        clock(cabinet, control, name);
        h.split(board, "ups_power_ports", {"output"}, sizeof(double), false, true);
        h.cable("@" + board + ".ups_power_ports:output > @" + name + ".power_latch:supply", volts);
    }
    h.cable(line + " > @" + board + ".ups_power_ports:line", volts);
    h.cable("@" + board + ".ups_power_ports:output > @" + output + ".power_switch:line", volts);
    h.split(output, "power_switch", {"load"}, sizeof(double), false, true);
    const auto backed = "@" + output + ".power_switch:load";
    h.cable(backed + " > @" + board + ".ups_power_ports:load sense", volts);
}

void build_blank_power(HouseBuild& h) {
    auto declarations = h.lines_of("map_blank_power");
    if (declarations.empty()) return;
    std::string floor, ups, descriptor, manifest;
    double rated_w{};
    if (declarations.size() != 1 ||
        !(declarations.front() >> std::quoted(floor) >> std::quoted(ups) >> std::quoted(descriptor) >> rated_w) ||
        floor.empty() || ups.empty() || !(rated_w > 0.))
        throw std::runtime_error("The rack requires one floor outlet and its UPS");
    declarations.front() >> std::quoted(manifest);
    lay_floor_ups(h, floor, ups, descriptor, manifest, rated_w);
    if (auto factories = h.lines_of("map_bench_factory_power"); !factories.empty()) {
        std::string outlet, supply, winder;
        double watts{};
        if (factories.size() != 1 || !(factories.front() >> std::quoted(outlet) >> std::quoted(supply) >> std::quoted(winder) >> watts) ||
            outlet.empty() || supply.empty() || winder.empty() || !(watts > 0.) || outlet == floor || supply == ups)
            throw std::runtime_error("The Fabricator requires its own floor outlet and UPS");
        lay_floor_ups(h, outlet, supply, descriptor, manifest, watts);
        h.cable("@" + supply + "/Output switch.power_switch:load > @" + winder + "/Cable relaxer.power_switch:line",
                "bytes 8 slots 2 keep 2 empty skip");
        h.cable("@" + winder + "/Cable relaxer.power_switch:load > @" + winder + "/Cable relaxer.power_latch:supply",
                "bytes 8 slots 2 keep 2 empty skip");
    }
}

void distribute_volts(HouseBuild& h, NodusHeadlessGraph* canvas, const std::string& strip, const std::string& source,
                      const std::vector<std::pair<std::string, std::string>>& loads, std::size_t first, std::size_t last) {
    if (first == last) return;
    if (last - first == 1) {
        h.cable(source + " > " + loads[first].first, loads[first].second);
        return;
    }
    const auto name = strip + std::to_string(first) + "-" + std::to_string(last);
    h.split_table(canvas, name, sizeof(double), false, true);
    const auto pin = "@" + name + ".port_split:";
    h.cable(source + " > " + pin + "0", "bytes 8 slots 2 keep 2 empty skip");
    const std::size_t size = (last - first + 7) / 8;
    for (std::size_t next = first, n = 1; next < last; next += size, ++n)
        distribute_volts(h, canvas, strip, pin + std::to_string(n), loads, next, std::min(last, next + size));
}

void wire_blank_power(HouseBuild& h) {
    auto declarations = h.lines_of("map_blank_power");
    if (declarations.empty()) return;
    std::string floor, ups;
    if (!(declarations.front() >> std::quoted(floor) >> std::quoted(ups)))
        throw std::runtime_error("Cannot locate the Blank UPS distribution");
    auto* cabinet = h.machine(h.top, ups);
    const std::string backed = "@" + ups + "/Output switch.power_switch:load";
    const std::string volts = "bytes 8 slots 2 keep 2 empty skip";
    std::string factory_ups, wire_factory;
    if (auto factories = h.lines_of("map_bench_factory_power"); !factories.empty()) {
        std::string outlet;
        factories.front() >> std::quoted(outlet) >> std::quoted(factory_ups) >> std::quoted(wire_factory);
    }
    struct Load { std::string identity, row; bool wakes; };
    std::vector<Load> loads;
    const auto collect = [&](auto&& scan, NodusHeadlessGraph* canvas) -> void {
        for (int table = 0; table < nodus_headless_get_module_count(canvas); ++table) {
            int latch = -1, rocker = -1, input = -1;
            const int rows = nodus_headless_get_module_row_count(canvas, table);
            for (int row = 0; row < rows; ++row) {
                if (auto* child = nodus_headless_row_canvas(canvas, table, row)) scan(scan, child);
                GP_CanvasModuleRowInfo info{};
                char tool[512]{};
                if (!nodus_headless_get_module_row(canvas, table, row, &info, tool, sizeof(tool))) continue;
                if (info.kind == 0 && input < 0) input = row;
                if (same_tool("power_latch", tool)) latch = row;
                if (same_tool("power_switch", tool)) rocker = row;
            }
            if (latch < 0) continue;
            const auto identity = h.identity(canvas, table);
            if ((!factory_ups.empty() && identity.starts_with(factory_ups + "/")) ||
                (!wire_factory.empty() && identity.starts_with(wire_factory + "/"))) continue;
            std::uint8_t current[64]{};
            std::size_t count{};
            std::uint32_t mode{};
            if (!nodus_headless_get_row_state(canvas, table, latch, current, sizeof(current), &count) || count < 12)
                throw std::runtime_error("Cannot read a Blank machine's power latch");
            std::memcpy(&mode, current + 8, sizeof(mode));
            std::int32_t exec_mode{};
            if (!nodus_headless_get_module_exec_mode(canvas, table, &exec_mode))
                throw std::runtime_error("Cannot read a Blank machine's execution mode");
            // Sample-clocked inputs already wake a Free board. Power comes
            // only on a change, so it cannot be the only "any" port there.
            bool sample_clocked = false;
            if (exec_mode == 3 && input > latch) {
                const auto count = nodus_headless_list_port_empty(canvas, table, nullptr, nullptr, 0);
                if (count > 0) {
                    std::vector<int> contacts(count), settings(count);
                    const auto listed = nodus_headless_list_port_empty(canvas, table, contacts.data(), settings.data(), count);
                    for (int i = 0; i < listed; ++i)
                        sample_clocked |= contacts[i] < GP_CANVAS_ROW_PORT_CONTACT_BASE && settings[i] == nodus::kPortEmptyWait;
                }
            }
            const bool wakes = exec_mode == 3 && input > latch && !sample_clocked;
            if (mode == 3) {
                // The latch counts its good readings in turns. A Free board that power cannot wake turns only when work
                // comes, and drops what came while it was off: the one asking then waits for ever, and no second turn
                // comes. Such a board closes on its first good reading.
                const auto state = exec_mode == 3 && !wakes ? latch_settings(0, 85., 60., 1) : on_mains();
                if (!nodus_headless_set_row_state(canvas, table, latch, state.data(), state.size()))
                    throw std::runtime_error("Cannot connect a Blank latch to its rack supply");
            }
            if (identity == ups + "/Power board") continue;
            if (h.strip_fed.contains(identity)) continue;      // its own rack's strip feeds it
            loads.push_back({identity, rocker < 0 ? "power_latch:supply" : "power_switch:line", wakes});
            // A chip machine's own switch already feeds its latch.
            bool fed = false;
            for (int e = 0; e < nodus_headless_get_edge_count(canvas); ++e) {
                GP_CanvasEdgeDesc edge{};
                int32_t type = 0;
                fed |= nodus_headless_get_edge(canvas, e, &edge, &type) && edge.a_module == table && edge.b_module == table &&
                       edge.b_contact_idx == GP_CANVAS_ROW_PORT_CONTACT_BASE + latch * GP_CANVAS_ROW_PORT_STRIDE;
            }
            if (rocker >= 0 && !fed)
                h.cable("@" + identity + ".power_switch:load > @" + identity + ".power_latch:supply", volts);
        }
    };
    collect(collect, h.top);

    std::vector<std::pair<std::string, std::string>> plugs;
    for (const auto& load : loads)
        plugs.emplace_back("@" + load.identity + "." + load.row, load.wakes ? "bytes 8 slots 2 keep 2 empty any" : volts);
    distribute_volts(h, cabinet, ups + "/PDU/", backed, plugs, 0, plugs.size());
}

// The window belongs to no service: every one has the same streams, each at its own place after the service's first port. When the service
// it is joined to names another one's first port, all of them dial there, this one with them.
void join_services(HouseBuild& house,HouseBuild& peer,NodusHeadlessGraph* canvas) {
    const auto service=head_stream(peer,canvas,"Device service",device_port(house,head_service_port),sizeof(std::int32_t),false,true);
    const auto four=fifo(sizeof(std::int32_t),4);
    std::vector<FoundRow> streams;
    find_tool_rows(canvas,peer.tool_id("tcp_byte_stream"),streams);
    int from=service.table,out=contact(service.row,1);
    std::size_t next=0;
    for(int k=0;next<streams.size();++k) {
        const std::string name="Device service split "+std::to_string(k);
        peer.split_table(canvas,name,sizeof(std::int32_t),false,false);
        const int split=nodus_headless_find_place(canvas,("@"+name).c_str(),nullptr);
        edge(canvas,from,out,split,contact(0,0),four,"service");
        const std::size_t left=streams.size()-next,room=HouseBuild::split_outputs-(left>HouseBuild::split_outputs?1:0);
        for(std::size_t p=0;p<std::min<std::size_t>(left,room);++p,++next)
            edge(canvas,split,contact(0,int(p)+1),streams[next].table,contact(streams[next].row,3),four,"service");
        from=split;out=contact(0,HouseBuild::split_outputs);
    }
}

void build_device_peer(HouseBuild& house,const std::filesystem::path& file) {
    HouseBuild peer;
    peer.library=house.library;peer.package=house.package;peer.home=file.parent_path();
    // Its streams follow a service order from the same first port as the house's own (head_stream).
    for(const auto [record,end]=house.lines.equal_range("map_native_head_peer");const auto& line:std::ranges::subrange(record,end))peer.lines.insert(line);
    peer.top=peer.house=nodus_headless_create();
    if(!peer.top)throw std::runtime_error("Cannot create the device peer canvas");
    try {
        auto* canvas=peer.top;
        const auto input=head_stream(peer,canvas,"Device input",device_port(house,head_input_port),sizeof(NodusShellInputV2),true,true);
        port_in(canvas,nodus_shell_input_v2,input.table,contact(input.row,0),fifo(sizeof(NodusShellInputV2),2));
        const auto info=head_stream(peer,canvas,"Device display info",device_port(house,head_display_info_port),sizeof(NodusShellDisplayInfo),true,true);
        port_in(canvas,nodus_shell_display_info,info.table,contact(info.row,0),fifo(sizeof(NodusShellDisplayInfo),2));
        const auto wheel=head_stream(peer,canvas,"Device wheel",device_port(house,head_wheel_port),sizeof(double),true,true);
        port_in(canvas,nodus_shell_wheel,wheel.table,contact(wheel.row,0),fifo(sizeof(double),8));
        const auto pointer=head_stream(peer,canvas,"Device pointer",device_port(house,head_pointer_port),sizeof(NodusShellPointer),false,true);
        port_out(canvas,nodus_shell_pointer,pointer.table,contact(pointer.row,1),fifo(sizeof(NodusShellPointer),2));
        const NodusHeadlessFifoConfig tensors{8,2,0,nodus_headless_abstract_tensor_type_id(),2,16,0};
        const auto pictures=head_stream(peer,canvas,"Device display",device_port(house,head_display_port),-1,false,true);
        const auto decode=head_codec(peer,canvas,"Device display packet",true,true);
        edge(canvas,pictures.table,contact(pictures.row,1),decode.table,contact(decode.row,0),tensors,"display packet");
        port_out(canvas,nodus_shell_display,decode.table,contact(decode.row,1),tensors);
        NodusHeadlessGraph* audio_canvas=nullptr;
        if(nodus_headless_find_place(house.top,"@Game audio out board",&audio_canvas)>=0) {
            const auto sounds=head_stream(peer,canvas,"Device audio",device_port(house,head_audio_port),-1,false,true);
            const auto unpack=head_codec(peer,canvas,"Device audio packet",true,false);
            edge(canvas,sounds.table,contact(sounds.row,1),unpack.table,contact(unpack.row,0),tensors,"audio packet");
            port_out(canvas,nodus_shell_audio,unpack.table,contact(unpack.row,1),tensors);
        }
        lay_shell_link(canvas);
        lay_hotbar(house,peer,canvas);
        lay_work_view(house,peer,canvas);
        lay_carried_view(house,peer,canvas);
        lay_go_to_view(house,peer,canvas);
        // The house answers the graph view from its data dish, a blank map from its Map Server's graph board.
        if(house.has("map_data_dish")||house.has("map_blank_service_rack"))
            if(const auto view=peer.tool_id("graph_view");!view.empty()) {
                auto link=head_policy;
                link.port=device_port(house,link.port);
                link.service=device_port(house,head_input_port);
                lay_graph_view(canvas,view.c_str(),peer.tool_id("tcp_byte_stream").c_str(),link);
            }
        lay_terminal_view(house,peer,canvas);
        join_services(house,peer,canvas);
        if(!nodus_headless_save_file(canvas,file.string().c_str()))throw std::runtime_error("Cannot save the device peer canvas");
        nodus_headless_destroy(peer.top);
    } catch(...) {
        nodus_headless_destroy(peer.top);
        throw;
    }
}

void restore_raster_job_rows(HouseBuild& h);

// A Blank Union level that records where everything in it stands: its renderer's geometry goes to the log beside the canvas, for
// photographs of a moment of it (house_archive_exposure.recorded_moment). map_record_geometry "BOARD"
void build_geometry_record(HouseBuild& h) {
    using namespace studio::machines;
    for (auto& line : h.lines_of("map_record_geometry")) {
        const auto board = word(line, "recorder board");
        const auto machine = machine_of(h, h.house, owner_of(board));
        const int table = h.table(machine.canvas, board);
        h.table_class(machine.canvas, table, classed("DataDish"));
        h.power_board(machine.canvas, table, always_on(), {});
        h.row(machine.canvas, table, "data_dish", saved(GeometryArchiveSettings{
            (h.home/"geometry-log").generic_string(), geometry_archive_segment_mib, geometry_archive_retain_mib, true}));
        h.cable("@"+h.raster_board()+".phong_raster:geometry feed > @"+board+".data_dish:geometry in",
                "bytes 8 slots 4 type abstract-tensor dtype 16 empty skip");
        if (!nodus_headless_set_module_empty_input(machine.canvas, table, 1)) throw std::runtime_error("Cannot clock "+board);
    }
}

void build_offices(HouseBuild& h) {
    restore_raster_job_rows(h);
    lay_rest(h);
    lay_blueprint(h);
    lay_programmer(h);
    lay_panel_order(h);
    lay_sheet_motion(h);
    lay_wifi(h, read_wifi(h, "map_printer_wifi", "map_printer_wifi_board", {}), "Fabricator switch printer peer");
    lay_wifi(h, read_wifi(h, "map_paper_wifi", "map_paper_wifi_board", "map_paper_laser"), "Fabricator switch office printer peer");
    lay_hal(h);
    wire_avatar_mains(h);
    lay_freight(h);
    lay_game_events(h);
    lay_player_controls(h);
    lay_data_dish(h);
}

}  // namespace house_build
