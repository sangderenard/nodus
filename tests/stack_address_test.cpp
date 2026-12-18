// Row addressing on a table's stack (include/stack_address.h).
//
// A table Input(pay u32, adr row_address) | K stack_count rows | Output: each stack_count row that runs adds one to the
// payload, so the payload that leaves says which rows ran.
//   - addressing off, payload alone: every row runs (K);
//   - addressing on, payload alone: every row runs (K): no address, no change;
//   - addressing on, an address of row j: only row j runs (1), the address is taken off; delivered 1, skipped j-1;
//   - the broadcast address: every row runs (K), the address leaves on top;
//   - an address no row answers to: no row runs (0), the address leaves on top and is counted unclaimed;
//   - addresses follow the table's identity and rows; a row's address set by hand is kept; saving keeps them all;
//   - packed: a stack addressed to a row of another table crosses in one tensor (stack_pack / stack_unpack) and is
//     delivered there.
// Profile: the same table of K rows run many ticks with addressing off, on with no address, and on with an address to
// the last row, the time per tick printed for each.
// Usage: stack_address_test <work dir>
#include "headless_rows.h"
#include "nodus_headless_abi.h"
#include "stack_address.h"
#include "value_types.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

std::string count_id, pack_id, unpack_id;
const int u32_type = static_cast<int>(ValueTypeRegistry::global().builtin(VT_UINT32));

NodusHeadlessFifoConfig typed(int bytes, int type) { return NodusHeadlessFifoConfig{bytes, 8, 0, type, 2, 0, 0}; }

struct Graph {
    NodusHeadlessGraph* g = nodus_headless_create();
    Graph() { nodus_headless_set_scheduler_mode(g, 1); }
    ~Graph() { nodus_headless_destroy(g); }
    int table(const char* label, int x, const std::vector<GP_CanvasModuleRowDesc>& rows) {
        GP_CanvasModuleDesc desc{};
        desc.x = x; desc.w = 420; desc.h = 320;
        std::snprintf(desc.label, sizeof(desc.label), "%s", label);
        const int m = nodus_headless_add_module(g, &desc);
        const bool ok = m >= 0 && nodus_headless_set_module_rows(g, m, rows.data(), static_cast<int32_t>(rows.size())) &&
                        nodus_headless_set_module_stack_contract(g, m, 1);
        CHECK(ok);
        return ok ? m : -1;
    }
    void in(const char* name, int m, int contact, NodusHeadlessFifoConfig c) {
        CHECK(nodus_headless_declare_input_port_ex(g, name, m, contact, &c));
    }
    void out(const char* name, int m, int contact, NodusHeadlessFifoConfig c) {
        CHECK(nodus_headless_declare_output_port_ex(g, name, m, contact, &c, 0));
    }
    void step() { nodus_headless_step(g, 1.0 / 60.0); }
    template <class T> bool pull(const char* port, T& v) {
        size_t written = 0;
        return nodus_headless_pull_token(g, port, &v, sizeof(T), &written) && written == sizeof(T);
    }
};

// Input(n_in) | K counters | Output(n_out); returns its rows. (An Input port with no packet reads zero, so a table
// that takes an address port is fed an address every tick; one with no address port is fed none.)
std::vector<GP_CanvasModuleRowDesc> counting(int k, int n_out, int n_in = 2) {
    std::vector<GP_CanvasModuleRowDesc> rows{{0, 0, n_in, 0, nullptr}};
    for (int i = 0; i < k; ++i) rows.push_back({1, 0, 0, 1, count_id.c_str()});
    rows.push_back({2, 0, n_out, 0, nullptr});
    return rows;
}

// One payload (and an address, unless 0) through a counting table; returns the payload that leaves, -1 if none.
long send(Graph& gr, uint64_t address, uint64_t* left_address = nullptr, const char* pay = "pay", const char* out = "out") {
    const uint32_t zero = 0;
    CHECK(nodus_headless_push_token(gr.g, pay, &zero, sizeof(zero)));
    if (address) CHECK(nodus_headless_push_token(gr.g, "adr", &address, sizeof(address)));
    gr.step();
    uint32_t got = 0;
    if (left_address) { *left_address = 0; gr.pull("left", *left_address); }
    return gr.pull(out, got) ? static_cast<long>(got) : -1;
}

void routing_cases() {
    const int k = 6;
    const int adr_type = nodus_headless_row_address_type_id();
    Graph gr;
    const int t = gr.table("rack", 0, counting(k, 1));
    gr.in("pay", t, 0, typed(4, u32_type));
    gr.in("adr", t, 1, typed(8, adr_type));
    gr.out("out", t, 2, typed(4, u32_type));   // Output contact: in_count + 0
    // A table fed no address: the same with addressing off and on.
    const int plain = gr.table("plain", 500, counting(k, 1, 1));
    gr.in("pay1", plain, 0, typed(4, u32_type));
    gr.out("out1", plain, 1, typed(4, u32_type));
    CHECK(send(gr, 0, nullptr, "pay1", "out1") == k);            // off
    CHECK(nodus_headless_set_module_stack_addressed(gr.g, plain, 1));
    int32_t on = 0;
    CHECK(nodus_headless_get_module_stack_addressed(gr.g, plain, &on) && on == 1);
    CHECK(send(gr, 0, nullptr, "pay1", "out1") == k);            // on, no address
    CHECK(nodus_headless_set_module_stack_addressed(gr.g, t, 1));
    // To row j: rows above it do not run; it takes the payload off its address and runs, and what it makes goes on
    // down the table as stack flow does, so the rows below it run too: k - j + 1.
    for (int j = 1; j <= k; ++j) {                               // rows 1..k are the counters
        const uint64_t a = nodus_headless_row_address(gr.g, t, j);
        CHECK(a != 0 && a != nodus::kStackBroadcastAddress);
        CHECK(send(gr, a) == k - j + 1);
    }
    uint64_t r[4] = {};
    CHECK(nodus_headless_module_address_report(gr.g, t, r));
    std::printf("routing: delivered %llu skipped %llu broadcast %llu unclaimed %llu\n", (unsigned long long)r[0],
                (unsigned long long)r[1], (unsigned long long)r[2], (unsigned long long)r[3]);
    CHECK(r[0] == static_cast<uint64_t>(k) && r[1] == static_cast<uint64_t>(k * (k - 1) / 2) && r[2] == 0 && r[3] == 0);
    // Addresses are distinct and follow the table's identity; one set by hand is kept.
    std::vector<uint64_t> before;
    for (int j = 0; j < k + 2; ++j) before.push_back(nodus_headless_row_address(gr.g, t, j));
    for (size_t i = 0; i < before.size(); ++i)
        for (size_t q = i + 1; q < before.size(); ++q) CHECK(before[i] != before[q]);
    CHECK(nodus_headless_set_module_identity(gr.g, t, "compute-rack-1"));
    CHECK(nodus_headless_row_address(gr.g, t, 3) != before[3]);
    CHECK(nodus_headless_set_row_address(gr.g, t, 3, 0xABCDEFull) && nodus_headless_row_address(gr.g, t, 3) == 0xABCDEFull);
    CHECK(!nodus_headless_set_row_address(gr.g, t, 3, nodus::kStackBroadcastAddress));
    CHECK(send(gr, 0xABCDEFull) == k - 3 + 1);
    const uint64_t keep2 = nodus_headless_row_address(gr.g, t, 2);
    CHECK(nodus_headless_set_module_stack_addressed(gr.g, t, 0) && nodus_headless_row_address(gr.g, t, 2) == 0);
    CHECK(!nodus_headless_set_row_address(gr.g, t, 2, 5));      // off: no addresses
    CHECK(nodus_headless_set_module_stack_addressed(gr.g, t, 1) && nodus_headless_row_address(gr.g, t, 2) == keep2 &&
          nodus_headless_row_address(gr.g, t, 3) == 0xABCDEFull);
}

void broadcast_and_unclaimed() {
    const int k = 5;
    const int adr_type = nodus_headless_row_address_type_id();
    Graph gr;
    const int t = gr.table("rack", 0, counting(k, 2));
    gr.in("pay", t, 0, typed(4, u32_type));
    gr.in("adr", t, 1, typed(8, adr_type));
    gr.out("left", t, 2, typed(8, adr_type));                    // the Output row takes the top first
    gr.out("out", t, 3, typed(4, u32_type));
    CHECK(nodus_headless_set_module_stack_addressed(gr.g, t, 1));
    uint64_t left = 0;
    CHECK(send(gr, nodus::kStackBroadcastAddress, &left) == k && left == nodus::kStackBroadcastAddress);
    CHECK(send(gr, 0x1234ull, &left) == 0 && left == 0x1234ull);  // nobody's: no row runs, it leaves with the stack
    uint64_t r[4] = {};
    CHECK(nodus_headless_module_address_report(gr.g, t, r));
    CHECK(r[0] == 0 && r[1] == static_cast<uint64_t>(k) && r[2] == static_cast<uint64_t>(k) && r[3] == 1);
}

void saved(const fs::path& dir) {
    const int adr_type = nodus_headless_row_address_type_id();
    const fs::path file = dir / "addressed.nodus";
    uint64_t a2 = 0;
    {
        Graph gr;
        const int t = gr.table("rack", 0, counting(4, 1));
        gr.in("pay", t, 0, typed(4, u32_type));
        gr.in("adr", t, 1, typed(8, adr_type));
        gr.out("out", t, 2, typed(4, u32_type));
        CHECK(nodus_headless_set_module_stack_addressed(gr.g, t, 1) && nodus_headless_set_row_address(gr.g, t, 4, 77));
        a2 = nodus_headless_row_address(gr.g, t, 2);
        CHECK(nodus_headless_save_file(gr.g, file.string().c_str()));
    }
    Graph back;
    CHECK(nodus_headless_load_file(back.g, file.string().c_str()));
    int32_t on = 0;
    CHECK(nodus_headless_get_module_stack_addressed(back.g, 0, &on) && on == 1);
    CHECK(nodus_headless_row_address(back.g, 0, 2) == a2 && nodus_headless_row_address(back.g, 0, 4) == 77);
}

// Table A packs an addressed stack; table B unpacks it and its addressed row 3 takes it.
void packed_case() {
    const int adr_type = nodus_headless_row_address_type_id();
    const int tensor_type = nodus_headless_abstract_tensor_type_id();
    Graph gr;
    const int a = gr.table("rack-a", 0, {{0, 0, 2, 0, nullptr}, {1, 0, 0, 1, pack_id.c_str()}, {2, 0, 1, 0, nullptr}});
    std::vector<GP_CanvasModuleRowDesc> b_rows{{0, 0, 1, 0, nullptr}, {1, 0, 0, 1, unpack_id.c_str()}};
    for (int i = 0; i < 4; ++i) b_rows.push_back({1, 0, 0, 1, count_id.c_str()});
    b_rows.push_back({2, 0, 1, 0, nullptr});
    const int b = gr.table("rack-b", 500, b_rows);
    gr.in("pay", a, 0, typed(4, u32_type));
    gr.in("adr", a, 1, typed(8, adr_type));
    GP_CanvasEdgeDesc e{a, 2, b, 0};
    const int edge = nodus_headless_add_edge(gr.g, &e, 0);
    const NodusHeadlessFifoConfig tensors{8, 8, 0, tensor_type, 2, 16, 0};
    CHECK(edge >= 0 && nodus_headless_configure_edge_fifo(gr.g, edge, &tensors));
    gr.out("out", b, 1, typed(4, u32_type));
    CHECK(nodus_headless_set_module_stack_addressed(gr.g, b, 1));
    const uint64_t target = nodus_headless_row_address(gr.g, b, 3);   // the second counter
    long got = -1;
    for (int tick = 0; tick < 6 && got < 0; ++tick) {
        if (tick == 0) {
            const uint32_t zero = 0;
            CHECK(nodus_headless_push_token(gr.g, "pay", &zero, sizeof(zero)));
            CHECK(nodus_headless_push_token(gr.g, "adr", &target, sizeof(target)));
        }
        gr.step();
        uint32_t v = 0;
        if (gr.pull("out", v)) got = v;
    }
    uint64_t r[4] = {};
    CHECK(nodus_headless_module_address_report(gr.g, b, r));
    std::printf("packed: payload %ld after crossing; rack-b delivered %llu skipped %llu\n", got,
                (unsigned long long)r[0], (unsigned long long)r[1]);
    CHECK(got == 3 && r[0] == 1 && r[1] == 1);   // the counter at row 3 and the two below it
}

// ns per tick of a table of k counters, `ticks` ticks, in one mode.
double profile(int k, int ticks, int mode) {
    const int adr_type = nodus_headless_row_address_type_id();
    Graph gr;
    const int n_in = mode == 2 ? 2 : 1;
    const int t = gr.table("rack", 0, counting(k, 1, n_in));
    gr.in("pay", t, 0, typed(4, u32_type));
    if (n_in == 2) gr.in("adr", t, 1, typed(8, adr_type));
    gr.out("out", t, n_in, typed(4, u32_type));
    if (mode > 0) CHECK(nodus_headless_set_module_stack_addressed(gr.g, t, 1));
    const uint64_t last = mode == 2 ? nodus_headless_row_address(gr.g, t, k) : 0;
    const uint32_t zero = 0;
    long expect = mode == 2 ? 1 : k, wrong = 0;
    for (int w = 0; w < 50; ++w) { if (send(gr, last) != expect) ++wrong; }   // warm
    double total = 0;
    for (int i = 0; i < ticks; ++i) {
        nodus_headless_push_token(gr.g, "pay", &zero, sizeof(zero));
        if (last) nodus_headless_push_token(gr.g, "adr", &last, sizeof(last));
        const auto t0 = std::chrono::steady_clock::now();
        gr.step();
        total += std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
        uint32_t v = 0;
        if (!gr.pull("out", v) || v != static_cast<uint32_t>(expect)) ++wrong;
    }
    CHECK(wrong == 0);
    return total / ticks;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: stack_address_test <work dir>\n"); return 2; }
    const fs::path work = fs::path(argv[1]) / ("stack_address_test_" + std::to_string(std::time(nullptr)));
    fs::create_directories(work);
    count_id = headless_rows::build(fs::path(NODUS_REPO_ROOT) / "tests" / "rows" / "stack_count_row.cpp", work / "rows");
    pack_id = headless_rows::build_named("stack_pack", work / "rows");
    unpack_id = headless_rows::build_named("stack_unpack", work / "rows");
    if (count_id.empty() || pack_id.empty() || unpack_id.empty()) { std::printf("FAIL rows did not build\n"); return 1; }
    routing_cases();
    broadcast_and_unclaimed();
    saved(work);
    packed_case();
    for (int k : {8, 32, 128}) {
        const int ticks = 2000;
        double off = 0, on_none = 0, on_last = 0;
        for (int rep = 0; rep < 3; ++rep) {   // interleaved, the best of three each
            const double o = profile(k, ticks, 0), n = profile(k, ticks, 1), l = profile(k, ticks, 2);
            off = rep ? std::min(off, o) : o; on_none = rep ? std::min(on_none, n) : n; on_last = rep ? std::min(on_last, l) : l;
        }
        std::printf("profile %3d rows: off %8.0f ns/tick | on, no address %8.0f (%+.1f%%) | on, to the last row %8.0f "
                    "(%+.1f%%; %d rows skipped)\n", k, off, on_none, 100.0 * (on_none - off) / off, on_last,
                    100.0 * (on_last - off) / off, k - 1);
    }
    std::printf("%d failures\n", failures);
    return failures ? 1 : 0;
}
