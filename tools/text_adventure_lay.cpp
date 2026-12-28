#include "../module_library/source/tools/house/walk_collide.h"
#include "../module_library/source/tools/house/pather.h"
#include "../module_library/source/tools/house/inventory.h"
#include "nodus_headless_abi.h"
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
                 int port, int send, int receive, bool dial, int& row) {
    const int board = add_table(canvas, name, x);
    row = bind(canvas, board, library);
    nodus::net::TcpByteStreamConfig stream;
    stream.id = "tcp_byte_stream";
    stream.port = static_cast<std::uint16_t>(port);
    stream.send_bytes = send;
    stream.receive_bytes = receive;
    stream.maximum_frame_bytes = std::max(send, receive);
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

int lay_true_blank(const char* output, const char* port_name, const char* firmware, const char* tcp, const char* canvas_row) {
    using nodus::true_blank::starting_cents;
    using BlankBoard = nodus::true_blank::Board;
    const int port = localhost_port(port_name);
    if (std::filesystem::exists(output) || std::filesystem::exists(std::string(output) + ".modules"))
        throw std::runtime_error("Output canvas or sidecar already exists");
    const std::unique_ptr<NodusHeadlessGraph, decltype(&nodus_headless_destroy)>
        graph(nodus_headless_create(), nodus_headless_destroy);
    if (!graph) throw std::runtime_error("Cannot create True Blank");
    char canvas_id[512]{};
    if (!nodus_headless_load_row_library(canvas_row, canvas_id, sizeof(canvas_id)))
        throw std::runtime_error("Cannot load the canvas row");
    auto* map = add_machine(graph.get(), "True Blank");
    add_table(map, "Plane", 80);
    auto* cabinet = add_machine(map, "Service cabinet", 360);
    const auto object = [&](NodusHeadlessGraph* canvas, const char* label, int x, const std::string& layout) {
        const int table = add_table(canvas, label, x);
        if (!nodus_headless_set_module_class(canvas, table, layout.c_str()))
            throw std::runtime_error(std::string("Cannot author ") + label);
        return table;
    };
    using nodus::true_blank::cover_poses;
    const auto pose_count = std::to_string(cover_poses.size());
    const int cover = object(cabinet, "Bolted cover", 80,
        "nodus.table-class.v1\nclass true_blank.service_cover\n"
        "field installed_bolts uint8 1\nfield current_pose uint8 1\n"
        "field lift_fraction float32 " + pose_count + "\nfield location uint8 " + pose_count +
        "\nfield pose_names uint8 " + std::to_string(cover_poses.size() * 16) + "\n");
    const auto cover_field = [&](const char* name) {
        auto* field = nodus_headless_module_object_field(cabinet, cover, name, nullptr, nullptr);
        if (!field) throw std::runtime_error(std::string("Missing cover field ") + name);
        return field;
    };
    *static_cast<std::uint8_t*>(cover_field("installed_bolts")) = 4;
    auto* lift = static_cast<float*>(cover_field("lift_fraction"));
    auto* location = static_cast<std::uint8_t*>(cover_field("location"));
    auto* names = static_cast<char*>(cover_field("pose_names"));
    for (std::size_t i = 0; i < cover_poses.size(); ++i) {
        lift[i] = cover_poses[i].lift_fraction;
        location[i] = static_cast<std::uint8_t>(cover_poses[i].location);
        std::copy(cover_poses[i].name.begin(), cover_poses[i].name.end(), names + i * 16);
    }
    object(cabinet, "Player state", 360, "nodus.table-class.v1\nclass true_blank.player\nfield place uint32 1\n");
    const int map_state = object(cabinet, "Map state", 640,
        "nodus.table-class.v1\nclass true_blank.map\nfield dimensions uint8 1\n");
    auto* dimensions = static_cast<std::uint8_t*>(
        nodus_headless_module_object_field(cabinet, map_state, "dimensions", nullptr, nullptr));
    if (!dimensions) throw std::runtime_error("Missing plane dimensions");
    *dimensions = 2;

    char id[512]{};
    if (!nodus_headless_load_row_library(firmware, id, sizeof(id)))
        throw std::runtime_error("Cannot load True Blank firmware");
    struct Endpoint { int table; int row; std::string label; };
    const auto board = [&](NodusHeadlessGraph* canvas, const char* name, int x, BlankBoard role) {
        const int table = add_table(canvas, name, x);
        const int row = nodus_headless_bind_plugin_tool(canvas, table, id);
        const std::uint32_t state[] = {static_cast<std::uint32_t>(role), starting_cents, 0, 0};
        if (row < 0 || !nodus_headless_set_row_state(canvas, table, row, reinterpret_cast<const std::uint8_t*>(state), sizeof(state)) ||
            !nodus_headless_set_module_empty_input(canvas, table, 1))
            throw std::runtime_error(std::string("Cannot configure ") + name);
        for (const int pin : {0, 3, 5})
            if (!nodus_headless_set_port_empty(canvas, table, contact(row, pin), nodus::kPortEmptySkip))
                throw std::runtime_error(std::string("Cannot configure input on ") + name);
        return Endpoint{table, row, "@" + std::string(name) + "." + std::to_string(row) + ":"};
    };
    const auto terminal = board(map, "Ordering terminal", 640, BlankBoard::terminal);
    const auto safe = board(map, "Safe", 920, BlankBoard::safe);
    const auto narrator = board(cabinet, "Narrator", 920, BlankBoard::narrator);
    const auto shelf = board(cabinet, "Delivery shelf", 1200, BlankBoard::cabinet);
    int stream_row{};
    const int stream = stream_board(map, "Terminal localhost port", 1200, tcp, port,
                                    sizeof(TextAdventureReply), sizeof(TextAdventureOrder), false, stream_row);
    wire(map, {stream, contact(stream_row, 1), terminal.table, contact(terminal.row, 0)}, sizeof(TextAdventureOrder));
    wire(map, {terminal.table, contact(terminal.row, 1), stream, contact(stream_row, 0)}, sizeof(TextAdventureReply));
    wire(map, {terminal.table, contact(terminal.row, 4), safe.table, contact(safe.row, 0)}, sizeof(TextAdventureOrder));
    wire(map, {safe.table, contact(safe.row, 1), terminal.table, contact(terminal.row, 5)}, sizeof(TextAdventureReply));

    const auto contract = [](std::size_t bytes) {
        return "bytes " + std::to_string(bytes) + " slots 4 empty skip";
    };
    cable(graph.get(), terminal.label + "narration command", narrator.label + "command", contract(sizeof(TextAdventureOrder)));
    cable(graph.get(), narrator.label + "response", terminal.label + "board response", contract(sizeof(TextAdventureReply)));
    cable(graph.get(), safe.label + "narration command", shelf.label + "command", contract(sizeof(TextAdventureOrder)));
    cable(graph.get(), shelf.label + "response", safe.label + "board response", contract(sizeof(TextAdventureReply)));

    if (!nodus_headless_save_file(graph.get(), output)) throw std::runtime_error("Cannot save True Blank");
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

studio::navigation::Card isolated_pather(const Board& board) {
    std::size_t size{};
    nodus_headless_get_row_state(board.canvas, board.table, board.row, nullptr, 0, &size);
    std::vector<std::uint8_t> bytes(size);
    if (!nodus_headless_get_row_state(board.canvas, board.table, board.row, bytes.data(), bytes.size(), &size))
        throw std::runtime_error("Cannot read the House PATHER card");
    MemoryInputArchive archive(bytes);
    studio::navigation::Card card;
    if (!card.deserialize(archive)) throw std::runtime_error("Cannot deserialize the House PATHER card");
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

} // namespace

int main(int argc, char** argv) try {
    if (argc > 1 && std::string_view(argv[1]) == "--true-blank") {
        if (argc != 7) {
            std::fprintf(stderr, "usage: nodus_text_adventure_lay --true-blank <output.canvas> <port> <true_blank_board library> <tcp_byte_stream library> <canvas_row library>\n");
            return 2;
        }
        return lay_true_blank(argv[2], argv[3], argv[4], argv[5], argv[6]);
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
