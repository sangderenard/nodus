// Isolated hook packet regression. No graph is created or advanced by this test.
// Build directly: c++ -std=c++20 -I include tests/canvas_timing_snapshot_packet_test.cpp -o timing_snapshot_test
#include "canvas_timing_snapshot.h"

#include <cstdio>
#include <limits>

using namespace nodus::canvas_hook;

#define CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "FAILED line %d: %s\n", __LINE__, #condition); return 1; } } while (0)

int main() {
    const auto request = timing_request(909, true);
    RequestHead h;
    std::string text;
    const uint8_t* data = nullptr;
    CHECK(parse(request.data(), request.size(), h, text, data));
    CHECK(h.tag == 909 && h.a == 1 && h.module == -1 && valid_timing_request(h));
    h.a = 2;
    CHECK(is_timing_request(h) && !valid_timing_request(h));
    const auto observation = timing_request(17);
    CHECK(parse(observation.data(), observation.size(), h, text, data) && h.a == 0 && valid_timing_request(h));
    const auto ordinary = nodus::canvas_hook::request(Op::SetPaused, 18, 0, -1, 1, -1, "", nullptr, 0);
    CHECK(parse(ordinary.data(), ordinary.size(), h, text, data) && !is_timing_request(h));

    TimingSnapshot snapshot;
    snapshot.header.monotonic_ns = 1000000123ull;
    snapshot.header.flags = timing_measurement_enabled | timing_topology_partial;
    snapshot.canvases = {{-1, -1, -1, 2, 1000000125ull}, {0, 1, 0, 1, 1000000130ull}};
    TimingTable first;
    first.name = "gpu_worker_0"; first.head.canvas = 0; first.head.module = 0;
    first.head.uuid = 77; first.head.mode = 3; first.head.runs = 33; first.head.wall_seconds = 0.5;
    first.head.flags = timing_table_measured | timing_table_nested_unavailable;
    first.head.row_count = 1;
    TimingTable second;
    second.name = std::string(300, 'a') + " \"full identity\"";
    second.head.canvas = 0; second.head.module = 1; second.head.mode = 1; second.head.row_count = 1;
    TimingTable third;
    third.name = "library"; third.head.canvas = 1; third.head.module = 0; third.head.mode = -1;
    third.head.row_count = 2; third.head.flags = timing_table_paused;
    snapshot.tables = {first, second, third};
    snapshot.rows = {{{0,0,0,1,0,1,0}, "gpu_work_row_ver_1"},
                     {{0,1,0,1,0,1,0}, "nodus.canvas_row"},
                     {{1,0,0,0,0,0,0}, ""},
                     {{1,0,1,1,0,1,0}, "nodus.tensor.state.library"}};
    snapshot.edges.push_back({0,0,7,1,2,42});
    snapshot.wires.push_back({0,0,12001,1,0,12002,1});
    snapshot.wires.push_back({1,0,12003,-1,1,12004,0}); // outside observed subtree, unplugged

    Result result;
    result.op = uint32_t(Op::TimingSnapshot);
    result.tag = 909; result.status = 1; result.value = 3;
    std::vector<uint8_t> bytes;
    CHECK(encode_timing_snapshot(result, snapshot, bytes));
    Result reply;
    TimingSnapshot back;
    CHECK(decode_timing_snapshot(bytes.data(), bytes.size(), reply, back));
    CHECK(reply.magic == kResultMagic && reply.tag == 909 && reply.value == 3);
    CHECK(back.header.canvases == 2 && back.header.tables == 3 && back.header.rows == 4 &&
          back.header.edges == 1 && back.header.wires == 2);
    CHECK(back.header.monotonic_ns == snapshot.header.monotonic_ns && back.header.flags == snapshot.header.flags);
    CHECK(back.canvases[1].parent_canvas == 0 && back.canvases[1].parent_module == 1 &&
          back.canvases[1].monotonic_ns == 1000000130ull);
    CHECK(back.tables[0].head.mode == 3 && back.tables[0].head.uuid == 77 &&
          back.tables[0].head.runs == 33 && back.tables[0].head.wall_seconds == 0.5);
    CHECK(back.tables[0].head.flags == first.head.flags && back.tables[1].name == second.name);
    CHECK(back.tables[2].head.flags == timing_table_paused && back.rows[2].name.empty());
    CHECK(back.rows[3].name == snapshot.rows[3].name && back.edges[0].from_contact == 7);
    CHECK(back.wires[1].to_canvas == -1 && back.wires[1].plugged == 0);
    for (size_t n = 0; n < bytes.size(); ++n)
        CHECK(!decode_timing_snapshot(bytes.data(), n, reply, back));

    auto damaged = bytes;
    const uint32_t excessive = std::numeric_limits<uint32_t>::max();
    std::memcpy(damaged.data() + sizeof(Result) + offsetof(TimingHeader, rows), &excessive, sizeof(excessive));
    CHECK(!decode_timing_snapshot(damaged.data(), damaged.size(), reply, back));
    damaged = bytes;
    damaged.push_back(0);
    CHECK(!decode_timing_snapshot(damaged.data(), damaged.size(), reply, back));
    damaged = bytes;
    const int32_t invalid_module = 99;
    std::memcpy(damaged.data() + sizeof(Result) + sizeof(TimingHeader) + 2*sizeof(TimingCanvas) +
                offsetof(TimingTableHead, module), &invalid_module, sizeof(invalid_module));
    CHECK(!decode_timing_snapshot(damaged.data(), damaged.size(), reply, back));
    CHECK(reply.tag == 909 && back.tables.size() == 3);   // a refused frame never replaces last good state
    snapshot.tables[0].head.wall_seconds = std::numeric_limits<double>::quiet_NaN();
    CHECK(!encode_timing_snapshot(result, snapshot, damaged));
    std::puts("TimingSnapshot packet round-trip and rejection checks passed");
    return 0;
}
