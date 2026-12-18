// A machine asks its rack, over the ring: its ring card (ring_card.cpp) puts a canvas hook request on its stack,
// addressed to the rack's ring controller (ring_controller.cpp); the rack's canvas sets what it asked for.
// Usage: ring_controller_test <work dir>
#include "headless_rows.h"
#include "canvas_hook.h"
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

std::string card_id, controller_id;

// Machine 0's board: RING IN | unpack | ring card | pack | RING OUT, and a canvas IN port "desires" into the card.
void card_board(NodusHeadlessGraph* machine, uint64_t controller) {
    GP_CanvasModuleDesc desc{};
    desc.w = 420; desc.h = 320;
    std::snprintf(desc.label, sizeof(desc.label), "board");
    const int board = nodus_headless_add_module(machine, &desc);
    const GP_CanvasModuleRowDesc rows[5] = {{0, 0, 1, 0, nullptr}, {1, 0, 0, 1, unpack_id.c_str()},
                                            {1, 0, 0, 1, card_id.c_str()}, {1, 0, 0, 1, pack_id.c_str()},
                                            {2, 0, 1, 0, nullptr}};
    CHECK(board >= 0 && nodus_headless_set_module_rows(machine, board, rows, 5) &&
          nodus_headless_set_module_stack_contract(machine, board, 1));
    const uint32_t head[2] = {0x31444352u, 1};
    uint8_t state[16];
    std::memcpy(state, head, sizeof(head));
    std::memcpy(state + sizeof(head), &controller, sizeof(controller));
    CHECK(nodus_headless_set_row_state(machine, board, 2, state, sizeof(state)));
    const int in = nodus_headless_declare_canvas_port(machine, "ring_in", 1, 0);
    const int out = nodus_headless_declare_canvas_port(machine, "ring_out", 0, 0);
    const int desires = nodus_headless_declare_canvas_port(machine, "desires", 1, 0);
    const int root = nodus_headless_canvas_root_module(machine);
    const NodusHeadlessFifoConfig fifo = tensor_fifo();
    const int card_port = GP_CANVAS_ROW_PORT_CONTACT_BASE + 2 * GP_CANVAS_ROW_PORT_STRIDE + 0;
    const GP_CanvasEdgeDesc into{root, in, board, 0}, back{board, 1, root, out}, want{root, desires, board, card_port};
    for (const auto& e : {into, back, want}) {
        const int32_t i = nodus_headless_add_edge(machine, &e, 0);
        CHECK(i >= 0 && nodus_headless_configure_edge_fifo(machine, i, &fifo));
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: ring_controller_test <work dir>\n"); return 2; }
    const fs::path work = fs::path(argv[1]) / ("ring_controller_test_" + std::to_string(std::time(nullptr)));
    fs::create_directories(work);
    const fs::path lib = work / "module_library";
    pack_id = headless_rows::build_named("stack_pack", lib);
    unpack_id = headless_rows::build_named("stack_unpack", lib);
    row_id = headless_rows::build_named("canvas_row", lib);
    card_id = headless_rows::build_named("ring_card", lib);
    controller_id = headless_rows::build_named("ring_controller", lib);
    count_id = headless_rows::build(fs::path(NODUS_REPO_ROOT) / "tests" / "rows" / "stack_count_row.cpp", lib);
    if (pack_id.empty() || unpack_id.empty() || row_id.empty() || card_id.empty() || controller_id.empty() ||
        count_id.empty()) {
        std::printf("FAIL a row did not build\n");
        return 1;
    }
    NodusHeadlessGraph* room = nodus_headless_create();
    nodus_headless_set_scheduler_mode(room, 1);
    const int rack = nodus_headless_add_rack(room, "rack", 2, unpack_id.c_str(), row_id.c_str(), pack_id.c_str());
    CHECK(rack >= 0 && nodus_headless_get_module_row_count(room, rack) == 7);
    const uint64_t controller = nodus_headless_row_address(room, rack, 4);
    CHECK(controller != 0);
    const auto state = row_state(kEmptyCanvas);
    NodusHeadlessGraph* m[2] = {};
    for (int k = 0; k < 2; ++k) {
        CHECK(nodus_headless_set_row_state(room, rack, k + 2, state.data(), state.size()));
        m[k] = nodus_headless_row_canvas(room, rack, k + 2);
    }
    card_board(m[0], controller);
    convert(m[1]);
    const NodusHeadlessFifoConfig fifo = tensor_fifo();
    CHECK(nodus_headless_declare_input_port_ex(room, "ri", rack, 0, &fifo));
    CHECK(nodus_headless_declare_output_port_ex(room, "ro", rack, 1, &fifo, 1));
    int32_t setting = -1;
    uint64_t report[3] = {};
    CHECK(nodus_headless_get_port_empty(room, rack, 0, &setting, report) && setting == nodus::kPortEmptySkip);

    std::vector<uint32_t> got;
    int tick = 0;
    for (uint32_t v : {5u, 10u, 20u, 30u}) {
        if (tick == 1) {   // machine 0 wants its rack's RING IN to hold when empty
            const auto req = nodus::canvas_hook::request(nodus::canvas_hook::Op::SetPortEmpty, 1, -1, -1, 0,
                                                         nodus::kPortEmptyHold, "", nullptr, 0);
            const uint64_t shape[1] = {req.size()};
            const uint64_t t = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
            CHECK(t && nodus_tensor_write(t, 0, req.data(), req.size()) == static_cast<int64_t>(req.size()));
            CHECK(nodus_headless_canvas_port_publish(m[0], "desires", &t, sizeof(t)));
        }
        const uint64_t t = packed_of(v);
        CHECK(nodus_headless_push_token(room, "ri", &t, sizeof(t)));
        nodus_headless_step(room, kDt);
        ++tick;
        uint64_t out = 0;
        size_t w = 0;
        if (nodus_headless_pull_token(room, "ro", &out, sizeof(out), &w) && w == sizeof(out) && out) {
            const auto values = values_of(out);
            got.insert(got.end(), values.begin(), values.end());
        }
    }
    CHECK(nodus_headless_get_port_empty(room, rack, 0, &setting, report) && setting == nodus::kPortEmptyHold);
    std::printf("%s machine 0's card asked over the ring; the rack's canvas set RING IN to hold\n",
                setting == nodus::kPortEmptyHold ? "ok  " : "FAIL");
    std::printf("     through the rack:");
    for (auto v : got) std::printf(" %u", v);
    std::printf("  (machine 1 counts; it skips the tick the request passes it)\n");
    CHECK(got.size() == 4 && got[0] == 6 && got[2] == 21 && got[3] == 31);
    nodus_headless_destroy(room);
    std::printf("%d failures\n", failures);
    return failures ? 1 : 0;
}
