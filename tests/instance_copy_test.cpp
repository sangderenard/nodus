// instance_copy_test <work dir> <nodus_row_build> <frontend_shell> [page]: a whole instance copied into a process of its own
// (nodus_headless_copy_instance, kit_records.h CopyStage).
//   1 asking for a copy changes nothing here: the tensors go on coming back, in order, while its rows are built
//   2 a child: each library is built again from its source, its canvas and start.args are written, the host program is
//     started with them as a child of this process, it dials in over loopback, and its graph is seen here
//   3 an independent copy: the same is written and nothing is started; started by someone else with start.args (here,
//     the test itself), it is a process this instance holds no handle of, and it dials in and is seen the same way
//   4 the copy's canvas names none of this instance's links
//   6 a fixed port one instance listens on is refused to a second, and is the second's own when its ports are moved;
//     a copy that uses the libraries as they are built here builds none, and starts with its ports moved
//   5 with a page: the graph report shows each copy as far as it had got at each reading
#include "row_program.h"   // first: winsock2.h before windows.h
#include "exec_pipe.h"
#include "contract_listener.h"
#include "nodus_headless_abi.h"
#include "kit_records.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <thread>

// ---- platform region: this process's id ----
#if defined(_WIN32)
#include <process.h>
static int own_pid() { return _getpid(); }
static void shift_ports(const char* by) { _putenv_s("NODUS_PORT_SHIFT", by); }
#else
#include <unistd.h>
static int own_pid() { return int(getpid()); }
static void shift_ports(const char* by) { if (*by) setenv("NODUS_PORT_SHIFT", by, 1); else unsetenv("NODUS_PORT_SHIFT"); }
#endif
// ---- end platform region ----

namespace fs = std::filesystem;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %d %s\n", __LINE__, #c); ++failures; } } while (0)

int main(int argc, char** argv) {
    if (argc != 4 && argc != 5) return 2;
    const std::string repo = NODUS_REPO_ROOT, builder = argv[2], host = argv[3];
    const fs::path at = fs::absolute(fs::path(argv[1]) / ("instance_copy_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())));
    fs::create_directories(at);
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
    // given -> widen 0 -> narrow 0 -> widen 1 -> narrow 1 -> made; each pair adds .075
    const int32_t in = nodus_headless_declare_canvas_port(home, "given", GP_CANVAS_PORT_IN, 0), out = nodus_headless_declare_canvas_port(home, "made", GP_CANVAS_PORT_OUT, 0);
    const int32_t root = nodus_headless_canvas_root_module(home);
    const int pairs = 2;
    int32_t from = root, contact = in;
    for (int k = 0; k < pairs; ++k) {
        const int32_t w = table(("widen " + std::to_string(k)).c_str(), widen), n = table(("narrow " + std::to_string(k)).c_str(), narrow);
        lay(from, contact, w, 0); lay(w, 1, n, 0);
        from = n; contact = 1;
    }
    lay(from, contact, root, out);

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
    const auto drain = [&](int most) { for (int k = 0; came < sent && k < most; ++k) { step(); std::this_thread::sleep_for(std::chrono::milliseconds(1)); } };
    if (argc == 5) CHECK(nodus_headless_graph_report_begin(home, argv[4], "copy", "Instance copy test"));
    const auto reading = [&](const char* name, double seconds_long) {
        if (argc != 5) return;
        CHECK(nodus_headless_meter_edges(home, 1000000, name) > 0);
        for (const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds_long); std::chrono::steady_clock::now() < until;) { give(); step(); std::this_thread::sleep_for(std::chrono::milliseconds(4)); }
        CHECK(nodus_headless_meter_edges(home, 1000000, "moving on") > 0);      // what comes next is not this step's reading
    };
    for (int k = 0; k < 20; ++k) { give(); step(); }
    drain(4000);
    CHECK(came == sent && !wrong);
    reading("before any copy", 2);

    const auto began = std::chrono::steady_clock::now();
    const auto seconds = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count(); };
    int32_t state[8] = {};
    char why[1024] = {}, named[64] = {};
    // This instance goes on with its own work at each beat, and the copy is asked how far it has got.
    const auto until = [&](int32_t index, int32_t stage, double most, const char* what) {
        const double from_s = seconds();
        int32_t last = -1;
        while (seconds() - from_s < most) {
            give(); step();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            nodus_headless_copy_state(home, index, named, sizeof(named), state, why, sizeof(why));
            if (state[0] != last) { std::printf("  %s: stage %d after %.1f s (%d of %d libraries done, %d built from source)\n", what, state[0], seconds() - from_s, state[2], state[1], state[3]); last = state[0]; }
            if (state[0] == stage || state[0] == nodus::work::kCopyRefused || state[0] == nodus::work::kCopyEnded) break;
        }
        return state[0] == stage;
    };

    // 1, 2
    CHECK(nodus_headless_copy_instance(home, "twin", (at / "twin").string().c_str(), host.c_str(), repo.c_str(), builder.c_str(), 1, "--rate\n200", why, sizeof(why)));
    CHECK(!nodus_headless_copy_instance(home, "twin", (at / "twin").string().c_str(), host.c_str(), repo.c_str(), builder.c_str(), 1, nullptr, why, sizeof(why)));
    CHECK(nodus_headless_copy_count(home) == 1);
    reading("its rows are being built from source", 6);
    const bool child_seen = until(0, nodus::work::kCopySeen, 400, "child");
    if (!child_seen) std::printf("the child was not seen: stage %d, %s\n", state[0], why);
    CHECK(child_seen && std::string(named) == "twin" && state[4] == 1 && state[7] == 1);
    CHECK(state[1] == 2 && state[2] == 2 && state[3] == 2);          // widen and narrow, both built again from their source
    CHECK(state[5] > 0 && state[5] != own_pid());                   // a process of its own
    std::printf("the child: process %d (this one is %d), seen after %.1f s\n", state[5], own_pid(), seconds());
    reading("the child runs as an instance of its own", 5);
    drain(4000);
    CHECK(came == sent && !wrong);

    // 3
    CHECK(nodus_headless_copy_instance(home, "free", (at / "free").string().c_str(), nullptr, repo.c_str(), builder.c_str(), 0, "--rate\n200", why, sizeof(why)));
    const bool written = until(1, nodus::work::kCopyWritten, 400, "independent");
    CHECK(written && state[4] == 0 && state[5] == 0);
    for (int k = 0; k < 100; ++k) { give(); step(); std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
    nodus_headless_copy_state(home, 1, nullptr, 0, state, nullptr, 0);
    CHECK(state[0] == nodus::work::kCopyWritten);                    // nothing starts it from here
    reading("an independent copy is written, not started", 3);
    nodus::exec::Child someone_elses;
    {
        nodus::exec::Program program;
        program.path = std::filesystem::absolute(host).string();   // it starts in the copy's folder
        std::ifstream start(at / "free" / "start.args", std::ios::binary);
        for (std::string line; std::getline(start, line);) if (!line.empty()) program.arguments.push_back(line);
        program.working_dir = (at / "free").string();
        std::string refused;
        CHECK(program.arguments.size() >= 6 && someone_elses.start(program, refused));
        if (!refused.empty()) std::printf("not started: %s\n", refused.c_str());
    }
    const bool free_seen = until(1, nodus::work::kCopySeen, 120, "independent");
    if (!free_seen) std::printf("the independent copy was not seen: stage %d, %s\n", state[0], why);
    CHECK(free_seen && state[4] == 0 && state[5] == 0 && state[7] == 1);
    std::printf("the independent copy: dialled in on 127.0.0.1:%d and seen\n", state[6]);
    reading("the independent copy has dialled in", 5);
    drain(4000);
    CHECK(came == sent && !wrong);

    // 6
    {
        nodus::contracts::ContractListener any(0);
        const uint16_t fixed = any.port();
        bool refused = false;
        try { nodus::contracts::ContractListener second(fixed); } catch (const std::exception&) { refused = true; }
        CHECK(refused);
        const int by = fixed > 60000 ? -1000 : 1000;
        shift_ports(std::to_string(by).c_str());
        try { nodus::contracts::ContractListener second(fixed); CHECK(second.port() == fixed + by); }
        catch (const std::exception& e) { std::printf("not moved: %s\n", e.what()); ++failures; }
        CHECK(nodus::contracts::ContractListener(0).port() != 0);
        shift_ports("");
    }
    CHECK(nodus_headless_copy_instance(home, "quick", (at / "quick").string().c_str(), host.c_str(), repo.c_str(), builder.c_str(), 1 | 2, "--rate\n200", why, sizeof(why)));
    CHECK(until(2, nodus::work::kCopySeen, 120, "as built") && state[1] == 2 && state[2] == 2 && state[3] == 0 && state[4] == 1);
    std::printf("the copy as built here: process %d\n", state[5]);
    {
        std::ifstream start(at / "quick" / "start.args", std::ios::binary);
        const std::string args((std::istreambuf_iterator<char>(start)), std::istreambuf_iterator<char>());
        CHECK(args.find("--port-shift\n3000\n") != std::string::npos);
    }
    drain(4000);
    CHECK(came == sent && !wrong);

    // 4
    for (const char* which : {"twin", "free"}) {
        std::ifstream in_file(at / which / "copy.canvas", std::ios::binary);
        const std::string canvas((std::istreambuf_iterator<char>(in_file)), std::istreambuf_iterator<char>());
        CHECK(!canvas.empty() && canvas.find("\nLINK_HOST ") == std::string::npos && canvas.find("\nLINK_DIAL ") == std::string::npos);
        CHECK(canvas.find("widen 1") != std::string::npos);
    }
    // 5
    if (argc == 5) {
        CHECK(nodus_headless_meter_edges(home, 0, "") == 0 && nodus_headless_graph_report_finish(home, 1));
        std::ifstream in_file(argv[4], std::ios::binary);
        const std::string page((std::istreambuf_iterator<char>(in_file)), std::istreambuf_iterator<char>());
        const auto has = [&](const std::string& what) { return page.find(what) != std::string::npos; };
        CHECK(has("\"copies\":[{\"name\":\"twin\",\"stage\":1,") && has("\"copies\":[{\"name\":\"twin\",\"stage\":5,\"rows\":2,\"done\":2,\"built\":2,\"child\":1,"));
        CHECK(has("{\"name\":\"free\",\"stage\":2,") && has("{\"name\":\"free\",\"stage\":5,\"rows\":2,\"done\":2,\"built\":2,\"child\":0,\"pid\":0,"));
    }
    someone_elses.stop();
    nodus_headless_destroy(home);
    std::printf("%d sent, %d came, %d wrong\ninstance_copy_test: %d failures\n", sent, came, wrong, failures);
    return failures ? 1 : 0;
}
