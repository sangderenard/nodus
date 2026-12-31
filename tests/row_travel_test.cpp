// row_travel_test <work dir> <nodus_row_build>: rows that go to another instance as source. Two plain Nodus graphs in one
// process, joined by a link; one offers to build and run rows, the other hands a table over to it (work_shift.cpp).
//   1 a parcel is the same bytes and key wherever it is made, and names that leave their folder are refused
//   2 the table works as before while its rows are built over there, and after: every tensor once, in order, right
//   3 the stretch grows to where the least data crosses, and a row whose results differ over there stays here
//   4 the worker goes away in the middle: nothing is lost
//   5 the table is given back; no tensor is left
//   route 1 (by expected wait): a burst is split where staying here would take longer than the answer, and the route is
//     changed on the live shift without it forgetting its stretch
// row_travel_test <work dir> <nodus_row_build> <broker host> <port> <prefix> <key file> [<pack> <repair>]: the same rows sent
// to a real worker elsewhere, met over a hub at the UDP broker (tools/linux/worker_host.sh, rows offered as "rowwork");
// stages 1 to 3 and 5, timed.
#include "row_program.h"   // first: winsock2.h before windows.h
#include "nodus_headless_abi.h"
#include "plugin_manager.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <thread>

namespace fs = std::filesystem;
using namespace nodus::link;
namespace work = nodus::work;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %d %s\n", __LINE__, #c); ++failures; } } while (0)

static int live_tensors() {
    int n = 0;
    for (uint64_t id = 1; id <= (1u << 16); ++id) { NodusTensorDesc d{}; if (nodus_tensor_describe(id, &d) == NODUS_OK) ++n; }
    return n;
}
static std::vector<double> given(int k) { std::vector<double> v(256); for (int i = 0; i < 256; ++i) v[size_t(i)] = k * .1 + i * .02; return v; }
static std::vector<double> wanted(int k) {
    std::vector<double> out;
    for (const double x : given(k)) {
        double sum = 0;
        for (int j = 0; j < 16; ++j) { double v = x + j * .01; for (int n = 0; n < 60; ++n) v = std::sin(v) + 1.01 * std::cos(.5 * v); sum += v; }
        out.push_back(sum / 16);
    }
    return out;
}

int main(int argc, char** argv) {
    const bool away = argc == 7 || argc == 9;
    if (argc != 3 && !away) return 2;
    const fs::path repo = NODUS_REPO_ROOT, at = fs::absolute(fs::path(argv[1]) / ("row_travel_test_" + std::to_string(std::time(nullptr))));
    fs::create_directories(at);
    CHECK(work::row_file_name_ok("include/a b/c.h") && !work::row_file_name_ok("../a") && !work::row_file_name_ok("a/../b") && !work::row_file_name_ok("/a") &&
          !work::row_file_name_ok("C:/a") && !work::row_file_name_ok("a\\b") && !work::row_file_name_ok("a//b") && !work::row_file_name_ok(""));

    CHECK(nodus::plugin_versions::external_archive_path("F:/staged camera/source.cpp") == "outside/F/staged camera/source.cpp");
    CHECK(nodus::plugin_versions::external_archive_path("/tmp/staged camera/source.cpp") == "outside/tmp/staged camera/source.cpp");

    NodusHeadlessGraph *asks = nodus_headless_create(), *works = away ? nullptr : nodus_headless_create();
    std::vector<std::string> ids;
    for (const char* name : {"chain_widen", "chain_heavy", "chain_narrow", "chain_odd"}) {
        char id[1024] = {};
        const auto source = (repo / "tests" / "fixtures" / (std::string(name) + ".cpp")).string();
        CHECK(gp_plugin_build_module_and_load(source.c_str(), repo.string().c_str(), (at / "bin").string().c_str(), nullptr, id, int(sizeof(id))));
        ids.push_back(id);
    }
    {
        std::string version, why;
        for (const auto& f : fs::directory_iterator(at / "bin")) if (f.path().extension() == ".version" && f.path().filename().string().rfind("chain_heavy", 0) == 0) version = nodus::plugin_versions::version_of(f.path());
        const auto a = work::parcel_of_version(repo, version, why);
        work::RowParcel b;
        CHECK(a.ok() && a.main == "tests/fixtures/chain_heavy.cpp" && a.files.count("include/tool_api.h") && a.files.count("tests/fixtures/chain_row.cpp"));
        CHECK(b.decode(a.encode()) && b.key() == a.key() && b.files == a.files);
        size_t bytes = 0;
        for (const auto& [n, t] : a.files) bytes += t.size();
        std::printf("a row's parcel: %zu files, %zu bytes %s\n", a.files.size(), bytes, why.c_str());
    }

    Key key{};
    random_bytes(key.data(), key.size());
    { std::ofstream k(at / "link.key", std::ios::binary); k.write(reinterpret_cast<const char*>(key.data()), key.size()); }
    const char* const cable = away ? "rowwork" : "rows";     // the link the rows go over: offered by its own name
    if (away) {
        const auto broker = uint16_t(std::atoi(argv[4]));
        CHECK(nodus_headless_open_link_dial(asks, "hub", "udp-host", argv[3], broker, argv[5], argv[6]) &&
              nodus_headless_open_link_dial(asks, cable, "udp-host", argv[3], broker, (std::string(argv[5]) + ".rows").c_str(), argv[6]) &&
              nodus_headless_hub_offer(asks, "hub", cable, "udp", argv[3], broker));
        if (argc == 9) CHECK(nodus_headless_set_link_options(cable, std::atoi(argv[7]), std::atoi(argv[8]), 0));
    }
    const int32_t port = away ? 0 : nodus_headless_open_link_host(asks, "rows", "rows", 0, 0, (at / "link.key").string().c_str());
    if (!away) CHECK(port > 0 && nodus_headless_open_link_dial(works, "home", "ws", "127.0.0.1", uint16_t(port), "rows", (at / "link.key").string().c_str()));
    if (!away) CHECK(!nodus_headless_offer_rows(works, "home", (at / "there").string().c_str(), "no such builder", 2));
    if (!away) CHECK(nodus_headless_offer_rows(works, "home", (at / "there").string().c_str(), argv[2], 2));

    GP_CanvasModuleDesc d{};
    d.w = 300; d.h = 200;
    std::snprintf(d.label, sizeof(d.label), "chain");
    const int m = nodus_headless_add_module(asks, &d);
    std::vector<GP_CanvasModuleRowDesc> rows{{0, 0, 1, 0, nullptr}};
    for (const auto& id : ids) rows.push_back({1, 0, 0, 1, id.c_str()});
    rows.push_back({2, 0, 1, 0, nullptr});
    CHECK(m >= 0 && nodus_headless_set_module_rows(asks, m, rows.data(), int(rows.size())) && nodus_headless_set_module_stack_contract(asks, m, 1));
    const int in = nodus_headless_declare_canvas_port(asks, "given", GP_CANVAS_PORT_IN, 0), out = nodus_headless_declare_canvas_port(asks, "made", GP_CANVAS_PORT_OUT, 0);
    const int said = nodus_headless_declare_canvas_port(asks, "state", GP_CANVAS_PORT_OUT, 0), root = nodus_headless_canvas_root_module(asks);
    const auto lay = [&](int a, int ac, int b, int bc, int32_t bytes, int32_t type) {
        const GP_CanvasEdgeDesc e{a, ac, b, bc};
        const NodusHeadlessFifoConfig fifo{bytes, 64, 0, type, type ? 2 : 0, 0, 0};
        const int edge = nodus_headless_add_edge(asks, &e, 0);
        CHECK(edge >= 0 && nodus_headless_configure_edge_fifo(asks, edge, &fifo));
    };
    lay(root, in, m, 0, 8, nodus_headless_abstract_tensor_type_id());
    lay(m, 1, root, out, 8, nodus_headless_abstract_tensor_type_id());
    CHECK(nodus_headless_set_port_empty(asks, m, 0, 5));

    const int before = live_tensors();
    int sent = 0, came = 0, wrong = 0;
    double state[13] = {};      // work_shift.cpp State: ..., away ms, here ms, then the last run's waiting, kept here, sent away
    const auto step = [&] {
        nodus_headless_step(asks, 1. / 60.);
        if (works) nodus_headless_step(works, 1. / 60.);
        uint64_t h = 0;
        size_t n = 0;
        while (nodus_headless_canvas_port_consume(asks, "made", &h, sizeof(h), &n) && h) {
            const auto t = tensor_of(h);
            nodus_tensor_destroy(h);
            const auto want = wanted(came++);
            const auto* v = reinterpret_cast<const double*>(t.bytes.data());
            bool good = t.bytes.size() == want.size() * 8;
            for (size_t i = 1; good && i < want.size(); ++i) good = std::abs(v[i] - want[i]) < 1e-9;
            wrong += !good;
            h = 0;
        }
        while (nodus_headless_canvas_port_consume(asks, "state", state, sizeof(state), &n)) {}
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
    const auto give = [&] {
        const uint64_t h = handle_of(tensor1(NODUS_DTYPE_F64, given(sent)));
        if (nodus_headless_canvas_port_publish(asks, "given", &h, sizeof(h))) ++sent; else nodus_tensor_destroy(h);
    };
    const auto until = [&](auto done, int seconds) {
        const auto began = std::chrono::steady_clock::now();
        while (!done() && std::chrono::steady_clock::now() - began < std::chrono::seconds(seconds)) step();
        return done();
    };
    for (int i = 0; i < 5; ++i) give();
    CHECK(until([&] { return came == 5; }, 10) && !wrong);

    char why[400] = {};
    CHECK(nodus_headless_shift_table(asks, m, "nowhere", repo.string().c_str(), why, sizeof(why)) < 0 && why[0]);
    const int shift = nodus_headless_shift_table(asks, m, cable, repo.string().c_str(), why, sizeof(why));
    std::printf("handed over as table %d %s\n", shift, shift < 0 ? why : "");
    CHECK(shift >= 0);
    lay(shift, GP_CANVAS_ROW_PORT_CONTACT_BASE + 4, root, said, 104, 0);
    // The whole way: rows built over there, the stretch grown, the odd row back here.
    const auto began = std::chrono::steady_clock::now();
    CHECK(until([&] { if (sent - came < 24) give(); return state[0] == 0 && state[1] == 3 && state[7] >= 2 && state[4] > 150; }, 400));
    std::printf("after %.1f s: rows %.0f to %.0f there, up to %.1f away, %.0f sent, %.0f agreed, %.0f late, %.0f wrong; %.1f ms there, %.1f ms here\n",
                std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count(), state[0], state[1], state[2], state[4], state[5], state[6], state[7], state[8], state[9]);
    CHECK(until([&] { return came == sent; }, 30));
    std::printf("%d of %d back, %d wrong\n", came, sent, wrong);
    CHECK(!wrong);
    {   // Route 1: an item stays here while it would be done here sooner than away. A burst of 16 arrives at once.
        char bad[200] = {};
        CHECK(!nodus_headless_set_shift_route(asks, shift, 2, 1, bad, sizeof(bad)) && bad[0]);
        CHECK(!nodus_headless_set_shift_route(asks, shift, 1, 0, bad, sizeof(bad)) && bad[0]);
        CHECK(!nodus_headless_set_shift_route(asks, m, 1, 1, bad, sizeof(bad)) && bad[0]);      // the plain table is no shift
        const auto burst = [&](int count) {
            CHECK(until([&] { return came == sent; }, 30));
            for (int i = 0; i < count; ++i) give();
            CHECK(until([&] { return came == sent; }, 60));
            for (int i = 0; i < 4; ++i) step();
        };
        const double from = state[0], to = state[1], here_ms = state[9], away_ms = state[8];
        CHECK(to > from && here_ms > 0 && away_ms > 0);
        // The break-even at ten: the eleventh of a burst is the first one that would be done sooner away.
        const int ten = 10;
        const double lean = away_ms / (here_ms * (ten + .5));
        CHECK(nodus_headless_set_shift_route(asks, shift, 1, lean, bad, sizeof(bad)));
        for (int i = 0; i < 4; ++i) step();
        CHECK(state[0] == from && state[1] == to && state[8] > 0);      // the stretch and what was measured are still there
        burst(16);
        const double waiting = state[10], kept = state[11], went = state[12], window = state[2];
        std::printf("route 1, lean %.3f, %.2f ms here, %.2f ms away: %.0f waiting, %.0f ran here, %.0f went away, window %.1f\n", lean, here_ms, away_ms, waiting, kept, went, window);
        CHECK(waiting == 16 && kept + went == waiting);
        // The measurements move a little as the burst runs, so the break-even may too. Past it only the window limits.
        CHECK(kept >= ten - 2);
        CHECK(kept <= ten + 2 + std::max(0., waiting - ten - std::floor(window)));
        CHECK(went <= std::floor(window) && state[1] == to);
        CHECK(!wrong);
        // Leaning to keep everything here: nothing goes, and the same stretch is still there.
        CHECK(nodus_headless_set_shift_route(asks, shift, 1, 1e-9, bad, sizeof(bad)));
        burst(16);
        CHECK(state[10] == 16 && state[11] == 16 && state[12] == 0 && state[0] == from && state[1] == to);
        // Leaning to send everything: the window alone limits what goes, as with route 0.
        CHECK(nodus_headless_set_shift_route(asks, shift, 1, 1e9, bad, sizeof(bad)));
        burst(16);
        CHECK(state[10] == 16 && state[12] >= 1 && state[12] <= std::floor(state[2]));
        CHECK(nodus_headless_set_shift_route(asks, shift, 0, 1, bad, sizeof(bad)));
        CHECK(until([&] { return came == sent; }, 30) && !wrong);
    }
    if (away) {   // how fast it goes once the stretch is there
        const auto t0 = std::chrono::steady_clock::now();
        const int first = came;
        until([&] { if (sent - came < 24) give(); return came - first >= 400; }, 60);
        const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        uint64_t t[10] = {};
        nodus_headless_link_traffic(cable, t);
        std::printf("there: %.0f a second; %.1f kB out before packing, %.1f sent; %.1f kB in, %.1f came; %llu datagrams, %llu again, %llu repaired, round trip %.1f ms\n", (came - first) / s,
                    t[0] / 1e3, t[1] / 1e3, t[3] / 1e3, t[4] / 1e3, (unsigned long long)t[6], (unsigned long long)t[7], (unsigned long long)t[8], t[9] / 1e3);
        CHECK(until([&] { return came == sent; }, 30) && !wrong);
    }
    // The worker goes away with work in its hands.
    if (!away) {
    for (int i = 0; i < 24; ++i) give();
    step(); step();
    nodus_headless_destroy(works);
    works = nullptr;
    for (int i = 0; i < 20; ++i) { give(); step(); }
    CHECK(until([&] { return came == sent; }, 60));
    std::printf("worker gone: %d of %d back, %d wrong, %.0f late\n", came, sent, wrong, state[6]);
    CHECK(!wrong);
    }
    CHECK(nodus_headless_unshift_table(asks, shift, m));
    for (int i = 0; i < 5; ++i) give();
    CHECK(until([&] { return came == sent; }, 10) && !wrong);
    nodus_headless_destroy(asks);
    const int after = live_tensors();
    // What may be left is an order still waiting on its cable for the worker that went: the canvas went with it there.
    int orders = 0;
    for (uint64_t id = 1; id <= (1u << 16); ++id) { NodusTensorDesc t{}; WorkItem w; if (nodus_tensor_describe(id, &t) == NODUS_OK && decode_work(tensor_of(id).bytes, w)) ++orders; }
    std::printf("tensors alive %d before, %d after, %d of them orders nobody took\n", before, after, orders);
    CHECK(after - orders <= before);
    std::printf("row_travel_test: %d failures\n", failures);
    return failures ? 1 : 0;
}
