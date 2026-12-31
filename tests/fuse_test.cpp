// fuse_test: a line of tables compiled into one row (nodus_headless_fuse_tables), and put back.
//   1 the same tensors, in order, before, during and after; none lost to the fused row, none left over
//   2 rows of the same class name, and a row that works on its own ports, live side by side in it
//   3 what cannot be one row is refused, and nothing is touched
//   4 it is timed against the tables apart: us a tick, and ticks from in to out
#include "nodus_headless_abi.h"
#include "graph_cluster.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %d %s\n", __LINE__, #c); ++failures; } } while (0)
using Clock = std::chrono::steady_clock;

// Each part by its name, or all of them: keeper, line, rollback, nested, cases, wide, boards, finder.
int main(int argc, char** argv) {
    const auto part = [&](const char* name) { return argc < 2 || !std::strcmp(argv[1], name); };
    const std::string repo = NODUS_REPO_ROOT;
    if (part("keeper")) {
        auto* map = nodus_headless_create();
        CHECK(map != nullptr);
        if (!map) return 1;
        char why[512]{};
        const int keeper = nodus_headless_fuse_itself(map, "old checkout", "old builder", "old table", why, sizeof(why));
        CHECK(keeper >= 0);
        if (keeper >= 0) {
            const std::string saved = "nodus fuse keeper 1\nrepo old checkout\nbuilder old builder\nquiet 17\nhold old table\n";
            const uint64_t length = saved.size();
            std::vector<uint8_t> state(sizeof(length) + saved.size());
            std::memcpy(state.data(), &length, sizeof(length));
            std::memcpy(state.data() + sizeof(length), saved.data(), saved.size());
            CHECK(nodus_headless_set_row_state(map, keeper, 0, state.data(), state.size()));
            CHECK(nodus_headless_set_module_paused(map, keeper, 1));
            CHECK(nodus_headless_fuse_itself(map, "new checkout", "new builder", "old table", why, sizeof(why)) == keeper);
            size_t bytes = 0;
            nodus_headless_get_row_state(map, keeper, 0, nullptr, 0, &bytes);
            state.resize(bytes);
            CHECK(nodus_headless_get_row_state(map, keeper, 0, state.data(), state.size(), &bytes));
            CHECK(bytes >= sizeof(length));
            if (bytes >= sizeof(length)) {
                const std::string result(state.begin() + sizeof(length), state.end());
                CHECK(result.find("\nrepo new checkout\nbuilder new builder\n") != std::string::npos);
                CHECK(result.find("\nquiet 17\n") != std::string::npos);
                CHECK(result.find("\nhold old table\n") != std::string::npos);
            }
            int32_t paused = 0;
            CHECK(nodus_headless_get_module_paused(map, keeper, &paused) && paused == 1);
        }
        nodus_headless_destroy(map);
        if (argc > 1) {
            std::printf("fuse_test keeper: %d failures\n", failures);
            return failures ? 1 : 0;
        }
    }
    auto* g = nodus_headless_create();
    const auto build = [&](const char* name) {
        char id[1024] = {};
        CHECK(nodus_headless_build_plugin_source((repo + "/tests/fixtures/" + name + ".cpp").c_str(), repo.c_str(), (repo + "/module_library").c_str(), id, sizeof(id)));
        return std::string(id);
    };
    const auto widen = build("chain_widen"), narrow = build("chain_narrow"), keep = build("keep_row");
    const int32_t type = nodus_headless_abstract_tensor_type_id();
    const auto table = [&](const char* label, const std::string& id, bool ports) {
        GP_CanvasModuleDesc d{};
        d.w = 200; d.h = 100;
        std::snprintf(d.label, sizeof(d.label), "%s", label);
        const int32_t m = nodus_headless_add_module(g, &d);
        std::vector<GP_CanvasModuleRowDesc> rows;
        if (!ports) rows.push_back({0, 0, 1, 0, nullptr});
        rows.push_back({1, 0, 0, 1, id.c_str()});
        if (!ports) rows.push_back({2, 0, 1, 0, nullptr});
        CHECK(m >= 0 && nodus_headless_set_module_rows(g, m, rows.data(), int(rows.size())));
        if (!ports) CHECK(nodus_headless_set_module_stack_contract(g, m, 1) && nodus_headless_set_port_empty(g, m, 0, 5));
        return m;
    };
    const auto lay = [&](int32_t a, int32_t ac, int32_t b, int32_t bc) {
        const GP_CanvasEdgeDesc e{a, ac, b, bc};
        const NodusHeadlessFifoConfig fifo{8, 64, 0, type, 2, 0, 0};
        const int32_t edge = nodus_headless_add_edge(g, &e, 0);
        CHECK(edge >= 0 && nodus_headless_configure_edge_fifo(g, edge, &fifo));
        return edge;
    };
    // widen -> narrow -> keep -> widen -> narrow -> ... : each pair of the line leaves the values as they were, plus .075
    const int32_t in = nodus_headless_declare_canvas_port(g, "given", GP_CANVAS_PORT_IN, 0), out = nodus_headless_declare_canvas_port(g, "made", GP_CANVAS_PORT_OUT, 0);
    const int32_t root = nodus_headless_canvas_root_module(g);   // there once a port is declared
    std::vector<int32_t> line;
    const int pairs = 4, row_port = GP_CANVAS_ROW_PORT_CONTACT_BASE;
    double added = pairs * .075;      // what the line adds to each value
    int32_t from = root, contact = in;
    for (int k = 0; k < pairs; ++k) {
        const int32_t w = table(("widen " + std::to_string(k)).c_str(), widen, false), n = table(("narrow " + std::to_string(k)).c_str(), narrow, false);
        lay(from, contact, w, 0); lay(w, 1, n, 0);
        line.push_back(w); line.push_back(n);
        from = n; contact = 1;
        if (k == 1) {
            const int32_t p = table("keep", keep, true);
            lay(n, 1, p, row_port);
            line.push_back(p);
            from = p; contact = row_port + 1;
        }
    }
    lay(from, contact, root, out);

    int sent = 0, came = 0, wrong = 0;
    const auto give = [&] {
        std::vector<double> v(16);
        for (int i = 0; i < 16; ++i) v[size_t(i)] = sent + i * .01;
        const uint64_t shape[1] = {v.size()};
        const uint64_t h = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
        nodus_tensor_write(h, 0, v.data(), v.size() * 8);
        if (nodus_headless_canvas_port_publish(g, "given", &h, sizeof(h))) ++sent; else nodus_tensor_destroy(h);
    };
    const auto step = [&] {
        nodus_headless_step(g, 1. / 60.);
        uint64_t h = 0;
        for (size_t n = 0; nodus_headless_canvas_port_consume(g, "made", &h, sizeof(h), &n) && h; h = 0) {
            std::vector<double> v(16);
            const bool read = nodus_tensor_read(h, 0, v.data(), v.size() * 8) == int64_t(v.size() * 8);
            nodus_tensor_destroy(h);
            bool good = read;
            for (int i = 0; good && i < 16; ++i) good = std::abs(v[size_t(i)] - (came + i * .01 + added)) < 1e-9;
            wrong += !good; ++came;
        }
    };
    const auto drain = [&] { int ticks = 0; while (came < sent && ticks < 500) { step(); ++ticks; } return ticks; };
    const auto tensors = [] { int n = 0; for (uint64_t id = 1; id <= 1u << 20; ++id) { NodusTensorDesc d{}; n += nodus_tensor_describe(id, &d) == NODUS_OK; } return n; };
    const auto measure = [&](const char* what) {
        drain();
        give();
        const int ticks = drain(), n = 3000, before = came;
        const auto began = Clock::now();
        for (int i = 0; i < n; ++i) { give(); step(); }
        const double us = std::chrono::duration<double, std::micro>(Clock::now() - began).count() / n;
        drain();
        std::printf("%-22s %7.1f us a tick at one item a tick, %d ticks from in to out, %d items\n", what, us, ticks, came - before);
        return us;
    };
    char why[600] = {};
    if (part("line")) {
    const int before = tensors();
    const double apart = measure("apart");
    CHECK(came == sent && !wrong);
    const auto fuse = [&](std::vector<int32_t> m) { why[0] = 0; return nodus_headless_fuse_tables(g, m.data(), int32_t(m.size()), repo.c_str(), nullptr, why, sizeof(why)); };

    const int32_t tables = nodus_headless_get_module_count(g);
    CHECK(fuse({line[0], line[0]}) < 0 && why[0]);
    CHECK(fuse({root, line[0]}) < 0 && why[0]);
    CHECK(nodus_headless_set_module_exec_skip_count(g, line[2], 3) && fuse({line[1], line[2]}) < 0 && why[0]);
    std::printf("refused: %s\n", why);
    CHECK(nodus_headless_set_module_exec_skip_count(g, line[2], 0) && nodus_headless_get_module_count(g) == tables);

    const auto began = Clock::now();
    const int32_t fused = fuse(line);
    std::printf("fused as table %d in %.1f s %s\n", fused, std::chrono::duration<double>(Clock::now() - began).count(), why);
    CHECK(fused >= 0);
    if (fused >= 0) {
        const double one = measure("as one row");
        CHECK(came == sent && !wrong);
        std::printf("%.1f times the speed\n", apart / one);
        CHECK(fuse({line[0]}) < 0);                                    // it is paused: it has no work of its own now
        // The whole network as one console program: it ends when idle, input starts it again, and it is where it was.
        std::string said;
        const auto order = [&](const std::string& text) {
            std::vector<char> out(1 << 16);
            const bool done = nodus_headless_instance_policy(g, text.c_str(), out.data(), int32_t(out.size())) != 0;
            said = out.data();
            return done;
        };
        const std::string at = "0 " + std::to_string(fused);
        const auto until = [&](auto&& f) {
            for (const auto end = Clock::now() + std::chrono::seconds(20); Clock::now() < end; std::this_thread::sleep_for(std::chrono::milliseconds(1))) { step(); if (f()) return true; }
            return false;
        };
        const auto stands = [&](const char* how) { return order("say") && said.find("capsule " + at + " " + how) != std::string::npos; };
        const auto idle = [&] { const auto t = Clock::now(); for (int i = 0; i < 3000; ++i) step(); return std::chrono::duration<double, std::micro>(Clock::now() - t).count() / 3000; };
        const double still = idle();
        if (order("capsules set idle 400\ncapsules on")) {
            CHECK(until([&] { return stands("dormant auto"); }));
            const double asleep = idle();
            for (int round = 0; round < 3; ++round) {
                const auto t = Clock::now();
                give();
                CHECK(until([&] { return came == sent; }) && !wrong && stands("running auto"));
                if (came != sent) std::printf("%d sent, %d back\n%s\n", sent, came, said.c_str());
                std::printf("woken by input, its answer after %.0f ms\n", std::chrono::duration<double, std::milli>(Clock::now() - t).count());
                for (int i = 0; i < 300; ++i) { give(); CHECK(until([&] { return came == sent; }) && !wrong); }
                std::printf("as its own program %d sent, %d back, %d wrong\n", sent, came, wrong);
                CHECK(until([&] { return stands("dormant auto"); }));
            }
            // Put to sleep with tensors waiting inside it, its output full: they come out when it goes on, the newest last.
            const auto first_of = [&] {
                uint64_t h = 0;
                size_t n = 0;
                double v = -1;
                if (!nodus_headless_canvas_port_consume(g, "made", &h, sizeof(h), &n) || !h) return v;
                nodus_tensor_read(h, 0, &v, 8);
                nodus_tensor_destroy(h);
                return v - added;
            };
            for (int i = 0; i < 400; ++i) { if (i % 8 == 0) give(); nodus_headless_step(g, 1. / 60.); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
            CHECK(order("capsules rest"));
            for (int i = 0; i < 3000 && !stands("dormant auto"); ++i) { nodus_headless_step(g, 1. / 60.); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
            CHECK(stands("dormant auto"));
            size_t held = 0;
            nodus_headless_get_row_state(g, fused, 0, nullptr, 0, &held);
            give();
            double last = -1;
            int out = 0;
            for (const auto end = Clock::now() + std::chrono::seconds(10); Clock::now() < end && std::abs(last - (sent - 1)) > 1e-6;) {
                nodus_headless_step(g, 1. / 60.);
                for (double v; (v = first_of()) > -.5; last = v, ++out) CHECK(v > last);
            }
            CHECK(std::abs(last - (sent - 1)) < 1e-6);
            std::printf("slept with %zu bytes of state, %d came out after\n", held, out);
            came = sent; wrong = 0;
            std::printf("nothing to do: %.1f us a tick here, %.1f us asleep\n", still, asleep);
        } else { std::printf("FAIL encapsidating: %s\n", said.c_str()); ++failures; }
        CHECK(nodus_headless_unfuse_tables(g, fused));
        measure("apart again");
        CHECK(came == sent && !wrong);
    }
    CHECK(tensors() == before);
    }
    nodus_headless_destroy(g);
    if (part("rollback")) {
        g = nodus_headless_create();
        const int32_t input = nodus_headless_declare_canvas_port(g, "given", GP_CANVAS_PORT_IN, 0);
        const int32_t output = nodus_headless_declare_canvas_port(g, "made", GP_CANVAS_PORT_OUT, 0);
        const int32_t base = nodus_headless_canvas_root_module(g);
        const int32_t group[] = {table("widen", widen, false), table("narrow", narrow, false)};
        lay(base, input, group[0], 0);
        const int32_t inside = lay(group[0], 1, group[1], 0);
        // The canvas requires this explicit type at both endpoints. The generated row does not advertise it.
        const int32_t edge_type = 71;
        CHECK(nodus_headless_set_module_io_types(g, group[1], nullptr, 0, &edge_type, 1));
        CHECK(nodus_headless_set_module_io_types(g, base, &edge_type, 1, nullptr, 0));
        const GP_CanvasEdgeDesc outbound{group[1], 1, base, output};
        const NodusHeadlessFifoConfig fifo{8, 64, 0, type, 2, 0, 0};
        const int32_t typed = nodus_headless_add_edge(g, &outbound, edge_type);
        CHECK(typed >= 0 && nodus_headless_configure_edge_fifo(g, typed, &fifo));
        // One packet is already inside the group and another is waiting at its input when the handoff fails.
        std::vector<double> values;
        for (int i = 0; i < 16; ++i) for (int j = 0; j < 16; ++j) values.push_back(i * .01 + j * .01);
        const uint64_t shape[] = {values.size()};
        const uint64_t handle = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
        CHECK(nodus_tensor_write(handle, 0, values.data(), values.size() * sizeof(double)) == int64_t(values.size() * sizeof(double)));
        NodusHeadlessPublishResult queued{};
        CHECK(nodus_headless_publish_edge_token(g, inside, &handle, sizeof(handle), &queued) && queued.accepted);
        sent = 1; came = wrong = 0; added = .075;
        give();
        const auto fuse = [&] { return nodus_headless_fuse_tables(g, group, 2, repo.c_str(), nullptr, why, sizeof(why)); };
        CHECK(fuse() < 0 && std::string(why).find("original tables restored") != std::string::npos);
        std::printf("planted cable refusal: %s\n", why);
        CHECK(nodus_headless_fused_units(g) == 0);
        drain();
        CHECK(came == 2 && !wrong);
        int32_t restored_edge = -1;
        for (int32_t e = 0; e < nodus_headless_get_edge_count(g); ++e) {
            GP_CanvasEdgeDesc d{};
            int32_t edge_kind = 0;
            if (nodus_headless_get_edge(g, e, &d, &edge_kind) && edge_kind == edge_type &&
                d.a_module == outbound.a_module && d.a_contact_idx == outbound.a_contact_idx &&
                d.b_module == outbound.b_module && d.b_contact_idx == outbound.b_contact_idx) restored_edge = e;
        }
        CHECK(restored_edge >= 0 && nodus_headless_remove_edge(g, restored_edge));
        lay(group[1], 1, base, output);
        const int32_t fused = fuse();
        CHECK(fused >= 0);
        give(); drain();
        CHECK(came == 3 && !wrong);
        CHECK(fused >= 0 && nodus_headless_unfuse_tables(g, fused));
        nodus_headless_destroy(g);
        added = pairs * .075;
    }
    if (part("nested")) {   // Cables that cross nested canvases (owner, 2026-12-23: "make sure fusing handles cross nested fifo").
        // given -> widen 0 -> narrow 0 -> widen 1 -> (wire) -> [narrow 1 -> widen 2] -> (wire) -> narrow 2 -> widen 3 -> narrow 3 -> made,
        // the bracketed pair in a canvas that a canvas row holds. Three groups are fused one after another: one whose cables
        // in and out are both wires, one with a wire out, one with a wire in. Then they are taken apart again.
        g = nodus_headless_create();
        NodusHeadlessGraph* top = g;
        sent = came = wrong = 0;
        char holder_row[1024] = {};
        CHECK(nodus_headless_build_plugin_source((repo + "/module_library/source/tools/canvas_row.cpp").c_str(), repo.c_str(), (repo + "/module_library").c_str(), holder_row, sizeof(holder_row)));
        const std::string frame_text = "CANVAS V4\n1280 720 48\nOFFSET 0 0\n";
        std::vector<uint8_t> frame(16 + frame_text.size());
        const uint32_t head[2] = {0x3152434E, 1};      // "NCR1" v1: the canvas file
        const uint64_t frame_size = frame_text.size();
        std::memcpy(frame.data(), head, 8); std::memcpy(frame.data() + 8, &frame_size, 8); std::memcpy(frame.data() + 16, frame_text.data(), frame_text.size());
        const int32_t given = nodus_headless_declare_canvas_port(top, "given", GP_CANVAS_PORT_IN, 0), made = nodus_headless_declare_canvas_port(top, "made", GP_CANVAS_PORT_OUT, 0);
        const int32_t base = nodus_headless_canvas_root_module(top);
        const int32_t w0 = table("widen 0", widen, false), n0 = table("narrow 0", narrow, false), w1 = table("widen 1", widen, false);
        GP_CanvasModuleDesc hd{};
        hd.w = 260; hd.h = 120;
        std::snprintf(hd.label, sizeof(hd.label), "nested pair");
        const int32_t holder = nodus_headless_add_module(top, &hd);
        // The table holds two canvases; the pair is in its second. The first has other rows at the same places.
        const GP_CanvasModuleRowDesc held[] = {{1, 0, 0, 1, holder_row}, {1, 0, 0, 1, holder_row}};
        CHECK(holder >= 0 && nodus_headless_set_module_rows(top, holder, held, 2) && nodus_headless_set_module_stack_contract(top, holder, 1) &&
              nodus_headless_set_row_state(top, holder, 0, frame.data(), frame.size()) && nodus_headless_set_row_state(top, holder, 1, frame.data(), frame.size()));
        NodusHeadlessGraph *first = nodus_headless_row_canvas(top, holder, 0), *inner = nodus_headless_row_canvas(top, holder, 1);
        CHECK(first && first != top && inner && inner != top && inner != first);
        g = first;
        table("widen, in the first canvas", widen, false); table("narrow, in the first canvas", narrow, false);
        g = inner;      // `table` and `lay` work on g
        const int32_t n1 = table("narrow 1", narrow, false), w2 = table("widen 2", widen, false);
        lay(n1, 1, w2, 0);
        g = top;
        const int32_t n2 = table("narrow 2", narrow, false), w3 = table("widen 3", widen, false), n3 = table("narrow 3", narrow, false);
        lay(base, given, w0, 0); lay(w0, 1, n0, 0); lay(n0, 1, w1, 0);
        const NodusHeadlessFifoConfig wire{8, 64, 0, type, 2, 0, 0};
        // One wire of each kind: joined into the canvas, direct out of it (as the wires of a laid house are).
        CHECK(inner && nodus_headless_join_wire(top, w1, 1, inner, n1, 0, &wire) >= 0 && nodus_headless_connect_across(inner, w2, 1, top, n2, 0, "", &wire, why, sizeof(why)) >= 0);
        lay(n2, 1, w3, 0); lay(w3, 1, n3, 0); lay(n3, 1, base, made);
        const int held_before = tensors();
        measure("nested, apart");
        CHECK(sent > 0 && came == sent && !wrong);
        const auto fuse_in = [&](NodusHeadlessGraph* c, std::vector<int32_t> m) { why[0] = 0; return nodus_headless_fuse_tables(c, m.data(), int32_t(m.size()), repo.c_str(), nullptr, why, sizeof(why)); };
        CHECK(fuse_in(top, {w1, holder}) < 0 && std::string(why).find("holds a canvas") != std::string::npos);
        const int32_t inside = fuse_in(inner, {n1, w2});
        std::printf("the pair inside the canvas, a wire in and a wire out: fused as table %d %s\n", inside, why);
        CHECK(inside >= 0);
        measure("wires in and out");
        CHECK(came == sent && !wrong);
        const int32_t sends = fuse_in(top, {n0, w1});
        std::printf("a pair whose output is a wire into the canvas: fused as table %d %s\n", sends, why);
        CHECK(sends >= 0);
        measure("and a wire out");
        CHECK(came == sent && !wrong);
        const int32_t takes = fuse_in(top, {n2, w3});
        std::printf("a pair whose input is a wire out of the canvas: fused as table %d %s\n", takes, why);
        CHECK(takes >= 0);
        measure("and a wire in");
        CHECK(came == sent && !wrong);
        CHECK(inside >= 0 && nodus_headless_unfuse_tables(inner, inside));
        measure("the inside pair apart");
        CHECK(came == sent && !wrong);
        CHECK(sends >= 0 && takes >= 0 && nodus_headless_unfuse_tables(top, takes) && nodus_headless_unfuse_tables(top, sends));
        measure("nested, apart again");
        CHECK(came == sent && !wrong);
        NodusHeadlessGraph* where[] = {top, inner, inner, top};
        const int32_t which[] = {w1, n1, w2, n2};
        why[0] = 0;
        const int32_t across = nodus_headless_fuse_group(top, where, which, 4, repo.c_str(), nullptr, 0, why, sizeof(why));
        std::printf("across the canvases, the inside pair in its table's second: fused as table %d %s\n", across, why);
        CHECK(across >= 0);
        measure("across the canvases");
        CHECK(came == sent && !wrong);
        CHECK(across >= 0 && nodus_headless_unfuse_tables(top, across));
        measure("and apart");
        CHECK(came == sent && !wrong);
        CHECK(tensors() == held_before);
        nodus_headless_destroy(top);
    }
    if (part("cases")) {   // Whole graphs, and what tables and cables do beyond carrying (owner, 2026-12-24: "all of those sound
        // solvable by just articulating those cases in the procedure for stitching the code together").
        // given -> widen A -> (wire) -> [abs -> narrow A] -> (wire) -> widen B -> narrow B -> made. abs is a row the program
        // brings itself, with no source and no library; narrow B keeps its stack between runs; widen B runs every other tick.
        g = nodus_headless_create();
        NodusHeadlessGraph* top = g;
        sent = came = wrong = 0;
        added = 2 * .075;
        char holder_row[1024] = {};
        CHECK(nodus_headless_build_plugin_source((repo + "/module_library/source/tools/canvas_row.cpp").c_str(), repo.c_str(), (repo + "/module_library").c_str(), holder_row, sizeof(holder_row)));
        const std::string frame_text = "CANVAS V4\n1280 720 48\nOFFSET 0 0\n";
        std::vector<uint8_t> frame(16 + frame_text.size());
        const uint32_t head[2] = {0x3152434E, 1};
        const uint64_t frame_size = frame_text.size();
        std::memcpy(frame.data(), head, 8); std::memcpy(frame.data() + 8, &frame_size, 8); std::memcpy(frame.data() + 16, frame_text.data(), frame_text.size());
        const int32_t given = nodus_headless_declare_canvas_port(top, "given", GP_CANVAS_PORT_IN, 0), made = nodus_headless_declare_canvas_port(top, "made", GP_CANVAS_PORT_OUT, 0);
        const int32_t base = nodus_headless_canvas_root_module(top);
        const int32_t wa = table("widen A", widen, false);
        GP_CanvasModuleDesc hd{};
        hd.w = 260; hd.h = 120;
        std::snprintf(hd.label, sizeof(hd.label), "nested pair");
        const int32_t holder = nodus_headless_add_module(top, &hd);
        const GP_CanvasModuleRowDesc held[] = {{1, 0, 0, 1, holder_row}};
        CHECK(holder >= 0 && nodus_headless_set_module_rows(top, holder, held, 1) && nodus_headless_set_module_stack_contract(top, holder, 1) &&
              nodus_headless_set_row_state(top, holder, 0, frame.data(), frame.size()));
        NodusHeadlessGraph* inner = nodus_headless_row_canvas(top, holder, 0);
        CHECK(inner && inner != top);
        g = inner;
        const int32_t ab = table("abs", "abstract_tensor.abs", false), na = table("narrow A", narrow, false);
        lay(ab, 1, na, 0);
        g = top;
        const int32_t wb = table("widen B", widen, false), nb = table("narrow B", narrow, false);
        CHECK(nodus_headless_set_module_stack_loopback(top, nb, 1) && nodus_headless_set_module_exec_skip_count(top, wb, 1));
        lay(base, given, wa, 0);
        const NodusHeadlessFifoConfig wire{8, 64, 0, type, 2, 0, 0};
        CHECK(nodus_headless_connect_across(top, wa, 1, inner, ab, 0, "", &wire, why, sizeof(why)) >= 0 && nodus_headless_connect_across(inner, na, 1, top, wb, 0, "", &wire, why, sizeof(why)) >= 0);
        lay(wb, 1, nb, 0); lay(nb, 1, base, made);
        const int held_before = tensors();
        const auto backlog = [&](const char* what) { for (int i = 0; i < 20; ++i) give(); for (int i = 0; i < 4; ++i) nodus_headless_step(g, 1. / 60.); std::printf("case %s: %d on their way\n", what, sent - came); };
        const auto all_through = [&](const char* what) { const int before = sent; for (int i = 0; i < 200; ++i) { if (i % 2) give(); step(); } drain(); const bool good = came == sent && !wrong && sent > before; std::printf("case %s: %d sent, %d came, %d wrong, %d tensors more than at first\n", what, sent, came, wrong, tensors() - held_before); return good; };
        CHECK(all_through("apart"));

        // Everything that can be, with packets on their way in every cable; widen B runs by other settings and is left out.
        char said[4000] = {};
        const auto everything = [&](int32_t flags) { said[0] = 0; const int32_t t = nodus_headless_fuse_group(g, nullptr, nullptr, 0, repo.c_str(), nullptr, flags, said, sizeof(said)); std::printf("case everything, flags %d: fused as table %d %s\n", flags, t, said); return t; };
        backlog("before fusing");
        int32_t one = everything(2);
        CHECK(one >= 0);
        int32_t paused = 0;
        CHECK(nodus_headless_get_module_paused(top, holder, &paused) && paused);     // nothing in it is left to run
        CHECK(nodus_headless_get_module_paused(top, wb, &paused) && !paused);
        CHECK(all_through("everything that can be"));
        // Saved fused, and loaded: the wires are laid at their own ends and handed over again.
        const std::string file = "fused.canvas";
        CHECK(nodus_headless_save_file(top, file.c_str()));
        {
            auto* was = g;
            const int s0 = sent, c0 = came;
            g = nodus_headless_create();
            sent = came = 0;
            CHECK(nodus_headless_load_file(g, file.c_str()));
            CHECK(all_through("loaded from a file, fused"));
            CHECK(nodus_headless_unfuse_tables(g, one));
            CHECK(all_through("loaded from a file, taken apart"));
            nodus_headless_destroy(g);
            g = was; sent = s0; came = c0;
        }
        // Taken apart with packets on their way: none are lost and they keep their order.
        for (int i = 0; i < 100; ++i) { give(); nodus_headless_step(g, 1. / 60.); }
        CHECK(one >= 0 && nodus_headless_unfuse_tables(top, one));
        CHECK(nodus_headless_get_module_paused(top, holder, &paused) && !paused);
        drain();
        std::printf("case taken apart full: %d sent, %d came, %d wrong\n", sent, came, wrong);
        CHECK(came == sent && !wrong);
        CHECK(all_through("apart again"));

        // Forced: widen B with them, run as the one row runs.
        backlog("before forcing");
        one = everything(3);
        CHECK(one >= 0 && nodus_headless_get_module_paused(top, wb, &paused) && paused);
        CHECK(all_through("everything, forced"));
        CHECK(one >= 0 && nodus_headless_unfuse_tables(top, one));
        CHECK(all_through("apart after forcing"));

        // Part of a canvas below: abs goes, narrow A stays, so their own cable is held from the canvas above.
        NodusHeadlessGraph* where[2] = {top, inner};
        const int32_t which[2] = {wa, ab};
        backlog("before the part");
        one = nodus_headless_fuse_group(top, where, which, 2, repo.c_str(), nullptr, 0, said, sizeof(said));
        std::printf("case part of a canvas below: fused as table %d %s\n", one, said);
        CHECK(one >= 0 && nodus_headless_get_module_paused(top, holder, &paused) && !paused);
        CHECK(all_through("part of a canvas below"));
        for (int i = 0; i < 40; ++i) { give(); nodus_headless_step(g, 1. / 60.); }
        CHECK(one >= 0 && nodus_headless_unfuse_tables(top, one));
        CHECK(all_through("and apart"));
        // This graph has nothing that takes back what abs was given: apart, one tensor an item stays; the one row ends what nobody names any more.
        std::printf("case tensors kept: %lld, %lld at the most (%lld before, %d sent)\n", (long long)tensors(), (long long)(held_before + sent + 200), (long long)held_before, sent);
        CHECK(tensors() <= held_before + sent + 200);
        nodus_headless_destroy(top);
    }
    added = pairs * .075;
    if (part("wide")) {   // One row with more ports than a row before a table's last has numbers for: forty tables, each with its own way in and out.
        g = nodus_headless_create();
        constexpr int ways = 40;
        for (int k = 0; k < ways; ++k) {
            const int32_t in_k = nodus_headless_declare_canvas_port(g, ("in_" + std::to_string(k)).c_str(), GP_CANVAS_PORT_IN, 0);
            const int32_t out_k = nodus_headless_declare_canvas_port(g, ("out_" + std::to_string(k)).c_str(), GP_CANVAS_PORT_OUT, 0);
            const int32_t t = table(("way " + std::to_string(k)).c_str(), keep, true), base = nodus_headless_canvas_root_module(g);
            lay(base, in_k, t, row_port); lay(t, row_port + 1, base, out_k);
        }
        const auto through = [&] {
            int good = 0;
            for (int k = 0; k < ways; ++k) {
                const uint64_t shape[1] = {1};
                const uint64_t h = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
                const double v = 100 + k;
                nodus_tensor_write(h, 0, &v, 8);
                CHECK(nodus_headless_canvas_port_publish(g, ("in_" + std::to_string(k)).c_str(), &h, sizeof(h)));
            }
            for (int i = 0; i < 20; ++i) nodus_headless_step(g, 1. / 60.);
            for (int k = 0; k < ways; ++k) {
                uint64_t h = 0;
                size_t n = 0;
                double v = 0;
                if (!nodus_headless_canvas_port_consume(g, ("out_" + std::to_string(k)).c_str(), &h, sizeof(h), &n) || !h) continue;
                good += nodus_tensor_read(h, 0, &v, 8) == 8 && v == 100 + k;
                nodus_tensor_destroy(h);
            }
            return good;
        };
        const int apart = through();
        char said[4000] = {};
        // The next commonest run setting after the last there is: no group, and told so.
        char source[4096] = {};
        CHECK(nodus_headless_fuse_group_source(g, nullptr, nullptr, 0, repo.c_str(), 2 | 200 << 8, source, sizeof(source), said, sizeof(said)) == 0 && !std::strcmp(said, "no more groups"));
        const int32_t one = nodus_headless_fuse_group(g, nullptr, nullptr, 0, repo.c_str(), nullptr, 2, said, sizeof(said));
        const int fused = through();
        // What a row holds and does not save goes over with it: way 0's output is full, so its row keeps the newest it was
        // given; taken apart, and as one again, the last to come out must be the last that went in.
        const auto kept = [&](bool apart_first) {
            double last = 0, v = 0;
            for (int i = 0; i < 100; ++i) {
                const uint64_t shape[1] = {1};
                const uint64_t h = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
                v = 1000 + i;
                nodus_tensor_write(h, 0, &v, 8);
                if (nodus_headless_canvas_port_publish(g, "in_0", &h, sizeof(h))) last = v; else nodus_tensor_destroy(h);
                nodus_headless_step(g, 1. / 60.);
            }
            const bool changed = apart_first ? nodus_headless_unfuse_tables(g, one) != 0
                                             : nodus_headless_fuse_group(g, nullptr, nullptr, 0, repo.c_str(), nullptr, 2, said, sizeof(said)) == one;
            double came_last = 0;
            for (int i = 0; i < 200; ++i) {
                nodus_headless_step(g, 1. / 60.);
                uint64_t h = 0;
                size_t n = 0;
                if (nodus_headless_canvas_port_consume(g, "out_0", &h, sizeof(h), &n) && h) { nodus_tensor_read(h, 0, &came_last, 8); nodus_tensor_destroy(h); }
            }
            std::printf("wide: kept across %s: %.0f of %.0f\n", apart_first ? "taking apart" : "fusing", came_last, last);
            return changed && last > 0 && came_last == last;
        };
        CHECK(one >= 0 && kept(true));
        const int again = through();
        CHECK(kept(false));
        CHECK(through() == ways && nodus_headless_unfuse_tables(g, one) && through() == ways);
        std::printf("wide: %d of %d ways carry apart, %d as one row of %d ports, %d apart again %s\n", apart, ways, fused, 2 * ways, again, said);
        CHECK(apart == ways && fused == ways && again == ways);
        nodus_headless_destroy(g);
    }
    if (part("boards")) {   // Tables as boards are: flow rows steering the turn by fields of the table's own object (owner, 2026-12-23: the flow
        // operators are no obstacle). given -> gate -> round -> made.
        //   gate:  Input, If(powered), widen, narrow, End, count, Output     class: powered, seen
        //   round: Input, Loop, count, Break(done), End, Output              class: seen, done   (three counts a turn)
        // Fused, the one row keeps both objects and walks both tables' flow; taken apart, the tables go on from its values.
        g = nodus_headless_create();
        sent = came = wrong = 0;
        const auto source = [&](const char* name) { return build(name); };
        const auto tool = [&](const char* name) {
            char id[1024] = {};
            CHECK(nodus_headless_build_plugin_source((repo + "/module_library/source/tools/" + name + ".cpp").c_str(), repo.c_str(), (repo + "/module_library").c_str(), id, sizeof(id)));
            return std::string(id);
        };
        const auto count = source("count_seen"), fif = tool("flow_if"), fend = tool("flow_end"), floop = tool("flow_loop"), fbreak = tool("flow_break");
        const auto flow_set = [](const char* condition) {      // flow_row.h's settings: taken when the field is not zero
            std::vector<uint8_t> b;
            const auto u32 = [&](uint32_t v) { b.insert(b.end(), reinterpret_cast<uint8_t*>(&v), reinterpret_cast<uint8_t*>(&v) + 4); };
            const double none = 0;
            u32(0x574C464Eu); u32(1); u32(uint32_t(std::strlen(condition))); b.insert(b.end(), condition, condition + std::strlen(condition));
            u32(1); b.insert(b.end(), reinterpret_cast<const uint8_t*>(&none), reinterpret_cast<const uint8_t*>(&none) + 8); u32(0); u32(0); u32(0);
            return b;
        };
        const auto board = [&](const char* label, const std::vector<std::string>& ids, const char* cls) {
            GP_CanvasModuleDesc d{};
            d.w = 200; d.h = 160;
            std::snprintf(d.label, sizeof(d.label), "%s", label);
            const int32_t m = nodus_headless_add_module(g, &d);
            std::vector<GP_CanvasModuleRowDesc> rows{{0, 0, 1, 0, nullptr}};
            for (const auto& id : ids) rows.push_back({1, 0, 0, 1, id.c_str()});
            rows.push_back({2, 0, 1, 0, nullptr});
            CHECK(m >= 0 && nodus_headless_set_module_rows(g, m, rows.data(), int(rows.size())) && nodus_headless_set_module_class(g, m, cls));
            CHECK(nodus_headless_set_module_stack_contract(g, m, 1) && nodus_headless_set_port_empty(g, m, 0, 5));
            return m;
        };
        const int32_t given = nodus_headless_declare_canvas_port(g, "given", GP_CANVAS_PORT_IN, 0), made = nodus_headless_declare_canvas_port(g, "made", GP_CANVAS_PORT_OUT, 0);
        const int32_t base = nodus_headless_canvas_root_module(g);
        const int32_t gate = board("gate", {fif, widen, narrow, fend, count}, "nodus.table-class.v1\nclass gate\nfield powered float64 1\nfield seen float64 1\n");
        const int32_t round = board("round", {floop, count, fbreak, fend}, "nodus.table-class.v1\nclass round\nfield seen float64 1\nfield done float64 1\n");
        const auto powered = flow_set("powered"), done = flow_set("done");
        CHECK(nodus_headless_set_row_state(g, gate, 1, powered.data(), powered.size()) && nodus_headless_set_row_state(g, round, 3, done.data(), done.size()));
        lay(base, given, gate, 0); lay(gate, 1, round, 0); lay(round, 1, base, made);
        const auto field = [&](int32_t m, const char* name) { uint64_t n = 0; const char* s = nullptr; return static_cast<double*>(nodus_headless_module_object_field(g, m, name, &n, &s)); };
        CHECK(field(gate, "powered") && field(gate, "seen") && field(round, "seen") && field(round, "done"));
        const int held_before = tensors();
        added = 0;                                       // not powered: the If's arm is passed over
        measure("boards apart, off");
        CHECK(sent > 0 && came == sent && !wrong && *field(gate, "seen") == sent && *field(round, "seen") == 3.0 * sent);
        *field(gate, "powered") = 1; added = .075;
        const double boards_apart = measure("boards apart, on");
        CHECK(came == sent && !wrong && *field(round, "seen") == 3.0 * sent);
        const auto fuse_boards = [&](std::vector<int32_t> m) { why[0] = 0; return nodus_headless_fuse_tables(g, m.data(), int32_t(m.size()), repo.c_str(), nullptr, why, sizeof(why)); };
        const int32_t one = fuse_boards({gate, round});
        std::printf("two boards with flow rows and objects: fused as table %d %s\n", one, why);
        CHECK(one >= 0);
        if (one >= 0) {
            const int at_fuse = sent;
            const double boards_one = measure("boards as one row");
            CHECK(came == sent && !wrong && sent > at_fuse);
            CHECK(*field(gate, "seen") == sent);         // the one row works on the tables' own objects, where they are
            std::printf("%.1f times the speed\n", boards_apart / boards_one);
            CHECK(nodus_headless_unfuse_tables(g, one));
            // Apart again they go on from what the one row counted, and from its power state.
            CHECK(*field(gate, "seen") == sent && *field(round, "seen") == 3.0 * sent && *field(gate, "powered") == 1);
            measure("boards apart again");
            CHECK(came == sent && !wrong && *field(gate, "seen") == sent && *field(round, "seen") == 3.0 * sent);
        }
        CHECK(tensors() == held_before);
        nodus_headless_destroy(g);
        added = pairs * .075;
    }
    if (part("finder")) {   // The group finder, on readings made by hand: a busy chain 0>1>2 with a quiet cable on to 3, which costs no more cut cables
        // to take in, and 4 that cannot join.
        using namespace nodus::canvas_hook;
        TimingSnapshot t;
        t.canvases.push_back({-1, -1, -1, 6, 0});
        const char* names[6]{"a", "b", "c", "d", "e", "fused 0,1"};
        for (int m = 0; m < 6; ++m) {
            TimingTable x; x.head.canvas = 0; x.head.module = m; x.head.mode = 0; x.head.row_count = 1; x.name = names[m];
            x.head.flags = m == 4 || m == 5 ? 0u : uint32_t(timing_table_joinable);
            t.tables.push_back(x);
            TimingRow r; r.head.canvas = 0; r.head.module = m; r.head.row = 0; r.head.kind = 1; r.name = m == 5 ? "nodus.fused.abc_ver_1" : "some.row";
            t.rows.push_back(r);
        }
        const auto cable = [&](int a, int b, uint64_t packets) { const int k = int(t.edges.size()); t.edges.push_back({0, a, 20000 + k, b, 20100 + k, 0}); PathReading r; r.metered = true; r.feeds = 100; r.writes = packets; t.edge_readings.push_back(r); };
        cable(0, 1, 800); cable(1, 2, 700); cable(2, 3, 5); cable(2, 4, 900); cable(5, 3, 40);
        const auto found = nodus::graph_cluster::found_in(t);
        CHECK(found.size() == 2);
        if (found.size() == 2) {
            CHECK(found[0].unit == 5 && found[0].tables == std::vector<int32_t>({0, 1}) && found[0].to.empty() && found[0].cables == 1);
            auto in = found[1].tables; std::sort(in.begin(), in.end());
            CHECK(found[1].unit == -1 && in == std::vector<int32_t>({0, 1, 2, 3}) && found[1].cables == 2 && found[1].quiet() > .6);
        }
        std::string to;
        CHECK(nodus::graph_cluster::stands_for("shift 7 to oracle", "nodus.work.shift_ver_9", to) == std::vector<int32_t>({7}) && to == "oracle");
        CHECK(nodus::graph_cluster::stands_for("fused 3,x", "nodus.fused.q", to).empty());
    }
    std::printf("fuse_test: %d failures\n", failures);
    return failures ? 1 : 0;
}
