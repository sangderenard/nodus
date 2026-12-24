// kit_local_test <work dir>: a kit whose place is this instance (kit_records.h): the group's one row laid beside it, in its own canvas.
//   1 planting it (no link) changes nothing: the group runs as before, its table is laid beside it and kept in "kits here"
//   2 handed over, the group's tables stand still and the same tensors come back, in order, through the kit's table
//   3 it changes hands only when the cables that move are empty
//   4 taken back, the group runs again and the kit's table stays laid; lifted, its table stands still
//   5 no tensor is left over
#include "row_program.h"   // first: winsock2.h before windows.h
#include "nodus_headless_abi.h"
#include "kit_records.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <thread>

namespace fs = std::filesystem;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %d %s\n", __LINE__, #c); ++failures; } } while (0)

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const std::string repo = NODUS_REPO_ROOT;
    NodusHeadlessGraph* home = nodus_headless_create();
    const auto build = [&](const std::string& source) {
        char id[1024] = {};
        CHECK(nodus_headless_build_plugin_source(source.c_str(), repo.c_str(), (repo + "/module_library").c_str(), id, sizeof(id)));
        return std::string(id);
    };
    const auto widen = build(repo + "/tests/fixtures/chain_widen.cpp"), narrow = build(repo + "/tests/fixtures/chain_narrow.cpp");
    const int32_t type = nodus_headless_abstract_tensor_type_id();
    const auto table = [&](const char* label, const std::string& id) {
        GP_CanvasModuleDesc d{};
        d.w = 200; d.h = 100;
        std::snprintf(d.label, sizeof(d.label), "%s", label);
        const int32_t m = nodus_headless_add_module(home, &d);
        const GP_CanvasModuleRowDesc rows[] = {{0, 0, 1, 0, nullptr}, {1, 0, 0, 1, id.c_str()}, {2, 0, 1, 0, nullptr}};
        CHECK(m >= 0 && nodus_headless_set_module_rows(home, m, rows, 3) && nodus_headless_set_module_stack_contract(home, m, 1) && nodus_headless_set_port_empty(home, m, 0, 5));
        return m;
    };
    const auto lay = [&](int32_t a, int32_t ac, int32_t b, int32_t bc) {
        const GP_CanvasEdgeDesc e{a, ac, b, bc};
        const NodusHeadlessFifoConfig fifo{8, 64, 0, type, 2, 0, 0};
        const int32_t edge = nodus_headless_add_edge(home, &e, 0);
        CHECK(edge >= 0 && nodus_headless_configure_edge_fifo(home, edge, &fifo));
    };
    // given -> widen 0 -> narrow 0 -> [widen 1 -> narrow 1] -> widen 2 -> narrow 2 -> made; each pair adds .075
    const int32_t in = nodus_headless_declare_canvas_port(home, "given", GP_CANVAS_PORT_IN, 0), out = nodus_headless_declare_canvas_port(home, "made", GP_CANVAS_PORT_OUT, 0);
    const int32_t root = nodus_headless_canvas_root_module(home);
    std::vector<int32_t> line;
    const int pairs = 3;
    int32_t from = root, contact = in;
    for (int k = 0; k < pairs; ++k) {
        const int32_t w = table(("widen " + std::to_string(k)).c_str(), widen), n = table(("narrow " + std::to_string(k)).c_str(), narrow);
        lay(from, contact, w, 0); lay(w, 1, n, 0);
        line.push_back(w); line.push_back(n);
        from = n; contact = 1;
    }
    lay(from, contact, root, out);
    const int32_t group[] = {line[2], line[3]};

    int sent = 0, came = 0, wrong = 0;
    const auto give = [&] {
        std::vector<double> v(16);
        for (int i = 0; i < 16; ++i) v[size_t(i)] = sent + i * .01;
        const uint64_t shape[1] = {v.size()};
        const uint64_t h = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
        nodus_tensor_write(h, 0, v.data(), v.size() * 8);
        if (nodus_headless_canvas_port_publish(home, "given", &h, sizeof(h))) ++sent; else nodus_tensor_destroy(h);
    };
    const auto step = [&] {
        nodus_headless_step(home, 1. / 60.);
        uint64_t h = 0;
        for (size_t n = 0; nodus_headless_canvas_port_consume(home, "made", &h, sizeof(h), &n) && h; h = 0) {
            std::vector<double> v(16);
            const bool read = nodus_tensor_read(h, 0, v.data(), v.size() * 8) == int64_t(v.size() * 8);
            nodus_tensor_destroy(h);
            bool good = read;
            for (int i = 0; good && i < 16; ++i) good = std::abs(v[size_t(i)] - (came + i * .01 + pairs * .075)) < 1e-9;
            wrong += !good; ++came;
        }
    };
    const auto drain = [&](int most) { int ticks = 0; while (came < sent && ticks < most) { step(); std::this_thread::sleep_for(std::chrono::milliseconds(1)); ++ticks; } return ticks; };
    const auto tensors = [] { int n = 0; for (uint64_t id = 1; id <= 65536; ++id) { NodusTensorDesc d{}; n += nodus_tensor_describe(id, &d) == NODUS_OK; } return n; };
    const auto run = [&](int items) { for (int k = 0; k < items; ++k) { give(); step(); } return drain(4000); };
    const auto paused = [&](int32_t m) { int32_t p = -1; nodus_headless_get_module_paused(home, m, &p); return p; };
    const auto find = [&](const std::string& label) {
        for (int32_t m = 0, n = nodus_headless_get_module_count(home); m < n; ++m) {
            GP_CanvasModuleDesc d{};
            if (nodus_headless_get_module_desc(home, m, &d) && label == std::string(d.label, strnlen(d.label, sizeof(d.label)))) return m;
        }
        return int32_t(-1);
    };
    run(20);
    CHECK(came == sent && !wrong);
    const int before = tensors();
    const int32_t tables_before = nodus_headless_get_module_count(home);

    // 1
    char why[1024] = {}, source[4096] = {};
    uint64_t key = 0;
    CHECK(nodus_headless_fuse_source(home, group, 2, repo.c_str(), source, sizeof(source), why, sizeof(why)));
    const std::string fused = build(source);
    const int32_t planter = nodus_headless_plant_kit(home, group, 2, repo.c_str(), fused.c_str(), "", &key, why, sizeof(why));
    if (planter < 0) std::printf("not planted: %s\n", why);
    CHECK(planter >= 0 && key);
    CHECK(nodus_headless_plant_kit(home, group, 2, repo.c_str(), fused.c_str(), nullptr, &key, why, sizeof(why)) == planter);     // again: the same one
    CHECK(nodus_headless_get_module_count(home) == tables_before + 2);                                                               // its planter and its table
    const int32_t kit = find("kit " + nodus::work::kit_name(key));
    CHECK(kit >= 0 && find("kits here") == planter && !paused(group[0]) && !paused(group[1]) && !paused(kit));
    CHECK(nodus_headless_kit_count(home, "") == 1 && nodus_headless_kit_count(home, "rows") == 0);
    int32_t state[6] = {};
    uint64_t named = 0;
    CHECK(nodus_headless_kit_state(home, "", 0, &named, state, nullptr, 0) && named == key);
    CHECK(state[0] == nodus::work::kKitLaid && state[1] == 0 && state[2] == 0 && !state[3] && !state[4] && state[5] == 2);        // laid here: no roots
    run(30);
    CHECK(came == sent && !wrong && !paused(group[0]));                                                                              // the originals run as before

    // 2, 3
    // Asks, and when the change has to wait for its cables to empty, runs until it is made (or refused).
    const auto change = [&](int32_t how) {
        int32_t done = nodus_headless_hand_kit(home, "", key, how, why, sizeof(why));
        for (int k = 0; done == 2 && k < 2000; ++k) {
            step();
            int32_t now[6] = {};
            if (!nodus_headless_kit_state(home, "", 0, nullptr, now, why, sizeof(why))) return false;
            if (now[3] != 2 && now[3] != 3) done = (now[3] == 1) == (how == 1) ? 1 : 0;
        }
        return done == 1;
    };
    {   // with tensors inside the group it waits for them, the supply held back, and none is lost
        CHECK(nodus_headless_set_module_paused(home, group[1], 1));
        for (int k = 0; k < 6; ++k) { give(); step(); }
        for (int k = 0; k < 20; ++k) step();
        const int32_t asked = nodus_headless_hand_kit(home, "", key, 1, why, sizeof(why));
        CHECK(asked == 2 && std::string(why).find("waiting") != std::string::npos && !paused(group[0]));
        CHECK(nodus_headless_kit_state(home, "", 0, nullptr, state, nullptr, 0) && state[3] == 2);
        CHECK(nodus_headless_set_module_paused(home, group[1], 0));
    }
    const bool handed = change(1);
    if (!handed) std::printf("not handed over: %s\n", why);
    drain(4000);
    CHECK(came == sent && !wrong);
    CHECK(handed && paused(group[0]) == 1 && paused(group[1]) == 1 && !paused(kit));
    CHECK(nodus_headless_kit_state(home, "", 0, nullptr, state, nullptr, 0) && state[3] == 1);
    const int was = came;
    run(60);
    CHECK(came == sent && came == was + 60 && !wrong);                                                                               // through the kit's table
    std::printf("handed over: %d of 60 back through the kit's table, %d wrong\n", came - was, wrong);

    // 4
    CHECK(change(0) && !paused(group[0]) && !paused(group[1]) && !paused(kit));
    run(20);
    CHECK(came == sent && !wrong);
    CHECK(change(1) && paused(group[0]) == 1);                                     // and over again
    run(10);
    CHECK(change(2) && !paused(group[0]) && !paused(group[1]) && paused(kit) == 1);
    run(10);
    CHECK(came == sent && !wrong);
    CHECK(nodus_headless_kit_state(home, "", 0, nullptr, state, nullptr, 0) && state[0] == nodus::work::kKitLifted && !state[3] && state[4] == 1);
    CHECK(find("kit " + nodus::work::kit_name(key)) == kit);                                                                          // still laid, stopped

    // 5
    for (int k = 0; k < 200; ++k) { step(); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
    const int after = tensors();
    CHECK(after <= before + 2);
    std::printf("tensors before %d, after %d; %d sent, %d came, %d wrong\n", before, after, sent, came, wrong);
    std::printf("kit_local_test: %d failures\n", failures);
    nodus_headless_destroy(home);
    return failures ? 1 : 0;
}
