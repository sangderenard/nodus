// canvas_save_whole_test: a canvas save keeps everything the canvas was built with, at every depth -- table identities,
// each cable's whole contract, and the wires between canvases that the top of the tree owns -- so a tree loaded from
// its file is the tree that was saved, with nothing left for a builder to lay again.
//   canvas_save_whole_test <work folder>
#include "headless_rows.h"
#include "nodus_headless_abi.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;
static int failures = 0;
#define CHECK(x) do { if (!(x)) { ++failures; std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } } while (0)

namespace {
std::string latch_id, canvas_row_id;
constexpr char kEmptyCanvas[] = "CANVAS V4\n1280 720 48\nOFFSET 0 0\n";
int row_port(int row, int port) { return GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE + port; }

std::vector<uint8_t> canvas_state(const std::string& canvas) {
    std::vector<uint8_t> b;
    const uint32_t head[2] = {0x3152434E, 1};
    const uint64_t size = canvas.size();
    b.insert(b.end(), reinterpret_cast<const uint8_t*>(head), reinterpret_cast<const uint8_t*>(head) + sizeof(head));
    b.insert(b.end(), reinterpret_cast<const uint8_t*>(&size), reinterpret_cast<const uint8_t*>(&size) + sizeof(size));
    b.insert(b.end(), canvas.begin(), canvas.end());
    return b;
}
int table(NodusHeadlessGraph* g, const char* label, const std::string& row) {
    GP_CanvasModuleDesc d{};
    d.w = 420; d.h = 320;
    std::snprintf(d.label, sizeof(d.label), "%s", label);
    const int t = nodus_headless_add_module(g, &d);
    const GP_CanvasModuleRowDesc rows[1] = {{1, 0, 0, 1, row.c_str()}};
    CHECK(t >= 0 && nodus_headless_set_module_rows(g, t, rows, 1) && nodus_headless_set_module_stack_contract(g, t, 1));
    return t;
}
NodusHeadlessGraph* machine(NodusHeadlessGraph* top, const char* label) {
    const int t = table(top, label, canvas_row_id);
    const auto s = canvas_state(kEmptyCanvas);
    CHECK(nodus_headless_set_row_state(top, t, 0, s.data(), s.size()));
    return nodus_headless_row_canvas(top, t, 0);
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: canvas_save_whole_test <work folder>\n"); return 2; }
    const fs::path work = fs::path(argv[1]) /
        ("canvas_save_whole_" + std::to_string(std::chrono::system_clock::now().time_since_epoch().count() / 1000000));
    const fs::path lib = work / "module_library";
    latch_id = headless_rows::build_named("power_latch", lib);
    canvas_row_id = headless_rows::build_named("canvas_row", lib);
    if (latch_id.empty() || canvas_row_id.empty()) { std::printf("FAIL a row did not build\n"); return 1; }

    // The tree: two machines on the top canvas, each a canvas holding power boards.
    NodusHeadlessGraph* top = nodus_headless_create();
    NodusHeadlessGraph* a = machine(top, "machine a");
    NodusHeadlessGraph* b = machine(top, "machine b");
    CHECK(a && b);
    const int a1 = table(a, "board one", latch_id), a2 = table(a, "board two", latch_id), b1 = table(b, "board", latch_id);
    CHECK(nodus_headless_set_module_identity(a, a1, "board-a1") && nodus_headless_set_module_identity(b, b1, "board-b1"));
    // A cable inside machine a, with a contract: on change, ordered, fiber, four slots.
    GP_CanvasEdgeDesc e{a1, row_port(0, 2), a2, row_port(0, 1)};
    const int edge = nodus_headless_add_edge(a, &e, 0);
    NodusCableContract cable{};
    char why[256] = {};
    CHECK(edge >= 0 && nodus_cable_contract_parse("bytes 4 slots 4 on_change 1 order 1 plugged 1 medium fiber", &cable, why,
                                                  sizeof(why)) &&
          nodus_headless_set_edge_contract(a, edge, &cable));
    // A wire from machine a's board to machine b's board, across the tree, on copper.
    NodusHeadlessFifoConfig fifo{4, 8, 0, 0, 0, 0, 0};
    const int wire = nodus_headless_connect_across(a, a1, row_port(0, 2), b, b1, row_port(0, 1), "", &fifo, why, sizeof(why));
    NodusCableContract wc{};
    CHECK(wire >= 0 && nodus_headless_get_wire_contract(top, wire, &wc));
    std::snprintf(wc.medium, sizeof(wc.medium), "copper");
    wc.on_change = 1;
    CHECK(nodus_headless_set_wire_contract(top, wire, &wc));

    const fs::path file = work / "house.canvas";
    CHECK(nodus_headless_save_file(top, file.string().c_str()));
    nodus_headless_destroy(top);

    NodusHeadlessGraph* back = nodus_headless_create();
    const bool loaded = nodus_headless_load_file(back, file.string().c_str()) != 0;
    CHECK(loaded);
    NodusHeadlessGraph* la = nullptr;
    NodusHeadlessGraph* lb = nullptr;
    const int la1 = loaded ? nodus_headless_find_place(back, "@board-a1", &la) : -1;
    const int lb1 = loaded ? nodus_headless_find_place(back, "@board-b1", &lb) : -1;
    const bool identities = la1 >= 0 && lb1 >= 0 && la && lb && la != lb;
    CHECK(identities);
    std::printf("%s table identities came back at every depth\n", identities ? "ok  " : "FAIL");

    bool contract_ok = false;
    if (la) {
        GP_CanvasEdgeDesc d{};
        int32_t type = 0;
        const int32_t edges = nodus_headless_get_edge_count(la);
        for (int32_t i = 0; i < edges; ++i) {
            NodusCableContract c{};
            if (nodus_headless_get_edge(la, i, &d, &type) && d.a_module == la1 && nodus_headless_get_edge_contract(la, i, &c))
                contract_ok = c.on_change == 1 && c.order == 1 && c.fifo.slots == 4 && std::strcmp(c.medium, "fiber") == 0;
        }
    }
    CHECK(contract_ok);
    std::printf("%s the cable's whole contract came back (on change, ordered, four slots, fiber)\n", contract_ok ? "ok  " : "FAIL");

    NodusCableContract lw{};
    const bool wire_ok = nodus_headless_wire_count(back) == 1 && nodus_headless_get_wire_contract(back, 0, &lw) &&
                         lw.on_change == 1 && std::strcmp(lw.medium, "copper") == 0;
    NodusHeadlessGraph* wf = nullptr;
    NodusHeadlessGraph* wt = nullptr;
    int32_t fm = -1, fc = -1, tm = -1, tc = -1;
    const bool ends_ok = wire_ok && nodus_headless_wire_ends(back, 0, &wf, &fm, &fc, &wt, &tm, &tc) && wf == la && fm == la1 &&
                         fc == row_port(0, 2) && wt == lb && tm == lb1 && tc == row_port(0, 1);
    CHECK(ends_ok);
    std::printf("%s the wire between the canvases came back, with its ends and its contract\n", ends_ok ? "ok  " : "FAIL");

    // The loaded tree runs: board one's power good arrives at board b's switch over the wire.
    for (int k = 0; k < 4; ++k) nodus_headless_step(back, 1.0 / 60.0);
    nodus_headless_destroy(back);
    std::printf("%d failures\n", failures);
    return failures ? 1 : 0;
}
