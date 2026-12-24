// kit_test <work dir> <nodus_row_build> [<page>]: a group of tables handed to another instance as a kit (kit_records.h). Two plain
// Nodus graphs in one process, joined by a hub link; one offers a row worker, the other makes the kit.
//   1 what cannot be a kit is refused, and a kit is not handed over before it is really there
//   2 planting changes nothing here: the group runs as before while its source travels and is built and laid there
//   3 handed over, the group's tables stand still here and the same tensors come back, in order, from the other instance
//   4 taken back, the group runs here again; lifted, its table there is stopped
//   5 no tensor is left over
//   6 a group of tables in a canvas that a canvas row holds is a kit as well (its roots stand in that canvas), and one that
//     is asked to change hands while tensors wait on its cables waits for them, with its supply pinched, and then does:
//     handed over and taken back while an item is given every tick, every item comes out and none is wrong (what is still
//     inside the other instance when a kit is taken back is the one thing the instance that takes it back cannot see)
// With <page> the home graph also writes its graph report there, a reading for each step (laid, handed over, taken back), and each step lasts a few seconds: the kit as a reading gives it, and a page to look at.
#include "row_program.h"   // first: winsock2.h before windows.h
#include "nodus_headless_abi.h"
#include "kit_records.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <thread>

namespace fs = std::filesystem;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %d %s\n", __LINE__, #c); ++failures; } } while (0)

int main(int argc, char** argv) {
    if (argc != 3 && argc != 4) return 2;
    const std::string repo = NODUS_REPO_ROOT;
    const fs::path at = fs::absolute(fs::path(argv[1]) / ("kit_test_" + std::to_string(std::time(nullptr))));
    fs::create_directories(at);
    NodusHeadlessGraph *home = nodus_headless_create(), *away = nodus_headless_create();
    if (argc == 4) CHECK(nodus_headless_graph_report_begin(home, argv[3], "kit", "Kit test"));
    const auto build = [&](const std::string& source) {
        char id[1024] = {};
        CHECK(nodus_headless_build_plugin_source(source.c_str(), repo.c_str(), (repo + "/module_library").c_str(), id, sizeof(id)));
        return std::string(id);
    };
    const auto widen = build(repo + "/tests/fixtures/chain_widen.cpp"), narrow = build(repo + "/tests/fixtures/chain_narrow.cpp");
    const int32_t type = nodus_headless_abstract_tensor_type_id();
    const auto put_table = [&](NodusHeadlessGraph* canvas, const char* label, const std::string& id) {
        GP_CanvasModuleDesc d{};
        d.w = 200; d.h = 100;
        std::snprintf(d.label, sizeof(d.label), "%s", label);
        const int32_t m = nodus_headless_add_module(canvas, &d);
        const GP_CanvasModuleRowDesc rows[] = {{0, 0, 1, 0, nullptr}, {1, 0, 0, 1, id.c_str()}, {2, 0, 1, 0, nullptr}};
        CHECK(m >= 0 && nodus_headless_set_module_rows(canvas, m, rows, 3) && nodus_headless_set_module_stack_contract(canvas, m, 1) && nodus_headless_set_port_empty(canvas, m, 0, 5));
        return m;
    };
    const auto put_edge = [&](NodusHeadlessGraph* canvas, int32_t a, int32_t ac, int32_t b, int32_t bc) {
        const GP_CanvasEdgeDesc e{a, ac, b, bc};
        const NodusHeadlessFifoConfig fifo{8, 64, 0, type, 2, 0, 0};
        const int32_t edge = nodus_headless_add_edge(canvas, &e, 0);
        CHECK(edge >= 0 && nodus_headless_configure_edge_fifo(canvas, edge, &fifo));
    };
    const auto table = [&](const char* label, const std::string& id) { return put_table(home, label, id); };
    const auto lay = [&](int32_t a, int32_t ac, int32_t b, int32_t bc) { put_edge(home, a, ac, b, bc); };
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

    // The hub, and the link to the other side's row worker, offered over it: as a house and its worker are joined.
    {
        uint8_t key[32];
        nodus::link::random_bytes(key, sizeof(key));
        std::ofstream(at / "link.key", std::ios::binary).write(reinterpret_cast<const char*>(key), sizeof(key));
    }
    const std::string key_file = (at / "link.key").string();
    const int32_t hub = nodus_headless_open_link_host(home, "hub", "hub", 0, 0, key_file.c_str());
    const int32_t rows = nodus_headless_open_link_host(home, "rows", "rows", 0, 0, key_file.c_str());
    CHECK(hub > 0 && rows > 0 && nodus_headless_hub_offer(home, "hub", "rows", "ws", "127.0.0.1", uint16_t(rows)));
    CHECK(nodus_headless_open_link_dial(away, "home", "ws", "127.0.0.1", uint16_t(hub), "hub", key_file.c_str()));
    CHECK(nodus_headless_hub_cable(away, "home", "rowwork", "rows") && nodus_headless_offer_rows(away, "rowwork", (at / "there").string().c_str(), argv[2], 2));

    CHECK(nodus_headless_share_graph(away, "home") && nodus_headless_view_graph(home, "hub", "Away", 500));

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
        if (away) nodus_headless_step(away, 1. / 60.);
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
    // A reading of its own for each step, when a page is written.
    const auto reading = [&](const char* name, double seconds) {
        if (argc != 4) return;
        drain(4000);
        CHECK(nodus_headless_meter_edges(home, 1000000, name) > 0);
        for (const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds); std::chrono::steady_clock::now() < until;) { give(); step(); std::this_thread::sleep_for(std::chrono::milliseconds(4)); }
        drain(4000);
        CHECK(nodus_headless_meter_edges(home, 1000000, "moving on") > 0);      // what comes next is not this step's reading
    };
    run(20);
    CHECK(came == sent && !wrong);
    const int before = tensors();

    // 1
    char why[1024] = {}, source[4096] = {};
    uint64_t key = 0;
    CHECK(nodus_headless_fuse_source(home, group, 2, repo.c_str(), source, sizeof(source), why, sizeof(why)));
    const std::string fused = build(source);
    CHECK(nodus_headless_plant_kit(home, group, 2, repo.c_str(), fused.c_str(), "hub", &key, why, sizeof(why)) < 0);       // no worker's link
    CHECK(nodus_headless_plant_kit(home, group, 2, repo.c_str(), fused.c_str(), "nowhere", &key, why, sizeof(why)) < 0);
    const int32_t planter = nodus_headless_plant_kit(home, group, 2, repo.c_str(), fused.c_str(), "rows", &key, why, sizeof(why));
    CHECK(planter >= 0 && key);
    if (planter < 0) std::printf("not planted: %s\n", why);
    CHECK(nodus_headless_plant_kit(home, group, 2, repo.c_str(), fused.c_str(), "rows", &key, why, sizeof(why)) == planter);   // again: the same one
    CHECK(nodus_headless_kit_count(home, "rows") == 1);
    // The worker's link answers to the planter now: no work shift can take it as well.
    CHECK(nodus_headless_shift_table(home, line[0], "rows", repo.c_str(), why, sizeof(why)) < 0 && std::string(why).find("answers to") != std::string::npos);
    CHECK(!nodus_headless_hand_kit(home, "rows", key, 1, why, sizeof(why)));                                                // not there yet
    CHECK(!paused(group[0]) && !paused(group[1]));
    if (argc == 4) CHECK(nodus_headless_meter_edges(home, 1000000, "planted") > 0);

    // 2
    int32_t state[6] = {};
    char said[1024] = {};
    const auto began = std::chrono::steady_clock::now();
    const auto seconds = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count(); };
    double built = 0, laid = 0, rooted = 0;
    while (seconds() < 900) {
        give(); step();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        uint64_t k = 0;
        CHECK(nodus_headless_kit_state(home, "rows", 0, &k, state, said, sizeof(said)) && k == key);
        if (state[0] == nodus::work::kKitRefused) break;
        if (!built && state[0] >= nodus::work::kKitBuilt) built = seconds();
        if (!laid && state[0] == nodus::work::kKitLaid) laid = seconds();
        if (laid && state[1] == state[2]) { rooted = seconds(); break; }
    }
    drain(4000);
    std::printf("the kit: %d roots; built there after %.1f s, laid after %.1f s, every root linked after %.1f s %s\n", state[1], built, laid, rooted, said);
    CHECK(state[0] == nodus::work::kKitLaid && state[1] == 1 && state[2] == 1 && !state[3] && state[5] == 2);
    CHECK(came == sent && !wrong && !paused(group[0]));
    reading("laid there", 5);

    // 3
    {   // with tensors inside the group it waits to change hands, its supply pinched, and none is lost by the asking
        CHECK(nodus_headless_set_module_paused(home, group[1], 1));        // so they wait on the cable between its two tables
        for (int k = 0; k < 6; ++k) { give(); step(); }
        for (int k = 0; k < 20; ++k) step();
        CHECK(nodus_headless_hand_kit(home, "rows", key, 1, why, sizeof(why)) == 2 && std::string(why).find("waiting") != std::string::npos && !paused(group[0]));
        nodus_headless_kit_state(home, "rows", 0, nullptr, state, nullptr, 0);
        CHECK(state[3] == 2);                                              // waiting to be handed over
        CHECK(nodus_headless_hand_kit(home, "rows", key, 1, why, sizeof(why)) == 2);   // asked again: the same wait
        for (int k = 0; k < 20; ++k) { give(); step(); }
        nodus_headless_kit_state(home, "rows", 0, nullptr, state, nullptr, 0);
        CHECK(state[3] == 2 && !paused(group[0]));                         // a stopped table uses nothing up
        CHECK(nodus_headless_set_module_paused(home, group[1], 0));
        for (int k = 0; k < 4000 && state[3] == 2; ++k) {                  // an item given every tick while it waits
            give(); step();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            nodus_headless_kit_state(home, "rows", 0, nullptr, state, said, sizeof(said));
        }
        CHECK(state[3] == 1 && paused(group[0]) == 1 && paused(group[1]) == 1);
        if (state[3] != 1) std::printf("not handed over: %s\n", said);
        drain(4000);
        CHECK(came == sent && !wrong);
    }
    const bool handed = nodus_headless_hand_kit(home, "rows", key, 1, why, sizeof(why)) != 0;
    CHECK(handed);
    if (!handed) std::printf("not handed over: %s\n", why);
    CHECK(paused(group[0]) == 1 && paused(group[1]) == 1);
    const int was = came;
    const auto t0 = std::chrono::steady_clock::now();
    const int ticks = run(60);
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    CHECK(came == sent && came == was + 60 && !wrong);
    std::printf("handed over: %d of 60 back through the other instance, %d wrong, %.0f a second (%d ticks to drain)\n", came - was, wrong, 60 / std::max(took, 1e-9), ticks);
    give(); const int one = drain(4000);
    std::printf("one tensor in to out through the kit: %d ticks\n", one);
    reading("handed over", 6);

    // 4
    CHECK(nodus_headless_hand_kit(home, "rows", key, 0, why, sizeof(why)) && !paused(group[0]) && !paused(group[1]));
    run(20);
    CHECK(came == sent && !wrong);
    reading("taken back", 4);
    CHECK(nodus_headless_hand_kit(home, "rows", key, 2, why, sizeof(why)));
    for (int k = 0; k < 4000 && state[0] != nodus::work::kKitLifted; ++k) {
        step(); std::this_thread::sleep_for(std::chrono::milliseconds(2));
        nodus_headless_kit_state(home, "rows", 0, nullptr, state, nullptr, 0);
    }
    CHECK(state[0] == nodus::work::kKitLifted && state[4] == 1);
    {   // A lifted kit holds no links: its roots are closed at home, their offers withdrawn, and their ends there closed too.
        const std::string root = "k" + nodus::work::kit_name(key).substr(8) + ".0";
        uint64_t report[16] = {};
        int32_t link_state = 0;
        CHECK(!nodus_headless_link_report(root.c_str(), &link_state, report) && !nodus_headless_link_report((root + ".r").c_str(), &link_state, report));
        CHECK(!nodus_headless_close_link(home, root.c_str()));      // closed already
        // Handed over again: its roots are opened again, both ends, and it runs there as before.
        int32_t again[6] = {};
        for (int k = 0; k < 6000; ++k) {
            nodus_headless_hand_kit(home, "rows", key, 1, why, sizeof(why));
            step(); std::this_thread::sleep_for(std::chrono::milliseconds(2));
            nodus_headless_kit_state(home, "rows", 0, nullptr, again, nullptr, 0);
            if (again[3] == 1) break;
        }
        CHECK(again[3] == 1 && again[0] == nodus::work::kKitLaid && again[2] == again[1]);
        CHECK(nodus_headless_link_report(root.c_str(), &link_state, report) != 0);
        const int had = came;
        run(30);
        CHECK(came == sent && !wrong && came >= had + 30);
        std::printf("lifted, its roots closed; handed over again: stage %d, %d of %d roots linked, %d more through it (%s)\n", again[0], again[2], again[1], came - had, why);
        CHECK(nodus_headless_hand_kit(home, "rows", key, 2, why, sizeof(why)));
        for (int k = 0; k < 4000; ++k) {
            step(); std::this_thread::sleep_for(std::chrono::milliseconds(2));
            nodus_headless_kit_state(home, "rows", 0, nullptr, state, nullptr, 0);
            if (state[0] == nodus::work::kKitLifted && state[3] == 0) break;
        }
        CHECK(state[0] == nodus::work::kKitLifted && state[4] == 1);
    }
    run(10);
    CHECK(came == sent && !wrong);

    // 6
    {   // the same kind of kit, of a group in a canvas that a canvas row of home holds
        const std::string holder_row = build(repo + "/module_library/source/tools/canvas_row.cpp");
        const std::string frame_text = "CANVAS V4\n1280 720 48\nOFFSET 0 0\n";
        std::vector<uint8_t> frame(16 + frame_text.size());
        const uint32_t head[2] = {0x3152434E, 1};      // "NCR1" v1: the canvas file
        const uint64_t frame_size = frame_text.size();
        std::memcpy(frame.data(), head, 8); std::memcpy(frame.data() + 8, &frame_size, 8); std::memcpy(frame.data() + 16, frame_text.data(), frame_text.size());
        GP_CanvasModuleDesc d{};
        d.w = 260; d.h = 120;
        std::snprintf(d.label, sizeof(d.label), "nested chain");
        const int32_t holder = nodus_headless_add_module(home, &d);
        const GP_CanvasModuleRowDesc held_row[] = {{1, 0, 0, 1, holder_row.c_str()}};
        CHECK(holder >= 0 && nodus_headless_set_module_rows(home, holder, held_row, 1) && nodus_headless_set_module_stack_contract(home, holder, 1) &&
              nodus_headless_set_row_state(home, holder, 0, frame.data(), frame.size()));
        NodusHeadlessGraph* inner = nodus_headless_row_canvas(home, holder, 0);
        CHECK(inner && inner != home);
        // given -> widen -> narrow -> widen -> narrow -> made; the group is the middle two
        const int32_t inner_in = nodus_headless_declare_canvas_port(inner, "given", GP_CANVAS_PORT_IN, 0), inner_out = nodus_headless_declare_canvas_port(inner, "made", GP_CANVAS_PORT_OUT, 0);
        const int32_t inner_root = nodus_headless_canvas_root_module(inner);
        const int32_t w0 = put_table(inner, "widen 0", widen), n0 = put_table(inner, "narrow 0", narrow), w1 = put_table(inner, "widen 1", widen), n1 = put_table(inner, "narrow 1", narrow);
        put_edge(inner, inner_root, inner_in, w0, 0); put_edge(inner, w0, 1, n0, 0); put_edge(inner, n0, 1, w1, 0); put_edge(inner, w1, 1, n1, 0); put_edge(inner, n1, 1, inner_root, inner_out);
        const int32_t nested_group[] = {n0, w1};
        // The canvas row takes up the canvas's ports as its own, once its cables carry tensors (asking for the canvas again).
        CHECK(nodus_headless_row_canvas(home, holder, 0) == inner);
        const int32_t given2 = nodus_headless_declare_canvas_port(home, "given2", GP_CANVAS_PORT_IN, 0), made2 = nodus_headless_declare_canvas_port(home, "made2", GP_CANVAS_PORT_OUT, 0);
        const int32_t row_ports = GP_CANVAS_ROW_PORT_CONTACT_BASE;
        put_edge(home, root, given2, holder, row_ports); put_edge(home, holder, row_ports + 1, root, made2);
        // skip: the canvas row runs every tick, with or without something given, so what is inside its canvas keeps moving
        CHECK(nodus_headless_set_port_empty(home, holder, row_ports, 4));

        struct Stream { const char *in, *out; int pairs, sent = 0, came = 0, wrong = 0; };
        Stream nest{"given2", "made2", 2};
        const auto feed = [&](Stream& s) {
            std::vector<double> v(16);
            for (int i = 0; i < 16; ++i) v[size_t(i)] = s.sent + i * .01;
            const uint64_t shape[1] = {v.size()};
            const uint64_t h = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
            nodus_tensor_write(h, 0, v.data(), v.size() * 8);
            if (nodus_headless_canvas_port_publish(home, s.in, &h, sizeof(h))) ++s.sent; else nodus_tensor_destroy(h);
        };
        const auto beat = [&](Stream& s, bool give_one) {
            if (give_one) feed(s);
            nodus_headless_step(home, 1. / 60.);
            if (away) nodus_headless_step(away, 1. / 60.);
            uint64_t h = 0;
            for (size_t n = 0; nodus_headless_canvas_port_consume(home, s.out, &h, sizeof(h), &n) && h; h = 0) {
                std::vector<double> v(16);
                const bool read = nodus_tensor_read(h, 0, v.data(), v.size() * 8) == int64_t(v.size() * 8);
                nodus_tensor_destroy(h);
                bool good = read;
                for (int i = 0; good && i < 16; ++i) good = std::abs(v[size_t(i)] - (s.came + i * .01 + s.pairs * .075)) < 1e-9;
                s.wrong += !good; ++s.came;
            }
        };
        const auto empty_out = [&](Stream& s, int most) { int ticks = 0; while (s.came < s.sent && ticks < most) { beat(s, false); std::this_thread::sleep_for(std::chrono::milliseconds(1)); ++ticks; } };
        const auto paused_in = [&](NodusHeadlessGraph* canvas, int32_t m) { int32_t p = -1; nodus_headless_get_module_paused(canvas, m, &p); return p; };
        for (int k = 0; k < 20; ++k) beat(nest, true);
        empty_out(nest, 4000);
        CHECK(nest.sent > 0 && nest.came == nest.sent && !nest.wrong);          // the chain works through the canvas row

        uint64_t nested_key = 0, listed = 0;
        int32_t nested_state[6] = {};
        CHECK(nodus_headless_fuse_source(inner, nested_group, 2, repo.c_str(), source, sizeof(source), why, sizeof(why)));
        const std::string nested_fused = build(source);
        const int32_t nested_planter = nodus_headless_plant_kit(inner, nested_group, 2, repo.c_str(), nested_fused.c_str(), "rows", &nested_key, why, sizeof(why));
        CHECK(nested_planter >= 0 && nested_key && nested_key != key);
        if (nested_planter < 0) std::printf("not planted in the nested canvas: %s\n", why);
        CHECK(nodus_headless_kit_count(home, "rows") == 2);
        CHECK(!nodus_headless_hand_kit(home, "rows", nested_key, 1, why, sizeof(why)));            // not there yet
        CHECK(!paused_in(inner, n0) && !paused_in(inner, w1));
            const auto has_table = [&](NodusHeadlessGraph* canvas, const std::string& label) {
            for (int32_t m = 0, n = nodus_headless_get_module_count(canvas); m < n; ++m) {
                GP_CanvasModuleDesc found{};
                if (nodus_headless_get_module_desc(canvas, m, &found) && label == found.label) return true;
            }
            return false;
        };
        const std::string root_send = "link k" + nodus::work::kit_name(nested_key).substr(8) + ".0 bulk send";
        CHECK(has_table(inner, root_send) && !has_table(home, root_send));
        for (const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(900); std::chrono::steady_clock::now() < until;) {
            beat(nest, true);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            CHECK(nodus_headless_kit_state(home, "rows", 1, &listed, nested_state, said, sizeof(said)) && listed == nested_key);
            if (nested_state[0] == nodus::work::kKitRefused || (nested_state[0] == nodus::work::kKitLaid && nested_state[1] == nested_state[2])) break;
        }
        empty_out(nest, 4000);
        std::printf("the nested kit: stage %d, %d roots, %d linked %s\n", nested_state[0], nested_state[1], nested_state[2], said);
        CHECK(nested_state[0] == nodus::work::kKitLaid && nested_state[1] == 1 && nested_state[2] == 1 && !nested_state[3] && nested_state[5] == 2);
        CHECK(nest.came == nest.sent && !nest.wrong && !paused_in(inner, n0));

        // Handed over with an item given every tick: its supply is pinched until its cables are empty, and then it changes hands
        const int32_t asked = nodus_headless_hand_kit(home, "rows", nested_key, 1, why, sizeof(why));
        CHECK(asked == 1 || asked == 2);
        for (int k = 0; k < 4000; ++k) {
            nodus_headless_kit_state(home, "rows", 1, nullptr, nested_state, said, sizeof(said));
            if (nested_state[3] == 1) break;
            beat(nest, true);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(nested_state[3] == 1 && paused_in(inner, n0) == 1 && paused_in(inner, w1) == 1);
        if (nested_state[3] != 1) std::printf("the nested kit was not handed over: %s\n", said);
        const int before_handed = nest.came;
        for (int k = 0; k < 60; ++k) { beat(nest, true); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
        empty_out(nest, 4000);
        CHECK(nest.came == nest.sent && nest.came > before_handed && !nest.wrong);       // every item sent came out, through the other instance
        std::printf("the nested kit handed over (asked: %d): %d sent, %d came, %d wrong\n", asked, nest.sent, nest.came, nest.wrong);

        // Taken back with an item given every tick: what feeds its roots is pinched until their home ends are empty
        const int32_t back = nodus_headless_hand_kit(home, "rows", nested_key, 0, why, sizeof(why));
        CHECK(back == 1 || back == 2);
        for (int k = 0; k < 4000; ++k) {
            nodus_headless_kit_state(home, "rows", 1, nullptr, nested_state, said, sizeof(said));
            if (nested_state[3] == 0) break;
            beat(nest, true);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(nested_state[3] == 0 && !paused_in(inner, n0) && !paused_in(inner, w1));
        if (nested_state[3] != 0) std::printf("the nested kit was not taken back: %s\n", said);
        for (int k = 0; k < 60; ++k) { beat(nest, true); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
        empty_out(nest, 4000);
        // Items that were inside the other instance when the cables moved are not seen from here; the count is printed
        std::printf("the nested kit taken back (asked: %d): %d sent, %d came, %d wrong, %d left inside the other instance\n", back, nest.sent, nest.came, nest.wrong, nest.sent - nest.came);
        CHECK(!nest.wrong && nest.sent - nest.came <= 16);
        CHECK(nodus_headless_hand_kit(home, "rows", nested_key, 2, why, sizeof(why)) != 0);
        for (int k = 0; k < 4000 && nested_state[0] != nodus::work::kKitLifted; ++k) {
            beat(nest, false); std::this_thread::sleep_for(std::chrono::milliseconds(2));
            nodus_headless_kit_state(home, "rows", 1, nullptr, nested_state, nullptr, 0);
        }
        CHECK(nested_state[0] == nodus::work::kKitLifted && nested_state[4] == 1);

        // 7: a table carried whole with its canvas. A table of home writes straight into a table inside the canvas (a wire
        // from the tree's top, which is a root already), and the canvas's own port gives what it makes (a cable at the table).
        {
            GP_CanvasModuleDesc cd{};
            cd.w = 260; cd.h = 120;
            std::snprintf(cd.label, sizeof(cd.label), "carried chain");
            const int32_t carrier = nodus_headless_add_module(home, &cd);
            CHECK(carrier >= 0 && nodus_headless_set_module_rows(home, carrier, held_row, 1) && nodus_headless_set_module_stack_contract(home, carrier, 1) &&
                  nodus_headless_set_row_state(home, carrier, 0, frame.data(), frame.size()));
            NodusHeadlessGraph* whole = nodus_headless_row_canvas(home, carrier, 0);
            CHECK(whole && whole != home && whole != inner);
            const int32_t whole_out = nodus_headless_declare_canvas_port(whole, "made", GP_CANVAS_PORT_OUT, 0);
            const int32_t whole_root = nodus_headless_canvas_root_module(whole);
            const int32_t cn = put_table(whole, "narrow inside", narrow), cw = put_table(whole, "widen inside", widen), cl = put_table(whole, "narrow last", narrow);
            put_edge(whole, cn, 1, cw, 0); put_edge(whole, cw, 1, cl, 0); put_edge(whole, cl, 1, whole_root, whole_out);
            // A second way through, so that the kit has two roots: given5 -> widen beside -> (wire) -> narrow beside -> also -> made5
            const int32_t whole_also = nodus_headless_declare_canvas_port(whole, "also", GP_CANVAS_PORT_OUT, 0);
            const int32_t cb = put_table(whole, "narrow beside", narrow);
            put_edge(whole, cb, 1, whole_root, whole_also);
            // A third way, where the wire ends on a row's own port inside (as the wires of a laid house mostly do):
            // given6 -> widen -> narrow -> (wire) -> keep's port in; keep's port out -> third -> made6
            const std::string keep = build(repo + "/tests/fixtures/keep_row.cpp");
            const int32_t whole_third = nodus_headless_declare_canvas_port(whole, "third", GP_CANVAS_PORT_OUT, 0);
            GP_CanvasModuleDesc kd{};
            kd.w = 200; kd.h = 100;
            std::snprintf(kd.label, sizeof(kd.label), "keep inside");
            const int32_t ck = nodus_headless_add_module(whole, &kd);
            const GP_CanvasModuleRowDesc keep_row{1, 0, 0, 1, keep.c_str()};
            CHECK(ck >= 0 && nodus_headless_set_module_rows(whole, ck, &keep_row, 1) && nodus_headless_set_port_empty(whole, ck, row_ports, 4));
            put_edge(whole, ck, row_ports + 1, whole_root, whole_third);
            CHECK(nodus_headless_row_canvas(home, carrier, 0) == whole);
            // given3 -> widen outside -> (wire) -> narrow inside -> widen inside -> narrow last -> made -> made3
            const int32_t given3 = nodus_headless_declare_canvas_port(home, "given3", GP_CANVAS_PORT_IN, 0), made3 = nodus_headless_declare_canvas_port(home, "made3", GP_CANVAS_PORT_OUT, 0);
            const int32_t feeder = table("widen outside", widen);
            lay(root, given3, feeder, 0);
            const NodusHeadlessFifoConfig wire{8, 64, 0, type, 2, 0, 0};
            // A direct wire, as the wires of a laid house are; fuse_test has a joined one taken over.
            const int32_t wired = nodus_headless_connect_across(home, feeder, 1, whole, cn, 0, "", &wire, why, sizeof(why));
            CHECK(wired >= 0);
            put_edge(home, carrier, row_ports, root, made3);
            const int32_t given5 = nodus_headless_declare_canvas_port(home, "given5", GP_CANVAS_PORT_IN, 0), made5 = nodus_headless_declare_canvas_port(home, "made5", GP_CANVAS_PORT_OUT, 0);
            const int32_t beside = table("widen beside", widen);
            lay(root, given5, beside, 0);
            CHECK(nodus_headless_connect_across(home, beside, 1, whole, cb, 0, "", &wire, why, sizeof(why)) >= 0);
            put_edge(home, carrier, row_ports + 1, root, made5);
            const int32_t given6 = nodus_headless_declare_canvas_port(home, "given6", GP_CANVAS_PORT_IN, 0), made6 = nodus_headless_declare_canvas_port(home, "made6", GP_CANVAS_PORT_OUT, 0);
            const int32_t w6 = table("widen third", widen), n6 = table("narrow third", narrow);
            lay(root, given6, w6, 0); lay(w6, 1, n6, 0);
            CHECK(nodus_headless_connect_across(home, n6, 1, whole, ck, row_ports, "", &wire, why, sizeof(why)) >= 0);
            put_edge(home, carrier, row_ports + 2, root, made6);
            Stream third{"given6", "made6", 1};
            // The row keeps only the newest it was given, so this way is fed one at a time.
            const auto one_by_one = [&](int count) {
                for (int k = 0; k < count; ++k) {
                    beat(third, true);
                    for (int w = 0; w < 400 && third.came < third.sent; ++w) { beat(third, false); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
                }
            };
            one_by_one(10);
            CHECK(third.sent == 10 && third.came == 10 && !third.wrong);
            Stream side{"given5", "made5", 1};
            for (int k = 0; k < 20; ++k) beat(side, true);
            empty_out(side, 4000);
            CHECK(side.sent > 0 && side.came == side.sent && !side.wrong);

            Stream car{"given3", "made3", 2};
            for (int k = 0; k < 20; ++k) beat(car, true);
            empty_out(car, 4000);
            CHECK(car.sent > 0 && car.came == car.sent && !car.wrong);          // the chain works through the wire and the canvas
            std::printf("carried whole, at home: %d sent, %d came, %d wrong\n", car.sent, car.came, car.wrong);

            uint64_t whole_key = 0;
            int32_t ws[6] = {};
            int32_t which = nodus_headless_kit_count(home, "rows");      // the place of the next kit among the link's
            const int32_t whole_planter = nodus_headless_plant_canvas_kit(home, carrier, repo.c_str(), "rows", &whole_key, why, sizeof(why));
            CHECK(whole_planter >= 0 && whole_key && nodus_headless_kit_count(home, "rows") == which + 1);
            if (whole_planter < 0) std::printf("not planted whole: %s\n", why);
            CHECK(nodus_headless_plant_canvas_kit(home, carrier, repo.c_str(), "rows", &listed, why, sizeof(why)) == whole_planter && listed == whole_key);   // asked again
            CHECK(nodus_headless_plant_canvas_kit(home, feeder, repo.c_str(), "rows", &listed, why, sizeof(why)) < 0);      // holds no canvas
            for (int k = 0; whole_planter >= 0 && k < 240000; ++k) {
                beat(car, false);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                CHECK(nodus_headless_kit_state(home, "rows", which, &listed, ws, said, sizeof(said)) && listed == whole_key);
                if (ws[0] == nodus::work::kKitRefused || (ws[0] == nodus::work::kKitLaid && ws[1] == ws[2])) break;
            }
            std::printf("the kit carried whole: stage %d, %d roots, %d linked %s\n", ws[0], ws[1], ws[2], said);
            CHECK(ws[0] == nodus::work::kKitLaid && ws[1] == 3 && ws[2] == 3 && !ws[3]);      // three roots: each wire in shares one with a cable out, one each way
            const auto through = [&](Stream& s) {      // one tensor, in to out: the ticks it takes
                empty_out(s, 4000);
                feed(s);
                int ticks = 0;
                while (s.came < s.sent && ticks < 2000) { beat(s, false); std::this_thread::sleep_for(std::chrono::milliseconds(1)); ++ticks; }
                return ticks;
            };
            const int ticks_home = through(car);
            for (int k = 0; k < 20; ++k) beat(car, true);
            empty_out(car, 4000);
            CHECK(car.came == car.sent && !car.wrong);                           // planted, laid there, and still run here

            const int32_t over = nodus_headless_hand_kit(home, "rows", whole_key, 1, why, sizeof(why));
            CHECK(over != 0);
            for (int k = 0; k < 4000; ++k) {
                beat(car, true);
                nodus_headless_kit_state(home, "rows", which, nullptr, ws, said, sizeof(said));
                if (ws[3] == 1) break;
            }
            CHECK(ws[3] == 1 && paused_in(home, carrier) == 1);
            if (ws[3] != 1) std::printf("the kit carried whole was not handed over: %s %s\n", why, said);
            const int here = car.came;
            for (int k = 0; k < 300; ++k) { beat(car, true); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
            empty_out(car, 8000);
            CHECK(car.came == car.sent && !car.wrong && car.came > here + 250);  // every one came back, through the other instance
            std::printf("the kit carried whole handed over (asked: %d): %d sent, %d came, %d wrong\n", over, car.sent, car.came, car.wrong);
            const int ticks_away = through(car);
            const int side_here = side.came;
            for (int k = 0; k < 200; ++k) { beat(side, true); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
            empty_out(side, 8000);
            CHECK(side.came == side.sent && !side.wrong && side.came > side_here + 150);      // the second root carries its own way through
            std::printf("the second root, handed over: %d sent, %d came, %d wrong\n", side.sent, side.came, side.wrong);
            one_by_one(30);
            CHECK(third.sent == 40 && third.came == 40 && !third.wrong);                      // a wire that ends on a row's port there
            std::printf("the third root, to a row's own port, handed over: %d sent, %d came, %d wrong\n", third.sent, third.came, third.wrong);
            std::printf("one tensor in to out through the carried canvas: %d ticks at home, %d ticks through the other instance\n", ticks_home, ticks_away);

            const int32_t back = nodus_headless_hand_kit(home, "rows", whole_key, 0, why, sizeof(why));
            CHECK(back != 0);
            for (int k = 0; k < 4000; ++k) {
                beat(car, false);
                nodus_headless_kit_state(home, "rows", which, nullptr, ws, said, sizeof(said));
                if (ws[3] == 0) break;
            }
            CHECK(ws[3] == 0 && !paused_in(home, carrier));
            if (ws[3] != 0) std::printf("the kit carried whole was not taken back: %s %s\n", why, said);
            for (int k = 0; k < 100; ++k) beat(car, true);
            empty_out(car, 4000);
            CHECK(car.came == car.sent && !car.wrong);
            std::printf("the kit carried whole taken back (asked: %d): %d sent, %d came, %d wrong\n", back, car.sent, car.came, car.wrong);
            // Duty (docs/TWIN_DUTY.md): laid and not handed over, the other instance runs only the tables it is given, and
            // those stand stopped here once it has answered. The link lost, they run here again.
            {
                const std::string kit_label = "kit " + nodus::work::kit_name(whole_key);
                const auto there = [&](const char* name) {
                    NodusHeadlessGraph* c = nullptr;
                    const int32_t m = nodus_headless_find_place(away, (kit_label + "|" + name).c_str(), &c);
                    return m >= 0 && c ? paused_in(c, m) : -1;
                };
                const auto settle = [&] {
                    int32_t ok = 0;
                    for (int k = 0; k < 6000 && !ok; ++k) { beat(car, false); std::this_thread::sleep_for(std::chrono::milliseconds(1)); ok = nodus_headless_settle_kit_duty(home, "rows", whole_key, why, sizeof(why)); }
                    return ok;
                };
                CHECK(there("narrow inside") == 0 && there("widen inside") == 0 && there("narrow last") == 0);      // as laid, it runs whole there
                CHECK(nodus_headless_kit_duty(home, "rows", whole_key, nullptr, nullptr, 0, why, sizeof(why)) == 1);   // none: it stands stopped there
                CHECK(nodus_headless_settle_kit_duty(home, "rows", whole_key, why, sizeof(why)) == 0);                 // not answered yet
                CHECK(settle() == 1);
                CHECK(there("narrow inside") == 1 && there("widen inside") == 1 && there("narrow last") == 1);
                CHECK(!paused_in(whole, cn) && !paused_in(whole, cw) && !paused_in(whole, cl));
                std::printf("duty none: there %d %d %d stopped, here %d %d %d (%s)\n", there("narrow inside"), there("widen inside"), there("narrow last"), paused_in(whole, cn), paused_in(whole, cw), paused_in(whole, cl), why);
                NodusHeadlessGraph* of[1] = {whole};
                const int32_t one[1] = {cw};
                CHECK(nodus_headless_kit_duty(home, "rows", whole_key, of, one, 1, why, sizeof(why)) == 2);
                CHECK(!paused_in(whole, cw));                                                                           // nothing changes here until it has answered
                CHECK(settle() == 1);
                CHECK(there("narrow inside") == 1 && there("widen inside") == 0 && there("narrow last") == 1);
                CHECK(!paused_in(whole, cn) && paused_in(whole, cw) == 1 && !paused_in(whole, cl));
                std::printf("duty one table: there %d %d %d stopped, here %d %d %d (%s)\n", there("narrow inside"), there("widen inside"), there("narrow last"), paused_in(whole, cn), paused_in(whole, cw), paused_in(whole, cl), why);
                NodusHeadlessGraph* top_of_it[1] = {home};
                const int32_t all[1] = {carrier};
                CHECK(nodus_headless_kit_duty(home, "rows", whole_key, top_of_it, all, 1, why, sizeof(why)) < 0);      // the whole kit is handed over, not given as duty
                const int32_t feed_only[1] = {feeder};
                CHECK(nodus_headless_kit_duty(home, "rows", whole_key, top_of_it, feed_only, 1, why, sizeof(why)) < 0);  // not under the kit's table
                CHECK(nodus_headless_kit_duty(home, "rows", whole_key, nullptr, nullptr, 0, why, sizeof(why)) == 3);   // back to none
                CHECK(settle() == 1);
                CHECK(there("widen inside") == 1 && !paused_in(whole, cw));
                for (int k = 0; k < 100; ++k) beat(car, true);
                empty_out(car, 4000);
                CHECK(car.came == car.sent && !car.wrong);                                                              // the chain runs here as before
                std::printf("duty none again: there %d stopped, here %d; %d sent, %d came, %d wrong\n", there("widen inside"), paused_in(whole, cw), car.sent, car.came, car.wrong);
            }
            CHECK(nodus_headless_hand_kit(home, "rows", whole_key, 2, why, sizeof(why)) != 0);
            for (int k = 0; k < 30000 && ws[0] != nodus::work::kKitLifted; ++k) {
                beat(car, false); std::this_thread::sleep_for(std::chrono::milliseconds(2));
                nodus_headless_kit_state(home, "rows", which, nullptr, ws, nullptr, 0);
            }
            CHECK(ws[0] == nodus::work::kKitLifted);

            // 8: the same, where the wire into the canvas carries bytes: each token crosses as a tensor of those bytes.
            // given4 -> tensors to bytes (home) -> (wire of 128-byte tokens) -> bytes to tensors (inside) -> made -> made4
            const auto byte_table = [&](NodusHeadlessGraph* canvas, const char* name, bool back) {
                GP_CanvasModuleDesc bd{};
                bd.w = 220; bd.h = 80;
                std::snprintf(bd.label, sizeof(bd.label), "%s", name);
                const int32_t m = nodus_headless_add_module(canvas, &bd);
                const GP_CanvasModuleRowDesc one{1, 0, 0, 1, "nodus.bytes.as_tensor"};
                const uint32_t set[3] = {0x31544142u, 128, back ? 1u : 0u};
                CHECK(m >= 0 && nodus_headless_set_module_rows(canvas, m, &one, 1) && nodus_headless_set_row_state(canvas, m, 0, reinterpret_cast<const uint8_t*>(set), sizeof(set)) &&
                      nodus_headless_set_port_empty(canvas, m, row_ports, 4));
                return m;
            };
            std::snprintf(cd.label, sizeof(cd.label), "carried bytes");
            const int32_t bearer = nodus_headless_add_module(home, &cd);
            CHECK(bearer >= 0 && nodus_headless_set_module_rows(home, bearer, held_row, 1) && nodus_headless_set_module_stack_contract(home, bearer, 1) &&
                  nodus_headless_set_row_state(home, bearer, 0, frame.data(), frame.size()));
            NodusHeadlessGraph* bytes_in = nodus_headless_row_canvas(home, bearer, 0);
            CHECK(bytes_in && bytes_in != whole);
            const int32_t bytes_out = nodus_headless_declare_canvas_port(bytes_in, "made", GP_CANVAS_PORT_OUT, 0);
            const int32_t wrap = byte_table(bytes_in, "bytes to tensors", false);
            put_edge(bytes_in, wrap, row_ports + 1, nodus_headless_canvas_root_module(bytes_in), bytes_out);
            CHECK(nodus_headless_row_canvas(home, bearer, 0) == bytes_in);
            const int32_t given4 = nodus_headless_declare_canvas_port(home, "given4", GP_CANVAS_PORT_IN, 0), made4 = nodus_headless_declare_canvas_port(home, "made4", GP_CANVAS_PORT_OUT, 0);
            const int32_t unwrap = byte_table(home, "tensors to bytes", true);
            lay(root, given4, unwrap, row_ports);
            const NodusHeadlessFifoConfig byte_wire{128, 64, 0, 0, 0, 0, 0};
            CHECK(nodus_headless_connect_across(home, unwrap, row_ports + 1, bytes_in, wrap, row_ports, "", &byte_wire, why, sizeof(why)) >= 0);
            put_edge(home, bearer, row_ports, root, made4);
            Stream by{"given4", "made4", 0};
            for (int k = 0; k < 20; ++k) beat(by, true);
            empty_out(by, 4000);
            CHECK(by.sent > 0 && by.came == by.sent && !by.wrong);
            std::printf("carried bytes, at home: %d sent, %d came, %d wrong\n", by.sent, by.came, by.wrong);
            uint64_t bytes_key = 0;
            which = nodus_headless_kit_count(home, "rows");
            const int32_t bytes_planter = nodus_headless_plant_canvas_kit(home, bearer, repo.c_str(), "rows", &bytes_key, why, sizeof(why));
            CHECK(bytes_planter >= 0 && bytes_key && bytes_key != whole_key);
            if (bytes_planter < 0) std::printf("the canvas with a wire of bytes was not planted: %s\n", why);
            for (int k = 0; bytes_planter >= 0 && k < 240000; ++k) {
                beat(by, false);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                CHECK(nodus_headless_kit_state(home, "rows", which, &listed, ws, said, sizeof(said)) && listed == bytes_key);
                if (ws[0] == nodus::work::kKitRefused || (ws[0] == nodus::work::kKitLaid && ws[1] == ws[2])) break;
            }
            CHECK(ws[0] == nodus::work::kKitLaid && ws[1] == 1 && ws[2] == 1);
            if (ws[0] != nodus::work::kKitLaid) std::printf("the kit with a wire of bytes: stage %d %s\n", ws[0], said);
            CHECK(nodus_headless_hand_kit(home, "rows", bytes_key, 1, why, sizeof(why)) != 0);
            for (int k = 0; k < 4000; ++k) {
                beat(by, true);
                nodus_headless_kit_state(home, "rows", which, nullptr, ws, said, sizeof(said));
                if (ws[3] == 1) break;
            }
            CHECK(ws[3] == 1 && paused_in(home, bearer) == 1);
            const int had = by.came;
            for (int k = 0; k < 300; ++k) { beat(by, true); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
            empty_out(by, 8000);
            CHECK(by.came == by.sent && !by.wrong && by.came > had + 250);
            std::printf("the kit with a wire of bytes handed over: %d sent, %d came, %d wrong\n", by.sent, by.came, by.wrong);
            CHECK(nodus_headless_hand_kit(home, "rows", bytes_key, 0, why, sizeof(why)) != 0);
            for (int k = 0; k < 4000; ++k) {
                beat(by, false);
                nodus_headless_kit_state(home, "rows", which, nullptr, ws, said, sizeof(said));
                if (ws[3] == 0) break;
            }
            CHECK(ws[3] == 0 && !paused_in(home, bearer));
            for (int k = 0; k < 100; ++k) beat(by, true);
            empty_out(by, 4000);
            CHECK(by.came == by.sent && !by.wrong);
            std::printf("the kit with a wire of bytes taken back: %d sent, %d came, %d wrong\n", by.sent, by.came, by.wrong);
            // 8b: capacity. A canvas with two tables, one of whose rows the other instance cannot build (chain_local.cpp).
            // The kit is not refused: it is laid without that row, its table there stands stopped, and the other runs.
            {
                const std::string local = build(repo + "/tests/fixtures/chain_local.cpp");
                std::snprintf(cd.label, sizeof(cd.label), "carried lacking");
                const int32_t lacker = nodus_headless_add_module(home, &cd);
                CHECK(lacker >= 0 && nodus_headless_set_module_rows(home, lacker, held_row, 1) && nodus_headless_set_module_stack_contract(home, lacker, 1) &&
                      nodus_headless_set_row_state(home, lacker, 0, frame.data(), frame.size()));
                NodusHeadlessGraph* lacking = nodus_headless_row_canvas(home, lacker, 0);
                CHECK(lacking && lacking != bytes_in);
                CHECK(put_table(lacking, "narrow kept", narrow) >= 0 && put_table(lacking, "local only", local) >= 0);
                // Two tables whose names run past the 63 characters a label holds and share those: by label neither has a
                // place; by identity ("@<identity>" as a place's segment) each has its own, there as here.
                const std::string long_name = "a table of this canvas whose name is longer than a label holds, the ";
                const std::string first_name = long_name + "first", second_name = long_name + "second";
                const int32_t long_a = put_table(lacking, first_name.c_str(), narrow), long_b = put_table(lacking, second_name.c_str(), narrow);
                CHECK(long_a >= 0 && long_b >= 0 && long_name.size() > 63);
                CHECK(nodus_headless_set_module_identity(lacking, long_a, first_name.c_str()) && nodus_headless_set_module_identity(lacking, long_b, second_name.c_str()));
                CHECK(nodus_headless_row_canvas(home, lacker, 0) == lacking);
                uint64_t lack_key = 0;
                const int32_t lack_at = nodus_headless_kit_count(home, "rows");
                const int32_t lack_planter = nodus_headless_plant_canvas_kit(home, lacker, repo.c_str(), "rows", &lack_key, why, sizeof(why));
                CHECK(lack_planter >= 0 && lack_key);
                if (lack_planter < 0) std::printf("the canvas with a row that cannot be built there was not planted: %s\n", why);
                for (int k = 0; lack_planter >= 0 && k < 240000; ++k) {
                    beat(by, false);
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    CHECK(nodus_headless_kit_state(home, "rows", lack_at, &listed, ws, said, sizeof(said)) && listed == lack_key);
                    if (ws[0] == nodus::work::kKitRefused || ws[0] == nodus::work::kKitLaid) break;
                }
                CHECK(ws[0] == nodus::work::kKitLaid && std::strstr(said, "stand stopped") && std::strstr(said, "chain_local"));
                NodusHeadlessGraph *there_a = nullptr, *there_b = nullptr;
                const std::string under = "kit " + nodus::work::kit_name(lack_key) + "|";
                const int32_t kept = nodus_headless_find_place(away, (under + "narrow kept").c_str(), &there_a), dead = nodus_headless_find_place(away, (under + "local only").c_str(), &there_b);
                CHECK(kept >= 0 && dead >= 0 && there_a && there_b && paused_in(there_a, kept) == 0 && paused_in(there_b, dead) == 1);
                std::printf("capacity: stage %d; there, \"narrow kept\" paused %d and \"local only\" paused %d; %s\n", ws[0], kept >= 0 ? paused_in(there_a, kept) : -1, dead >= 0 ? paused_in(there_b, dead) : -1, said);
                NodusHeadlessGraph *long_at = nullptr, *long_at_b = nullptr;
                const int32_t by_label = nodus_headless_find_place(away, (under + first_name.substr(0, 63)).c_str(), &long_at);
                const int32_t by_first = nodus_headless_find_place(away, (under + "@" + first_name).c_str(), &long_at);
                const int32_t by_second = nodus_headless_find_place(away, (under + "@" + second_name).c_str(), &long_at_b);
                CHECK(by_label < 0 && by_first >= 0 && by_second >= 0 && by_first != by_second && long_at == long_at_b && long_at == there_a);
                std::printf("long names: by the 63 characters they share %d; by identity tables %d and %d of one canvas there\n", by_label, by_first, by_second);

                // 8c: cleared. This instance has the other one take the kit out of its canvas: the table and the canvas
                // under it are gone there, what stood before it still stands, and handed over again it is laid from nothing.
                const auto table_there = [&](const std::string& label) {
                    for (int32_t m = 0, n = nodus_headless_get_module_count(away); m < n; ++m) {
                        GP_CanvasModuleDesc d{};
                        if (nodus_headless_get_module_desc(away, m, &d) && label == d.label) return m;
                    }
                    return -1;
                };
                const std::string kit_label = "kit " + nodus::work::kit_name(lack_key);
                const int32_t tables_there = nodus_headless_get_module_count(away), wires_there = nodus_headless_wire_count(away);
                CHECK(table_there(kit_label) == tables_there - 1);
                CHECK(nodus_headless_hand_kit(home, "rows", lack_key, 5, why, sizeof(why)) == 0);      // not while it stands laid
                CHECK(nodus_headless_hand_kit(home, "rows", lack_key, 2, why, sizeof(why)) != 0);
                for (int k = 0; k < 20000; ++k) {
                    beat(by, false);
                    nodus_headless_kit_state(home, "rows", lack_at, &listed, ws, said, sizeof(said));
                    if (ws[0] == nodus::work::kKitLifted) break;
                }
                CHECK(ws[0] == nodus::work::kKitLifted && table_there(kit_label) >= 0);      // lifted: stopped there, still standing
                CHECK(nodus_headless_hand_kit(home, "rows", lack_key, 5, why, sizeof(why)) == 1);
                for (int k = 0; k < 20000; ++k) {
                    beat(by, false);
                    nodus_headless_kit_state(home, "rows", lack_at, &listed, ws, said, sizeof(said));
                    if (std::strstr(said, "cleared")) break;
                }
                CHECK(std::strstr(said, "cleared") && table_there(kit_label) < 0 && nodus_headless_get_module_count(away) == tables_there - 1);
                CHECK(nodus_headless_find_place(away, (under + "narrow kept").c_str(), &there_a) < 0 && nodus_headless_wire_count(away) <= wires_there);
                std::printf("cleared: %s; the other canvas has %d tables (it had %d)\n", said, nodus_headless_get_module_count(away), tables_there);
                for (int k = 0; k < 200; ++k) beat(by, true);      // both instances go on running
                empty_out(by, 8000);
                CHECK(by.came == by.sent && !by.wrong);
                // Asked for again: it is no longer lifted, and is being laid there (handing over is asked once it is).
                CHECK(nodus_headless_hand_kit(home, "rows", lack_key, 1, why, sizeof(why)) == 0 && std::strstr(why, "being laid there again"));
                for (int k = 0; k < 240000; ++k) {
                    beat(by, false);
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    nodus_headless_kit_state(home, "rows", lack_at, &listed, ws, said, sizeof(said));
                    if (ws[0] == nodus::work::kKitRefused || ws[0] == nodus::work::kKitLaid) break;
                }
                const int32_t again = nodus_headless_find_place(away, (under + "narrow kept").c_str(), &there_a);
                CHECK(ws[0] == nodus::work::kKitLaid && table_there(kit_label) == tables_there - 1 && again >= 0 && there_a && paused_in(there_a, again) == 0);
                std::printf("laid again after the clear: stage %d, %d tables there; %s\n", ws[0], nodus_headless_get_module_count(away), said);
            }
            // 9: handed over again, and the other instance is gone (its links with it). The kit comes home by itself and
            // goes on here. Not when a page is written: that page shows the other instance.
            if (argc != 4) {
                CHECK(nodus_headless_hand_kit(home, "rows", bytes_key, 1, why, sizeof(why)) != 0);
                for (int k = 0; k < 4000; ++k) {
                    beat(by, true);
                    nodus_headless_kit_state(home, "rows", which, nullptr, ws, said, sizeof(said));
                    if (ws[3] == 1) break;
                }
                for (int k = 0; k < 100; ++k) { beat(by, true); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
                empty_out(by, 8000);
                CHECK(ws[3] == 1 && by.came == by.sent && !by.wrong);
                nodus_headless_destroy(away);
                away = nullptr;
                int ticks = 0;
                for (; ticks < 20000; ++ticks) {
                    beat(by, false); std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    nodus_headless_kit_state(home, "rows", which, nullptr, ws, said, sizeof(said));
                    if (ws[3] == 0) break;
                }
                CHECK(ws[3] == 0 && !paused_in(home, bearer) && std::strstr(said, "came home by itself"));
                const int lost_before = by.came;
                for (int k = 0; k < 100; ++k) beat(by, true);
                empty_out(by, 4000);
                CHECK(by.came == by.sent && !by.wrong && by.came >= lost_before + 100);
                CHECK(tensors() <= before + 2);      // nothing of the kit's is left over; counted here, since what this instance
                                                     // goes on asking the other one (its graph, its hub) now waits on dead links
                std::printf("the other instance gone: the kit came home after %d ticks (%s); then %d sent, %d came, %d wrong\n", ticks, said, by.sent, by.came, by.wrong);
            }
        }
    }

    // 5
    for (int k = 0; k < 200; ++k) { step(); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
    if (argc == 4) {
        CHECK(nodus_headless_meter_edges(home, 0, "") == 0 && nodus_headless_graph_report_finish(home, 1));
        std::ifstream in(argv[3], std::ios::binary);
        const std::string page((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const auto has = [&](const std::string& what) { return page.find(what) != std::string::npos; };
        CHECK(has("\"kits\":[{\"canvas\":0,\"tables\":[" + std::to_string(group[0]) + "," + std::to_string(group[1]) + "]"));
        CHECK(has("\"stage\":4,\"handed\":0") && has("\"stage\":4,\"handed\":1") && has("\"name\":\"" + nodus::work::kit_name(key) + "\",\"peer\":\"hub\""));
        CHECK(has("kit " + nodus::work::kit_name(key)));      // its table, in the other instance's graph
    }
    const int after = tensors();
    CHECK(after <= before + 2 || !away);
    std::printf("tensors before %d, after %d; %d sent, %d came, %d wrong\n", before, after, sent, came, wrong);
    std::printf("kit_test: %d failures\n", failures);
    if (away) nodus_headless_destroy(away);
    nodus_headless_destroy(home);
    return failures ? 1 : 0;
}
