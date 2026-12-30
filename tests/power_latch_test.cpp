// power_latch_test: a power board as its table runs it (module_library/source/tools/power_latch.cpp):
//   power_latch | flow_break (powered, expect 0) | flow_if (boot) | run_tally (the BIOS) | flow_end | run_tally (work)
// Off, nothing below the latch runs; on, the BIOS runs once and the work every turn; off and on again, the BIOS again.
// Push-on waits for the switch; restore comes back on after a supply failure; the latch's state saves. Run it with a
// work folder.
#include "headless_rows.h"
#include "nodus_headless_abi.h"
#include "port_empty.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
static int failures = 0;
#define CHECK(x) do { if (!(x)) { ++failures; std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } } while (0)

namespace {
std::string switch_id, latch_id, break_id, if_id, end_id, tally_id, canvas_row_id;
constexpr char kEmptyCanvas[] = "CANVAS V4\n1280 720 48\nOFFSET 0 0\n";
int row_port(int row, int port) { return GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE + port; }
NodusHeadlessFifoConfig bytes_fifo(int bytes) { return NodusHeadlessFifoConfig{bytes, 64, 0, 0, 0, 0, 0}; }

template <class T> void put(std::vector<uint8_t>& b, const T& v) {
    const auto* p = reinterpret_cast<const uint8_t*>(&v);
    b.insert(b.end(), p, p + sizeof(T));
}
std::vector<uint8_t> flow_state(const std::string& condition, uint32_t expect) {
    std::vector<uint8_t> b;
    put(b, 0x574C464Eu); put(b, 1u); put(b, uint32_t(condition.size()));
    b.insert(b.end(), condition.begin(), condition.end());
    put(b, expect); put(b, 0.0); put(b, 0u); put(b, 0u); put(b, 0u);
    return b;
}
std::vector<uint8_t> latch_state(uint32_t mode, double on, double off, uint32_t good_turns) {
    std::vector<uint8_t> b;
    put(b, 0x4C57504Eu); put(b, 1u); put(b, mode); put(b, on); put(b, off); put(b, good_turns);
    put(b, 0u); put(b, 0u); put(b, 0u); put(b, 0.0);
    return b;
}

std::vector<uint8_t> switch_state(uint32_t closed) {
    std::vector<uint8_t> b;
    put(b, 0x5753504Eu); put(b, 1u); put(b, closed); put(b, 0.0);
    return b;
}

// The machine: a canvas row on the top canvas, its canvas holding the power board. Stepping the top canvas ticks it.
struct Board { NodusHeadlessGraph* top = nullptr; NodusHeadlessGraph* g = nullptr; int table = -1; };
std::vector<uint8_t> canvas_state(const std::string& canvas) {
    std::vector<uint8_t> b;
    put(b, 0x3152434Eu); put(b, 1u); put(b, uint64_t(canvas.size()));
    b.insert(b.end(), canvas.begin(), canvas.end());
    return b;
}
// `rocker` 0 or 1: a power_switch row above the latch, open or closed, in series with the supply; -1: none.
Board board(uint32_t mode, uint32_t good_turns, int rocker = -1) {
    const int at = rocker < 0 ? 0 : 1;   // the latch's row
    Board b;
    b.top = nodus_headless_create();
    nodus_headless_set_scheduler_mode(b.top, 1);
    GP_CanvasModuleDesc holder{};
    holder.w = 420; holder.h = 320;
    std::snprintf(holder.label, sizeof(holder.label), "machine");
    const int m = nodus_headless_add_module(b.top, &holder);
    const GP_CanvasModuleRowDesc crow[1] = {{1, 0, 0, 1, canvas_row_id.c_str()}};
    const auto empty = canvas_state(kEmptyCanvas);
    CHECK(m >= 0 && nodus_headless_set_module_rows(b.top, m, crow, 1) &&
          nodus_headless_set_row_state(b.top, m, 0, empty.data(), empty.size()));
    b.g = nodus_headless_row_canvas(b.top, m, 0);
    CHECK(b.g != nullptr);
    GP_CanvasModuleDesc desc{};
    desc.w = 420; desc.h = 320;
    std::snprintf(desc.label, sizeof(desc.label), "power board");
    b.table = nodus_headless_add_module(b.g, &desc);
    const GP_CanvasModuleRowDesc rows[7] = {{1, 0, 0, 1, switch_id.c_str()}, {1, 0, 0, 1, latch_id.c_str()}, {1, 0, 0, 1, break_id.c_str()},
                                            {1, 0, 0, 1, if_id.c_str()},    {1, 0, 0, 1, tally_id.c_str()},
                                            {1, 0, 0, 1, end_id.c_str()},   {1, 0, 0, 1, tally_id.c_str()}};
    CHECK(b.table >= 0 && nodus_headless_set_module_rows(b.g, b.table, rows + 1 - at, 6 + at) &&
          nodus_headless_set_module_stack_contract(b.g, b.table, 1));
    CHECK(nodus_headless_set_module_class(b.g, b.table,
        "nodus.table-class.v1\nclass PowerBoard\nfield powered int64 1\nfield boot int64 1\n"));
    const auto latch = latch_state(mode, 100.0, 90.0, good_turns);
    const auto brk = flow_state("powered", 0), cond = flow_state("boot", 1), end = flow_state("", 1);
    CHECK(nodus_headless_set_row_state(b.g, b.table, at, latch.data(), latch.size()));
    CHECK(nodus_headless_set_row_state(b.g, b.table, at + 1, brk.data(), brk.size()));
    CHECK(nodus_headless_set_row_state(b.g, b.table, at + 2, cond.data(), cond.size()));
    CHECK(nodus_headless_set_row_state(b.g, b.table, at + 4, end.data(), end.size()));
    if (at) {
        const auto contact = switch_state(uint32_t(rocker));
        CHECK(nodus_headless_set_row_state(b.g, b.table, 0, contact.data(), contact.size()));
    }
    const int supply = nodus_headless_declare_canvas_port(b.g, "supply", 1, 0);
    const int sw = nodus_headless_declare_canvas_port(b.g, "switch", 1, 0);
    const int bios = nodus_headless_declare_canvas_port(b.g, "bios", 0, 0);
    const int work = nodus_headless_declare_canvas_port(b.g, "work", 0, 0);
    const int good = nodus_headless_declare_canvas_port(b.g, "good", 0, 0);
    const int root = nodus_headless_canvas_root_module(b.g);  // made by the first port
    const GP_CanvasEdgeDesc edges[6] = {{root, supply, b.table, row_port(0, 0)}, {root, sw, b.table, row_port(0, 1)},
                                        {b.table, row_port(at + 3, 0), root, bios}, {b.table, row_port(at + 5, 0), root, work},
                                        {b.table, row_port(at, 2), root, good},
                                        {b.table, row_port(0, 2), b.table, row_port(at, 0)}};
    const int sizes[6] = {8, 4, 4, 4, 4, 8};
    for (int k = 0; k < 5 + at; ++k) {
        const int e = nodus_headless_add_edge(b.g, &edges[k], 0);
        const auto fifo = bytes_fifo(sizes[k]);
        CHECK(e >= 0 && nodus_headless_configure_edge_fifo(b.g, e, &fifo));
    }
    return b;
}
int drain(NodusHeadlessGraph* g, const char* port) {
    int n = 0;
    for (;;) {
        uint32_t v = 0;
        size_t w = 0;
        if (!nodus_headless_canvas_port_consume(g, port, &v, sizeof(v), &w) || w != sizeof(v)) break;
        ++n;
    }
    return n;
}
void supply(Board& b, double volts) { CHECK(nodus_headless_canvas_port_publish(b.g, "supply", &volts, sizeof(volts))); }
void press(Board& b) { const int32_t p = 1; CHECK(nodus_headless_canvas_port_publish(b.g, "switch", &p, sizeof(p))); }
void step(Board& b, int n) { for (int k = 0; k < n; ++k) nodus_headless_step(b.top, 1.0 / 60.0); }
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: power_latch_test <work folder>\n"); return 2; }
    const fs::path lib = fs::path(argv[1]) /
        ("power_latch_test_" + std::to_string(std::chrono::system_clock::now().time_since_epoch().count() / 1000000)) /
        "module_library";
    switch_id = headless_rows::build_named("power_switch", lib);
    latch_id = headless_rows::build_named("power_latch", lib);
    break_id = headless_rows::build_named("flow_break", lib);
    if_id = headless_rows::build_named("flow_if", lib);
    end_id = headless_rows::build_named("flow_end", lib);
    canvas_row_id = headless_rows::build_named("canvas_row", lib);
    tally_id = headless_rows::build(fs::path(NODUS_REPO_ROOT) / "tests" / "rows" / "run_tally_row.cpp", lib);
    if (switch_id.empty() || latch_id.empty() || break_id.empty() || if_id.empty() || end_id.empty() || tally_id.empty() || canvas_row_id.empty()) {
        std::printf("FAIL a row did not build\n");
        return 1;
    }
    for (const int start : {0, 1}) {   // a rear rocker in series: open, no supply reaches the latch; each press moves it
        Board b = board(0, 1, start);
        supply(b, 120.0);
        step(b, 20);
        CHECK((drain(b.g, "work") > 0) == (start == 1));
        CHECK(drain(b.g, "bios") == start);
        press(b);
        step(b, 20);
        drain(b.g, "work");
        step(b, 20);
        CHECK((drain(b.g, "work") > 0) == (start == 0));
        CHECK(drain(b.g, "bios") == 1 - start);
        press(b);
        step(b, 20);
        drain(b.g, "work");
        step(b, 20);
        CHECK((drain(b.g, "work") > 0) == (start == 1));
        CHECK(drain(b.g, "bios") == start);
        nodus_headless_destroy(b.top);
    }
    {   // auto: on with the supply, the BIOS once per power-on
        Board b = board(0, 1);
        step(b, 10);
        const int off_bios = drain(b.g, "bios"), off_work = drain(b.g, "work");
        supply(b, 120.0);
        step(b, 20);
        const int bios1 = drain(b.g, "bios"), work1 = drain(b.g, "work");
        supply(b, 50.0);
        step(b, 10);
        const int dead_bios = drain(b.g, "bios"), dead_work = drain(b.g, "work");
        supply(b, 120.0);
        step(b, 10);
        const int bios2 = drain(b.g, "bios"), work2 = drain(b.g, "work");
        const bool ok = off_bios == 0 && off_work == 0 && bios1 == 1 && work1 >= 19 && dead_bios == 0 && dead_work <= 1 &&
                        bios2 == 1 && work2 >= 9;
        CHECK(ok);
        std::printf("%s auto: off %d/%d runs; on: BIOS %d, work %d of 20; supply lost: %d/%d; on again: BIOS %d, work %d\n",
                    ok ? "ok  " : "FAIL", off_bios, off_work, bios1, work1, dead_bios, dead_work, bios2, work2);
        nodus_headless_destroy(b.top);
    }
    {   // push-on: the supply alone does not latch it; the switch does; restore after a failure in mode 2
        Board b = board(1, 1);
        supply(b, 120.0);
        step(b, 10);
        const int idle = drain(b.g, "work");
        press(b);
        step(b, 10);
        const int bios = drain(b.g, "bios"), work = drain(b.g, "work");
        supply(b, 0.0);
        step(b, 5);
        supply(b, 120.0);
        step(b, 10);
        drain(b.g, "bios");
        const int after = drain(b.g, "work");
        const bool ok = idle == 0 && bios == 1 && work >= 9 && after == 0;
        CHECK(ok);
        std::printf("%s push-on: %d runs before the press; BIOS %d, work %d after it; after a supply failure %d (stays off)\n",
                    ok ? "ok  " : "FAIL", idle, bios, work, after);
        nodus_headless_destroy(b.top);
        Board r = board(2, 1);
        supply(r, 120.0);
        press(r);
        step(r, 5);
        drain(r.g, "bios"); drain(r.g, "work");
        supply(r, 0.0);
        step(r, 5);
        drain(r.g, "work");
        supply(r, 120.0);
        step(r, 10);
        const int rbios = drain(r.g, "bios"), rwork = drain(r.g, "work");
        CHECK(rbios == 1 && rwork >= 9);
        std::printf("%s restore: back on after the supply returned, BIOS %d, work %d\n",
                    rbios == 1 && rwork >= 9 ? "ok  " : "FAIL", rbios, rwork);
        // its latch saved: on, and comes back on
        uint8_t buf[256];
        size_t n = 0;
        CHECK(nodus_headless_get_row_state(r.g, r.table, 0, buf, sizeof(buf), &n) && n == 52);
        uint32_t latched = 0;
        std::memcpy(&latched, buf + 32, 4);
        CHECK(latched == 1);
        std::printf("%s the latch's state saves (%zu bytes, latched %u)\n", n == 52 && latched == 1 ? "ok  " : "FAIL", n, latched);
        nodus_headless_destroy(r.top);
    }
    {   // a power-good delay of 5 turns
        Board b = board(0, 5);
        supply(b, 120.0);
        step(b, 4);
        const int early = drain(b.g, "work");
        step(b, 6);
        const int bios = drain(b.g, "bios"), work = drain(b.g, "work");
        const bool ok = early == 0 && bios == 1 && work >= 5;
        CHECK(ok);
        std::printf("%s power-good delay 5 turns: %d runs in the first 4; then BIOS %d, work %d\n",
                    ok ? "ok  " : "FAIL", early, bios, work);
        nodus_headless_destroy(b.top);
    }
    for (const uint32_t turns : {1u, 2u}) {   // a Free board its power cannot wake, given one piece of work after the supply came
        Board b = board(0, turns);
        CHECK(nodus_headless_set_port_empty(b.g, b.table, row_port(0, 0), nodus::kPortEmptySkip) &&
              nodus_headless_set_port_empty(b.g, b.table, row_port(0, 1), nodus::kPortEmptyWait) &&
              nodus_headless_set_module_exec_mode(b.g, b.table, 3));
        supply(b, 120.0);
        step(b, 5);
        press(b);
        int work = 0;
        for (int k = 0; k < 40 && !work; ++k) {
            step(b, 1);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            work += drain(b.g, "work");
        }
        const bool ok = work == (turns == 1 ? 1 : 0);   // a second good turn never comes: the one asking waits for its answer
        CHECK(ok);
        std::printf("%s a Free board woken by work alone, good after %u turn%s: %d run\n", ok ? "ok  " : "FAIL", turns, turns == 1 ? "" : "s", work);
        nodus_headless_destroy(b.top);
    }
    std::printf("%d failures\n", failures);
    return failures ? 1 : 0;
}
