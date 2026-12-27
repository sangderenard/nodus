#include "nodus_headless_abi.h"
#include "port_empty.h"
#include "tcp_byte_stream_tool.h"
#include "text_adventure.h"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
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
} // namespace

int main(int argc, char** argv) try {
    if (argc != 7) {
        std::fprintf(stderr, "usage: nodus_text_adventure_lay <Blank.canvas> <output.canvas> <map table identity> <port> <text_adventure_io library> <tcp_byte_stream library>\n");
        return 2;
    }
    const std::string_view port_text = argv[4];
    int port{};
    const auto parsed = std::from_chars(port_text.data(), port_text.data() + port_text.size(), port);
    if (parsed.ec != std::errc{} || parsed.ptr != port_text.data() + port_text.size() || port < 1024 || port > 65535)
        throw std::runtime_error("Specify a loopback port from 1024 to 65535");
    if (std::filesystem::exists(argv[2]) || std::filesystem::exists(std::string(argv[2]) + ".modules"))
        throw std::runtime_error("Output canvas or sidecar already exists");
    const std::unique_ptr<NodusHeadlessGraph, decltype(&nodus_headless_destroy)>
        graph(nodus_headless_create(), nodus_headless_destroy);
    if (!graph || !nodus_headless_load_file(graph.get(), argv[1])) throw std::runtime_error("Cannot open Blank");

    const std::string map_name = argv[3];
    NodusHeadlessGraph* parent{};
    const int map = nodus_headless_find_place(graph.get(), ("@" + map_name).c_str(), &parent);
    NodusHeadlessGraph* canvas{};
    if (map >= 0 && parent)
        for (int row = 0; row < nodus_headless_get_module_row_count(parent, map) && !canvas; ++row)
            canvas = nodus_headless_row_canvas(parent, map, row);
    if (!canvas) throw std::runtime_error("The named map has no canvas");
    const auto regions = map_regions(canvas, map_name);
    if (regions.empty() || regions.size() > text_adventure_choices)
        throw std::runtime_error("The map's region count does not fit the text adventure object");

    const int adventure = add_table(canvas, "Text adventure", 80);
    const auto table_class = nodus::serialize_table_class(text_adventure_binding().table_class());
    if (!nodus_headless_set_module_class(canvas, adventure, table_class.c_str()))
        throw std::runtime_error("Cannot bind the text adventure object");
    const auto field = [&](const char* name) {
        auto* data = nodus_headless_module_object_field(canvas, adventure, name, nullptr, nullptr);
        if (!data) throw std::runtime_error(std::string("Missing text adventure field ") + name);
        return data;
    };
    const auto write = [](void* target, std::string_view value) {
        if (value.size() >= text_adventure_label_bytes)
            throw std::runtime_error("A map fact does not fit the text adventure object");
        std::memcpy(target, value.data(), value.size());
        static_cast<char*>(target)[value.size()] = '\0';
    };
    write(field("title"), map_name);
    write(field("item_kind"), "region");
    write(field("items_kind"), "regions");
    *static_cast<std::uint32_t*>(field("choice_count")) = static_cast<std::uint32_t>(regions.size());
    auto* labels = static_cast<char*>(field("choice_labels"));
    auto* names = static_cast<char*>(field("fact_names"));
    auto* values = static_cast<char*>(field("fact_values"));
    for (std::size_t index = 0; index < regions.size(); ++index) {
        const auto& region = regions[index];
        write(labels + index * text_adventure_label_bytes, region.name);
        const auto fact = [&](std::size_t slot, std::string_view name, std::string_view value) {
            const auto offset = (index * text_adventure_facts_per_choice + slot) * text_adventure_label_bytes;
            write(names + offset, name);
            write(values + offset, value);
        };
        fact(0, "Dimensions", std::to_string(region.dimensions));
        fact(1, "Extents", region.extents);
        fact(2, "Inside", region.parent);
    }
    const int adventure_row = bind(canvas, adventure, argv[5]);

    const int peer = add_table(canvas, "Text adventure terminal", 360);
    const int peer_row = bind(canvas, peer, argv[6]);
    nodus::net::TcpByteStreamConfig stream;
    stream.id = "tcp_byte_stream";
    stream.port = static_cast<std::uint16_t>(port);
    stream.send_bytes = sizeof(TextAdventureReply);
    stream.receive_bytes = sizeof(TextAdventureOrder);
    stream.maximum_frame_bytes = sizeof(TextAdventureReply);
    stream.reconnectable = true;
    MemoryOutputArchive settings;
    if (!stream.serialize(settings) ||
        !nodus_headless_set_row_state(canvas, peer, peer_row, settings.bytes.data(), settings.bytes.size()) ||
        !nodus_headless_set_module_empty_input(canvas, peer, 1) ||
        !nodus_headless_set_port_empty(canvas, peer, contact(peer_row, 0), nodus::kPortEmptySkip))
        throw std::runtime_error("Cannot configure terminal transport");
    wire(canvas, {peer, contact(peer_row, 1), adventure, contact(adventure_row, 0)}, sizeof(TextAdventureOrder));
    wire(canvas, {adventure, contact(adventure_row, 1), peer, contact(peer_row, 0)}, sizeof(TextAdventureReply));
    if (!nodus_headless_save_file(graph.get(), argv[2])) throw std::runtime_error("Cannot save Blank");
    std::printf("Text adventure object bound in %s, terminal on 127.0.0.1:%d\n", map_name.c_str(), port);
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
}
