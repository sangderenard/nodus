// Taps inside one table, and what an Input port does when its FIFO is empty (include/port_empty.h).
//
// A tap is an Output row and an Input row of the same table joined by a FIFO: the route an IBM 8228 card lays when a
// stack goes somewhere other than straight down. Each table here: float32 stack, typed edges, the stack read at the end
// of the tick (nodus_headless_get_stack_tail).
//   - forward tap: Input(in) | Output(tap) | Input(tap) | echo: the value goes out and comes back within the tick;
//     with the table waiting on empty inputs it still runs (a self-fed port never holds it back), and a second table
//     beside it keeps its order (a self-edge is no precedence edge);
//   - backward tap: Input(tap) | Input(in) | Output(tap) | echo: the value arrives on the next tick, under the new one;
//   - the "in" port's empty settings: zero, skip, hold, wait (and the table's own wait), any, and saving them;
//   - a cable contract's "empty" setting lands on the port it plugs into, and a tensor wire refuses hold.
// Usage: stack_tap_test <work dir>
#include "headless_rows.h"
#include "nodus_headless_abi.h"
#include "value_types.h"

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

std::string echo_id;
const double kDt = 1.0 / 60.0;
int f32() { return static_cast<int>(ValueTypeRegistry::global().builtin(VT_FLOAT32)); }

// Row kinds: 0 Input, 1 Tool, 2 Output. Inputs are numbered 0.. in row order, Outputs after every Input.
struct Table {
    NodusHeadlessGraph* g = nodus_headless_create();
    int t = -1;
    int in_contact = -1;
    Table(const std::vector<int>& kinds, int in_contact_, int tap_out = -1, int tap_in = -1) : in_contact(in_contact_) {
        nodus_headless_set_scheduler_mode(g, 1);
        GP_CanvasModuleDesc desc{};
        desc.w = 420; desc.h = 320;
        std::snprintf(desc.label, sizeof(desc.label), "taps");
        t = nodus_headless_add_module(g, &desc);
        std::vector<GP_CanvasModuleRowDesc> rows;
        for (int k : kinds) rows.push_back(k == 1 ? GP_CanvasModuleRowDesc{1, 0, 0, 1, echo_id.c_str()}
                                                  : GP_CanvasModuleRowDesc{k, 0, 1, 0, nullptr});
        CHECK(t >= 0 && nodus_headless_set_module_rows(g, t, rows.data(), static_cast<int>(rows.size())) &&
              nodus_headless_set_module_stack_contract(g, t, 1));
        NodusHeadlessFifoConfig in{4, 16, 0, f32(), 2, 0, 0};
        CHECK(nodus_headless_declare_input_port_ex(g, "in", t, in_contact, &in));
        if (tap_out >= 0) {
            const GP_CanvasEdgeDesc ends{t, tap_out, t, tap_in};
            const int32_t e = nodus_headless_add_edge(g, &ends, 0);
            CHECK(e >= 0 && nodus_headless_configure_edge_fifo(g, e, &in));
            edge = e;
        }
    }
    ~Table() { nodus_headless_destroy(g); }
    int edge = -1;
    // Sends `value` (0 = nothing), runs one tick, returns the stack bottom first.
    std::vector<uint32_t> tick(uint32_t value) {
        const float v = static_cast<float>(value);
        if (value) CHECK(nodus_headless_push_token(g, "in", &v, sizeof(v)));
        nodus_headless_step(g, kDt);
        float tail[64] = {};
        int32_t n = 0;
        std::vector<uint32_t> stack;
        if (!nodus_headless_get_stack_tail(g, t, tail, 64, &n)) return {0xDEADu};
        for (int32_t i = 0; i < n; ++i) stack.push_back(static_cast<uint32_t>(tail[i]));
        return stack;
    }
    uint64_t report(int k) {
        uint64_t r[3] = {};
        int32_t s = 0;
        CHECK(nodus_headless_get_port_empty(g, t, in_contact, &s, r));
        return r[k];
    }
};

std::string text(const std::vector<uint32_t>& v) {
    std::string s = "[";
    for (size_t i = 0; i < v.size(); ++i) s += (i ? " " : "") + std::to_string(v[i]);
    return s + "]";
}

void expect(const char* what, const std::vector<uint32_t>& got, const std::vector<uint32_t>& want) {
    if (got != want) { std::printf("FAIL %s: got %s, want %s\n", what, text(got).c_str(), text(want).c_str()); ++failures; }
    else std::printf("ok   %s: %s\n", what, text(got).c_str());
}

void cases(const fs::path& dir) {
    // Forward: in (contact 0) | tap out (contact 2) | tap in (contact 1) | echo.
    {
        Table fwd({0, 2, 0, 1}, 0, 2, 1);
        expect("forward tap, same tick 1", fwd.tick(7), {7});
        expect("forward tap, same tick 2", fwd.tick(9), {9});
        CHECK(nodus_headless_set_module_empty_input(fwd.g, fwd.t, 1));
        expect("forward tap, table waits on empty: still runs", fwd.tick(4), {4});
        CHECK(nodus_headless_set_port_empty(fwd.g, fwd.t, 1, 2));
        expect("forward tap, its port set to wait: still runs", fwd.tick(5), {5});
    }
    // Backward: tap in (contact 0) | in (contact 1) | tap out (contact 2) | echo.
    {
        Table back({0, 0, 2, 1}, 1, 2, 0);
        CHECK(nodus_headless_set_port_empty(back.g, back.t, 0, 4));   // the tap's first tick: nothing yet, push nothing
        expect("backward tap tick 1", back.tick(1), {});
        expect("backward tap tick 2", back.tick(2), {1});
        expect("backward tap tick 3", back.tick(3), {2});
    }
    // The "in" port's empty settings: Input(in) | echo.
    {
        Table zero({0, 1}, 0);
        expect("zero: a value", zero.tick(3), {3});
        expect("zero: empty (the table's default)", zero.tick(0), {0});
        CHECK(nodus_headless_set_port_empty(zero.g, zero.t, 0, 1));
        expect("zero: empty (its own)", zero.tick(0), {0});
    }
    {
        Table skip({0, 1}, 0);
        CHECK(nodus_headless_set_port_empty(skip.g, skip.t, 0, 4));
        expect("skip: a value", skip.tick(3), {3});
        expect("skip: empty pushes nothing", skip.tick(0), {});
        CHECK(skip.report(1) == 1);
    }
    {
        Table hold({0, 1}, 0);
        CHECK(nodus_headless_set_port_empty(hold.g, hold.t, 0, 3));
        expect("hold: nothing yet", hold.tick(0), {0});
        expect("hold: a value", hold.tick(6), {6});
        expect("hold: empty holds it", hold.tick(0), {6});
        expect("hold: still", hold.tick(0), {6});
        expect("hold: a new value", hold.tick(8), {8});
        CHECK(hold.report(0) == 2);
        // saved and loaded
        const fs::path file = dir / "hold.canvas";
        CHECK(nodus_headless_save_file(hold.g, file.string().c_str()));
        NodusHeadlessGraph* again = nodus_headless_create();
        CHECK(nodus_headless_load_file(again, file.string().c_str()));
        int32_t s = -1;
        CHECK(nodus_headless_get_port_empty(again, hold.t, 0, &s, nullptr) && s == 3);
        nodus_headless_destroy(again);
    }
    {
        Table wait({0, 1}, 0);
        CHECK(nodus_headless_set_port_empty(wait.g, wait.t, 0, 2));
        expect("wait: a value", wait.tick(3), {3});
        (void)wait.tick(0);
        CHECK(wait.report(2) == 1);
        expect("wait: runs again on a value", wait.tick(4), {4});
        CHECK(nodus_headless_set_port_empty(wait.g, wait.t, 0, 0));   // back to the table's: zero
        expect("table's own: zero", wait.tick(0), {0});
        CHECK(nodus_headless_set_port_empty(wait.g, wait.t, 0, 6) == 0);   // no such setting
    }
    // Any: two independent inputs; the table waits while both are empty and runs on either one alone, the empty one
    // pushing nothing.
    {
        Table any({0, 0}, 0);
        NodusHeadlessFifoConfig second{4, 16, 0, f32(), 2, 0, 0};
        CHECK(nodus_headless_declare_input_port_ex(any.g, "other", any.t, 1, &second));
        CHECK(nodus_headless_set_port_empty(any.g, any.t, 0, 5) && nodus_headless_set_port_empty(any.g, any.t, 1, 5));
        expect("any: the first alone", any.tick(3), {3});
        const uint64_t before = any.report(2);
        (void)any.tick(0);
        CHECK(any.report(2) == before + 1);   // both empty: it waited
        const float v = 7.f;
        CHECK(nodus_headless_push_token(any.g, "other", &v, sizeof(v)));
        expect("any: the second alone", any.tick(0), {7});
        int32_t s = -1;
        CHECK(nodus_headless_get_port_empty(any.g, any.t, 1, &s, nullptr) && s == 5);
    }
    // A cable's contract carries it to the port it plugs into; hold is refused on a tensor wire.
    {
        Table fwd({0, 2, 0, 1}, 0, 2, 1);
        NodusCableContract c{};
        CHECK(nodus_headless_get_edge_contract(fwd.g, fwd.edge, &c));
        char err[128] = {};
        CHECK(nodus_cable_contract_parse("empty hold", &c, err, sizeof(err)) && c.empty == 3);
        CHECK(nodus_headless_set_edge_contract(fwd.g, fwd.edge, &c));
        int32_t s = -1;
        CHECK(nodus_headless_get_port_empty(fwd.g, fwd.t, 1, &s, nullptr) && s == 3);
        NodusCableContract back{};
        CHECK(nodus_headless_get_edge_contract(fwd.g, fwd.edge, &back) && back.empty == 3);
        char line[512] = {};
        CHECK(nodus_cable_contract_format(&back, line, sizeof(line)) > 0 && std::strstr(line, "empty hold"));
        CHECK(nodus_cable_contract_parse("empty never", &c, err, sizeof(err)) == 0);
        NodusCableContract any_contract{};
        CHECK(nodus_cable_contract_parse("empty any", &any_contract, err, sizeof(err)) && any_contract.empty == 5);
        char any_line[512] = {};
        CHECK(nodus_cable_contract_format(&any_contract, any_line, sizeof(any_line)) > 0 && std::strstr(any_line, "empty any"));
        NodusCableContract tensor = back;
        tensor.fifo.type_id = nodus_headless_abstract_tensor_type_id();
        tensor.fifo.token_bytes = 8;
        CHECK(nodus_headless_set_edge_contract(fwd.g, fwd.edge, &tensor) == 0);
    }
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: stack_tap_test <work dir>\n"); return 2; }
    const fs::path work = fs::path(argv[1]) / ("stack_tap_test_" + std::to_string(std::time(nullptr)));
    fs::create_directories(work);
    echo_id = headless_rows::build(fs::path(NODUS_REPO_ROOT) / "tests" / "rows" / "stack_echo_row.cpp", work / "rows");
    if (echo_id.empty()) { std::printf("FAIL the echo row did not build\n"); return 1; }
    cases(work);
    std::printf("%d failures\n", failures);
    return failures ? 1 : 0;
}
