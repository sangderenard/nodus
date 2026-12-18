// The clock on the IBM ring (docs/TIME_AND_DT.md): a master clock machine's ring_clock chip sends timing contracts
// down its rack to a machine's timing mezzanine (ring_timing), which hands them down its ribbon to a timing card
// (timing_gate). The card applies them as its own table's Nodus settings: the skip count, set through the canvas hook;
// a pause held at the gate; a frequency gate on the system's own clock. The tick and its dt are never touched. A
// machine never sent to keeps its own settings; the clock's hook request sets a port deep inside a machine; a table's
// skip count and pause are saved with its canvas.
// Usage: ring_clock_test <work dir>
#include "headless_rows.h"
#include "canvas_hook.h"
#include "ring_clock.h"
#include "nodus_headless_abi.h"
#include "stack_pack.h"
#include "port_empty.h"
#include "value_types.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <cstdio>
#include <cstring>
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

#include <cmath>
std::string clock_id, timing_id, gate_id, tally_id, controller_id;
using nodus::ring_clock::Contract;

int add_edge(NodusHeadlessGraph* g, GP_CanvasEdgeDesc e, const NodusHeadlessFifoConfig& fifo) {
    const int32_t i = nodus_headless_add_edge(g, &e, 0);
    CHECK(i >= 0 && nodus_headless_configure_edge_fifo(g, i, &fifo));
    return i;
}
NodusHeadlessFifoConfig bytes_fifo(int bytes) { return NodusHeadlessFifoConfig{bytes, 64, 0, 0, 0, 0, 0}; }
int row_port(int row, int port) { return GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE + port; }

int add_table(NodusHeadlessGraph* g, const char* label, const GP_CanvasModuleRowDesc* rows, int n) {
    GP_CanvasModuleDesc desc{};
    desc.w = 420; desc.h = 320;
    std::snprintf(desc.label, sizeof(desc.label), "%s", label);
    const int t = nodus_headless_add_module(g, &desc);
    CHECK(t >= 0 && nodus_headless_set_module_rows(g, t, rows, n) && nodus_headless_set_module_stack_contract(g, t, 1));
    return t;
}

// A machine's ring board: RING IN | unpack | <chip> | pack | RING OUT, on the machine's ring_in and ring_out.
int ring_board(NodusHeadlessGraph* machine, const std::string& chip) {
    const GP_CanvasModuleRowDesc rows[5] = {{0, 0, 1, 0, nullptr}, {1, 0, 0, 1, unpack_id.c_str()},
                                            {1, 0, 0, 1, chip.c_str()}, {1, 0, 0, 1, pack_id.c_str()},
                                            {2, 0, 1, 0, nullptr}};
    const int board = add_table(machine, "ring board", rows, 5);
    const int in = nodus_headless_declare_canvas_port(machine, "ring_in", 1, 0);
    const int out = nodus_headless_declare_canvas_port(machine, "ring_out", 0, 0);
    const int root = nodus_headless_canvas_root_module(machine);
    add_edge(machine, {root, in, board, 0}, tensor_fifo());
    add_edge(machine, {board, 1, root, out}, tensor_fifo());
    return board;
}

struct Timed { int ring = -1, work = -1; };
// A timed machine: its mezzanine on its ring board, and a work table timed by a timing card: timing_gate | run_tally.
// The mezzanine's ribbon goes to the card; each has its own hook port; the system's own clock comes in on "sysclock";
// the tally goes out on "runs".
Timed timed(NodusHeadlessGraph* machine) {
    Timed t;
    t.ring = ring_board(machine, timing_id);
    const GP_CanvasModuleRowDesc rows[2] = {{1, 0, 0, 1, gate_id.c_str()}, {1, 0, 0, 1, tally_id.c_str()}};
    t.work = add_table(machine, "work", rows, 2);
    const int root = nodus_headless_canvas_root_module(machine);
    const int ring_hooks = nodus_headless_declare_canvas_port(machine, "hooks", 2, 0);
    const int gate_hooks = nodus_headless_declare_canvas_port(machine, "gate_hooks", 2, 0);
    const int sysclock = nodus_headless_declare_canvas_port(machine, "sysclock", 1, 0);
    const int runs = nodus_headless_declare_canvas_port(machine, "runs", 0, 0);
    add_edge(machine, {t.ring, row_port(2, 0), t.work, row_port(0, 0)}, bytes_fifo(sizeof(Contract)));
    add_edge(machine, {t.ring, row_port(2, 1), root, ring_hooks}, tensor_fifo());
    add_edge(machine, {root, ring_hooks, t.ring, row_port(2, 2)}, tensor_fifo());
    add_edge(machine, {t.work, row_port(0, 1), root, gate_hooks}, tensor_fifo());
    add_edge(machine, {root, gate_hooks, t.work, row_port(0, 2)}, tensor_fifo());
    add_edge(machine, {root, sysclock, t.work, row_port(0, 3)}, bytes_fifo(sizeof(double)));
    add_edge(machine, {t.work, row_port(1, 0), root, runs}, bytes_fifo(sizeof(uint32_t)));
    return t;
}

void dispense(NodusHeadlessGraph* clock_machine, uint64_t address, const void* payload, size_t bytes) {
    std::vector<uint8_t> b(8 + bytes);
    std::memcpy(b.data(), &address, 8);
    std::memcpy(b.data() + 8, payload, bytes);
    const uint64_t shape[1] = {b.size()};
    const uint64_t t = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
    CHECK(t && nodus_tensor_write(t, 0, b.data(), b.size()) == static_cast<int64_t>(b.size()));
    CHECK(nodus_headless_canvas_port_publish(clock_machine, "contracts", &t, sizeof(t)));
}

int runs(NodusHeadlessGraph* machine) {
    int n = 0;
    for (;;) {
        uint32_t v = 0;
        size_t w = 0;
        if (!nodus_headless_canvas_port_consume(machine, "runs", &v, sizeof(v), &w) || w != sizeof(v)) break;
        ++n;
    }
    return n;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: ring_clock_test <work dir>\n"); return 2; }
    const fs::path work = fs::path(argv[1]) / ("ring_clock_test_" + std::to_string(std::time(nullptr)));
    fs::create_directories(work);
    const fs::path lib = work / "module_library";
    pack_id = headless_rows::build_named("stack_pack", lib);
    unpack_id = headless_rows::build_named("stack_unpack", lib);
    row_id = headless_rows::build_named("canvas_row", lib);
    clock_id = headless_rows::build_named("ring_clock", lib);
    timing_id = headless_rows::build_named("ring_timing", lib);
    gate_id = headless_rows::build_named("timing_gate", lib);
    controller_id = headless_rows::build_named("ring_controller", lib);   // a rack is addressed once the ring has one
    tally_id = headless_rows::build(fs::path(NODUS_REPO_ROOT) / "tests" / "rows" / "run_tally_row.cpp", lib);
    if (pack_id.empty() || unpack_id.empty() || row_id.empty() || clock_id.empty() || timing_id.empty() ||
        gate_id.empty() || tally_id.empty() || controller_id.empty()) {
        std::printf("FAIL a row did not build\n");
        return 1;
    }
    NodusHeadlessGraph* room = nodus_headless_create();
    nodus_headless_set_scheduler_mode(room, 1);
    const int rack = nodus_headless_add_rack(room, "rack", 3, unpack_id.c_str(), row_id.c_str(), pack_id.c_str());
    CHECK(rack >= 0);
    const auto state = row_state(kEmptyCanvas);
    NodusHeadlessGraph* m[3] = {};
    for (int k = 0; k < 3; ++k) {
        CHECK(nodus_headless_set_row_state(room, rack, k + 2, state.data(), state.size()));
        m[k] = nodus_headless_row_canvas(room, rack, k + 2);
        nodus_headless_set_scheduler_mode(m[k], 1);
    }
    // Machine 0 is the master clock; machines 1 and 2 are timed; only machine 1 is ever sent to.
    const int clock_board = ring_board(m[0], clock_id);
    const int contracts = nodus_headless_declare_canvas_port(m[0], "contracts", 1, 0);
    add_edge(m[0], {nodus_headless_canvas_root_module(m[0]), contracts, clock_board, row_port(2, 0)}, tensor_fifo());
    const Timed t1 = timed(m[1]);
    const Timed t2 = timed(m[2]);
    const uint64_t machine1 = nodus_headless_row_address(room, rack, 3);
    CHECK(machine1 != 0);
    const NodusHeadlessFifoConfig fifo = tensor_fifo();
    CHECK(nodus_headless_declare_input_port_ex(room, "ri", rack, 0, &fifo));
    CHECK(nodus_headless_declare_output_port_ex(room, "ro", rack, 1, &fifo, 1));
    double system_seconds = 0.0, system_step = 0.0;   // machine 1's own system clock, when it keeps one
    const auto step = [&](int n) {
        for (int k = 0; k < n; ++k) {
            const uint64_t t = packed_of(1);
            CHECK(nodus_headless_push_token(room, "ri", &t, sizeof(t)));
            if (system_step > 0.0) {
                system_seconds += system_step;
                CHECK(nodus_headless_canvas_port_publish(m[1], "sysclock", &system_seconds, sizeof(system_seconds)));
            }
            nodus_headless_step(room, kDt);
            uint64_t out = 0;
            size_t w = 0;
            while (nodus_headless_pull_token(room, "ro", &out, sizeof(out), &w) && w == sizeof(out) && out)
                nodus_tensor_destroy(out);
        }
    };
    const auto skip_of = [](NodusHeadlessGraph* g, int t) {
        int32_t c = -1;
        return nodus_headless_get_module_exec_skip_count(g, t, &c) ? c : -1;
    };

    step(30);
    int r1 = runs(m[1]), r2 = runs(m[2]);
    CHECK(r1 >= 28 && r2 >= 28);
    std::printf("%s before any contract both work tables run every tick (%d and %d of 30)\n",
                r1 >= 28 && r2 >= 28 ? "ok  " : "FAIL", r1, r2);

    Contract c{};
    c.skip_count = 2;
    dispense(m[0], machine1, &c, sizeof(c));
    step(10);
    runs(m[1]); runs(m[2]);
    step(60);
    r1 = runs(m[1]); r2 = runs(m[2]);
    CHECK(skip_of(m[1], t1.work) == 2 && skip_of(m[2], t2.work) == 0 && r1 >= 18 && r1 <= 22 && r2 >= 58);
    std::printf("%s skip count 2 became machine 1's table's own Nodus skip count: %d runs in 60 ticks; machine 2 "
                "untouched, %d runs\n", skip_of(m[1], t1.work) == 2 && r1 >= 18 && r1 <= 22 ? "ok  " : "FAIL", r1, r2);

    c.skip_count = 0;
    c.paused = 1;
    dispense(m[0], machine1, &c, sizeof(c));
    step(10);
    runs(m[1]);
    step(30);
    r1 = runs(m[1]);
    c.paused = 0;
    dispense(m[0], machine1, &c, sizeof(c));
    step(10);
    runs(m[1]);
    step(30);
    const int resumed = runs(m[1]);
    CHECK(r1 == 0 && resumed >= 28);
    std::printf("%s paused held the table at its gate (%d runs), and the next contract let it go (%d of 30)\n",
                r1 == 0 && resumed >= 28 ? "ok  " : "FAIL", r1, resumed);

    // The system's own clock runs at a tenth of a second a tick; a 2 Hz frequency gate runs the table once per half
    // second of it, every 5 ticks, at its own step.
    c.frequency_hz = 2.0;
    c.synchronize = 1;
    system_step = 0.1;
    dispense(m[0], machine1, &c, sizeof(c));
    step(10);
    runs(m[1]);
    step(60);
    r1 = runs(m[1]);
    CHECK(r1 >= 11 && r1 <= 13);
    std::printf("%s a 2 Hz gate on the system's own clock (0.1 s a tick) ran the table %d times in 60 ticks\n",
                r1 >= 11 && r1 <= 13 ? "ok  " : "FAIL", r1);

    // A setting deep inside machine 1, from the clock: its ring board's RING IN set to hold, through its own canvas.
    const auto req = nodus::canvas_hook::request(nodus::canvas_hook::Op::SetPortEmpty, 1, t1.ring, -1, 0,
                                                 nodus::kPortEmptyHold, "", nullptr, 0);
    dispense(m[0], machine1, req.data(), req.size());
    step(6);
    int32_t setting = -1;
    uint64_t report[3] = {};
    CHECK(nodus_headless_get_port_empty(m[1], t1.ring, 0, &setting, report) && setting == nodus::kPortEmptyHold);
    std::printf("%s the clock set a port inside machine 1 through the ring and the machine's own canvas\n",
                setting == nodus::kPortEmptyHold ? "ok  " : "FAIL");
    nodus_headless_destroy(room);

    // A machine added to a rack after it was made: it goes after the last machine, ahead of the ring controller.
    {
        NodusHeadlessGraph* g = nodus_headless_create();
        const int r = nodus_headless_add_rack(g, "late-rack", 1, unpack_id.c_str(), row_id.c_str(), pack_id.c_str());
        char error[256] = {};
        const int added = nodus_headless_add_rack_machine(g, r, row_id.c_str(), error, sizeof(error));
        CHECK(r >= 0 && added == 3 && nodus_headless_get_module_row_count(g, r) == 7);
        CHECK(nodus_headless_set_row_state(g, r, added, state.data(), state.size()) &&
              nodus_headless_row_canvas(g, r, added) != nullptr && nodus_headless_row_address(g, r, added) != 0);
        std::printf("%s a machine added to a made rack is row %d of 7, addressed, holding its canvas %s\n",
                    added == 3 ? "ok  " : "FAIL", added, error);
        nodus_headless_destroy(g);
    }

    // A table's skip count and pause are saved with its canvas.
    {
        NodusHeadlessGraph* g = nodus_headless_create();
        const GP_CanvasModuleRowDesc rows[1] = {{1, 0, 0, 1, tally_id.c_str()}};
        const int a = add_table(g, "a", rows, 1);
        const int b = add_table(g, "b", rows, 1);
        CHECK(nodus_headless_set_module_exec_skip_count(g, a, 3) && nodus_headless_set_module_paused(g, b, 1));
        const std::string path = (work / "saved.canvas").string();
        CHECK(nodus_headless_save_file(g, path.c_str()));
        nodus_headless_destroy(g);
        NodusHeadlessGraph* h = nodus_headless_create();
        CHECK(nodus_headless_load_file(h, path.c_str()));
        int32_t pa = -1, pb = -1;
        CHECK(nodus_headless_get_module_paused(h, a, &pa) && nodus_headless_get_module_paused(h, b, &pb));
        const bool ok = skip_of(h, a) == 3 && skip_of(h, b) == 0 && pa == 0 && pb == 1;
        CHECK(ok);
        std::printf("%s skip count and pause saved and loaded with the canvas (skip %d, paused %d)\n", ok ? "ok  " : "FAIL",
                    skip_of(h, a), pb);
        nodus_headless_destroy(h);
    }
    std::printf("%d failures\n", failures);
    return failures ? 1 : 0;
}
