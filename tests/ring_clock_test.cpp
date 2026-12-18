// The clock on the IBM ring: a master clock machine's ring_clock chip sends tick contracts, only on change, down its
// rack to a machine's timing mezzanine (ring_timing), whose clock then runs from the ticks the machine is granted;
// a machine never sent to stays quiet; a hook request from the clock sets a port deep inside the machine.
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
std::string clock_id, timing_id, controller_id;
using nodus::ring_clock::Contract;
using nodus::ring_clock::Sample;

int add_edge(NodusHeadlessGraph* g, GP_CanvasEdgeDesc e, const NodusHeadlessFifoConfig& fifo) {
    const int32_t i = nodus_headless_add_edge(g, &e, 0);
    CHECK(i >= 0 && nodus_headless_configure_edge_fifo(g, i, &fifo));
    return i;
}

// A machine's ring board: RING IN | unpack | <chip> | pack | RING OUT, on the machine's ring_in and ring_out.
int ring_board(NodusHeadlessGraph* machine, const std::string& chip) {
    GP_CanvasModuleDesc desc{};
    desc.w = 420; desc.h = 320;
    std::snprintf(desc.label, sizeof(desc.label), "ring board");
    const int board = nodus_headless_add_module(machine, &desc);
    const GP_CanvasModuleRowDesc rows[5] = {{0, 0, 1, 0, nullptr}, {1, 0, 0, 1, unpack_id.c_str()},
                                            {1, 0, 0, 1, chip.c_str()}, {1, 0, 0, 1, pack_id.c_str()},
                                            {2, 0, 1, 0, nullptr}};
    CHECK(board >= 0 && nodus_headless_set_module_rows(machine, board, rows, 5) &&
          nodus_headless_set_module_stack_contract(machine, board, 1));
    const int in = nodus_headless_declare_canvas_port(machine, "ring_in", 1, 0);
    const int out = nodus_headless_declare_canvas_port(machine, "ring_out", 0, 0);
    const int root = nodus_headless_canvas_root_module(machine);
    add_edge(machine, {root, in, board, 0}, tensor_fifo());
    add_edge(machine, {board, 1, root, out}, tensor_fifo());
    return board;
}

int chip_port(int port) { return GP_CANVAS_ROW_PORT_CONTACT_BASE + 2 * GP_CANVAS_ROW_PORT_STRIDE + port; }

// A timed machine: its mezzanine's ribbon out on the canvas port "clock", its hooks to the canvas's hook port.
int timed(NodusHeadlessGraph* machine) {
    const int board = ring_board(machine, timing_id);
    const int clock = nodus_headless_declare_canvas_port(machine, "clock", 0, 0);
    const int hooks = nodus_headless_declare_canvas_port(machine, "hooks", 2, 0);
    const int root = nodus_headless_canvas_root_module(machine);
    add_edge(machine, {board, chip_port(0), root, clock}, NodusHeadlessFifoConfig{sizeof(Sample), 16, 0, 0, 0, 0, 0});
    add_edge(machine, {board, chip_port(1), root, hooks}, tensor_fifo());
    add_edge(machine, {root, hooks, board, chip_port(2)}, tensor_fifo());
    return board;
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

std::vector<Sample> samples(NodusHeadlessGraph* machine) {
    std::vector<Sample> out;
    for (;;) {
        Sample s{};
        size_t w = 0;
        if (!nodus_headless_canvas_port_consume(machine, "clock", &s, sizeof(s), &w) || w != sizeof(s)) break;
        out.push_back(s);
    }
    return out;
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
    controller_id = headless_rows::build_named("ring_controller", lib);
    if (pack_id.empty() || unpack_id.empty() || row_id.empty() || clock_id.empty() || timing_id.empty() ||
        controller_id.empty()) {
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
    }
    // Machine 0 is the master clock; machines 1 and 2 have timing mezzanines; only machine 1 is ever sent to.
    const int clock_board = ring_board(m[0], clock_id);
    const int contracts = nodus_headless_declare_canvas_port(m[0], "contracts", 1, 0);
    add_edge(m[0], {nodus_headless_canvas_root_module(m[0]), contracts, clock_board, chip_port(0)}, tensor_fifo());
    const int board1 = timed(m[1]);
    timed(m[2]);
    const uint64_t machine1 = nodus_headless_row_address(room, rack, 3);
    CHECK(machine1 != 0);
    const NodusHeadlessFifoConfig fifo = tensor_fifo();
    CHECK(nodus_headless_declare_input_port_ex(room, "ri", rack, 0, &fifo));
    CHECK(nodus_headless_declare_output_port_ex(room, "ro", rack, 1, &fifo, 1));
    const auto step = [&](int n) {
        for (int k = 0; k < n; ++k) {
            const uint64_t t = packed_of(1);
            CHECK(nodus_headless_push_token(room, "ri", &t, sizeof(t)));
            nodus_headless_step(room, kDt);
            uint64_t out = 0;
            size_t w = 0;
            while (nodus_headless_pull_token(room, "ro", &out, sizeof(out), &w) && w == sizeof(out) && out)
                nodus_tensor_destroy(out);
        }
    };

    step(3);
    CHECK(samples(m[1]).empty() && samples(m[2]).empty());
    std::printf("ok   before any contract both machines' clocks are quiet\n");

    Contract c{};
    c.rate = 2.0;
    c.synchronize = 1.0;
    c.seconds = 100.0;
    dispense(m[0], machine1, &c, sizeof(c));
    step(6);
    auto s1 = samples(m[1]);
    CHECK(!s1.empty() && samples(m[2]).empty());
    bool sync_seen = false, rising = true;
    for (size_t k = 0; k < s1.size(); ++k) {
        if (s1[k].synchronize == 1.0) sync_seen = true;
        if (k && !(s1[k].seconds > s1[k - 1].seconds)) rising = false;
    }
    const double per_tick = s1.size() > 1 ? s1.back().seconds - s1[s1.size() - 2].seconds : 0.0;
    CHECK(sync_seen && rising && s1.front().seconds > 100.0 && s1.front().seconds < 100.1 &&
          std::fabs(per_tick - 2.0 * kDt) < 1e-6);
    std::printf("%s machine 1's clock from its contract: set to 100, then %.4f s a tick at rate 2; machine 2 quiet\n",
                failures ? "FAIL" : "ok  ", per_tick);

    // The same contract again is not sent: had it arrived, it would set the clock back to 100.
    const double before = s1.back().seconds;
    dispense(m[0], machine1, &c, sizeof(c));
    step(4);
    auto s2 = samples(m[1]);
    CHECK(!s2.empty() && s2.front().seconds > before && s2.back().seconds > before);
    std::printf("%s the same contract again is not sent (the clock was not set back)\n",
                !s2.empty() && s2.front().seconds > before ? "ok  " : "FAIL");

    // A changed contract is.
    c.rate = 0.5;
    c.seconds = 500.0;
    dispense(m[0], machine1, &c, sizeof(c));
    step(4);
    auto s3 = samples(m[1]);
    CHECK(!s3.empty() && s3.back().seconds > 500.0 && s3.back().seconds < 501.0 && s3.back().rate == 0.5);
    std::printf("%s a changed contract is sent: the clock at %.3f, rate %.1f\n", !s3.empty() &&
                s3.back().seconds > 500.0 ? "ok  " : "FAIL", s3.empty() ? 0.0 : s3.back().seconds,
                s3.empty() ? 0.0 : s3.back().rate);

    // A setting deep inside machine 1, from the clock: its ring board's RING IN set to hold, through its own canvas.
    const auto req = nodus::canvas_hook::request(nodus::canvas_hook::Op::SetPortEmpty, 1, board1, -1, 0,
                                                 nodus::kPortEmptyHold, "", nullptr, 0);
    dispense(m[0], machine1, req.data(), req.size());
    step(4);
    int32_t setting = -1;
    uint64_t report[3] = {};
    CHECK(nodus_headless_get_port_empty(m[1], board1, 0, &setting, report) && setting == nodus::kPortEmptyHold);
    std::printf("%s the clock set a port inside machine 1 through the ring and the machine's own canvas\n",
                setting == nodus::kPortEmptyHold ? "ok  " : "FAIL");

    nodus_headless_destroy(room);
    std::printf("%d failures\n", failures);
    return failures ? 1 : 0;
}
