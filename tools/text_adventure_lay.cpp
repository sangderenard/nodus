#include "native_console.h"
#include "exec_row_registry.h"
#include "tool_registry.h"
#include <house/walk_collide.h>
#include <house/pather.h>
#include <house/inventory.h>
#include <port_split.h>
#include "frame_tensor_packet_tool.h"
#include "text_adventure_player.h"
#include "nodus_headless_abi.h"
#include "nodus_shell_contract.h"
#include "canvas_row_tool.h"
#include "port_empty.h"
#include "tcp_byte_stream_tool.h"
#include "text_adventure.h"
#include "true_blank.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <memory>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace nodus::oop;

int add_table(NodusHeadlessGraph* canvas, const char* label, int x) {
    GP_CanvasModuleDesc desc{};
    desc.x = x;
    desc.y = 80;
    desc.w = 250;
    desc.h = 100;
    std::snprintf(desc.label, sizeof(desc.label), "%s", label);
    const int table = nodus_headless_add_module(canvas, &desc);
    if (table < 0 || !nodus_headless_claim_module_identity(canvas, table, label, nullptr, 0) ||
        !nodus_headless_set_module_stack_contract(canvas, table, 1))
        throw std::runtime_error("Cannot add text adventure table");
    return table;
}

NodusHeadlessGraph* add_machine(NodusHeadlessGraph* parent, const char* label = "Text adventure",
                              int x = 80) {
    const int table = add_table(parent, label, x);
    const int row = nodus_headless_bind_plugin_tool(parent, table, nodus::canvas_row::kCanvasRowToolId);
    constexpr std::string_view empty_canvas = "CANVAS V4\n1280 720 48\nOFFSET 0 0\n";
    MemoryOutputArchive state;
    const std::uint32_t header[] = {0x3152434E, 1}; // Canvas row's NCR1 v1 record.
    const std::uint64_t bytes = empty_canvas.size();
    if (row < 0 || !state.write(header, sizeof(header)) || !state.write(&bytes, sizeof(bytes)) ||
        !state.write(empty_canvas.data(), empty_canvas.size()) ||
        !nodus_headless_set_row_state(parent, table, row, state.bytes.data(), state.bytes.size()) ||
        !nodus_headless_set_module_empty_input(parent, table, 1))
        throw std::runtime_error("Cannot create the text adventure machine");
    auto* machine = nodus_headless_row_canvas(parent, table, row);
    if (!machine) throw std::runtime_error("The text adventure machine has no canvas");
    return machine;
}

int localhost_port(std::string_view text) {
    int port{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), port);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || port < 1024 || port > 65535)
        throw std::runtime_error("Specify a localhost port from 1024 to 65535");
    return port;
}

int bind(NodusHeadlessGraph* canvas, int table, const char* library) {
    char id[512]{};
    if (!nodus_headless_load_row_library(library, id, sizeof(id)))
        throw std::runtime_error(std::string("Cannot load ") + library);
    const int row = nodus_headless_bind_plugin_tool(canvas, table, id);
    if (row < 0) throw std::runtime_error(std::string("Cannot bind ") + id);
    return row;
}

int contact(int row, int port) {
    return GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE + port;
}

void wire(NodusHeadlessGraph* canvas, GP_CanvasEdgeDesc ends, int bytes) {
    const auto edge = nodus_headless_add_edge(canvas, &ends, 0);
    const NodusHeadlessFifoConfig fifo{bytes, 4, 0, -1, 2, 0, 0};
    if (edge < 0 || !nodus_headless_configure_edge_fifo(canvas, edge, &fifo))
        throw std::runtime_error("Cannot wire text adventure");
}

int stream_board(NodusHeadlessGraph* canvas, const char* name, int x, const char* library,
                 int port, int send, int receive, bool dial, int& row, int slots = 8) {
    const int board = add_table(canvas, name, x);
    row = bind(canvas, board, library);
    nodus::net::TcpByteStreamConfig stream;
    stream.id = "tcp_byte_stream";
    stream.port = static_cast<std::uint16_t>(port);
    stream.send_bytes = send;
    stream.receive_bytes = receive;
    stream.maximum_frame_bytes = send < 0 || receive < 0 ? 64u * 1024u * 1024u : std::max(send, receive);
    stream.pending_frames = slots;
    stream.reconnectable = true;
    stream.dial = dial;
    MemoryOutputArchive settings;
    if (!stream.serialize(settings) ||
        !nodus_headless_set_row_state(canvas, board, row, settings.bytes.data(), settings.bytes.size()) ||
        !nodus_headless_set_module_empty_input(canvas, board, 1) ||
        !nodus_headless_set_port_empty(canvas, board, contact(row, 0), nodus::kPortEmptySkip))
        throw std::runtime_error(std::string("Cannot configure ") + name);
    return board;
}

void wire_narration(NodusHeadlessGraph* canvas, int table, int row, const char* tcp, int port) {
    if (!port) return;
    int eth_row{};
    const int eth = stream_board(canvas, "Text adventure/eth0", 640, tcp, port,
                                 sizeof(TextAdventureNarration), sizeof(TextAdventureReply), true, eth_row);
    wire(canvas, {table, contact(row, 2), eth, contact(eth_row, 0)}, sizeof(TextAdventureNarration));
    wire(canvas, {eth, contact(eth_row, 1), table, contact(row, 3)}, sizeof(TextAdventureReply));
    wire(canvas, {eth, contact(eth_row, 2), table, contact(row, 8)}, sizeof(std::int32_t));
    for (const int pin : {3, 8})
        if (!nodus_headless_set_port_empty(canvas, table, contact(row, pin), nodus::kPortEmptySkip))
            throw std::runtime_error("Cannot configure the narrator eth0 input");
}

void lay_text_head(const char* output, const char* port_name, const char* view_library, const char* tcp) {
    const auto port = localhost_port(port_name);
    if (std::filesystem::exists(output) || std::filesystem::exists(std::string(output) + ".modules"))
        throw std::runtime_error("Output canvas or sidecar already exists");
    const std::unique_ptr<NodusHeadlessGraph, decltype(&nodus_headless_destroy)>
        graph(nodus_headless_create(), nodus_headless_destroy);
    if (!graph) throw std::runtime_error("Cannot create the text head");
    const auto canvas = graph.get();
    const int view = add_table(canvas, "Go To controls", 80);
    const int row = bind(canvas, view, view_library);
    int stream_row{};
    const int stream = stream_board(canvas, "Ordering terminal connection", 380, tcp, port,
                                    sizeof(TextAdventureOrder), sizeof(TextAdventureReply), true, stream_row);
    // Go To's text sockets are appended after its existing navigation sockets.
    wire(canvas, {view, contact(row, 13), stream, contact(stream_row, 0)}, sizeof(TextAdventureOrder));
    wire(canvas, {stream, contact(stream_row, 1), view, contact(row, 14)}, sizeof(TextAdventureReply));
    wire(canvas, {stream, contact(stream_row, 2), view, contact(row, 12)}, sizeof(std::int32_t));
    const NodusHeadlessFifoConfig inputs{sizeof(NodusShellInputV2), 2, 0, -1, 2, 0, 0};
    const NodusHeadlessFifoConfig sizes{sizeof(NodusShellDisplayInfo), 2, 0, -1, 2, 0, 0};
    const NodusHeadlessFifoConfig pixels{8, 2, 0, nodus_headless_abstract_tensor_type_id(), 2, 16, 0};
    if (!nodus_headless_set_module_empty_input(canvas, view, 1))
        throw std::runtime_error("Cannot expose the Go To text head to the SDL device");
    const auto shell_port = [&](const char* name, int pin, bool outgoing, const NodusHeadlessFifoConfig& spec) {
        const int socket = nodus_headless_declare_canvas_port(canvas, name, outgoing ? GP_CANVAS_PORT_OUT : GP_CANVAS_PORT_IN, 1);
        if (socket < 0) throw std::runtime_error(std::string("Cannot declare ") + name);
        const int root = nodus_headless_canvas_root_module(canvas);
        const auto endpoints = outgoing ? GP_CanvasEdgeDesc{view, contact(row, pin), root, socket}
                                        : GP_CanvasEdgeDesc{root, socket, view, contact(row, pin)};
        const int edge = nodus_headless_add_edge(canvas, &endpoints, 0);
        if (edge < 0 || !nodus_headless_configure_edge_fifo(canvas, edge, &spec))
            throw std::runtime_error(std::string("Cannot wire ") + name);
    };
    shell_port(nodus_shell_input_v2, 0, false, inputs);
    shell_port(nodus_shell_display_info, 1, false, sizes);
    shell_port(nodus_shell_display, 9, true, pixels);
    for (const int pin : {0, 1, 12, 14})
        if (!nodus_headless_set_port_empty(canvas, view, contact(row, pin), nodus::kPortEmptySkip))
            throw std::runtime_error("Cannot schedule the Go To text head");
    if (!nodus_headless_save_file(canvas, output)) throw std::runtime_error("Cannot save the text head");
}

struct Region {
    std::string name;
    std::string parent;
    unsigned dimensions{};
    std::string extents;
};

std::vector<Region> map_regions(NodusHeadlessGraph* map, const std::string& name) {
    std::vector<Region> regions;
    const std::string prefix = name + "/place/";
    const auto bounds = [](NodusHeadlessGraph* canvas, int table, const char* field) {
        std::uint64_t count{};
        const char* storage{};
        const auto* data = static_cast<const double*>(
            nodus_headless_module_object_field(canvas, table, field, &count, &storage));
        if (!data || count != 3 || !storage || std::string_view(storage) != "float64")
            throw std::runtime_error(std::string("Missing region bounds: ") + field);
        return data;
    };
    const auto read = [&](auto&& self, NodusHeadlessGraph* canvas, const std::string& parent) -> void {
        for (int table = 0; table < nodus_headless_get_module_count(canvas); ++table) {
            char identity[1024]{};
            if (nodus_headless_module_identity(canvas, table, identity, sizeof(identity)) <= 0 ||
                !std::string_view(identity).starts_with(prefix)) continue;
            Region region{identity + prefix.size(), parent, 0, {}};
            const auto* low = bounds(canvas, table, "minimum");
            const auto* high = bounds(canvas, table, "maximum");
            std::ostringstream extents;
            for (std::size_t axis = 0; axis < 3; ++axis) {
                const double span = high[axis] - low[axis];
                if (!std::isfinite(span) || span < 0) throw std::runtime_error("Invalid region bounds");
                if (span == 0) continue;
                if (region.dimensions++) extents << ", ";
                extents << "XYZ"[axis] << ' ' << span << " m";
            }
            region.extents = extents.str();
            regions.push_back(region);
            for (int row = 0; row < nodus_headless_get_module_row_count(canvas, table); ++row)
                if (auto* child = nodus_headless_row_canvas(canvas, table, row))
                    self(self, child, region.name);
        }
    };
    read(read, map, name);
    return regions;
}
// For a terminal-only copy, leave just the canvas ancestry active. Saved
// production listeners and simulation tables must never run in this copy.
struct Board {
    NodusHeadlessGraph* canvas{};
    int table{-1};
    int row{-1};
};

bool isolate(NodusHeadlessGraph* canvas, NodusHeadlessGraph* target, const Board& walker, const Board& pather, const Board& inventory) {
    bool on_path = canvas == target;
    for (int table = 0; table < nodus_headless_get_module_count(canvas); ++table) {
        bool keep = (canvas == walker.canvas && table == walker.table) ||
                    (canvas == pather.canvas && table == pather.table) ||
                    (canvas == inventory.canvas && table == inventory.table);
        for (int row = 0; row < nodus_headless_get_module_row_count(canvas, table); ++row)
            if (auto* child = nodus_headless_row_canvas(canvas, table, row))
                keep |= isolate(child, target, walker, pather, inventory);
        if (!nodus_headless_set_module_paused(canvas, table, !keep))
            throw std::runtime_error("Cannot isolate the text terminal canvas");
        on_path |= keep;
    }
    return on_path;
}

std::string display_place(std::string_view id) {
    std::string name(id);
    bool start = true;
    for (char& letter : name) {
        if (letter == '_') letter = ' ';
        else if (start && letter >= 'a' && letter <= 'z') letter -= 'a' - 'A';
        start = letter == ' ';
    }
    return name;
}

Board find_board(NodusHeadlessGraph* tree, const std::string& identity, std::string_view tool) {
    Board board;
    board.table = nodus_headless_find_place(tree, ("@" + identity).c_str(), &board.canvas);
    if (board.canvas && board.table >= 0) {
        for (int row = 0; row < nodus_headless_get_module_row_count(board.canvas, board.table); ++row) {
            GP_CanvasModuleRowInfo info{};
            char name[512]{};
            if (nodus_headless_get_module_row(board.canvas, board.table, row, &info, name, sizeof(name)) &&
                std::string_view(name).starts_with(tool)) {
                board.row = row;
                return board;
            }
        }
    }
    throw std::runtime_error("Cannot find the House board " + identity);
}

void cable(NodusHeadlessGraph* tree, const std::string& from, const std::string& to, const std::string& contract) {
    char error[512]{};
    int kind{};
    const auto pair = from + " > " + to;
    if (nodus_headless_lay_cable(tree, pair.c_str(), contract.c_str(), &kind, error, sizeof(error)) < 0)
        throw std::runtime_error(pair + ": " + error);
}

struct PlayerFitting {
    std::string controller, walker, inventory;
    std::vector<std::string> labels;
    std::vector<studio::navigation::ObjectFace> targets;
    std::vector<ControlPermission> item_access;
    std::string holder, placement, details, interfaces, library;
    std::size_t instances{};
    std::vector<std::int32_t> item_instances;
    std::map<std::string,std::string> service_words;
    std::set<std::size_t> service, portable;
    std::map<std::size_t,std::set<int>> chassis_poses;
    Board map, walk;
    std::uint64_t capacity{};
    int controls{}, state{}, safe{};
    const char *codec{}, *split{};
};

void wire_player_travel(NodusHeadlessGraph* graph, const std::string& text,
                        const std::string& map, const std::string& walker) {
    using studio::machines::MapPlayerJourney;
    using studio::navigation::PlayerJourneyResult;
    cable(graph, text + "player destination", map + "player_destination",
          "bytes " + std::to_string(sizeof(MapPlayerJourney)) + " slots 8 empty skip");
    cable(graph, walker + "player_journey_result", text + "player journey result",
          "bytes " + std::to_string(sizeof(PlayerJourneyResult)) + " slots 8 empty skip");
}

void wire_player_safe(NodusHeadlessGraph* graph, NodusHeadlessGraph* machine,
                      const std::string& text, const char* tcp, int safe_port) {
    const char* name = "Safe connection";
    int row{};
    stream_board(machine, name, 1200, tcp, safe_port, sizeof(PlayerTextOrder), sizeof(PlayerTextReply), true, row);
    const auto safe = std::string("@") + name + "." + std::to_string(row) + ":";
    const auto record = [](std::size_t size) { return "bytes " + std::to_string(size) + " slots 4 empty skip"; };
    cable(graph, text + "Safe order", safe + "send", record(sizeof(PlayerTextOrder)));
    cable(graph, safe + "receive", text + "Safe reply", record(sizeof(PlayerTextReply)));
    cable(graph, safe + "connected", text + "Safe connected", record(sizeof(std::int32_t)));
}

void wire_players(NodusHeadlessGraph* graph, NodusHeadlessGraph* cabinet, int narrator,
                  const std::string& narrator_port, const PlayerFitting& players, const char* tcp);

void lay_service_cabinet(NodusHeadlessGraph* graph, NodusHeadlessGraph* map, int port,
                         const char* adventure_io, const char* tcp, const PlayerFitting* players, int narration_port) {
    if (!players) throw std::runtime_error("True Blank requires the placed service assembly");
    auto* cabinet = players->map.canvas;
    const auto object = [&](NodusHeadlessGraph* canvas, const char* label, int x, const std::string& layout) {
        const int table = add_table(canvas, label, x);
        if (!nodus_headless_set_module_class(canvas, table, layout.c_str()))
            throw std::runtime_error(std::string("Cannot author ") + label);
        return table;
    };
    const int narrator = object(cabinet, "Narrator", 920,
        players ? nodus::serialize_table_class(player_text_adventure_binding(players->capacity, players->labels.size(), true, players->interfaces.size()).table_class())
                : nodus::serialize_table_class(text_adventure_binding().table_class()));
    const auto field = [&](const char* name) {
        auto* data = nodus_headless_module_object_field(cabinet, narrator, name, nullptr, nullptr);
        if (!data) throw std::runtime_error(std::string("Missing text adventure field ") + name);
        return data;
    };
    int stream_row{};
    stream_board(cabinet, "Ordering terminal", 1540, tcp, port,
                 players ? sizeof(PlayerTextReply) : sizeof(TextAdventureReply),
                 players ? sizeof(PlayerTextOrder) : sizeof(TextAdventureOrder), false, stream_row);
    const int narrator_row = bind(cabinet, narrator, adventure_io);
    wire_narration(cabinet, narrator, narrator_row, tcp, narration_port);
    const std::string head_port = "@Ordering terminal." + std::to_string(stream_row) + ":";
    const std::string narrator_port = "@Narrator." + std::to_string(narrator_row) + ":";
    const auto contract = [](std::size_t bytes) {
        return "bytes " + std::to_string(bytes) + " slots 4 empty skip";
    };
    if (players) {
        cable(graph, head_port + "receive", narrator_port + "player text order", contract(sizeof(PlayerTextOrder)));
        cable(graph, narrator_port + "player text reply", head_port + "send", contract(sizeof(PlayerTextReply)));
        if (!nodus_headless_set_module_empty_input(cabinet, narrator, 1))
            throw std::runtime_error("Cannot schedule the player terminal");
        for (const int pin : {7, 9, 11, 13, 14, 16, 17, 18, 21, 23, 24, 25, 27})
            if (!nodus_headless_set_port_empty(cabinet, narrator, contact(narrator_row, pin), nodus::kPortEmptySkip))
                throw std::runtime_error("Cannot schedule asynchronous player input");
        wire_players(graph, cabinet, narrator, narrator_port, *players, tcp);
    } else {
        cable(graph, head_port + "receive", narrator_port + "text order", contract(sizeof(TextAdventureOrder)));
        cable(graph, narrator_port + "text reply", head_port + "send", contract(sizeof(TextAdventureReply)));
    }
}

PlayerFitting fit_players(NodusHeadlessGraph* root, const char* scene);

int lay_true_blank(const char* output, const char* port_name, const char* adventure_io, const char* tcp, const char* canvas_row,
                   char** player_args, int narration_port) {
    const int port = localhost_port(port_name);
    if (std::filesystem::exists(output) || std::filesystem::exists(std::string(output) + ".modules"))
        throw std::runtime_error("Output canvas or sidecar already exists");
    const std::unique_ptr<NodusHeadlessGraph, decltype(&nodus_headless_destroy)>
        graph(nodus_headless_create(), nodus_headless_destroy);
    if (!graph) throw std::runtime_error("Cannot create True Blank");
    char canvas_id[512]{};
    if (!nodus_headless_load_row_library(canvas_row, canvas_id, sizeof(canvas_id)))
        throw std::runtime_error("Cannot load the canvas row");
    const auto directory = std::filesystem::path(output).parent_path() / "data-ports.json";
    std::optional<PlayerFitting> fitting;
    if (player_args) {
        if (std::filesystem::exists(directory)) throw std::runtime_error("Output already has a port directory");
        if (!nodus_headless_load_file(graph.get(), player_args[0])) throw std::runtime_error("Cannot load True Blank player map");
        auto& players = fitting.emplace(fit_players(graph.get(), player_args[1]));
        players.controls = localhost_port(player_args[2]);
        players.state = localhost_port(player_args[3]);
        players.safe = localhost_port(player_args[4]);
        if (std::set{port, players.controls, players.state, players.safe}.size() != 4)
            throw std::runtime_error("The terminal, controller, map state and Safe require distinct loopback ports");
        players.codec = player_args[5];
        players.split = player_args[6];
        lay_service_cabinet(graph.get(), graph.get(), port, adventure_io, tcp, &players, narration_port);
    } else {
        throw std::runtime_error("Missing instanced player map");
    }
    if (!nodus_headless_save_file(graph.get(), output)) throw std::runtime_error("Cannot save True Blank");
    if (fitting) {
        std::ofstream manifest(directory);
        manifest << "{\"ports\":[{\"name\":\"player_control_event\",\"port\":" << fitting->controls
                 << ",\"bytes\":" << sizeof(studio::machines::MapPlaybackEvent) << ",\"slots\":32,\"outgoing\":false},"
                 << "{\"name\":\"data_map_state\",\"port\":" << fitting->state
                 << ",\"bytes\":-1,\"slots\":4,\"outgoing\":true}]}\n";
        manifest.close();
        if (!manifest) throw std::runtime_error("Cannot save the native port directory");
    }
    std::printf("True Blank terminal on 127.0.0.1:%d\n", port);
    return 0;
}

// A saved board can predate the appended FPS ports. For an isolated lay,
// adopt the newer native row at the same stack index with every saved setting.
void update_board(const Board& board, const char* library) {
    char plugin[512]{};
    if (!nodus_headless_load_row_library(library, plugin, sizeof(plugin)))
        throw std::runtime_error(std::string("Cannot load navigation firmware ") + library);
    const auto count = nodus_headless_get_module_row_count(board.canvas, board.table);
    std::vector<GP_CanvasModuleRowDesc> rows(count);
    std::vector<std::array<char, 512>> ids(count);
    std::vector<std::vector<std::uint8_t>> settings(count);
    for (int row = 0; row < count; ++row) {
        GP_CanvasModuleRowInfo info{};
        if (!nodus_headless_get_module_row(board.canvas, board.table, row, &info, ids[row].data(), 512))
            throw std::runtime_error("Cannot read the navigation board's stack");
        rows[row] = {info.kind, info.tool, info.attachment_count, info.tool_origin,
                     row == board.row ? plugin : ids[row].data()};
        std::size_t size{};
        nodus_headless_get_row_state(board.canvas, board.table, row, nullptr, 0, &size);
        if (!size) continue;
        settings[row].resize(size);
        if (!nodus_headless_get_row_state(board.canvas, board.table, row, settings[row].data(), size, &size))
            throw std::runtime_error("Cannot save a navigation row setting");
    }
    if (!nodus_headless_set_module_rows(board.canvas, board.table, rows.data(), count))
        throw std::runtime_error("Cannot adopt the navigation board's newer stack");
    for (int row = 0; row < count; ++row)
        if (!settings[row].empty() && !nodus_headless_set_row_state(
                board.canvas, board.table, row, settings[row].data(), settings[row].size()))
            throw std::runtime_error("Cannot restore a navigation row setting");
}

void clear_navigation_contacts(NodusHeadlessGraph* tree, const Board& board, int first_pin, int count) {
    const int first = contact(board.row, first_pin);
    const auto overlaps = [&](int table, int port) {
        return table == board.table && port >= first && port < first + count;
    };
    // In this isolated copy the compact walk row may reuse numbers that
    // previously belonged to another actor's ports. Local edges win over
    // tree wires at a contact, so remove those old edges before wiring Go To.
    for (int edge = nodus_headless_get_edge_count(board.canvas) - 1; edge >= 0; --edge) {
        GP_CanvasEdgeDesc ends{};
        int type{};
        if (!nodus_headless_get_edge(board.canvas, edge, &ends, &type))
            throw std::runtime_error("Cannot inspect the isolated navigation contacts");
        if ((overlaps(ends.a_module, ends.a_contact_idx) || overlaps(ends.b_module, ends.b_contact_idx)) &&
            !nodus_headless_remove_edge(board.canvas, edge))
            throw std::runtime_error("Cannot clear an old cable from an isolated navigation contact");
    }
    for (int wire = 0; wire < nodus_headless_wire_count(tree); ++wire) {
        NodusHeadlessGraph *from{}, *to{};
        int from_table{}, from_contact{}, to_table{}, to_contact{};
        if (!nodus_headless_wire_ends(tree, wire, &from, &from_table, &from_contact, &to, &to_table, &to_contact))
            continue;
        if (((from == board.canvas && overlaps(from_table, from_contact)) ||
             (to == board.canvas && overlaps(to_table, to_contact))) && !nodus_headless_set_wire_plugged(tree, wire, 0))
            throw std::runtime_error("Cannot unplug an old navigation wire in the isolated copy");
    }
}

void allow_idle_ticks(const Board& board) {
    if (!nodus_headless_set_module_empty_input(board.canvas, board.table, 1))
        throw std::runtime_error("Cannot clock the isolated navigation board");
    for (int pin = 0; pin < GP_CANVAS_ROW_PORT_STRIDE; ++pin) {
        const int port = contact(board.row, pin);
        int policy{};
        if (nodus_headless_get_port_empty(board.canvas, board.table, port, &policy, nullptr) &&
            (policy == nodus::kPortEmptyAny || policy == nodus::kPortEmptyWait) &&
            !nodus_headless_set_port_empty(board.canvas, board.table, port, nodus::kPortEmptySkip))
            throw std::runtime_error("Cannot leave inactive input optional on the isolated navigation board");
    }
}

studio::navigation::Card read_pather(const Board& board) {
    std::size_t size{};
    nodus_headless_get_row_state(board.canvas, board.table, board.row, nullptr, 0, &size);
    std::vector<std::uint8_t> bytes(size);
    if (!nodus_headless_get_row_state(board.canvas, board.table, board.row, bytes.data(), bytes.size(), &size))
        throw std::runtime_error("Cannot read the House PATHER card");
    MemoryInputArchive archive(bytes);
    studio::navigation::Card card;
    if (!card.deserialize(archive)) throw std::runtime_error("Cannot deserialize the House PATHER card");
    return card;
}

studio::navigation::Card isolated_pather(const Board& board) {
    auto card = read_pather(board);
    // This copy runs the walker with its authored geometry and live door
    // reports. The camera that publishes pose backups is paused in this copy.
    card.live_pose_backup = false;
    MemoryOutputArchive settings;
    if (!card.serialize(settings) ||
        !nodus_headless_set_row_state(board.canvas, board.table, board.row, settings.bytes.data(), settings.bytes.size()))
        throw std::runtime_error("Cannot configure the isolated House PATHER card");
    return card;
}

studio::WalkCollideSettings read_walker(NodusHeadlessGraph* root, const char* identity) {
    NodusHeadlessGraph* canvas{};
    const int table = nodus_headless_find_place(root, ("@" + std::string(identity)).c_str(), &canvas);
    if (canvas && table >= 0) {
        for (int row = 0; row < nodus_headless_get_module_row_count(canvas, table); ++row) {
            std::size_t size{};
            nodus_headless_get_row_state(canvas, table, row, nullptr, 0, &size);
            if (size < sizeof(std::uint32_t)) continue;
            std::vector<std::uint8_t> bytes(size);
            if (!nodus_headless_get_row_state(canvas, table, row, bytes.data(), bytes.size(), &size))
                continue;
            MemoryInputArchive archive(bytes);
            studio::WalkCollideSettings settings;
            if (settings.deserialize(archive)) return settings;
        }
    }
    throw std::runtime_error("Cannot read the walker's saved place geometry");
}

struct Footprint {
    studio::Vec span{};
};

Footprint footprint(const studio::WalkCollideSettings& walker, std::string_view id) {
    const auto place = std::find_if(walker.places.begin(), walker.places.end(),
        [&](const auto& item) { return item.name == id; });
    if (place == walker.places.end() || place->surfaces.empty())
        throw std::runtime_error("No walking surfaces for " + std::string(id));

    const double infinity = std::numeric_limits<double>::infinity();
    studio::Vec low{infinity, infinity, infinity};
    studio::Vec high{-infinity, -infinity, -infinity};
    using studio::operator+;
    for (const auto& surface : place->surfaces)
        for (const auto& corner : {surface.origin, surface.origin + surface.u,
                                  surface.origin + surface.v, surface.origin + surface.u + surface.v})
            for (std::size_t axis = 0; axis < corner.size(); ++axis) {
                if (!std::isfinite(corner[axis])) throw std::runtime_error("Invalid walking surface");
                low[axis] = std::min(low[axis], corner[axis]);
                high[axis] = std::max(high[axis], corner[axis]);
            }
    return {{high[0] - low[0], high[1] - low[1], high[2] - low[2]}};
}

std::string metres(double value) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(1) << value;
    return out.str();
}

std::vector<std::string> room_objects(NodusHeadlessGraph* map, int place) {
    for (int row = 0; row < nodus_headless_get_module_row_count(map, place); ++row) {
        auto* room = nodus_headless_row_canvas(map, place, row);
        if (!room) continue;
        std::vector<std::string> objects;
        const int root = nodus_headless_canvas_root_module(room);
        for (int table = 0; table < nodus_headless_get_module_count(room); ++table) {
            if (table == root) continue;
            char identity[1024]{};
            if (nodus_headless_module_identity(room, table, identity, sizeof(identity)) <= 0) continue;
            // A table that holds a machine is itself in the room. Its child
            // canvas belongs to that machine, so traversal ends at the table.
            std::string_view name(identity);
            const auto separator = name.rfind('/');
            if (separator != std::string_view::npos) name.remove_prefix(separator + 1);
            std::string label(name);
            std::replace(label.begin(), label.end(), '-', ' ');
            objects.push_back(display_place(label));
        }
        return objects;
    }
    throw std::runtime_error("The map place has no room canvas for object inspection");
}

struct CrossingMap {
    std::vector<std::string> ids;
    std::vector<std::string> names;
    std::vector<std::vector<int>> neighbors;
    int at{};
};

CrossingMap read_crossing_map(NodusHeadlessGraph* canvas, const std::string& map_name,
                              const std::string& state_identity) {
    const int tables = nodus_headless_get_module_count(canvas);
    CrossingMap result;
    result.ids.resize(tables);
    result.names.resize(tables);
    result.neighbors.resize(tables);
    const auto prefix = map_name + "/place/";
    int state = -1;
    for (int table = 0; table < tables; ++table) {
        char identity[1024]{};
        if (nodus_headless_module_identity(canvas, table, identity, sizeof(identity)) <= 0) continue;
        const std::string_view id(identity);
        if (id.starts_with(prefix)) {
            result.ids[table] = id.substr(prefix.size());
            result.names[table] = display_place(result.ids[table]);
        }
        if (id == state_identity) state = table;
    }
    std::uint64_t count{};
    const char* storage{};
    const auto* at = state < 0 ? nullptr : static_cast<const std::int64_t*>(
        nodus_headless_module_object_field(canvas, state, "at", &count, &storage));
    const auto is_place = [&](std::int64_t table) {
        return table >= 0 && table < tables && !result.names[table].empty();
    };
    if (!at || count != 1 || !storage || std::string_view(storage) != "int64" || !is_place(*at))
        throw std::runtime_error("The map state does not identify a starting place");
    result.at = static_cast<int>(*at);

    for (int index = 0; index < nodus_headless_get_edge_count(canvas); ++index) {
        GP_CanvasEdgeDesc edge{};
        int type{};
        if (!nodus_headless_get_edge(canvas, index, &edge, &type))
            throw std::runtime_error("Cannot read map crossing");
        if (!is_place(edge.a_module) || !is_place(edge.b_module)) continue;
        const auto connect = [&](int from, int to) {
            auto& list = result.neighbors[from];
            if (std::find(list.begin(), list.end(), to) == list.end()) list.push_back(to);
        };
        connect(edge.a_module, edge.b_module);
        connect(edge.b_module, edge.a_module);
    }
    return result;
}

PlayerFitting fit_players(NodusHeadlessGraph* root, const char* scene) {
    std::ifstream source(scene);
    PlayerFitting result;
    std::set<std::string> declared, declared_racks;
    std::map<std::pair<std::string,std::string>,bool> guest_permissions;
    for (std::string line; std::getline(source, line);) {
        std::istringstream row(line);
        std::string token;
        if (!(row >> token)) continue;
        declared.insert(token);
        if (token == "map_machine") {
            std::string machine, board, chip;
            if (!(row >> std::quoted(machine) >> std::quoted(board) >> std::quoted(chip)) ||
                machine.empty()) throw std::runtime_error("Missing map machine identity");
            result.holder = machine;
            result.controller = machine + "/" + chip;
        } else if (token == "map_object_store") {
            if (!(row >> std::quoted(result.library)) || result.library.empty())
                throw std::runtime_error("Missing object library board");
        } else if (token == "map_placement_bounds") {
            std::string identity;
            if (!(row >> std::quoted(identity))) throw std::runtime_error("Missing placement identity");
            if (identity.starts_with(result.holder + "/")) result.placement = identity;
            else if (result.placement.empty() && identity == "Service cabinet") result.placement = identity;
        } else if (token == "inventory_chassis_poses") {
            std::size_t index{};
            if (!(row >> index)) throw std::runtime_error("Invalid chassis identity");
            auto& poses = result.chassis_poses[index];
            for (int pose; row >> pose;)
                if (pose <= 0 || !poses.insert(pose).second) throw std::runtime_error("Invalid chassis pose");
        } else if (token == "inventory_chassis" || token == "inventory_service" || token == "inventory_portable") {
            std::size_t index{};
            if (!(row >> index)) throw std::runtime_error("Invalid inventory reference");
            (token == "inventory_portable" ? result.portable : result.service).insert(index);
        } else if (token == "map_player_rack") {
            std::string owner;
            if (!(row >> std::quoted(owner)) || owner.empty() || !declared_racks.insert(owner).second)
                throw std::runtime_error("Invalid rack owner in player permissions");
        } else if (token == "map_player_permission") {
            std::string target, operation;
            int permit{};
            if (!(row >> std::quoted(target) >> std::quoted(operation) >> permit) ||
                target.empty() || operation.empty() || (permit != 0 && permit != 1) ||
                !guest_permissions.emplace(std::make_pair(target, operation), permit != 0).second)
                throw std::runtime_error("Invalid player control permission");
        } else if (token == "map_walk_board") row >> std::quoted(result.walker);
        else if (token == "map_inventory_board") row >> std::quoted(result.inventory);
        else if (token == "inventory_part") {
            std::string label;
            auto& face = result.targets.emplace_back();
            int tool{};
            row >> std::quoted(face.identity) >> std::quoted(label) >> face.pose >> tool;
            for (auto& x : face.center) row >> x;
            for (auto& x : face.normal) row >> x;
            row >> face.radius;
            if (!row || face.identity.empty() || face.identity.size() >= 128 || label.empty() ||
                label.size() >= text_adventure_label_bytes || !(face.radius > 0))
                throw std::runtime_error("Cannot read text inventory label");
            result.labels.push_back(label);
        }
    }
    for (auto key : {"map_player_journeys", "map_occupancy", "map_player_seat_board", "map_retain_player_inventory"})
        if (!declared.contains(key)) throw std::runtime_error(std::string("Missing player declaration ") + key);
    for (auto key : {"map_video_lab_vcr", "map_data_dish"})
        if (declared.contains(key)) throw std::runtime_error("Use --seated-house for cabinets with VCR or Data Dish");
    const auto directory = std::filesystem::path(scene).parent_path();
    const auto read_document = [&](const char* name, std::size_t limit) {
        std::ifstream input(directory / name, std::ios::binary);
        if (!input || std::filesystem::file_size(directory / name) >= limit)
            throw std::runtime_error(std::string("Missing or oversized machine metadata ") + name);
        std::string bytes{std::istreambuf_iterator<char>(input), {}};
        if (bytes.empty() || bytes.find('\0') != std::string::npos)
            throw std::runtime_error(std::string("Invalid machine metadata ") + name);
        return bytes;
    };
    result.details = read_document("object_details.tsv", text_adventure_object_details_bytes);
    result.interfaces = read_document("faceplates.json", 32 * 1024 * 1024);
    std::ifstream machine(std::filesystem::path(scene).parent_path() / "service-cabinet.machine.json");
    const std::string contents{std::istreambuf_iterator<char>(machine), {}};
    nodus::console::Json layout;
    if (!nodus::console::Parser(contents).parse(layout) || !layout.get("nodes"))
        throw std::runtime_error("Missing authored service cabinet layout");
    // A tool can share the cabinet's placement without belonging to a rack
    // machine. Resolve each grip to its actual chassis, never its display name.
    std::set<std::string> rack_owners, nodes;
    std::map<std::string,std::int32_t> ordinal;
    for (const auto& node : layout.get("nodes")->a) {
        const auto* id = node.get("identity");
        if (!id) continue;
        if (!nodes.insert(id->s).second) throw std::runtime_error("Duplicate instance " + id->s);
        ordinal.emplace(id->s, std::int32_t(result.instances++));
        std::string words;
        for (auto [key, operation] : {std::pair{"service_remove_words","remove"},
                                     std::pair{"service_install_words","install"}}) {
            if (const auto* verbs = node.get(key)) for (const auto& verb : verbs->a) {
                if (verb.s.empty() || verb.s.find_first_of("\t\r\n") != std::string::npos)
                    throw std::runtime_error("Invalid authored service phrase");
                words += std::string(operation) + "\t" + verb.s + "\n";
            }
        }
        if (!words.empty()) result.service_words.emplace(id->s, std::move(words));
        if (node.get("rack")) rack_owners.insert(id->s.substr(0, id->s.rfind('/')));
    }
    if (result.instances != layout.get("nodes")->a.size() || !nodes.contains(result.library))
        throw std::runtime_error("The placed objects have no complete instance register or library board");
    nodus::console::Json interfaces;
    if (!nodus::console::Parser(result.interfaces).parse(interfaces) ||
        !interfaces.get("schema") || interfaces.get("schema")->s != "machine-sim.faceplate-cache.v1" ||
        !interfaces.get("actions") || !interfaces.get("panels"))
        throw std::runtime_error("Missing machine interfaces");
    for (const auto& action : interfaces.get("actions")->a) {
        const auto* source = action.get("source");
        if (!source || !nodes.contains(source->s)) throw std::runtime_error("Unplaced control source");
        if (const auto* binding = action.get("board_control")) {
            const auto* placement = binding->get("placement");
            if (!placement || !nodes.contains(placement->s)) throw std::runtime_error("Unplaced control board");
        }
    }
    std::set<int> poses;
    for (const auto item : result.service) {
        const auto& part = result.targets.at(item);
        if (!part.identity.starts_with(result.placement + ".") || !poses.insert(part.pose).second)
            throw std::runtime_error("Ambiguous service instance " + part.identity);
        rack_owners.insert(part.identity);
    }
    if (!result.service.empty() &&
        (result.chassis_poses.size() != 1 || result.chassis_poses.begin()->second != poses))
        throw std::runtime_error("Inventory and chassis pose ownership disagree");
    if (declared_racks != rack_owners) throw std::runtime_error("Player rack list does not match fitted chassis");
    for (const auto& face : result.targets) {
        if (!nodes.contains(face.identity)) {
            if (!face.identity.starts_with("developer_"))
                throw std::runtime_error("Missing item control target " + face.identity);
            result.item_instances.push_back(-1);
            result.item_access.push_back(ControlPermission::unclassified);
            continue;
        }
        result.item_instances.push_back(ordinal.at(face.identity));
        const bool mounted = std::any_of(rack_owners.begin(), rack_owners.end(),
            [&](const auto& owner){ return face.identity == owner || face.identity.starts_with(owner + "/"); });
        const auto rule = guest_permissions.find({face.identity,"pickup"});
        result.item_access.push_back(mounted ? ControlPermission::rack :
            rule != guest_permissions.end() && rule->second ? ControlPermission::object : ControlPermission::unclassified);
    }
    result.map = find_board(root, result.controller, "house_map");
    result.walk = find_board(root, result.walker, "walk_collide");
    const Board inventory = find_board(root, result.inventory, "inventory");
    std::uint64_t actors{}, items{};
    if (!nodus_headless_module_object_field(result.map.canvas, result.map.table, "occupant_room", &result.capacity, nullptr) ||
        !nodus_headless_module_object_field(inventory.canvas, inventory.table, "selected", &actors, nullptr) ||
        !nodus_headless_module_object_field(inventory.canvas, inventory.table, "held_by", &items, nullptr) ||
        actors != result.capacity || actors < 2 || actors > 4096 || items != result.labels.size() || !items)
        throw std::runtime_error("Player machine and inventory pages disagree");
    std::size_t size{};
    nodus_headless_get_row_state(result.map.canvas, result.map.table, result.map.row, nullptr, 0, &size);
    std::vector<std::uint8_t> bytes(size);
    if (!nodus_headless_get_row_state(result.map.canvas, result.map.table, result.map.row, bytes.data(), size, &size))
        throw std::runtime_error("Cannot read the fitted player machine");
    MemoryInputArchive archive(bytes);
    house::Reader read{archive};
    std::uint32_t magic{}, version{};
    studio::machines::HouseMapSettings map;
    auto& limits = map.seat_limits.emplace();
    if (!read(magic)(version).ok || magic != house::magic("HMAP") || version != 8 ||
        !read(map.local)(map.capacity)(map.identity_bytes)(map.hit_groups)(map.learning_actors)(map.circulation_enabled)
             (map.keyed_live_actors)(map.keyed_spawn_room)(map.keyed_spawn_eye)(map.keyed_spawn_direction)
             (map.retain_inventory_on_disconnect)(map.player_journeys)(limits.reserved)(limits.public_seats).ok ||
        map.capacity != actors || !map.keyed_live_actors || !map.retain_inventory_on_disconnect || !map.player_journeys)
        throw std::runtime_error("The saved player machine lacks seat switches, player journeys or retained inventory");
    std::printf("Player machine: %u reserved, %u public, %llu saved pages, %llu items\n",
        limits.reserved, limits.public_seats, (unsigned long long)actors, (unsigned long long)items);
    return result;
}

void wire_players(NodusHeadlessGraph* graph, NodusHeadlessGraph* cabinet, int narrator,
                  const std::string& text, const PlayerFitting& players, const char* tcp) {
    using namespace studio::machines;
    static_assert(sizeof(MapPlaybackEvent) == 152);
    const auto field = [&](const char* key) {
        auto* data = nodus_headless_module_object_field(cabinet, narrator, key, nullptr, nullptr);
        if (!data) throw std::runtime_error(std::string("Missing player field ") + key);
        return data;
    };
    const auto write = [](char* out, const std::string& value) {
        if (value.size() >= text_adventure_label_bytes) throw std::runtime_error("Player label too long");
        std::memcpy(out, value.c_str(), value.size() + 1);
    };
    const auto path = players.walker.substr(0, players.walker.rfind('.')) + ".pather";
    const auto pather = find_board(graph, path, "pather");
    auto card = read_pather(pather);
    const auto walker = read_walker(graph, players.walker.c_str());
    if (!walker.keyed_live_actors || !walker.player_journeys || !card.player_journeys ||
        card.rooms.empty() || card.rooms.size() > text_adventure_room_capacity)
        throw std::runtime_error("The installed walker and PATHER must carry player journeys");
    const auto regions = map_regions(players.map.canvas,players.holder);
    if (regions.size() != card.rooms.size() || card.rooms.size() != 1)
        throw std::runtime_error("The True Blank floor must match its MapRegion and PATHER room");
    // Resolve only the physical sides admitted by PATHER and its flood.
    // The narrator never appends a destination or writes back to that board.
    const auto target = [&](const std::string& id) -> std::int32_t {
        const auto it = std::find_if(card.named_objects.begin(),card.named_objects.end(),
            [&](const auto& face){ return face.identity == id && face.room == card.spawn; });
        return it == card.named_objects.end() ? -1 : std::int32_t(it - card.named_objects.begin());
    };
    const auto& region = regions.front();
    if (region.name != card.rooms[card.spawn].name) throw std::runtime_error("PATHER region mismatch");
    TextAdventureRoom room{};
    write(room.label.data(), display_place(region.name));
    write(room.dimensions.data(),region.extents);
    write(static_cast<char*>(field("title")),room.label.data());
    *static_cast<std::uint32_t*>(field("room_count")) = std::uint32_t(card.rooms.size());
    *static_cast<std::uint32_t*>(field("current_room")) = card.spawn;
    *static_cast<std::uint32_t*>(field("instance_count")) = std::uint32_t(players.instances);
    std::memcpy(field("machine_interfaces"),players.interfaces.data(),players.interfaces.size());
    std::memcpy(field("object_details"),players.details.c_str(),players.details.size()+1);
    auto* targets = static_cast<std::int32_t*>(field("object_targets"));
    std::set<std::string> shown;
    const auto show = [&](const std::string& label, int destination) {
        if (!shown.insert(label).second) return;
        if (room.object_count >= text_adventure_objects_per_place)
            throw std::runtime_error("Too many fitted objects in " + region.name);
        targets[room.object_count] = destination + 1;
        write(room.objects.data() + room.object_count++ * text_adventure_label_bytes,label);
    };
    const auto front = target(players.placement + ".front");
    if (front < 0) throw std::runtime_error("No PATHER approach to the placed cabinet");
    show(players.holder,front);
    std::istringstream rows(players.details);
    for (std::string line; std::getline(rows,line);) {
        const auto first = line.find('\t'), second = line.find('\t',first+1);
        if (first==std::string::npos || second==std::string::npos || line.substr(0,first)!=room.label.data())
            throw std::runtime_error("Unplaced object metadata");
        auto name = line.substr(first+1,second-first-1);
        if (std::find(players.labels.begin(),players.labels.end(),name)==players.labels.end()) show(name,front);
    }
    std::memcpy(field("rooms"),&room,sizeof(room));
    for (std::size_t i=0; i<players.labels.size(); ++i) {
        const auto& part = players.targets.at(i);
        const auto index = target(part.identity);
        if (players.portable.contains(i) && index<0) throw std::runtime_error("No PATHER grip " + part.identity);
        write(static_cast<char*>(field("item_labels")) + i * text_adventure_label_bytes, players.labels[i]);
        static_cast<std::uint8_t*>(field("item_access"))[i] = std::uint8_t(players.item_access.at(i));
        static_cast<std::int32_t*>(field("item_targets"))[i] = index;
        static_cast<std::int32_t*>(field("item_pose"))[i] = part.pose;
        static_cast<std::int32_t*>(field("item_instance"))[i] = players.item_instances.at(i);
        std::memcpy(static_cast<char*>(field("item_identities")) + i*128,part.identity.c_str(),part.identity.size()+1);
        if (auto phrases=players.service_words.find(part.identity); phrases!=players.service_words.end()) {
            if (!players.service.contains(i) || index<0)
                throw std::runtime_error("Unbound service target " + part.identity);
            if (phrases->second.size()>=text_adventure_command_bytes)
                throw std::runtime_error("Service vocabulary exceeds storage for " + part.identity);
            std::memcpy(static_cast<char*>(field("service_words")) + i*text_adventure_command_bytes,
                        phrases->second.c_str(),phrases->second.size()+1);
        }
    }
    std::printf("MapRegion %s, %zu library instances, %u named objects, %zu inventory poses, %zu PATHER approaches\n",
        region.name.c_str(),players.instances,room.object_count,players.labels.size(),card.named_objects.size());
    const auto parent_port = [](NodusHeadlessGraph* child) {
        int module{}, row{};
        char place[1024]{};
        auto* parent = nodus_headless_canvas_parent(child, &module, &row);
        if (!parent || nodus_headless_place_of(parent, module, place, sizeof(place)) < 0)
            throw std::runtime_error("No parent for a player machine port");
        return std::string(place) + "." + std::to_string(row) + ":";
    };
    const auto record = [](std::size_t size, int slots) {
        return "bytes " + std::to_string(size) + " slots " + std::to_string(slots) + " empty skip";
    };
    const auto assigned = [&](const char* name, int x, const char* library, const auto& settings) {
        int table = add_table(cabinet, name, x), row = bind(cabinet, table, library);
        MemoryOutputArchive bytes;
        if (!settings.serialize(bytes) ||
            !nodus_headless_set_row_state(cabinet, table, row, bytes.bytes.data(), bytes.bytes.size()) ||
            !nodus_headless_set_module_empty_input(cabinet, table, 1))
            throw std::runtime_error(std::string("Cannot configure ") + name);
        return "@" + std::string(name) + "." + std::to_string(row) + ":";
    };
    const auto map = parent_port(players.map.canvas);
    const auto walk = parent_port(players.walk.canvas);
    const auto inventory = find_board(graph, players.inventory, "inventory");
    auto* library_holder = static_cast<NodusHeadlessGraph*>(nullptr);
    const auto library_table = nodus_headless_find_place(graph,("@" + players.library).c_str(),&library_holder);
    auto* library = library_table < 0 ? nullptr : nodus_headless_row_canvas(library_holder,library_table,0);
    if (!library) throw std::runtime_error("Object Library is not installed");
    cable(graph,text + "instance query",parent_port(library) + "instance_query",record(8,4));
    cable(graph,parent_port(library) + "instance_reply",text + "instance reply","bytes 8 slots 4 type abstract-tensor dtype 16 empty skip");
    NodusHeadlessGraph* poses_split_canvas = nullptr;
    if (const int pose_table = nodus_headless_find_place(graph, "@Inventory poses", &poses_split_canvas);
        pose_table >= 0 && poses_split_canvas) {
        char pose_place[1024]{};
        if (nodus_headless_place_of(poses_split_canvas, pose_table, pose_place, sizeof(pose_place)) < 0)
            throw std::runtime_error("Cannot resolve inventory poses");
        std::string pose_base(pose_place);
        if (pose_base.starts_with('@')) pose_base.erase(0, 1);
        const auto split_place = pose_base + "/split inventory_poses poses";
        NodusHeadlessGraph* dummy = nullptr;
        if (nodus_headless_find_place(graph, ("@" + split_place).c_str(), &dummy) >= 0) {
            const auto split = find_board(graph, split_place, "port_split");
            cable(graph, "@" + split_place + "." + std::to_string(split.row) + ":2", text + "inventory poses",
                  "bytes 8 slots 2 type abstract-tensor dtype 16 empty skip");
        } else {
            cable(graph,parent_port(inventory.canvas) + "inventory_pose_changes",text + "inventory poses","bytes 8 slots 2 type abstract-tensor dtype 16 empty skip");
        }
    } else {
        cable(graph,parent_port(inventory.canvas) + "inventory_pose_changes",text + "inventory poses","bytes 8 slots 2 type abstract-tensor dtype 16 empty skip");
    }
    cable(graph,parent_port(inventory.canvas) + "inventory_receipt",text + "service receipt",record(sizeof(InventoryReceipt),1));
    // The shell's optional walk_order is the usual wake input on a Free
    // walker. A text player instead enters by HouseMap's edit wire and
    // a journey continues for many frames after its single route arrives.
    // Follow the canvas clock so both the vertical law and the follower
    // get the actual frame dt, even without keyboard or resident packets.
    allow_idle_ticks(players.walk);
    if (!nodus_headless_set_module_exec_mode(players.walk.canvas, players.walk.table, 3) ||
        !nodus_headless_set_module_free_clock(players.walk.canvas, players.walk.table, 1))
        throw std::runtime_error("Cannot clock the player walker once per frame");
    allow_idle_ticks(inventory);
    int control_row{}, state_row{};
    stream_board(cabinet, "Player control", 1820, tcp, players.controls, 0, sizeof(MapPlaybackEvent), false, control_row, 32);
    stream_board(cabinet, "Player map state", 2100, tcp, players.state, -1, 0, false, state_row, 4);
    wire_player_safe(graph, cabinet, text, tcp, players.safe);
    cable(graph, "@Player control." + std::to_string(control_row) + ":receive", text + "player controls", record(sizeof(MapPlaybackEvent), 32));
    cable(graph, text + "player influence", map + "player_control_event", record(sizeof(MapPlaybackEvent), 32));
    cable(graph, map + "player_movement", text + "player movement", record(sizeof(MapActorMovement), 16));
    wire_player_travel(graph, text, map, walk);
    cable(graph, text + "request belongings", parent_port(inventory.canvas) + "inventory_order", record(sizeof(InventoryOrder), 64));
    {
        const auto split_place = players.inventory + "/split inventory belongings";
        NodusHeadlessGraph* dummy = nullptr;
        if (nodus_headless_find_place(graph, ("@" + split_place).c_str(), &dummy) >= 0) {
            const auto split = find_board(graph, split_place, "port_split");
            cable(graph, "@" + split_place + "." + std::to_string(split.row) + ":2", text + "belongings",
                  "bytes 8 slots 2 type abstract-tensor dtype 16 empty skip");
        } else {
            cable(graph, "@" + players.inventory + "." + std::to_string(inventory.row) + ":belongings",
                  text + "belongings", "bytes 8 slots 2 type abstract-tensor dtype 16 empty skip");
        }
    }
    const auto split = assigned("Player map readers", 2380, players.split, PortSplitSettings{8,2,1,1});
    using Codec = nodus::gpu::FrameTensorPacketTool;
    const auto codec = assigned("Player state packet", 2660, players.codec, Codec(0, 0, 64u*1024u*1024u, Codec::Mode::encode));
    const auto tensor = "bytes 8 slots 4 type abstract-tensor dtype 2 empty skip";
    cable(graph, "@" + players.controller + "." + std::to_string(players.map.row) + ":network state", split + "0", tensor);
    cable(graph, split + "1", text + "player network state", tensor);
    cable(graph, split + "2", codec + "tensor in", tensor);
    cable(graph, codec + "tensor out", "@Player map state." + std::to_string(state_row) + ":send",
        "bytes 8 slots 4 type abstract-tensor dtype 16 empty skip");
}

int lay_seated_house(const char* input, const char* output, const char* scene, const char* port_name,
                     const char* safe_port_name, const char* narrator_library, const char* stream_library, int narration_port) {
    const auto text_port=localhost_port(port_name);
    const auto safe_port=localhost_port(safe_port_name);
    if(text_port==safe_port)throw std::runtime_error("The terminal and Safe require distinct ports");
    if(std::filesystem::exists(output) || std::filesystem::exists(std::string(output)+".modules"))
        throw std::runtime_error("Output canvas or sidecar already exists");
    std::ifstream authored(scene);
    if(!authored)throw std::runtime_error("Cannot read the House scene");
    std::string controller, walker, inventory, safe, library;
    struct Item { std::string identity, label; std::int32_t pose{}; };
    std::vector<Item> parts;
    std::map<std::size_t, std::int32_t> registered_items;
    std::set<std::size_t> portable;
    std::uint32_t instances{};
    bool journeys=false, seats=false, dish=false;
    for(std::string line;std::getline(authored,line);) {
        std::istringstream row(line);
        std::string kind;
        row>>kind;
        if(kind=="map_machine") {
            std::string holder, board, chip;
            if(!(row>>std::quoted(holder)>>std::quoted(board)>>std::quoted(chip)))
                throw std::runtime_error("Invalid House map machine");
            controller=holder+"/"+chip;
        } else if(kind=="map_walk_board") row>>std::quoted(walker);
        else if(kind=="map_inventory_board") row>>std::quoted(inventory);
        else if(kind=="map_player_journeys") journeys=true;
        else if(kind=="map_player_seat_board") seats=true;
        else if(kind=="map_data_dish") dish=true;
        else if(kind=="map_seated_safe") row>>std::quoted(safe);
        else if(kind=="map_object_store") row>>std::quoted(library);
        else if(kind=="map_text_instances") row>>instances;
        else if(kind=="map_text_item_instance") {
            std::size_t item{};
            std::int32_t ordinal{};
            if(!(row>>item>>ordinal) || ordinal<0 || !registered_items.emplace(item,ordinal).second)
                throw std::runtime_error("Invalid House inventory membership");
        } else if(kind=="inventory_portable") {
            std::size_t item{};
            if(!(row>>item))throw std::runtime_error("Invalid House portable item");
            portable.insert(item);
        }
        else if(kind=="inventory_part") {
            auto& item = parts.emplace_back();
            if(!(row>>std::quoted(item.identity)>>std::quoted(item.label)>>item.pose) ||
               item.identity.empty() || item.label.empty() || item.label.size()>=text_adventure_label_bytes)
                throw std::runtime_error("Cannot read a fitted House inventory label");
        }
    }
    if(!journeys || !seats || !dish || controller.empty() || walker.empty() || inventory.empty() || parts.empty())
        throw std::runtime_error("The House needs fitted seats, journeys, map, walker, shader link and inventory");
    if(library.empty() || !instances || registered_items.empty())
        throw std::runtime_error("The House needs the fitted Object Library and its inventory membership");
    if(safe.empty() || !std::filesystem::is_regular_file(std::filesystem::path(scene).parent_path()/"safe-cabinet.machine.json"))
        throw std::runtime_error("The House needs the fitted Safe and its cabinet record");
    const std::unique_ptr<NodusHeadlessGraph, decltype(&nodus_headless_destroy)>
        graph(nodus_headless_create(), nodus_headless_destroy);
    std::string declared_report;
    const auto declared_rows=std::filesystem::absolute(input).parent_path()/"exec-rows.txt";
    if(nodus::exec::register_declared_rows(declared_rows.string(),tool_registry_global(),declared_report)<1)
        throw std::runtime_error("Cannot load the House's declared rows: "+declared_report);
    if(!graph || !nodus_headless_load_file(graph.get(),input))
        throw std::runtime_error("Cannot load the seated House");
    NodusHeadlessGraph* carried_canvas{};
    const bool native_head = nodus_headless_find_place(graph.get(), "@Native head carried packet", &carried_canvas) >= 0;
    const auto map=find_board(graph.get(),controller,"house_map");
    const auto walk=find_board(graph.get(),walker,"walk_collide");
    const auto path=find_board(graph.get(),walker.substr(0,walker.rfind('.'))+".pather","pather");
    const auto inventory_board=find_board(graph.get(),inventory,"inventory");
    const auto inventory_poses=find_board(graph.get(),"Inventory poses","inventory_poses");
    NodusHeadlessGraph* library_parent{};
    const auto library_place=nodus_headless_find_place(graph.get(),("@"+library).c_str(),&library_parent);
    auto* library_canvas=library_place<0 ? nullptr : nodus_headless_row_canvas(library_parent,library_place,0);
    if(!library_canvas)throw std::runtime_error("The House Object Library is not installed");
    const auto metadata=std::filesystem::path(scene).parent_path()/"faceplates.json";
    std::ifstream interfaces_file(metadata,std::ios::binary);
    if(!interfaces_file || std::filesystem::file_size(metadata)>=32*1024*1024)
        throw std::runtime_error("Missing or oversized House machine interfaces");
    const std::string interfaces{std::istreambuf_iterator<char>(interfaces_file),{}};
    nodus::console::Json faceplates;
    if(!nodus::console::Parser(interfaces).parse(faceplates) || !faceplates.get("schema") ||
       faceplates.get("schema")->s!="machine-sim.faceplate-cache.v1" || !faceplates.get("actions") || !faceplates.get("panels"))
        throw std::runtime_error("Invalid House machine interfaces");
    const auto card=read_pather(path);
    if(!card.player_journeys || !read_walker(graph.get(),walker.c_str()).player_journeys ||
        card.rooms.empty() || card.rooms.size()>text_adventure_room_capacity)
        throw std::runtime_error("The fitted House PATHER cannot serve seated room journeys");
    std::uint64_t capacity{}, items{}, actors{};
    if(!nodus_headless_module_object_field(map.canvas,map.table,"occupant_room",&capacity,nullptr) ||
       !nodus_headless_module_object_field(inventory_board.canvas,inventory_board.table,"held_by",&items,nullptr) ||
       !nodus_headless_module_object_field(inventory_board.canvas,inventory_board.table,"selected",&actors,nullptr) ||
       items!=parts.size() || actors!=capacity || capacity<2 || capacity>4096)
        throw std::runtime_error("House seats and fitted inventory pages disagree");
    const auto table=add_table(map.canvas,"House narrator",920);
    const auto layout=nodus::serialize_table_class(player_text_adventure_binding(capacity,items,false,interfaces.size()).table_class());
    if(!nodus_headless_set_module_class(map.canvas,table,layout.c_str()))
        throw std::runtime_error("Cannot bind the House narrator table");
    const auto field=[&](const char* name) {
        auto* value=nodus_headless_module_object_field(map.canvas,table,name,nullptr,nullptr);
        if(!value)throw std::runtime_error(std::string("Missing House narrator field ")+name);
        return value;
    };
    *static_cast<std::uint32_t*>(field("room_count"))=std::uint32_t(card.rooms.size());
    *static_cast<std::uint32_t*>(field("instance_count"))=instances;
    std::memcpy(field("machine_interfaces"),interfaces.data(),interfaces.size());
    auto* room_fields=static_cast<char*>(field("rooms"));
    for(std::size_t i=0;i<card.rooms.size();++i) {
        TextAdventureRoom room;
        const auto label=display_place(card.rooms[i].name);
        if(label.empty() || label.size()>=room.label.size())throw std::runtime_error("Invalid House room name");
        label.copy(room.label.data(),label.size());
        std::set<int> neighbors;
        for(const auto& door:card.doors) {
            if(door.a==int(i))neighbors.insert(door.b);
            if(door.b==int(i))neighbors.insert(door.a);
        }
        if(neighbors.size()>room.adjacent.size())throw std::runtime_error("Too many paths from "+label);
        room.adjacent_count=std::uint32_t(neighbors.size());
        std::copy(neighbors.begin(),neighbors.end(),room.adjacent.begin());
        std::memcpy(room_fields+i*sizeof(room),&room,sizeof(room));
    }
    auto* names=static_cast<char*>(field("item_labels"));
    auto* targets=static_cast<std::int32_t*>(field("item_targets"));
    auto* membership=static_cast<std::int32_t*>(field("item_instance"));
    auto* poses=static_cast<std::int32_t*>(field("item_pose"));
    auto* permissions=static_cast<std::uint8_t*>(field("item_access"));
    for(std::size_t i=0;i<parts.size();++i) {
        const auto& part=parts[i];
        part.label.copy(names+i*text_adventure_label_bytes,part.label.size());
        poses[i]=part.pose;
        targets[i]=membership[i]=-1;
        permissions[i]=std::uint8_t(ControlPermission::unclassified);
    }
    for(const auto& [item,ordinal]:registered_items) {
        if(item>=parts.size() || std::uint32_t(ordinal)>=instances)
            throw std::runtime_error("House inventory ordinal is outside the Object Library");
        membership[item]=ordinal;
        const auto& part=parts[item];
        if(!portable.contains(item))continue;
        const auto face=std::find_if(card.named_objects.begin(),card.named_objects.end(),
                                    [&](const auto& target){ return target.identity==part.identity && target.room>=0; });
        if(face!=card.named_objects.end()) {
            targets[item]=std::int32_t(face-card.named_objects.begin());
            permissions[item]=std::uint8_t(ControlPermission::object);
        }
    }
    const int narrator=bind(map.canvas,table,narrator_library);
    int stream{};
    stream_board(map.canvas,"House text terminal",1540,stream_library,text_port,
                 sizeof(PlayerTextReply),sizeof(PlayerTextOrder),false,stream);
    if(!nodus_headless_set_module_empty_input(map.canvas,table,1))
        throw std::runtime_error("Cannot schedule the House narrator");
    for(const auto pin:{7,9,11,13,14,16,17,18,21,23,24,25,27})
        if(!nodus_headless_set_port_empty(map.canvas,table,contact(narrator,pin),nodus::kPortEmptySkip))
            throw std::runtime_error("Cannot schedule a House narrator contact");
    if (narration_port == text_port || narration_port == safe_port)
        throw std::runtime_error("Narrator eth0 needs a separate port");
    wire_narration(map.canvas, table, narrator, stream_library, narration_port);
    const auto port="@House narrator."+std::to_string(narrator)+":";
    const auto terminal="@House text terminal."+std::to_string(stream)+":";
    const auto packet=[](std::size_t size) {return "bytes "+std::to_string(size)+" slots 4 empty skip";};
    cable(graph.get(),terminal+"receive",port+"player text order",packet(sizeof(PlayerTextOrder)));
    cable(graph.get(),port+"player text reply",terminal+"send",packet(sizeof(PlayerTextReply)));
    wire_player_safe(graph.get(), map.canvas, port, stream_library, safe_port);
    const auto split_port=[&](std::string place, int output) {
        if(place.starts_with('@'))place.erase(0,1);
        const auto split=find_board(graph.get(),place,"port_split");
        return "@"+place+"."+std::to_string(split.row)+":"+std::to_string(output);
    };
    cable(graph.get(),split_port(controller+"/split house_map network state",2),port+"player network state",
          "bytes 8 slots 4 type abstract-tensor dtype 2 empty skip");
    const auto parent_port=[](const Board& child) {
        int module{}, row{};
        char place[1024]{};
        auto* parent=nodus_headless_canvas_parent(child.canvas,&module,&row);
        if(!parent || nodus_headless_place_of(parent,module,place,sizeof(place))<0)
            throw std::runtime_error("Cannot resolve a fitted House port");
        return std::string(place)+"."+std::to_string(row)+":";
    };
    wire_player_travel(graph.get(),port,parent_port(map),parent_port(walk));
    cable(graph.get(),port+"player influence","@"+controller+"."+std::to_string(map.row)+":ordered playback",
          packet(sizeof(studio::machines::MapPlaybackEvent)));
    const auto object_library=parent_port(Board{library_canvas});
    cable(graph.get(),port+"instance query",object_library+"instance_query",packet(8));
    cable(graph.get(),object_library+"instance_reply",port+"instance reply","bytes 8 slots 4 type abstract-tensor dtype 16 empty skip");
    char pose_place[1024]{};
    if(nodus_headless_place_of(inventory_poses.canvas,inventory_poses.table,pose_place,sizeof(pose_place))<0)
        throw std::runtime_error("Cannot resolve House inventory poses");
    cable(graph.get(),split_port(std::string(pose_place)+"/split inventory_poses poses",2),port+"inventory poses",
          "bytes 8 slots 2 type abstract-tensor dtype 16 empty skip");
    cable(graph.get(),port+"request belongings",parent_port(inventory_board)+"inventory_order",
          packet(sizeof(studio::machines::InventoryOrder)));
    const auto belongings=split_port(inventory+"/split inventory belongings",native_head?3:2);
    cable(graph.get(),belongings,port+"belongings","bytes 8 slots 2 type abstract-tensor dtype 16 empty skip");
    if(!nodus_headless_save_file(graph.get(),output))throw std::runtime_error("Cannot save the seated House");
    std::printf("Seated House terminal on 127.0.0.1:%d, %zu PATHER rooms\n",text_port,card.rooms.size());
    return 0;
}

} // namespace

int main(int argc, char** argv) try {
    int narration_port = 0;
    if (argc >= 4 && std::string_view(argv[argc - 2]) == "--narrator-port") {
        narration_port = localhost_port(argv[argc - 1]);
        argc -= 2;
    }
    if(argc>1 && std::string_view(argv[1])=="--seated-house") {
        if(argc!=9)throw std::runtime_error("usage: --seated-house <map.canvas> <output.canvas> <scene> <text port> <Safe port> <narrator row> <stream row>");
        return lay_seated_house(argv[2],argv[3],argv[4],argv[5],argv[6],argv[7],argv[8],narration_port);
    }
    if (argc > 1 && std::string_view(argv[1]) == "--text-head") {
        if (argc != 6) {
            std::fprintf(stderr, "usage: nodus_text_adventure_lay --text-head <output.canvas> <port> <go_to_view library> <tcp_byte_stream library>\n");
            return 2;
        }
        lay_text_head(argv[2], argv[3], argv[4], argv[5]);
        return 0;
    }
    if (argc > 1 && std::string_view(argv[1]) == "--true-blank") {
        if (argc != 15 || std::string_view(argv[7]) != "--players") {
            std::fprintf(stderr, "usage: nodus_text_adventure_lay --true-blank <output.canvas> <port> <text_adventure_io library> <tcp_byte_stream library> <canvas_row library> --players <map.canvas> <scene> <control port> <state port> <Safe port> <frame_tensor_packet library> <port_split library>\n");
            return 2;
        }
        return lay_true_blank(argv[2], argv[3], argv[4], argv[5], argv[6], argc == 15 ? argv + 8 : nullptr, narration_port);
    }
    const char* details_file{};
    if (argc >= 3 && std::string_view(argv[argc - 2]) == "--object-details") {
        details_file = argv[argc - 1];
        argc -= 2;
    }
    if (argc < 7 || argc > 15 || argc == 11 || argc == 13 || argc == 14) {
        std::fprintf(stderr, "usage: nodus_text_adventure_lay <input.canvas> <output.canvas> <map table identity> <port> <text_adventure_io library> <tcp_byte_stream library> [map state table identity [walk board identity [narrator eth0 localhost port]] [--object-details FILE]\n");
        return 2;
    }
    const int port = localhost_port(argv[4]);
    const int eth_port = argc >= 10 && std::string_view(argv[9]) != "0" ? localhost_port(argv[9]) : 0;
    if (eth_port == port) throw std::runtime_error("Terminal and eth0 need distinct localhost ports");
    if (std::filesystem::exists(argv[2]) || std::filesystem::exists(std::string(argv[2]) + ".modules"))
        throw std::runtime_error("Output canvas or sidecar already exists");
    const std::unique_ptr<NodusHeadlessGraph, decltype(&nodus_headless_destroy)>
        graph(nodus_headless_create(), nodus_headless_destroy);
    if (!graph || !nodus_headless_load_file(graph.get(), argv[1])) throw std::runtime_error("Cannot open input canvas");

    const std::string map_name = argv[3];
    NodusHeadlessGraph* parent{};
    const int map = nodus_headless_find_place(graph.get(), ("@" + map_name).c_str(), &parent);
    NodusHeadlessGraph* canvas{};
    if (map >= 0 && parent)
        for (int row = 0; row < nodus_headless_get_module_row_count(parent, map) && !canvas; ++row)
            canvas = nodus_headless_row_canvas(parent, map, row);
    if (!canvas) throw std::runtime_error("The named map has no canvas");
    const bool crossings = argc >= 8;
    const bool place_geometry = argc >= 9;
    const auto walker = place_geometry ? read_walker(graph.get(), argv[8]) : studio::WalkCollideSettings{};
    const auto regions = crossings ? std::vector<Region>{} : map_regions(canvas, map_name);
    const auto walking = crossings ? read_crossing_map(canvas, map_name, argv[7]) : CrossingMap{};
    const auto count = crossings ? walking.neighbors[walking.at].size() : regions.size();
    if (count > text_adventure_choices)
        throw std::runtime_error("The map choices do not fit the text adventure object");
    Board walk_board, pather_board, inventory_board;
    std::string walk_id, pather_id;
    std::uint32_t map_actor = 0, map_item = 0;
    if (argc == 15) {
        inventory_board = find_board(graph.get(), argv[12], "inventory");
        const auto positive = [](std::string_view value) {
            std::uint32_t index{};
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), index);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || !index)
                throw std::runtime_error("Use the inventory's one-based actor and authored map item numbers");
            return index;
        };
        map_actor = positive(argv[13]);
        map_item = positive(argv[14]);
        std::uint64_t actors{}, items{};
        if (!nodus_headless_module_object_field(inventory_board.canvas, inventory_board.table, "selected", &actors, nullptr) ||
            !nodus_headless_module_object_field(inventory_board.canvas, inventory_board.table, "held_by", &items, nullptr) ||
            map_actor > actors || map_item > items)
            throw std::runtime_error("The named map profile or actor is outside the inventory");
    }
    if (place_geometry) {
        walk_id = argv[8];
        pather_id = walk_id.substr(0, walk_id.rfind('.')) + ".pather";
        walk_board = find_board(graph.get(), walk_id, "walk_collide");
        pather_board = find_board(graph.get(), pather_id, "pather");
        if (argc >= 12) {
            update_board(walk_board, argv[10]);
            update_board(pather_board, argv[11]);
        }
    }
    if (crossings && !isolate(graph.get(), canvas, walk_board, pather_board, inventory_board))
        throw std::runtime_error("Cannot locate terminal canvas in the isolated copy");

    auto* machine = add_machine(canvas);
    const int adventure = add_table(machine, "Text adventure/faculty", 80);
    const auto table_class = nodus::serialize_table_class(text_adventure_binding().table_class());
    if (!nodus_headless_set_module_class(machine, adventure, table_class.c_str()))
        throw std::runtime_error("Cannot bind the text adventure object");
    const auto field = [&](const char* name) {
        auto* data = nodus_headless_module_object_field(machine, adventure, name, nullptr, nullptr);
        if (!data) throw std::runtime_error(std::string("Missing text adventure field ") + name);
        return data;
    };
    if (details_file) {
        std::ifstream details(details_file, std::ios::binary);
        if (!details) throw std::runtime_error("Cannot open the text adventure object details");
        auto* target = static_cast<char*>(field("object_details"));
        details.read(target, text_adventure_object_details_bytes - 1);
        const auto bytes = details.gcount();
        if (details.bad() || details.peek() != std::char_traits<char>::eof())
            throw std::runtime_error("The text adventure object details exceed the table capacity");
        target[bytes] = '\0';
    }
    const auto write = [](void* target, std::string_view value) {
        if (value.size() >= text_adventure_label_bytes)
            throw std::runtime_error("A map fact does not fit the text adventure object");
        std::memcpy(target, value.data(), value.size());
        static_cast<char*>(target)[value.size()] = '\0';
    };
    write(field("title"), crossings ? walking.names[walking.at] : map_name);
    write(field("choice_relation"), crossings ? "connects to" : "contains");
    *static_cast<std::uint32_t*>(field("choice_count")) = static_cast<std::uint32_t>(count);
    auto* labels = static_cast<char*>(field("choice_labels"));
    auto* names = static_cast<char*>(field("fact_names"));
    auto* values = static_cast<char*>(field("fact_values"));
    auto* notice_counts = static_cast<std::uint32_t*>(field("notice_counts"));
    auto* notice_labels = static_cast<char*>(field("notice_labels"));
    const auto add_room_objects = [&](std::size_t index, int place) {
        const auto objects = room_objects(canvas, place);
        if (objects.size() > text_adventure_objects_per_place)
            throw std::runtime_error("The room's objects do not fit the text adventure object");
        notice_counts[index] = static_cast<std::uint32_t>(objects.size());
        for (std::size_t object = 0; object < objects.size(); ++object) {
            const auto offset = (index * text_adventure_objects_per_place + object) * text_adventure_label_bytes;
            write(notice_labels + offset, objects[object]);
        }
    };
    if (crossings) {
        add_room_objects(text_adventure_scene_facts, walking.at);
        std::random_device entropy;
        *static_cast<std::uint32_t*>(field("notice_seed")) = 1 + entropy() % (std::minstd_rand::max() - 1);
    }
    const auto fact = [&](std::size_t index, std::size_t slot, std::string_view predicate, std::string_view value) {
        const auto offset = (index * text_adventure_facts_per_choice + slot) * text_adventure_label_bytes;
        write(names + offset, predicate);
        write(values + offset, value);
    };
    for (std::size_t index = 0; !place_geometry && index < count; ++index) {
        auto* label = labels + index * text_adventure_label_bytes;
        if (crossings) {
            const int place = walking.neighbors[walking.at][index];
            write(label, walking.names[place]);
            add_room_objects(index, place);
            std::vector<std::string_view> others;
            for (const int neighbor : walking.neighbors[place])
                if (neighbor != walking.at) others.push_back(walking.names[neighbor]);
            if (others.empty()) {
                fact(index, 2, "only connects to", walking.names[walking.at]);
            } else {
                std::string destinations;
                for (std::size_t other = 0; other < others.size(); ++other) {
                    if (other) destinations += other + 1 == others.size() ? (others.size() == 2 ? " and " : ", and ") : ", ";
                    destinations += others[other];
                }
                fact(index, 2, "also connects to", destinations);
            }
        } else {
            const auto& region = regions[index];
            write(label, region.name);
            const char* dimension[] = {"zero-dimensional", "one-dimensional", "two-dimensional", "three-dimensional"};
            fact(index, 0, "is", std::string("a ") + dimension[region.dimensions] + " region inside " + region.parent);
            fact(index, 1, "spans", region.extents);
        }
    }
    if (place_geometry) {
        // The isolated text seat uses only the local player. The old saved
        // board's other actor seats would leave the appended FPS pins outside
        // the row's available contact span.
        auto local_walker = walker;
        local_walker.actors.clear();
        local_walker.keyed_live_actors = false;
        MemoryOutputArchive walk_settings;
        if (!local_walker.serialize(walk_settings) ||
            !nodus_headless_set_row_state(walk_board.canvas, walk_board.table, walk_board.row,
                                         walk_settings.bytes.data(), walk_settings.bytes.size()))
            throw std::runtime_error("Cannot configure the isolated local Walk / Collide seat");
        clear_navigation_contacts(graph.get(), walk_board,
            studio::WalkCollideTool::configured_port_count(local_walker) - 3, 3);
        // With the local-only walk seat, the native "local move" output
        // follows eight pins before FPS navigation.
        clear_navigation_contacts(graph.get(), walk_board,
            studio::WalkCollideTool::configured_port_count(local_walker) - 11, 1);
        clear_navigation_contacts(graph.get(), pather_board, 20, 3);
        const auto card = isolated_pather(pather_board);
        if (card.rooms.size() > text_adventure_room_capacity || card.rooms.size() > walking.ids.size())
            throw std::runtime_error("The House map does not fit the text adventure");
        for (std::size_t index = 0; index < card.rooms.size(); ++index) {
            if (walking.ids[index] != card.rooms[index].name)
                throw std::runtime_error("PATHER and the House traversal disagree on room " + std::to_string(index));
            TextAdventureRoom room;
            write(room.label.data(), walking.names[index]);
            const auto span = footprint(walker, walking.ids[index]).span;
            write(room.dimensions.data(), "about " + metres(span[0]) + " metres across and " + metres(span[2]) + " metres deep");
            write(room.ground.data(), span[1] < .05 ? "a nearly level walking surface" :
                 "about " + metres(span[1]) + " metres between its lowest and highest footing");
            const auto objects = room_objects(canvas, static_cast<int>(index));
            const auto& neighbors = walking.neighbors[index];
            if (neighbors.size() > room.adjacent.size() || objects.size() > text_adventure_objects_per_place)
                throw std::runtime_error("House room exceeds the text projection capacity");
            room.adjacent_count = static_cast<std::uint32_t>(neighbors.size());
            std::copy(neighbors.begin(), neighbors.end(), room.adjacent.begin());
            room.object_count = static_cast<std::uint32_t>(objects.size());
            for (std::size_t object = 0; object < objects.size(); ++object)
                write(room.objects.data() + object * text_adventure_label_bytes, objects[object]);
            auto* data = static_cast<char*>(field("rooms"));
            std::memcpy(data + index * sizeof(room), &room, sizeof(room));
        }
        *static_cast<std::uint32_t*>(field("room_count")) = static_cast<std::uint32_t>(card.rooms.size());
        *static_cast<std::uint32_t*>(field("current_room")) = static_cast<std::uint32_t>(walking.at);
        static_cast<std::uint8_t*>(field("visited_rooms"))[walking.at] = 1;
    }
    const int adventure_row = bind(machine, adventure, argv[5]);
    int peer_row{};
    const int peer = stream_board(machine, "Text adventure/terminal", 360, argv[6],
                                  port, sizeof(TextAdventureReply), sizeof(TextAdventureOrder), false, peer_row);
    wire(machine, {peer, contact(peer_row, 1), adventure, contact(adventure_row, 0)}, sizeof(TextAdventureOrder));
    wire(machine, {adventure, contact(adventure_row, 1), peer, contact(peer_row, 0)}, sizeof(TextAdventureReply));

    if (eth_port) {
        *static_cast<std::uint32_t*>(field("narrator_enabled")) = 1;
        int eth_row{};
        const int eth = stream_board(machine, "Text adventure/eth0", 640, argv[6], eth_port,
                                     sizeof(TextAdventureNarration), sizeof(TextAdventureReply), true, eth_row);
        if (!nodus_headless_set_module_empty_input(machine, adventure, 1) ||
            !nodus_headless_set_port_empty(machine, adventure, contact(adventure_row, 0), nodus::kPortEmptySkip) ||
            !nodus_headless_set_port_empty(machine, adventure, contact(adventure_row, 3), nodus::kPortEmptySkip))
            throw std::runtime_error("Cannot configure the narrator reply port");
        wire(machine, {adventure, contact(adventure_row, 2), eth, contact(eth_row, 0)}, sizeof(TextAdventureNarration));
        wire(machine, {eth, contact(eth_row, 1), adventure, contact(adventure_row, 3)}, sizeof(TextAdventureReply));
        wire(machine, {eth, contact(eth_row, 2), adventure, contact(adventure_row, 8)}, sizeof(std::int32_t));
        if (!nodus_headless_set_port_empty(machine, adventure, contact(adventure_row, 8), nodus::kPortEmptySkip))
            throw std::runtime_error("Cannot configure the narrator connection report");
    }
    if (place_geometry) {
        const auto walk = "@" + walk_id + "." + std::to_string(walk_board.row) + ":";
        const auto path = "@" + pather_id + "." + std::to_string(pather_board.row) + ":";
        const auto text = "@Text adventure/faculty." + std::to_string(adventure_row) + ":";
        const auto contract = [](std::size_t bytes) {
            return "bytes " + std::to_string(bytes) + " slots 1 empty skip";
        };
        cable(graph.get(), walk + "FPS navigation", path + "FPS navigation", contract(sizeof(studio::navigation::Position)) + " keep 1");
        cable(graph.get(), text + "FPS destination", path + "FPS destination", contract(sizeof(studio::navigation::FpsDestination)));
        cable(graph.get(), path + "FPS route", walk + "FPS route", "bytes 8 slots 1 type abstract-tensor empty skip");
        cable(graph.get(), walk + "FPS result", text + "FPS result", contract(sizeof(studio::navigation::JourneyResult)));
        cable(graph.get(), walk + "local move", text + "local move",
              "bytes " + std::to_string(sizeof(studio::machines::MapOrder)) + " slots 8 empty skip");
        if (map_item) {
            *static_cast<std::uint32_t*>(field("map_actor")) = map_actor;
            *static_cast<std::uint32_t*>(field("map_item")) = map_item;
            clear_navigation_contacts(graph.get(), inventory_board, 19, 1);
            allow_idle_ticks(inventory_board);
            const auto inventory = "@" + std::string(argv[12]) + "." + std::to_string(inventory_board.row) + ":";
            cable(graph.get(), inventory + "belongings", text + "belongings",
                  "bytes 8 slots 2 type abstract-tensor empty skip");
        }
        allow_idle_ticks(walk_board);
        allow_idle_ticks(pather_board);
        if (!nodus_headless_set_module_empty_input(machine, adventure, 1) ||
            !nodus_headless_set_port_empty(machine, adventure, contact(adventure_row, 0), nodus::kPortEmptySkip) ||
            !nodus_headless_set_port_empty(machine, adventure, contact(adventure_row, 5), nodus::kPortEmptySkip))
            throw std::runtime_error("Cannot configure the House movement receipt port");
    }
    if (!nodus_headless_save_file(graph.get(), argv[2])) throw std::runtime_error("Cannot save terminal canvas");
    std::printf("Text adventure object bound in %s, terminal on 127.0.0.1:%d\n", map_name.c_str(), port);
    if (eth_port) std::printf("Narrator eth0 dials 127.0.0.1:%d\n", eth_port);
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
}
