// A rack (nodus_headless_add_rack): RING IN | unpack | machine rows | pack | RING OUT, its stack straight down its
// machines. Three machines, each a canvas row:
//   - machines 0 and 2 are on the ring: their canvases declare ring_in and ring_out, and a board inside takes the stack
//     (Input | stack_unpack | stack_count | stack_pack | Output), adding one to the uint32 on top;
//   - machine 1 is not converted: its canvas has no ring ports, and the stack goes past it untouched.
// A packed stack [5] sent to RING IN comes back from RING OUT as [7], every tick, in order; a tick with nothing sent
// sends nothing. Then a canvas port refused: a machine whose ring_in is full is passed over.
// Usage: rack_ring_test <work dir>
#include "headless_rows.h"
#include "nodus_headless_abi.h"
#include "stack_pack.h"
#include "port_empty.h"
#include "value_types.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <cstdio>
#include <ctime>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

std::string pack_id, unpack_id, row_id, count_id;
const double kDt = 1.0 / 60.0;
constexpr char kEmptyCanvas[] = "CANVAS V4\n1280 720 48\nOFFSET 0 0\n";

NodusHeadlessFifoConfig tensor_fifo() {
    return NodusHeadlessFifoConfig{8, 8, 0, nodus_headless_abstract_tensor_type_id(), 2, 0, 0};
}

// The canvas row's saved state: "NCR1", version 1, then the canvas file (canvas_row.cpp).
std::vector<uint8_t> row_state(const std::string& canvas) {
    std::vector<uint8_t> b;
    const uint32_t head[2] = {0x3152434E, 1};
    const uint64_t size = canvas.size();
    b.insert(b.end(), reinterpret_cast<const uint8_t*>(head), reinterpret_cast<const uint8_t*>(head) + sizeof(head));
    b.insert(b.end(), reinterpret_cast<const uint8_t*>(&size), reinterpret_cast<const uint8_t*>(&size) + sizeof(size));
    b.insert(b.end(), canvas.begin(), canvas.end());
    return b;
}

// A machine on the ring: its canvas's ring ports and one board taking the stack through it.
void convert(NodusHeadlessGraph* machine) {
    GP_CanvasModuleDesc desc{};
    desc.w = 420; desc.h = 320;
    std::snprintf(desc.label, sizeof(desc.label), "board");
    const int board = nodus_headless_add_module(machine, &desc);
    const GP_CanvasModuleRowDesc rows[5] = {{0, 0, 1, 0, nullptr}, {1, 0, 0, 1, unpack_id.c_str()},
                                            {1, 0, 0, 1, count_id.c_str()}, {1, 0, 0, 1, pack_id.c_str()},
                                            {2, 0, 1, 0, nullptr}};
    CHECK(board >= 0 && nodus_headless_set_module_rows(machine, board, rows, 5) &&
          nodus_headless_set_module_stack_contract(machine, board, 1));
    const int in = nodus_headless_declare_canvas_port(machine, "ring_in", 1, 0);
    const int out = nodus_headless_declare_canvas_port(machine, "ring_out", 0, 0);
    const int root = nodus_headless_canvas_root_module(machine);
    CHECK(in >= 0 && out >= 0 && root >= 0);
    const NodusHeadlessFifoConfig fifo = tensor_fifo();
    const GP_CanvasEdgeDesc into{root, in, board, 0}, back{board, 1, root, out};
    const int32_t e1 = nodus_headless_add_edge(machine, &into, 0), e2 = nodus_headless_add_edge(machine, &back, 0);
    CHECK(e1 >= 0 && e2 >= 0 && nodus_headless_configure_edge_fifo(machine, e1, &fifo) &&
          nodus_headless_configure_edge_fifo(machine, e2, &fifo));
}

uint64_t packed_of(uint32_t value) {
    RawStackFrame f{};
    raw_stack_init_frame(f, 256);
    const ValueTypeId u32 = ValueTypeRegistry::global().builtin(VT_UINT32);
    raw_stack_push_known_type(f, &value, u32, sizeof(value));
    uint64_t t = 0;
    std::string why;
    CHECK(nodus::stack_pack::pack(f, t, why));
    raw_stack_free_mask(f);
    if (f.backend) gp_mem_backend_release(f.backend);
    return t;
}

std::vector<uint32_t> values_of(uint64_t packed) {
    RawStackFrame f{};
    raw_stack_init_frame(f, 256);
    std::string why;
    std::vector<uint32_t> out;
    const ValueTypeId u32 = ValueTypeRegistry::global().builtin(VT_UINT32);
    if (nodus::stack_pack::unpack(f, packed, why)) {
        uint32_t v = 0;
        while (raw_stack_pop_known_type(f, &v, u32, sizeof(v), true)) out.insert(out.begin(), v);
    }
    nodus_tensor_destroy(packed);
    raw_stack_free_mask(f);
    if (f.backend) gp_mem_backend_release(f.backend);
    return out;
}

void cases(const fs::path& work_dir) {
    NodusHeadlessGraph* room = nodus_headless_create();
    nodus_headless_set_scheduler_mode(room, 1);
    CHECK(nodus_headless_add_rack(room, "bad", 2, "no.such.row", row_id.c_str(), pack_id.c_str()) == -1);
    const int rack = nodus_headless_add_rack(room, "rack", 3, unpack_id.c_str(), row_id.c_str(), pack_id.c_str());
    CHECK(rack >= 0);
    std::vector<NodusHeadlessGraph*> machines;
    const auto state = row_state(kEmptyCanvas);
    for (int k = 0; k < 3; ++k) {
        CHECK(nodus_headless_set_row_state(room, rack, k + 2, state.data(), state.size()));
        machines.push_back(nodus_headless_row_canvas(room, rack, k + 2));
        CHECK(machines.back() != nullptr);
    }
    convert(machines[0]);
    convert(machines[2]);
    const NodusHeadlessFifoConfig fifo = tensor_fifo();
    CHECK(nodus_headless_declare_input_port_ex(room, "ri", rack, 0, &fifo));
    CHECK(nodus_headless_declare_output_port_ex(room, "ro", rack, 1, &fifo, 1));
    std::vector<uint32_t> got;
    for (uint32_t v : {5u, 10u, 0u, 20u}) {
        if (v) {
            const uint64_t t = packed_of(v);
            CHECK(nodus_headless_push_token(room, "ri", &t, sizeof(t)));
        }
        nodus_headless_step(room, kDt);
        for (;;) {
            uint64_t t = 0;
            size_t w = 0;
            if (!nodus_headless_pull_token(room, "ro", &t, sizeof(t), &w) || w != sizeof(t) || !t) break;
            const auto values = values_of(t);
            got.insert(got.end(), values.begin(), values.end());
        }
    }
    const std::vector<uint32_t> want{7, 12, 22};
    if (got != want) {
        std::printf("FAIL through the rack:");
        for (auto v : got) std::printf(" %u", v);
        std::printf(" (want 7 12 22)\n");
        ++failures;
    } else std::printf("ok   a stack through the rack, two machines on the ring and one not: 7 12 22\n");

    // Reinstalled lower: machine 0 (row 2) goes to the bottom (row 4). The stack's order is the rows' order, so it
    // reaches the machines in their new order with nothing re-wired; the machines and their canvases are the same.
    char why[256] = {};
    CHECK(nodus_headless_move_row(room, rack, 2, 4, why, sizeof(why)));
    CHECK(nodus_headless_row_canvas(room, rack, 4) == machines[0]);
    CHECK(nodus_headless_row_canvas(room, rack, 2) == machines[1]);
    CHECK(nodus_headless_row_canvas(room, rack, 3) == machines[2]);
    CHECK(!nodus_headless_move_row(room, rack, 0, 2, why, sizeof(why)));   // RING IN never moves
    CHECK(!nodus_headless_move_row(room, rack, 4, 6, why, sizeof(why)));   // nor does a machine pass RING OUT
    got.clear();
    for (uint32_t v : {30u, 40u}) {
        const uint64_t t = packed_of(v);
        CHECK(nodus_headless_push_token(room, "ri", &t, sizeof(t)));
        nodus_headless_step(room, kDt);
        uint64_t out = 0;
        size_t w = 0;
        if (nodus_headless_pull_token(room, "ro", &out, sizeof(out), &w) && w == sizeof(out) && out) {
            const auto values = values_of(out);
            got.insert(got.end(), values.begin(), values.end());
        }
    }
    if (got != std::vector<uint32_t>{32, 42}) {
        std::printf("FAIL after the move:");
        for (auto v : got) std::printf(" %u", v);
        std::printf(" (want 32 42)\n");
        ++failures;
    } else std::printf("ok   reinstalled lower, the stack follows the new order: 32 42\n");

    // A cable on a shifted machine's own port follows it. Machine 1 (now row 2) gets an OUT port "probe", plugged into
    // a sink table; moving machine 1 to row 3 re-lays the cable from row 3's port, with its contract.
    CHECK(nodus_headless_declare_canvas_port(machines[1], "probe", 0, 0) >= 0);
    nodus_headless_step(room, kDt);                          // the row takes up its canvas's new port
    GP_CanvasModuleDesc sd{};
    sd.w = 200; sd.h = 120;
    std::snprintf(sd.label, sizeof(sd.label), "sink");
    const int sink = nodus_headless_add_module(room, &sd);
    const GP_CanvasModuleRowDesc sink_rows[1] = {{0, 0, 1, 0, nullptr}};
    CHECK(sink >= 0 && nodus_headless_set_module_rows(room, sink, sink_rows, 1));
    const int from_port = GP_CANVAS_ROW_PORT_CONTACT_BASE + 2 * GP_CANVAS_ROW_PORT_STRIDE + 0;
    const GP_CanvasEdgeDesc probe{rack, from_port, sink, 0};
    const int32_t e = nodus_headless_add_edge(room, &probe, 0);
    const NodusHeadlessFifoConfig raw{8, 4, 0, 0, 0, 0, 0};
    CHECK(e >= 0 && nodus_headless_configure_edge_fifo(room, e, &raw));
    NodusCableContract before{};
    CHECK(nodus_headless_get_edge_contract(room, e, &before));
    before.empty = nodus::kPortEmptyHold;

    CHECK(nodus_headless_set_edge_contract(room, e, &before));
    const int32_t edges = nodus_headless_get_edge_count(room);
    CHECK(nodus_headless_move_row(room, rack, 2, 3, why, sizeof(why)));
    CHECK(nodus_headless_get_edge_count(room) == edges);
    bool found = false;
    for (int32_t k = 0; k < nodus_headless_get_edge_count(room); ++k) {
        GP_CanvasEdgeDesc d{};
        int32_t type = 0;
        if (!nodus_headless_get_edge(room, k, &d, &type) || d.b_module != sink) continue;
        NodusCableContract after{};
        found = d.a_module == rack && d.a_contact_idx == from_port + GP_CANVAS_ROW_PORT_STRIDE &&
                nodus_headless_get_edge_contract(room, k, &after) && after.empty == nodus::kPortEmptyHold;
    }
    CHECK(found);
    if (found) std::printf("ok   a cable on a moved machine's port is re-laid at its new row, contract kept\n");

    // A rack's save is the canvas's save: saved and loaded into a fresh canvas, it is the same rack -- its machines
    // in their order, their boards, its ring -- and the stack runs through it as before.
    const std::string file = (fs::path(work_dir) / "rack_room.canvas").string();
    CHECK(nodus_headless_save_file(room, file.c_str()));
    nodus_headless_destroy(room);
    NodusHeadlessGraph* again = nodus_headless_create();
    nodus_headless_set_scheduler_mode(again, 1);
    CHECK(nodus_headless_load_file(again, file.c_str()));
    int loaded = -1;
    for (int m = 0; m < nodus_headless_get_module_count(again); ++m) {
        GP_CanvasModuleDesc d{};
        if (nodus_headless_get_module_desc(again, m, &d) && std::string(d.label) == "rack") loaded = m;
    }
    CHECK(loaded >= 0 && nodus_headless_get_module_row_count(again, loaded) == 7);
    CHECK(nodus_headless_declare_input_port_ex(again, "ri", loaded, 0, &fifo));
    CHECK(nodus_headless_declare_output_port_ex(again, "ro", loaded, 1, &fifo, 1));
    got.clear();
    for (uint32_t v : {50u, 60u}) {
        const uint64_t t = packed_of(v);
        CHECK(nodus_headless_push_token(again, "ri", &t, sizeof(t)));
        nodus_headless_step(again, kDt);
        uint64_t out = 0;
        size_t w = 0;
        if (nodus_headless_pull_token(again, "ro", &out, sizeof(out), &w) && w == sizeof(out) && out) {
            const auto values = values_of(out);
            got.insert(got.end(), values.begin(), values.end());
        }
    }
    if (got != std::vector<uint32_t>{52, 62}) {
        std::printf("FAIL after save and load:");
        for (auto v : got) std::printf(" %u", v);
        std::printf(" (want 52 62)\n");
        ++failures;
    } else std::printf("ok   a rack saved and loaded is the same rack: 52 62\n");
    nodus_headless_destroy(again);
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: rack_ring_test <work dir>\n"); return 2; }
    const fs::path work = fs::path(argv[1]) / ("rack_ring_test_" + std::to_string(std::time(nullptr)));
    fs::create_directories(work);
    const fs::path lib = work / "module_library";
    pack_id = headless_rows::build_named("stack_pack", lib);
    unpack_id = headless_rows::build_named("stack_unpack", lib);
    row_id = headless_rows::build_named("canvas_row", lib);
    count_id = headless_rows::build(fs::path(NODUS_REPO_ROOT) / "tests" / "rows" / "stack_count_row.cpp", lib);
    if (pack_id.empty() || unpack_id.empty() || row_id.empty() || count_id.empty()) {
        std::printf("FAIL a row did not build\n");
        return 1;
    }
    cases(work);
    std::printf("%d failures\n", failures);
    return failures ? 1 : 0;
}
