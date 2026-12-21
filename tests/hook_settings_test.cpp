// The canvas hook port's settings operations (include/canvas_hook.h SetEdgeContract, SetPortEmpty, SetLoopback): a
// table asks its own canvas, on the edge that ends at the canvas's hook port, to change another table's settings, and
// the canvas applies them after its tick with its own operators. A request for the wrong table is refused.
//
//   requests (canvas IN) -> asker: Input | Output -> hooks (canvas HOOK)
//   data (canvas IN)     -> target: Input | Output
#include "canvas_hook.h"
#include "nodus_headless_abi.h"
#include "port_empty.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <cstdio>
#include <cstring>
#include <vector>

namespace {
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

NodusHeadlessFifoConfig tensor_fifo() {
    return NodusHeadlessFifoConfig{8, 8, 0, nodus_headless_abstract_tensor_type_id(), 2, 0, 0};
}

int table(NodusHeadlessGraph* g, const char* label) {
    GP_CanvasModuleDesc d{};
    d.w = 300; d.h = 200;
    std::snprintf(d.label, sizeof(d.label), "%s", label);
    const int m = nodus_headless_add_module(g, &d);
    const GP_CanvasModuleRowDesc rows[2] = {{0, 0, 1, 0, nullptr}, {2, 0, 1, 0, nullptr}};
    CHECK(m >= 0 && nodus_headless_set_module_rows(g, m, rows, 2) && nodus_headless_set_module_stack_contract(g, m, 1));
    return m;
}

void ask(NodusHeadlessGraph* g, nodus::canvas_hook::Op op, int32_t module, int32_t a, int32_t b, const void* data,
         size_t bytes, const std::string& text = "") {
    const auto req = nodus::canvas_hook::request(op, 7, module, -1, a, b, text, data, bytes);
    const uint64_t shape[1] = {req.size()};
    const uint64_t t = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
    CHECK(t && nodus_tensor_write(t, 0, req.data(), req.size()) == static_cast<int64_t>(req.size()));
    CHECK(nodus_headless_canvas_port_publish(g, "requests", &t, sizeof(t)));
    for (int k = 0; k < 3; ++k) nodus_headless_step(g, 1.0 / 60.0);
}
}  // namespace

int main() {
    NodusHeadlessGraph* g = nodus_headless_create();
    const int asker = table(g, "asker"), target = table(g, "target");
    const int requests = nodus_headless_declare_canvas_port(g, "requests", 1, 0);
    const int hooks = nodus_headless_declare_canvas_port(g, "hooks", 2, 0);
    const int data = nodus_headless_declare_canvas_port(g, "data", 1, 0);
    const int root = nodus_headless_canvas_root_module(g);
    const NodusHeadlessFifoConfig fifo = tensor_fifo();
    const GP_CanvasEdgeDesc e_req{root, requests, asker, 0}, e_hook{asker, 1, root, hooks}, e_data{root, data, target, 0};
    const int32_t a = nodus_headless_add_edge(g, &e_req, 0), b = nodus_headless_add_edge(g, &e_hook, 0),
                  c = nodus_headless_add_edge(g, &e_data, 0);
    CHECK(a >= 0 && b >= 0 && c >= 0 && nodus_headless_configure_edge_fifo(g, a, &fifo) &&
          nodus_headless_configure_edge_fifo(g, b, &fifo) && nodus_headless_configure_edge_fifo(g, c, &fifo));

    // Port empty: the target's Input contact 0 to hold.
    ask(g, nodus::canvas_hook::Op::SetPortEmpty, target, 0, nodus::kPortEmptyHold, nullptr, 0);
    int32_t setting = -1;
    uint64_t report[3] = {};
    CHECK(nodus_headless_get_port_empty(g, target, 0, &setting, report) && setting == nodus::kPortEmptyHold);
    std::printf("%s port empty set through the hook\n", setting == nodus::kPortEmptyHold ? "ok  " : "FAIL");

    // Loopback with a policy.
    NodusHeadlessLoopbackPolicy policy{1, 0, 5, 0.0};
    ask(g, nodus::canvas_hook::Op::SetLoopback, target, 1, 0, &policy, sizeof(policy));
    int32_t on = 0;
    NodusHeadlessLoopbackPolicy got{};
    CHECK(nodus_headless_get_module_stack_loopback(g, target, &on) && on == 1);
    CHECK(nodus_headless_get_module_loopback_policy(g, target, &got) && got.order == 1 && got.expire_ticks == 5);
    std::printf("%s loopback and its policy set through the hook\n", on == 1 && got.expire_ticks == 5 ? "ok  " : "FAIL");

    // The data edge's contract: on change, hold when empty.
    NodusCableContract contract{};
    CHECK(nodus_headless_get_edge_contract(g, c, &contract));
    contract.on_change = 1;
    contract.empty = nodus::kPortEmptyHold;
    ask(g, nodus::canvas_hook::Op::SetEdgeContract, target, c, 0, &contract, sizeof(contract));
    NodusCableContract now{};
    CHECK(nodus_headless_get_edge_contract(g, c, &now) && now.on_change == 1);
    std::printf("%s edge contract set through the hook\n", now.on_change == 1 ? "ok  " : "FAIL");

    // Refused: the same contract named for the wrong table (the asker does not read that edge).
    contract.on_change = 0;
    ask(g, nodus::canvas_hook::Op::SetEdgeContract, asker, c, 0, &contract, sizeof(contract));
    CHECK(nodus_headless_get_edge_contract(g, c, &now) && now.on_change == 1);
    std::printf("%s a contract for an edge the named table does not read is refused\n", now.on_change == 1 ? "ok  " : "FAIL");

    // A Free table: the hook switches it to Sequential for one tick, applies the request, and puts it back in Free.
    CHECK(nodus_headless_set_module_exec_mode(g, target, 3));
    for (int k = 0; k < 2; ++k) nodus_headless_step(g, 1.0 / 60.0);
    ask(g, nodus::canvas_hook::Op::SetPortEmpty, target, 0, nodus::kPortEmptySkip, nullptr, 0);
    int32_t mode = -1;
    CHECK(nodus_headless_get_port_empty(g, target, 0, &setting, report) && setting == nodus::kPortEmptySkip);
    CHECK(nodus_headless_get_module_exec_mode(g, target, &mode) && mode == 3);
    std::printf("%s a Free table's setting applied through the hook, and the table back in Free\n",
                setting == nodus::kPortEmptySkip && mode == 3 ? "ok  " : "FAIL");

    // A table can request a path policy while the path's worker is Free.
    // The requested policy has its own mode, independent of the asker's mode.
    const auto route = "\"\" " + std::to_string(c) + " 0 0 2 -2 0";
    ask(g, nodus::canvas_hook::Op::SetPathPolicy, -1, -1, -1, nullptr, 0, route);
    CHECK(nodus_headless_get_edge_contract(g, c, &now) && now.fifo.top_k == 0 && now.empty == 2);
    CHECK(nodus_headless_get_module_exec_mode(g, target, &mode) && mode == 0);
    const auto restore = "\"\" " + std::to_string(c) + " 0 0 4 -2 3";
    ask(g, nodus::canvas_hook::Op::SetPathPolicy, -1, -1, -1, nullptr, 0, restore);
    CHECK(nodus_headless_get_port_empty(g, target, 0, &setting, report) && setting == 4);
    CHECK(nodus_headless_get_module_exec_mode(g, target, &mode) && mode == 3);

    nodus_headless_destroy(g);
    std::printf("%d failures\n", failures);
    return failures ? 1 : 0;
}
