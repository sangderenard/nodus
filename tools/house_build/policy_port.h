#pragma once
// The running house's graph policy port (graph_policy.h): one TCP byte-stream row on the root canvas, its records
// carried to the canvas's hook port and the answers back. Loopback only; no gateway lists it.
#include "canvas_abi.h"
#include "nodus_headless_abi.h"
#include "port_empty.h"
#include "tcp_byte_stream_tool.h"

#include <cstdint>
#include <stdexcept>
#include <string>

namespace house_build {

inline constexpr const char* policy_table_name = "Graph policy port";

inline nodus::net::TcpByteStreamConfig policy_stream_config() {
    nodus::net::TcpByteStreamConfig config;
    config.id = "tcp_byte_stream";
    config.port = 18830;
    config.reconnectable = true;
    config.maximum_frame_bytes = 16u * 1024u * 1024u;
    config.pending_frames = 4;
    config.send_bytes = -1;
    config.receive_bytes = -1;
    return config;
}

// `row` is the table's configured tcp_byte_stream row.
inline void connect_policy_port(NodusHeadlessGraph* top, int table, int row) {
    const auto contact = [&](int pin) { return GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE + pin; };
    const int port = nodus_headless_declare_canvas_port(top, "graph_policy", GP_CANVAS_PORT_HOOK, 0);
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

}  // namespace house_build
