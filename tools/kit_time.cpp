// nodus_kit_time <work dir> <nodus_row_build> [--values=N] [--page=<file>] [--away=<host>:<port>:<name>:<key file>]
//                [--pack=N --repair=N] [--route=N --lean=X]
// The same two tables timed four ways, one after another, in one running graph:
//   apart            as they were laid: two tables, a cable between them
//   one row here     compiled as one row and laid beside them in this instance (nodus_headless_fuse_tables); the two stand
//                    still, their cables go to the one
//   shared link      the costly table handed to a work shift (work_shift.cpp): its rows run at the far end of the row
//                    worker's own link, every item an order and an answer on that one shared link
//   kit, own roots   both tables as a kit (kit_records.h): one row laid in the other instance, a link of its own for each
//                    root, handed over
// For each: what a tick of this instance costs with one item a tick, how long one item takes from in to out, and how many
// go through a second with up to 32 on their way. Without --away the other instance is a second graph in this process,
// joined over the loopback; with it, a row worker reached through a UDP broker (tools/linux/worker_host.sh), and --pack
// and --repair set the links' compression level and repair share. --page writes the graph report, a reading for each way.
#include "row_program.h"   // first: winsock2.h before windows.h
#include "nodus_headless_abi.h"
#include "kit_records.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <thread>

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

int main(int argc, char** argv) {
    if (argc < 3) { std::fprintf(stderr, "nodus_kit_time <work dir> <nodus_row_build> [--values=N] [--page=<file>] [--away=<host>:<port>:<name>:<key file>] [--pack=N --repair=N] [--route=N --lean=X]\n"); return 2; }
    std::string page, far_host, far_name, far_key;
    int values = 16, far_port = 0, pack = -1, repair = -1, route = 0;
    double lean = 1;
    for (int i = 3; i < argc; ++i) {
        const std::string a = argv[i];
        if (a.rfind("--values=", 0) == 0) values = std::clamp(std::atoi(a.c_str() + 9), 1, 1 << 16);
        else if (a.rfind("--page=", 0) == 0) page = a.substr(7);
        else if (a.rfind("--pack=", 0) == 0) pack = std::atoi(a.c_str() + 7);
        else if (a.rfind("--repair=", 0) == 0) repair = std::atoi(a.c_str() + 9);
        else if (a.rfind("--route=", 0) == 0) route = std::atoi(a.c_str() + 8);
        else if (a.rfind("--lean=", 0) == 0) lean = std::atof(a.c_str() + 7);
        else if (a.rfind("--away=", 0) == 0) {
            const auto one = a.find(':', 7), two = a.find(':', one + 1), three = a.find(':', two + 1);
            if (one == std::string::npos || two == std::string::npos || three == std::string::npos) return 2;
            far_host = a.substr(7, one - 7); far_port = std::atoi(a.substr(one + 1, two - one - 1).c_str()); far_name = a.substr(two + 1, three - two - 1); far_key = a.substr(three + 1);
        } else return 2;
    }
    const bool remote = !far_host.empty();
    const std::string repo = NODUS_REPO_ROOT;
    const fs::path at = fs::absolute(fs::path(argv[1]) / ("kit_time_" + std::to_string(std::time(nullptr))));
    fs::create_directories(at);
    int failures = 0;
    const auto must = [&](bool ok, const char* what) { if (!ok) { std::printf("NOT DONE: %s\n", what); ++failures; } return ok; };

    NodusHeadlessGraph *home = nodus_headless_create(), *away = remote ? nullptr : nodus_headless_create();
    if (!page.empty()) must(nodus_headless_graph_report_begin(home, page.c_str(), "kit-time", "Two tables, four ways") != 0, "the graph report");
    const auto build = [&](const std::string& source) {
        char id[1024] = {};
        must(nodus_headless_build_plugin_source(source.c_str(), repo.c_str(), (repo + "/module_library").c_str(), id, sizeof(id)) != 0, source.c_str());
        return std::string(id);
    };
    const auto widen = build(repo + "/tests/fixtures/chain_widen.cpp"), narrow = build(repo + "/tests/fixtures/chain_narrow.cpp"), heavy = build(repo + "/tests/fixtures/chain_heavy.cpp");
    const int32_t type = nodus_headless_abstract_tensor_type_id();
    const auto table = [&](const char* label, std::vector<std::string> ids) {
        GP_CanvasModuleDesc d{};
        d.w = 200; d.h = 100;
        std::snprintf(d.label, sizeof(d.label), "%s", label);
        const int32_t m = nodus_headless_add_module(home, &d);
        std::vector<GP_CanvasModuleRowDesc> rows{{0, 0, 1, 0, nullptr}};
        for (const auto& id : ids) rows.push_back({1, 0, 0, 1, id.c_str()});
        rows.push_back({2, 0, 1, 0, nullptr});
        must(m >= 0 && nodus_headless_set_module_rows(home, m, rows.data(), int32_t(rows.size())) && nodus_headless_set_module_stack_contract(home, m, 1) && nodus_headless_set_port_empty(home, m, 0, 5), label);
        return m;
    };
    const auto lay = [&](int32_t a, int32_t ac, int32_t b, int32_t bc, int32_t bytes, int32_t kind) {
        const GP_CanvasEdgeDesc e{a, ac, b, bc};
        const NodusHeadlessFifoConfig fifo{bytes, 64, 0, kind, kind ? 2 : 0, 0, 0};
        const int32_t edge = nodus_headless_add_edge(home, &e, 0);
        must(edge >= 0 && nodus_headless_configure_edge_fifo(home, edge, &fifo), "a cable");
    };
    // given -> before -> [costly -> light] -> after -> made. `values` doubles go in; the costly table makes 16 times as many
    // and works on each, the light one works on each again and brings them back to `values`.
    const int32_t in = nodus_headless_declare_canvas_port(home, "given", GP_CANVAS_PORT_IN, 0), out = nodus_headless_declare_canvas_port(home, "made", GP_CANVAS_PORT_OUT, 0);
    const int32_t said = nodus_headless_declare_canvas_port(home, "state", GP_CANVAS_PORT_OUT, 0), root = nodus_headless_canvas_root_module(home);
    const int32_t before = table("before", {widen, narrow}), costly = table("costly", {widen, heavy}), light = table("light", {heavy, narrow}), after = table("after", {widen, narrow});
    lay(root, in, before, 0, 8, type); lay(before, 1, costly, 0, 8, type); lay(costly, 1, light, 0, 8, type); lay(light, 1, after, 0, 8, type); lay(after, 1, root, out, 8, type);
    const int32_t group[] = {costly, light};

    // The hub, and the row worker's link offered over it.
    const std::string link = remote ? "rowwork" : "rows";
    if (remote) {
        must(nodus_headless_open_link_dial(home, "hub", "udp-host", far_host.c_str(), uint16_t(far_port), far_name.c_str(), far_key.c_str()) &&
             nodus_headless_open_link_dial(home, link.c_str(), "udp-host", far_host.c_str(), uint16_t(far_port), (far_name + ".rows").c_str(), far_key.c_str()) &&
             nodus_headless_hub_offer(home, "hub", link.c_str(), "udp", far_host.c_str(), uint16_t(far_port)), "the links to the worker");
    } else {
        uint8_t key[32];
        nodus::link::random_bytes(key, sizeof(key));
        std::ofstream(at / "link.key", std::ios::binary).write(reinterpret_cast<const char*>(key), sizeof(key));
        const std::string key_file = (at / "link.key").string();
        const int32_t hub = nodus_headless_open_link_host(home, "hub", "hub", 0, 0, key_file.c_str());
        const int32_t rows = nodus_headless_open_link_host(home, "rows", "rows", 0, 0, key_file.c_str());
        must(hub > 0 && rows > 0 && nodus_headless_hub_offer(home, "hub", "rows", "ws", "127.0.0.1", uint16_t(rows)) &&
             nodus_headless_open_link_dial(away, "home", "ws", "127.0.0.1", uint16_t(hub), "hub", key_file.c_str()) &&
             nodus_headless_hub_cable(away, "home", "rowwork", "rows") && nodus_headless_offer_rows(away, "rowwork", (at / "there").string().c_str(), argv[2], 2) &&
             nodus_headless_share_graph(away, "home"), "the second instance");
    }
    if (pack >= 0 || repair >= 0) must(nodus_headless_set_link_options(link.c_str(), std::max(pack, 0), std::max(repair, 0), 0) != 0, "the link's options");
    nodus_headless_view_graph(home, "hub", remote ? "Worker" : "Second", 500);

    // What goes in repeats every 32 items; what comes out of the tables apart is what every other way must give.
    int sent = 0, came = 0, wrong = 0;
    double state[13] = {}, home_seconds = 0;
    std::vector<std::vector<double>> wanted;
    const auto give = [&] {
        std::vector<double> v(static_cast<size_t>(values));
        for (int i = 0; i < values; ++i) v[size_t(i)] = (sent % 32) * .5 + i * .01;
        const uint64_t shape[1] = {v.size()};
        const uint64_t h = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
        nodus_tensor_write(h, 0, v.data(), v.size() * 8);
        if (nodus_headless_canvas_port_publish(home, "given", &h, sizeof(h))) { ++sent; return true; }
        nodus_tensor_destroy(h);
        return false;
    };
    const auto step = [&] {
        const auto t0 = Clock::now();
        nodus_headless_step(home, 1. / 60.);
        home_seconds += std::chrono::duration<double>(Clock::now() - t0).count();
        if (away) nodus_headless_step(away, 1. / 60.);
        uint64_t h = 0;
        size_t n = 0;
        for (; nodus_headless_canvas_port_consume(home, "made", &h, sizeof(h), &n) && h; h = 0) {
            std::vector<double> v(static_cast<size_t>(values));
            const bool read = nodus_tensor_read(h, 0, v.data(), v.size() * 8) == int64_t(v.size() * 8);
            nodus_tensor_destroy(h);
            if (wanted.size() < 32) wanted.push_back(v);
            else {
                const auto& w = wanted[size_t(came % 32)];
                bool good = read;
                for (int i = 0; good && i < values; ++i) good = std::abs(v[size_t(i)] - w[size_t(i)]) <= 1e-6 * (1 + std::abs(w[size_t(i)]));
                wrong += !good;
            }
            ++came;
        }
        while (nodus_headless_canvas_port_consume(home, "state", state, sizeof(state), &n)) {}
    };
    const auto until = [&](auto done, double seconds, bool rest = true) {
        const auto began = Clock::now();
        while (!done() && std::chrono::duration<double>(Clock::now() - began).count() < seconds) { step(); if (rest) std::this_thread::sleep_for(std::chrono::milliseconds(1)); else std::this_thread::yield(); }
        return done();
    };
    const auto settle = [&] { return until([&] { return came == sent; }, 60); };
    for (int i = 0; i < 32; ++i) { give(); step(); }
    must(settle() && wanted.size() == 32, "the first 32 items through the tables as laid");

    const double megabytes = values * 8 / 1e6;
    std::printf("%d values an item (%.1f kB each way at the group's edge)%s\n", values, values * 8 / 1e3, remote ? (", the worker at " + far_host).c_str() : ", the second instance in this process");
    std::printf("%-34s %12s %14s %7s %10s %8s\n", "", "us a tick", "in to out ms", "ticks", "items/s", "MB/s");
    const auto measure = [&](const char* way) {
        settle();
        if (!page.empty()) nodus_headless_meter_edges(home, 1000000, way);
        // One item at a time, in to out.
        std::vector<double> ms;
        std::vector<int> ticks;
        for (int k = 0; k < 15; ++k) {
            const auto t0 = Clock::now();
            int n = 0;
            give();
            until([&] { ++n; return came == sent; }, 30, false);
            ms.push_back(std::chrono::duration<double, std::milli>(Clock::now() - t0).count()); ticks.push_back(n - 1);
        }
        std::sort(ms.begin(), ms.end()); std::sort(ticks.begin(), ticks.end());
        // As many as go, up to 32 on their way.
        const int first = came, most = 400;
        const auto t0 = Clock::now();
        until([&] { if (sent - came < 32 && sent - first < most) give(); return came - first >= most; }, remote ? 120 : 60, false);
        const double took = std::chrono::duration<double>(Clock::now() - t0).count(), rate = (came - first) / std::max(took, 1e-9);
        settle();
        // What a tick here costs, one item a tick.
        const double was = home_seconds;
        const int n = 600;
        for (int i = 0; i < n; ++i) { give(); step(); if (remote) std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
        const double us = (home_seconds - was) / n * 1e6;
        settle();
        std::printf("%-34s %12.1f %14.2f %7d %10.0f %8.2f\n", way, us, ms[ms.size() / 2], ticks[ticks.size() / 2], rate, rate * megabytes);
        if (!page.empty()) {      // a few seconds at a steady pace, so the reading has something to show
            const auto until_then = Clock::now() + std::chrono::seconds(4);
            while (Clock::now() < until_then) { if (sent - came < 8) give(); step(); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
            settle();
            nodus_headless_meter_edges(home, 1000000, "changing over");      // what is set up next is not this way's reading
        }
        return rate;
    };
    char why[1024] = {};

    measure("apart");

    // One row here, beside them.
    const int32_t unit = nodus_headless_fuse_tables(home, group, 2, repo.c_str(), nullptr, why, sizeof(why));
    if (must(unit >= 0, why)) {
        measure("one row here, beside them");
        must(nodus_headless_unfuse_tables(home, unit) != 0, "taking the one row out again");
    }

    // The costly table's rows over the worker's own link.
    why[0] = 0;
    const int32_t shift = nodus_headless_shift_table(home, costly, link.c_str(), repo.c_str(), why, sizeof(why));
    if (must(shift >= 0, why)) {
        lay(shift, GP_CANVAS_ROW_PORT_CONTACT_BASE + 4, root, said, 104, 0);
        if (route != 0 || lean != 1) must(nodus_headless_set_shift_route(home, shift, route, lean, why, sizeof(why)) != 0, why);
        const auto began = Clock::now();
        // Until its stretch is over there and has proved itself: rows from..to, a window above one.
        const bool there = until([&] { if (sent - came < 24) give(); return state[1] > state[0] && state[2] >= 2 && state[5] >= 20; }, 600);
        std::printf("   work shift after %.1f s: rows %.0f to %.0f there, up to %.1f away at once, %.0f sent, %.0f agreed, %.0f late, %.0f wrong\n",
                    std::chrono::duration<double>(Clock::now() - began).count(), state[0], state[1], state[2], state[4], state[5], state[6], state[7]);
        if (must(there, "the work shift never moved its rows")) {
            const double sent_before = state[4];
            measure("costly rows over the shared link");
            std::printf("   of those, %.0f went over; the rest ran here because no room was free there or staying here was quicker (route %d, lean %g); %.1f ms there, %.1f ms here an item; the last run had %.0f waiting, %.0f kept here, %.0f sent\n", state[4] - sent_before, route, lean, state[8], state[9], state[10], state[11], state[12]);
        }
        must(nodus_headless_unshift_table(home, shift, costly) != 0, "taking the shift out again");
        settle();
    }

    // Both tables as a kit, on roots of its own.
    char source[4096] = {};
    uint64_t key = 0;
    why[0] = 0;
    if (must(nodus_headless_fuse_source(home, group, 2, repo.c_str(), source, sizeof(source), why, sizeof(why)) != 0, why)) {
        const std::string fused = build(source);
        const auto began = Clock::now();
        const int32_t planter = nodus_headless_plant_kit(home, group, 2, repo.c_str(), fused.c_str(), link.c_str(), &key, why, sizeof(why));
        int32_t s[6] = {};
        char told[1024] = {};
        double built = 0, laid = 0;
        if (must(planter >= 0, why)) {
            const bool rooted = until([&] {
                if (sent - came < 4) give();
                nodus_headless_kit_state(home, link.c_str(), 0, nullptr, s, told, sizeof(told));
                const double now = std::chrono::duration<double>(Clock::now() - began).count();
                if (!built && s[0] >= nodus::work::kKitBuilt && s[0] <= nodus::work::kKitLaid) built = now;
                if (!laid && s[0] == nodus::work::kKitLaid) laid = now;
                return s[0] == nodus::work::kKitRefused || (s[0] == nodus::work::kKitLaid && s[1] == s[2]);
            }, 900);
            std::printf("   kit %s: built there after %.1f s, laid after %.1f s, %d of %d roots linked after %.1f s %s\n", nodus::work::kit_name(key).c_str(), built, laid, s[2], s[1],
                        std::chrono::duration<double>(Clock::now() - began).count(), told);
            why[0] = 0;
            if (must(rooted && s[0] == nodus::work::kKitLaid, "the kit was not laid with its roots") && must(settle(), "the items on their way") && must(nodus_headless_hand_kit(home, link.c_str(), key, 1, why, sizeof(why)) != 0, why)) {
                until([&] { nodus_headless_kit_state(home, link.c_str(), 0, nullptr, s, nullptr, 0); return s[3] != 2; }, 30);   // 2: it waits for its cables to empty
                measure("kit there, on its own roots");
                const std::string first = "k" + nodus::work::kit_name(key).substr(8) + ".0";
                uint64_t t[10] = {};
                if (nodus_headless_link_traffic(first.c_str(), t))
                    std::printf("   its first root: %.1f kB out before packing, %.1f sent; %.1f kB in, %.1f came; round trip %.1f ms\n", t[0] / 1e3, t[1] / 1e3, t[3] / 1e3, t[4] / 1e3, t[9] / 1e3);
                settle();
                must(nodus_headless_hand_kit(home, link.c_str(), key, 0, why, sizeof(why)) != 0, why);
                until([&] { nodus_headless_kit_state(home, link.c_str(), 0, nullptr, s, nullptr, 0); return s[3] != 3; }, 30);   // 3: it waits for its roots to empty
                measure("apart again");
            }
            nodus_headless_hand_kit(home, link.c_str(), key, 2, why, sizeof(why));
            until([&] { nodus_headless_kit_state(home, link.c_str(), 0, nullptr, s, nullptr, 0); return s[0] == nodus::work::kKitLifted; }, 20);
        }
    }
    settle();
    std::printf("%d sent, %d came, %d wrong\n", sent, came, wrong);
    if (!page.empty()) { nodus_headless_meter_edges(home, 0, ""); nodus_headless_graph_report_finish(home, 1); }
    if (away) nodus_headless_destroy(away);
    nodus_headless_destroy(home);
    return failures || wrong || came != sent ? 1 : 0;
}
