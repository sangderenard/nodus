// The edge meter (table_abi.h gp_table_meter_edges, nodus_headless_meter_edges): every edge of a tree and every wire
// between its canvases listened to for a while, tensors counted by their own bytes, the readings on the graph page as a
// window of their own, nothing of it saved, and what a tick of it costs.
//   edge_meter_test <work folder> [the page to write]
#include "headless_rows.h"
#include "nodus_headless_abi.h"
#include "table_abi.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
namespace {
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)
int port(int row, int pin) { return GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE + pin; }
NodusHeadlessFifoConfig tensors(int slots) {
    return NodusHeadlessFifoConfig{8, slots, 0, nodus_headless_abstract_tensor_type_id(), 2, 0, 0};
}
std::string read(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}
int add(NodusHeadlessGraph* g, const char* label) {
    GP_CanvasModuleDesc d{};
    d.w = 300; d.h = 200;
    std::snprintf(d.label, sizeof(d.label), "%s", label);
    const int m = nodus_headless_add_module(g, &d);
    CHECK(m >= 0 && nodus_headless_set_module_identity(g, m, label));
    return m;
}
int pass(NodusHeadlessGraph* g, const char* label) {
    const int m = add(g, label);
    const GP_CanvasModuleRowDesc rows[2] = {{0, 0, 1, 0, nullptr}, {2, 0, 1, 0, nullptr}};
    CHECK(nodus_headless_set_module_rows(g, m, rows, 2) && nodus_headless_set_module_stack_contract(g, m, 1));
    return m;
}
int cable(NodusHeadlessGraph* g, int a, int ac, int b, int bc, int slots = 8) {
    const GP_CanvasEdgeDesc d{a, ac, b, bc};
    const int e = nodus_headless_add_edge(g, &d, 0);
    const auto f = tensors(slots);
    CHECK(e >= 0 && nodus_headless_configure_edge_fifo(g, e, &f));
    return e;
}
std::vector<uint8_t> state_of(NodusHeadlessGraph* g, const fs::path& path) {
    CHECK(nodus_headless_save_file(g, path.string().c_str()));
    nodus_headless_destroy(g);
    const std::string canvas = read(path);
    const uint32_t head[2] = {0x3152434E, 1};
    const uint64_t size = canvas.size();
    std::vector<uint8_t> b(reinterpret_cast<const uint8_t*>(head), reinterpret_cast<const uint8_t*>(head) + 8);
    b.insert(b.end(), reinterpret_cast<const uint8_t*>(&size), reinterpret_cast<const uint8_t*>(&size) + 8);
    b.insert(b.end(), canvas.begin(), canvas.end());
    return b;
}
int hold(NodusHeadlessGraph* g, const char* label, const std::string& row_id, const std::vector<uint8_t>& state) {
    const int m = add(g, label), row = nodus_headless_bind_plugin_tool(g, m, row_id.c_str());
    CHECK(row == 0 && nodus_headless_set_row_state(g, m, row, state.data(), state.size()));
    return m;
}

// One tick over `edges` configured edges of one table, all of them written that tick or none.
void cost(int edges) {
    GP_TableContext* t = gp_table_create(nullptr);
    GP_TableEdgeTensorSpecTyped spec{};
    for (int e = 0; e < edges; ++e) gp_table_add_edge(t, 1000u + uint64_t(e), 900000u + uint64_t(e));
    spec.dims[0] = 4; spec.dim_count = 1; spec.slots = 8; spec.top_k = 4; spec.elem_size = 1; spec.type_id = -1;
    int configured = 0;
    for (int e = 0; e < edges; ++e) configured += gp_table_edge_set_tensor_spec(t, e, &spec) != 0;
    const float one = 1.f;
    const auto publish = [&] { for (int e = 0; e < edges; ++e) gp_table_edge_publish(t, e, 7, &one, sizeof(one), nullptr); };
    const auto time = [&](const auto& work) {
        double best = 1e9;
        for (int round = 0; round < 9; ++round) {
            const auto a = std::chrono::steady_clock::now();
            for (int k = 0; k < 40; ++k) work(k);
            best = std::min(best, std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - a).count() / 40);
        }
        return best;
    };
    const double push_off = time([&](int) { publish(); });
    CHECK(gp_table_meter_edges(t, 1) == edges);
    const double push_on = time([&](int) { publish(); });
    const double quiet = time([&](int k) { gp_table_meta_feed_tick(t, uint64_t(k)); });
    const double both = time([&](int k) { publish(); gp_table_meta_feed_tick(t, uint64_t(k)); });
    std::printf("cost over %d edges (%d configured), us a tick: listening quiet %.1f, all written %.1f; publishing off %.1f, on %.1f\n",
                edges, configured, quiet, both - push_on, push_off, push_on);
    CHECK(gp_table_meter_edges(t, 0) == 0 && gp_table_get_meta_group_count(t) == 0);
    const double push_again = time([&](int) { publish(); });
    std::printf("proof | ns a packet written | off %.2f | on %.2f | off again %.2f\n", push_off * 1000 / edges, push_on * 1000 / edges, push_again * 1000 / edges);
    gp_table_destroy(t);
}

// What a table's own runs take: one that takes a packet a run leaves the rest, one that drains leaves none, whatever the
// scheduler's ticks; and a queue lengthened and shortened with packets in it loses none and keeps their order.
void runs_and_length() {
    GP_TableContext* t = gp_table_create(nullptr);
    const int e = 0;
    gp_table_add_edge(t, 1000, 2000);
    GP_TableEdgeTensorSpecTyped spec{};
    spec.dims[0] = 2; spec.dim_count = 1; spec.slots = 4; spec.elem_size = 4; spec.type_id = -1;
    CHECK(gp_table_edge_set_tensor_spec(t, e, &spec));
    CHECK(gp_table_edge_subscribe(t, e, 9));
    CHECK(gp_table_meter_edges(t, 1) == 1);
    uint64_t sent = 0, got = 0;
    const auto send = [&] { const bool ok = gp_table_edge_publish(t, e, 7, &sent, sizeof(sent), nullptr) != 0; sent += ok; return ok; };
    const auto take = [&] {
        uint64_t v = 0; int32_t n = 0;
        if (!gp_table_edge_consume(t, e, 9, &v, sizeof(v), &n) || !n) return false;
        CHECK(v == got); ++got;
        return true;
    };
    const auto run = [&](int most) { const auto outer = gp_table_run_begin(); for (int k = 0; k < most && take(); ++k) {} gp_table_run_end(outer); };
    const auto totals = [&] { gp_table_meta_feed_tick(t, 1); GP_EdgeMeterTotals m{}; CHECK(gp_table_meter_read(t, &m, 1) == 1); return m; };
    for (int k = 0; k < 4; ++k) CHECK(send());
    CHECK(!send());
    run(1); run(1);          // finds 4, then 3; takes one of each
    auto m = totals();
    CHECK(m.turns == 2 && m.several == 2 && m.left == 2 && m.found == 7 && m.taken == 2 && m.most == 1);
    run(9);                  // finds 2 and takes both
    run(9);                  // nothing there: not a turn
    m = totals();
    CHECK(m.turns == 3 && m.several == 3 && m.left == 2 && m.found == 9 && m.taken == 4 && m.most == 2);
    CHECK(send() && take());   // outside any run: no table's
    CHECK(totals().turns == 3);

    for (int k = 0; k < 3; ++k) CHECK(send());
    CHECK(gp_table_edge_set_length(t, e, 9));
    for (int k = 0; k < 6; ++k) CHECK(send());
    CHECK(!send() && gp_table_edge_set_length(t, e, 2) && !send() && totals().slots == 2);
    for (int k = 0; k < 7; ++k) CHECK(take());
    CHECK(!send() && take() && send() && !send());   // it takes more only once below its new length
    CHECK(gp_table_edge_set_length(t, e, 3) && send() && !send());
    while (take()) {}
    CHECK(got == sent && !gp_table_edge_set_length(t, e, 0));
    std::printf("%s runs counted by the table's own, and no packet lost in %llu over three lengths\n", got == sent ? "ok  " : "FAIL", (unsigned long long)sent);
    gp_table_destroy(t);
}

// Every packet written was taken by the slowest reader, was overwritten before it, or still waits; where nobody reads,
// nothing was taken. Listening again counts from zero.
void what_became_of_them() {
    const int before = failures;
    GP_TableContext* t = gp_table_create(nullptr);
    for (int e = 0; e < 2; ++e) gp_table_add_edge(t, 1000u + uint64_t(e), 2000u + uint64_t(e));
    GP_TableEdgeTensorSpecTyped spec{};
    spec.dims[0] = 2; spec.dim_count = 1; spec.slots = 4; spec.top_k = 2; spec.elem_size = 4; spec.type_id = -1;
    CHECK(gp_table_edge_set_tensor_spec(t, 0, &spec) && gp_table_edge_set_tensor_spec(t, 1, &spec));
    CHECK(gp_table_edge_subscribe(t, 0, 9));
    uint64_t sent = 0, took = 0;
    const auto send = [&](int e) { ++sent; return gp_table_edge_publish(t, e, 7, &sent, sizeof(sent), nullptr) != 0; };
    const auto take = [&](int e) { uint64_t v = 0; int32_t n = 0; const bool ok = gp_table_edge_consume(t, e, 9, &v, sizeof(v), &n) && n; took += ok; return ok; };
    GP_EdgeMeterTotals m[2]{};
    const auto look = [&] { gp_table_meta_feed_tick(t, 1); CHECK(gp_table_meter_read(t, m, 2) == 2); };
    for (int k = 0; k < 7; ++k) send(0);
    while (take(0)) {}
    took = 0;
    CHECK(gp_table_meter_edges(t, 1) == 2);
    look();
    CHECK(!m[0].writes && !m[0].reads && !m[0].dropped);          // from here on
    uint64_t wrote = 0;
    for (int round = 0; round < 40; ++round) {
        for (int k = 0; k < round % 6; ++k) wrote += send(0);
        for (int k = 0; k < round % 3; ++k) take(0);
        look();
        CHECK(m[0].writes == wrote && m[0].reads == took && m[0].writes == m[0].reads + m[0].dropped + m[0].occupancy);
    }
    CHECK(m[0].dropped > 0 && took > 0 && (m[0].flags & GP_META_FLAG_READERS));
    // The true numbers are the test's own: what it wrote and took, and what it can still take now.
    const uint64_t taken = took;
    const auto counted = m[0];
    while (take(0)) {}
    const uint64_t waiting = took - taken, over = wrote - taken - waiting;
    CHECK(counted.occupancy == waiting && counted.dropped == over);
    std::printf("proof | a reader     | true: written %llu, taken %llu, overwritten %llu, waiting %llu | counted: %llu, %llu, %llu, %u\n",
                (unsigned long long)wrote, (unsigned long long)taken, (unsigned long long)over, (unsigned long long)waiting,
                (unsigned long long)counted.writes, (unsigned long long)counted.reads, (unsigned long long)counted.dropped, counted.occupancy);
    // Nobody reads the second. One that comes later is given what it takes, and no more.
    for (int k = 0; k < 5; ++k) CHECK(send(1));
    look();
    CHECK(m[1].writes == 5 && !m[1].reads && !m[1].occupancy && !(m[1].flags & GP_META_FLAG_READERS));
    std::printf("proof | nobody reads | true: written 5, taken 0 | counted: %llu, %llu\n", (unsigned long long)m[1].writes, (unsigned long long)m[1].reads);
    CHECK(gp_table_edge_subscribe(t, 1, 9));
    look();
    CHECK(!m[1].reads);
    took = 0;
    for (int k = 0; k < 2; ++k) CHECK(send(1));
    while (take(1)) {}
    look();
    CHECK(took >= 2 && m[1].reads <= took && m[1].reads >= 2 && (m[1].flags & GP_META_FLAG_READERS));
    // A packet that comes after a tick's end and is taken as the next one starts has waited a tick; one that comes and goes
    // within a tick has not.
    while (take(0)) {}
    look();
    const auto lay = [&](bool between) { const auto was = m[0].occupancy_sum; if (between) CHECK(send(0)); gp_table_meter_begin_tick(t); if (!between) CHECK(send(0)); CHECK(take(0)); look(); return m[0].occupancy_sum - was; };
    CHECK(lay(true) == 1 && lay(false) == 0 && lay(true) == 1 && !m[0].occupancy);
    CHECK(send(0)); look();
    const auto lying = m[0].occupancy_sum;
    gp_table_meter_begin_tick(t);
    CHECK(gp_table_meter_read(t, m, 2) == 2 && m[0].occupancy_sum == lying);      // counted at the end already
    CHECK(gp_table_meter_edges(t, 0) == 0 && gp_table_get_meta_group_count(t) == 0);
    send(0);
    CHECK(gp_table_meter_edges(t, 1) == 2);
    look();
    CHECK(!m[0].writes && !m[1].writes);
    std::printf("%s written = taken + overwritten + waiting, and nothing is taken where nobody reads\n", failures == before ? "ok  " : "FAIL");
    gp_table_destroy(t);
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: edge_meter_test <work folder> [page]\n"); return 2; }
    const fs::path work = fs::path(argv[1]) / ("edge_meter_" + std::to_string(std::chrono::system_clock::now().time_since_epoch().count() / 1000000));
    fs::create_directories(work);
    const fs::path page = argc > 2 ? fs::path(argv[2]) : work / "page.html";
    cost(1500);
    runs_and_length();
    what_became_of_them();
    const std::string row = headless_rows::build_named("canvas_row", work / "module_library");
    if (row.empty()) { std::printf("FAIL the canvas row did not build\n"); return 1; }

    // machine: canvas port in -> pass -> canvas port out. room: a table holding a machine.
    NodusHeadlessGraph* g = nodus_headless_create();
    const int in = nodus_headless_declare_canvas_port(g, "in", GP_CANVAS_PORT_IN, 1), out = nodus_headless_declare_canvas_port(g, "out", GP_CANVAS_PORT_OUT, 1);
    int root = nodus_headless_canvas_root_module(g);
    const int inner = pass(g, "machine/pass");
    cable(g, root, in, inner, 0); cable(g, inner, 1, root, out);
    const auto machine = state_of(g, work / "machine.canvas");
    g = nodus_headless_create();
    CHECK(hold(g, "room/machine", row, machine) == 0);
    const auto room = state_of(g, work / "room.canvas");

    // top: feed (IN) -> "sender", whose output crosses straight into the machine inside "room", which nobody reads.
    NodusHeadlessGraph* top = nodus_headless_create();
    const int feed = nodus_headless_declare_canvas_port(top, "feed", GP_CANVAS_PORT_IN, 1);
    root = nodus_headless_canvas_root_module(top);
    const int sender = hold(top, "sender", row, machine), holder = hold(top, "room", row, room);
    const int entry = cable(top, root, feed, sender, port(0, 0));
    NodusHeadlessGraph* inside = nodus_headless_row_canvas(top, holder, 0);
    CHECK(inside && nodus_headless_row_canvas(top, sender, 0) && nodus_headless_row_canvas(inside, 0, 0));
    char why[256] = {};
    const auto wire_fifo = tensors(6);
    const int wire = nodus_headless_connect_across(top, sender, port(0, 1), inside, 0, port(0, 0), "", &wire_fifo, why, sizeof(why));
    CHECK(wire >= 0);
    if (wire < 0) std::printf("connect_across: %s\n", why);
    CHECK(nodus_headless_graph_report_begin(top, page.string().c_str(), "run", "Edge meter test"));

    std::vector<uint8_t> payload(1000, 7);
    int sent = 0;
    const auto tick = [&](int n, size_t bytes) {
        for (int k = 0; k < n; ++k) {
            const uint64_t shape[1] = {bytes};
            const uint64_t t = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
            payload[0] = uint8_t(k);
            CHECK(t && nodus_tensor_write(t, 0, payload.data(), bytes) == int64_t(bytes));
            if (nodus_headless_canvas_port_publish(top, "feed", &t, sizeof(t))) ++sent; else nodus_tensor_destroy(t);
            CHECK(nodus_headless_step(top, 1.0 / 60.0));
        }
    };
    tick(3, 1000);
    // Timing is on loan: off until somebody looks, on in every canvas while they do, and off again after.
    const auto timed = [&](NodusHeadlessGraph* canvas, int m) { uint64_t runs = 0; double seconds = 0; return nodus_headless_get_module_timing(canvas, m, &runs, &seconds) != 0; };
    CHECK(!timed(top, sender) && !timed(inside, 0));
    // A tick of this small tree with timing off, on, and off again: the middle one of many, and how far they lie apart.
    const auto ticks = [&](const char* what) {
        std::vector<double> us;
        for (int k = 0; k < 2000; ++k) {
            const auto a = std::chrono::steady_clock::now();
            CHECK(nodus_headless_step(top, 1.0 / 60.0));
            us.push_back(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - a).count());
        }
        std::sort(us.begin(), us.end());
        std::printf("proof | us a tick, timing %-9s | quarter %.1f | middle %.1f | three quarters %.1f\n", what, us[500], us[1000], us[1500]);
    };
    ticks("off");
    CHECK(nodus_headless_meter_edges(top, 1000000, "cost") > 0);
    ticks("on");
    CHECK(nodus_headless_meter_edges(top, 0, "") == 0);
    ticks("off again");
    CHECK(!timed(top, sender) && !timed(inside, 0));
    const int paths = nodus_headless_meter_edges(top, 1000, "before");
    CHECK(timed(top, sender) && timed(inside, 0));
    CHECK(paths >= 6);   // the entry, two in each of two machines, and the wire
    sent = 0;
    tick(30, 1000);
    const int in_window = sent;
    // Saved while metered: the file has nothing of the meter.
    const fs::path metered_file = work / "metered.canvas", plain_file = work / "plain.canvas";
    CHECK(nodus_headless_save_file(top, metered_file.string().c_str()));
    CHECK(nodus_headless_meter_edges(top, 0, "") == 0);
    CHECK(nodus_headless_save_file(top, plain_file.string().c_str()));
    const std::string with = read(metered_file), without = read(plain_file);
    CHECK(!with.empty() && with.size() == without.size());
    tick(1, 1000);      // the canvas inside leaves before a tick of its own
    const bool gone = !timed(top, sender) && !timed(inside, 0);
    CHECK(gone);
    std::printf("%s nothing is timed once nobody looks\n", gone ? "ok  " : "FAIL");
    // Asked for by a call of its own, it stays on through a loan and after it.
    CHECK(nodus_headless_set_module_timing_enabled(inside, 1) && nodus_headless_meter_edges(top, 2, "kept") == paths);
    tick(5, 1000);
    CHECK(timed(inside, 0) && !timed(top, sender) && nodus_headless_set_module_timing_enabled(inside, 0) && !timed(inside, 0));
    std::printf("%s nothing of the meter is saved\n", with.size() == without.size() ? "ok  " : "FAIL");

    // A second window under another name, with smaller tensors: its own entry, from zero, and it ends by itself.
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    CHECK(nodus_headless_meter_edges(top, 20, "after") == paths);
    tick(12, 250);
    CHECK(nodus_headless_meter_edges(top, 20, "after") == paths);   // asked again: the lease is longer, the readings go on
    tick(22, 250);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    // The table holding the room runs Free: the room and the machine in it are still read, and it runs on.
    CHECK(nodus_headless_set_module_exec_mode(top, holder, 3) && nodus_headless_meter_edges(top, 20, "free") == paths);
    for (int k = 0; k < 24; ++k) { tick(1, 250); std::this_thread::sleep_for(std::chrono::milliseconds(3)); }
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    int32_t mode = -1;
    CHECK(nodus_headless_get_module_exec_mode(top, holder, &mode) && mode == 3);
    CHECK(nodus_headless_graph_report_finish(top, 1));
    const std::string text = read(page);
    const auto entry_of = [&](const char* id) {
        const auto at = text.find(std::string("PAGES.push({\"id\":\"") + id + "\"");
        return at == std::string::npos ? std::string() : text.substr(at, text.find('\n', at) - at);
    };
    const std::string before = entry_of("run/before"), after = entry_of("run/after"), whole = entry_of("run");
    CHECK(!before.empty() && !after.empty() && !whole.empty());
    const std::string free = entry_of("run/free");
    const bool nested = free.find("room/machine") != std::string::npos;
    CHECK(nested);
    std::printf("%s a canvas under a Free table is read\n", nested ? "ok  " : "FAIL");
    CHECK(before.find("\"ticks\":30") != std::string::npos);
    // The feed's edge: flags 3 (metered, tensors), 30 ticks, every packet, 1,000 bytes each.
    const std::string fed = "[3,30," + std::to_string(in_window) + ",";
    const auto at = before.find(fed);
    const bool counted = at != std::string::npos && before.find("," + std::to_string(in_window * 1000) + ",", at) != std::string::npos;
    CHECK(in_window > 0 && counted);
    std::printf("%s the page has %d packets of 1,000 bytes as %d bytes, not %d handles\n", counted ? "ok  " : "FAIL", in_window, in_window * 1000, in_window);
    // The wire between canvases is in no scheduler's table: it is read all the same.
    const auto wires = before.find("\"wires\":[[");
    CHECK(wires != std::string::npos && before.find(",[3,30,", wires) != std::string::npos &&
          before.find(",[3,30,0,", wires) == std::string::npos);
    std::printf("wire: %s\n", wires == std::string::npos ? "missing" : before.substr(wires, 120).c_str());
    CHECK(whole.find(",[3,30,") == std::string::npos && whole.find(",[3,3") == std::string::npos);
    CHECK(nodus_headless_meter_edges(inside, 5, "x") == -1 && nodus_headless_meter_edges(top, -1, "x") == -1);
    (void)entry;
    nodus_headless_destroy(top);
    std::printf("%d failures\npage %s\n", failures, page.string().c_str());
    return failures ? 1 : 0;
}
