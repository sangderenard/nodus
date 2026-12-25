// output_room_test <keep_row library>: a table that runs when any of its inputs holds something (port_empty.h any) also
// runs when an output that had no room for its work has room again. Nothing new has to arrive.
//   the work in the row's own memory, and on a loopback stack that finishes old work first; pooled and Free;
//   with nothing refused the table does not run
#include "nodus_headless_abi.h"
#include "plugin_manager.h"
#include "port_empty.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %d %s\n", __LINE__, #c); ++failures; } } while (0)
static NodusHeadlessGraph* g;
static void step(int n) { for (int i = 0; i < n; ++i) { nodus_headless_step(g, 1. / 60.); std::this_thread::sleep_for(std::chrono::milliseconds(1)); } }
static uint64_t tensor(int v) {
    const uint64_t shape[1] = {1}, t = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
    const uint8_t b = uint8_t(v);
    nodus_tensor_write(t, 0, &b, 1);
    return t;
}
static int take(const char* port) {   // the byte that came, -1 none
    uint64_t h = 0;
    size_t n = 0;
    if (!nodus_headless_canvas_port_consume(g, port, &h, sizeof(h), &n) || !h) return -1;
    uint8_t b = 0;
    nodus_tensor_read(h, 0, &b, 1);
    nodus_tensor_destroy(h);
    return b;
}
static void give(const char* port, int v) { const uint64_t t = tensor(v); CHECK(nodus_headless_canvas_port_publish(g, port, &t, sizeof(t))); }

static void run(bool stack, int mode) {
    g = nodus_headless_create();
    const GP_CanvasModuleRowDesc in{0, 0, 1, 0, nullptr}, out{2, 0, 1, 0, nullptr}, row{1, 0, 0, 1, "keep_row"};
    GP_CanvasModuleDesc d{};
    d.w = 300; d.h = 200;
    std::snprintf(d.label, sizeof(d.label), "keeps");
    const int m = nodus_headless_add_module(g, &d);
    const std::vector<GP_CanvasModuleRowDesc> rows = stack ? std::vector<GP_CanvasModuleRowDesc>{in, out} : std::vector<GP_CanvasModuleRowDesc>{row};
    CHECK(m >= 0 && nodus_headless_set_module_rows(g, m, rows.data(), int(rows.size())) && nodus_headless_set_module_stack_contract(g, m, 1));
    const int from = stack ? 0 : GP_CANVAS_ROW_PORT_CONTACT_BASE, to = from + 1;
    const int given = nodus_headless_declare_canvas_port(g, "given", GP_CANVAS_PORT_IN, 0), sent = nodus_headless_declare_canvas_port(g, "sent", GP_CANVAS_PORT_OUT, 0);
    const int root = nodus_headless_canvas_root_module(g);
    const auto lay = [&](int a, int ac, int b, int bc, int slots) {
        const GP_CanvasEdgeDesc e{a, ac, b, bc};
        const NodusHeadlessFifoConfig fifo{8, slots, 0, nodus_headless_abstract_tensor_type_id(), 2, 0, 0};
        const int at = nodus_headless_add_edge(g, &e, 0);
        CHECK(at >= 0 && nodus_headless_configure_edge_fifo(g, at, &fifo));
    };
    lay(root, given, m, from, 8); lay(m, to, root, sent, 1);
    CHECK(nodus_headless_set_port_empty(g, m, from, nodus::kPortEmptyAny));
    if (stack) {
        NodusHeadlessLoopbackPolicy old_first{};
        old_first.wait = 1;
        CHECK(nodus_headless_set_module_stack_loopback(g, m, 1) &&
              nodus_headless_set_module_loopback_policy(g, m, &old_first));
    }
    CHECK(nodus_headless_set_module_exec_mode(g, m, mode));
    step(3);
    for (int round = 0; round < 5; ++round) {
        give("given", 10 + round);
        step(4);
        give("given", 20 + round);   // the one slot is taken: this one stays with the table
        step(8);
        CHECK(take("sent") == 10 + round);
        int came = -1;
        for (int k = 0; k < 40 && came < 0; ++k) { step(1); came = take("sent"); }
        CHECK(came == 20 + round);
        step(3);
        CHECK(take("sent") == -1);
    }
    int32_t setting = 0;
    uint64_t was[3] = {}, now[3] = {};
    CHECK(nodus_headless_get_port_empty(g, m, from, &setting, was));
    step(20);
    CHECK(nodus_headless_get_port_empty(g, m, from, &setting, now));
    if (mode != 3) CHECK(now[2] - was[2] == 20);   // it waited every tick: nothing owed, nothing run
    std::printf("%s, mode %d: %d failures so far\n", stack ? "on the stack" : "in the row", mode, failures);
    nodus_headless_destroy(g);
}

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    g = nodus_headless_create();
    char id[512] = {};
    CHECK(gp_plugin_load_from_path(argv[1], id, int(sizeof(id))));
    nodus_headless_destroy(g);
    for (const bool stack : {false, true}) for (const int mode : {0, 3}) run(stack, mode);
    std::printf("output_room_test: %d failures\n", failures);
    return failures ? 1 : 0;
}
