#pragma once
// The running house's graph policy ports (graph_policy.h): TCP byte-stream rows on the root canvas, their records
// carried to a hook port of the canvas and the answers back. Loopback only; no gateway lists them. A stream serves one
// peer at a time, so the web page's gateway, the native head and the graph solver have one each.
#include "canvas_abi.h"
#include "nodus_headless_abi.h"
#include "port_empty.h"
#include "nodus_shell_contract.h"
#include "tcp_byte_stream_tool.h"

#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace house_build {

struct PolicyLink { const char* table; const char* hook; std::uint16_t port, service = 0; };   // service: a window's link, whose service's first port this is
inline constexpr PolicyLink page_policy{"Graph policy port", "graph_policy", 18830}, head_policy{"Native head graph link", "graph_policy_head", 18816},
                            solver_policy{"Graph solver link", "graph_policy_solver", 18831};
// Any graph can have these ports. Two on one machine need ports of their own: the page's is `first`, the solver's the
// next, the head's the one after.
inline PolicyLink from_port(PolicyLink link, int first) {
    if (first) link.port = std::uint16_t(first + (link.table == solver_policy.table ? 1 : link.table == head_policy.table ? 2 : 0));
    return link;
}

inline nodus::net::TcpByteStreamConfig policy_stream_config(const PolicyLink& link, bool dial = false) {
    nodus::net::TcpByteStreamConfig config;
    config.id = "tcp_byte_stream";
    config.port = link.port;
    config.dial = dial;
    config.reconnectable = true;
    config.maximum_frame_bytes = 16u * 1024u * 1024u;
    config.pending_frames = 4;
    config.send_bytes = -1;
    config.receive_bytes = -1;
    if (dial) config.service_port = link.service;
    return config;
}

// `row` is the table's configured tcp_byte_stream row.
inline void connect_policy_port(NodusHeadlessGraph* top, int table, int row, const PolicyLink& link) {
    const auto contact = [&](int pin) { return GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE + pin; };
    const int port = nodus_headless_declare_canvas_port(top, link.hook, GP_CANVAS_PORT_HOOK, 0);
    const int root = nodus_headless_canvas_root_module(top);
    const NodusHeadlessFifoConfig tensors{8, 4, 0, nodus_headless_abstract_tensor_type_id(), 2, 0, 0};
    const GP_CanvasEdgeDesc ask{table, contact(1), root, port}, answer{root, port, table, contact(0)};
    for (const auto& desc : {ask, answer}) {
        const bool asking = desc.a_module == table;
        const auto edge = port < 0 ? -1 : nodus_headless_add_edge(top, &desc, 0);
        if (edge < 0 || !nodus_headless_configure_edge_fifo(top, edge, &tensors))
            throw std::runtime_error(std::string("Cannot cable the graph policy port: ") + (asking ? "request" : "answer") +
                (port < 0 ? " (no hook port)" : edge < 0 ? " (edge refused)" : " (FIFO refused)") +
                " root=" + std::to_string(root) + " port=" + std::to_string(port) + " table=" + std::to_string(table));
    }
    if (!nodus_headless_set_port_empty(top, table, contact(0), nodus::kPortEmptySkip) ||
        !nodus_headless_set_module_empty_input(top, table, 1))
        throw std::runtime_error("Cannot clock the graph policy port");
}

// A table holding one row, laid straight on a loaded canvas (HouseBuild lays its own).
inline std::pair<int, int> lay_row(NodusHeadlessGraph* canvas, const char* name, const char* tool, const std::vector<std::uint8_t>& settings) {
    GP_CanvasModuleDesc desc{};
    desc.w = 420; desc.h = 320;
    std::snprintf(desc.label, sizeof(desc.label), "%s", name);
    char given[1024]{};
    const int table = nodus_headless_add_module(canvas, &desc);
    if (table < 0 || !nodus_headless_claim_module_identity(canvas, table, name, given, sizeof(given)) || std::string(given) != name ||
        !nodus_headless_set_module_stack_contract(canvas, table, 1))
        throw std::runtime_error(std::string("Cannot lay the table ") + name);
    const int row = nodus_headless_bind_plugin_tool(canvas, table, tool);
    if (row < 0 || (!settings.empty() && !nodus_headless_set_row_state(canvas, table, row, settings.data(), settings.size())))
        throw std::runtime_error(std::string("Cannot put the row in ") + name);
    return {table, row};
}
inline std::pair<int, int> lay_policy_stream(NodusHeadlessGraph* canvas, const PolicyLink& link, const char* tool, bool dial) {
    MemoryOutputArchive settings;
    if (!policy_stream_config(link, dial).serialize(settings)) throw std::runtime_error("Cannot write the policy stream's settings");
    return lay_row(canvas, link.table, tool, settings.bytes);
}

inline int row_contact(int row, int pin) { return GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE + pin; }
inline void lay_cable(NodusHeadlessGraph* canvas, const GP_CanvasEdgeDesc& desc, const NodusHeadlessFifoConfig& fifo) {
    const auto edge = nodus_headless_add_edge(canvas, &desc, 0);
    if (edge < 0 || !nodus_headless_configure_edge_fifo(canvas, edge, &fifo)) throw std::runtime_error("Cannot cable a view of the head");
}
// Puts a row between some of a device peer canvas's shell ports and what they went to: for each port, its pins in and out.
struct Pass { const char* port; int in, out; bool from_shell; };
inline void lay_between(NodusHeadlessGraph* canvas, int view, int row, std::initializer_list<Pass> passes) {
    const int root = nodus_headless_canvas_root_module(canvas);
    for (const Pass& pass : passes) {
        int at = -1;
        for (int i = 0; i < nodus_headless_canvas_port_count(canvas); ++i) {
            char name[128]{};
            int direction = 0, end = 0, up = 0;
            if (nodus_headless_canvas_port_at(canvas, i, name, sizeof(name), &direction, &end, &up) && std::string(name) == pass.port) at = end;
        }
        bool moved = false;
        for (int e = 0; at >= 0 && !moved && e < nodus_headless_get_edge_count(canvas); ++e) {
            GP_CanvasEdgeDesc old{};
            NodusHeadlessFifoConfig fifo{};
            int type = 0;
            if (!nodus_headless_get_edge(canvas, e, &old, &type)) continue;
            if (pass.from_shell ? old.a_module != root || old.a_contact_idx != at : old.b_module != root || old.b_contact_idx != at) continue;
            if (!nodus_headless_get_edge_fifo_config(canvas, e, &fifo) || !nodus_headless_remove_edge(canvas, e)) break;
            lay_cable(canvas, {old.a_module, old.a_contact_idx, view, row_contact(row, pass.in)}, fifo);
            lay_cable(canvas, {view, row_contact(row, pass.out), old.b_module, old.b_contact_idx}, fifo);
            moved = true;
        }
        if (!moved) throw std::runtime_error(std::string("The device peer has no cable at ") + pass.port);
    }
}
// A view that takes the whole head. Its row's pins: input, display info, wheel, picture and pointer in from 0, and the same
// out from 6.
inline void lay_view_between(NodusHeadlessGraph* canvas, int view, int row) {
    lay_between(canvas, view, row, {{nodus_shell_input_v2, 0, 6, true}, {nodus_shell_display_info, 1, 7, true}, {nodus_shell_wheel, 2, 8, true},
                                    {nodus_shell_display, 3, 9, false}, {nodus_shell_pointer, 4, 10, false}});
    for (int pin = 0; pin < 6; ++pin)
        if (!nodus_headless_set_port_empty(canvas, view, row_contact(row, pin), nodus::kPortEmptySkip)) throw std::runtime_error("Cannot clock a view of the head");
    if (!nodus_headless_set_module_empty_input(canvas, view, 1)) throw std::runtime_error("Cannot clock a view of the head");
}

inline constexpr const char* graph_view_table_name = "Graph view";
// The head's graph view (house/graph_view.cpp), with its own link to the house.
inline void lay_graph_view(NodusHeadlessGraph* canvas, const char* view_tool, const char* stream_tool, const PolicyLink& to = head_policy) {
    const auto [view, row] = lay_row(canvas, graph_view_table_name, view_tool, {});
    const auto [link, stream] = lay_policy_stream(canvas, to, stream_tool, true);
    lay_view_between(canvas, view, row);
    const NodusHeadlessFifoConfig tensors{8, 4, 0, nodus_headless_abstract_tensor_type_id(), 2, 0, 0};
    lay_cable(canvas, {view, row_contact(row, 11), link, row_contact(stream, 0)}, tensors);
    lay_cable(canvas, {link, row_contact(stream, 1), view, row_contact(row, 5)}, tensors);
    if (!nodus_headless_set_port_empty(canvas, link, row_contact(stream, 0), nodus::kPortEmptySkip) || !nodus_headless_set_module_empty_input(canvas, link, 1))
        throw std::runtime_error("Cannot clock the graph view");
}

// A device peer tells its shell whether the house is there: the picture stream's "connected" on the shell's link port.
inline constexpr const char* peer_pictures_table_name = "Device display";
inline void lay_shell_link(NodusHeadlessGraph* canvas) {
    NodusHeadlessGraph* held = nullptr;
    const int table = nodus_headless_find_place(canvas, (std::string("@") + peer_pictures_table_name).c_str(), &held);
    if (table < 0 || !held) throw std::runtime_error("The device peer has no picture stream");
    int stream = -1;   // the board's power rows come first
    for (int row = 0; row < nodus_headless_get_module_row_count(held, table); ++row) {
        GP_CanvasModuleRowInfo info{};
        char id[512]{};
        if (nodus_headless_get_module_row(held, table, row, &info, id, sizeof(id)) && std::string(id).starts_with("tcp_byte_stream")) stream = row;
    }
    if (stream < 0) throw std::runtime_error("The device peer's picture stream has no stream row");
    const int port = nodus_headless_declare_canvas_port(held, nodus_shell_link, 0, 1);
    const GP_CanvasEdgeDesc desc{table, GP_CANVAS_ROW_PORT_CONTACT_BASE + stream * GP_CANVAS_ROW_PORT_STRIDE + 2,
                                 nodus_headless_canvas_root_module(held), port};
    const NodusHeadlessFifoConfig fifo{4, 4, 0, -1, 2, 0, 0};
    const auto edge = port < 0 ? -1 : nodus_headless_add_edge(held, &desc, 0);
    if (edge < 0 || !nodus_headless_configure_edge_fifo(held, edge, &fifo)) throw std::runtime_error("Cannot cable the shell's link port");
}

}  // namespace house_build
