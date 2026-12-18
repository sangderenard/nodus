// A machine bench with a rack (include/machine_table.h, `rack` lines): the rack is a table in its place, and each place
// named in it is one of its machine rows, a canvas row in the order written. Two tone generators, each standing in its
// machine of the rack; A's output is cabled to B's FM input across the two machines; B's output leaves on a port.
// The bench is built, run, and its packets arrive; the rack's table is RING IN | unpack | 2 machines | pack | RING OUT;
// and the whole canvas saved and loaded is the same rack.
// Usage: bench_rack_test <tone-generator machine table> <work dir>
#include "headless_rows.h"
#include "machine_table.h"
#include "nodus_headless_abi.h"

#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

namespace {
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

int module_named(NodusHeadlessGraph* g, const std::string& label) {
    for (int m = 0; m < nodus_headless_get_module_count(g); ++m) {
        GP_CanvasModuleDesc d{};
        if (nodus_headless_get_module_desc(g, m, &d) && label == d.label) return m;
    }
    return -1;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) { std::fprintf(stderr, "usage: bench_rack_test <tone table> <work dir>\n"); return 2; }
    const fs::path work = fs::path(argv[2]) / ("bench_rack_test_" + std::to_string(std::time(nullptr)));
    fs::create_directories(work);
    const fs::path lib = work / "module_library";
    const std::string pack = headless_rows::build_named("stack_pack", lib);
    const std::string unpack = headless_rows::build_named("stack_unpack", lib);
    const std::string row = headless_rows::build_named("canvas_row", lib);
    if (pack.empty() || unpack.empty() || row.empty()) { std::printf("FAIL a row did not build\n"); return 1; }
    // A loaded row also answers to its bare id (stack_pack, stack_unpack, nodus.canvas_row): the bench names those.
    const fs::path bench_file = work / "rack.bench.txt";
    {
        std::ofstream f(bench_file);
        f << "nodus.machine-bench.v1\nbench rack-bench\nframe 1024\nrate 48000\n"
          << "machine tone_a tone-generator " << argv[1] << "\n"
          << "machine tone_b tone-generator " << argv[1] << "\n"
          << (argc > 3 ? "place room\nplace machine_a room\nplace machine_b room\n"
                       : "place room\nrack rack room\nplace machine_a rack\nplace machine_b rack\n")
          << "at tone_a machine_a\nat tone_b machine_b\n"
          << "cable tone_a tone-generator.output tone_b tone-generator.fm_input\n"
          << "port out b_out tone_b tone-generator.output\n";
    }
    nodus::machine::MachineBench bench;
    std::string why;
    CHECK(nodus::machine::read_machine_bench(bench_file.string(), bench, &why));
    if (!why.empty()) std::printf("read: %s\n", why.c_str());
    NodusHeadlessGraph* g = nodus_headless_create();
    nodus_headless_set_scheduler_mode(g, 1);
    nodus::machine::BenchGraph made;
    const bool built = nodus::machine::add_machine_bench(g, bench, 3, 9, made, &why);
    CHECK(built);
    if (!built) { std::printf("build: %s\n", why.c_str()); return 1; }
    NodusHeadlessGraph* room = made.place.at("room");
    const int rack = module_named(room, "rack");
    CHECK(rack >= 0 && nodus_headless_get_module_row_count(room, rack) == 6);
    CHECK(nodus_headless_row_canvas(room, rack, 2) == made.place.at("machine_a"));
    CHECK(nodus_headless_row_canvas(room, rack, 3) == made.place.at("machine_b"));
    CHECK(made.standing.at("tone_a") == made.place.at("machine_a"));
    if (argc > 3) { std::printf("(no rack: plain places)\n"); }
    std::printf("ok   the bench's rack: a table in its room, its two machines its canvas rows in order\n");

    // A wrong bench: a machine standing in the rack itself.
    {
        const fs::path bad = work / "bad.bench.txt";
        std::ofstream f(bad);
        f << "nodus.machine-bench.v1\nbench bad\nframe 1024\nrate 48000\nmachine tone_a tone-generator " << argv[1]
          << "\nplace room\nrack rack room\nat tone_a rack\n";
        f.close();
        nodus::machine::MachineBench b2;
        std::string w2;
        CHECK(!nodus::machine::read_machine_bench(bad.string(), b2, &w2) && w2.find("stands in the rack") != std::string::npos);
    }

    // Run: B's output reaches its port.
    int packets = 0;
    NodusHeadlessGraph* out_graph = made.port_graph.count("b_out") ? made.port_graph.at("b_out") : nullptr;
    CHECK(out_graph != nullptr);
    NodusHeadlessGraph* ga = made.standing.at("tone_a");
    NodusHeadlessGraph* gb = made.standing.at("tone_b");
    for (auto* c : {room, ga, gb}) nodus_headless_set_module_timing_enabled(c, 1);
    for (int tick = 0; tick < 40 && out_graph; ++tick) {
        nodus_headless_step(g, 1024.0 / 48000.0);
        uint64_t t = 0;
        size_t w = 0;
        while (nodus_headless_pull_token(out_graph, "b_out", &t, sizeof(t), &w) && w) { ++packets; if (t) nodus_headless_tensor_destroy(t); }
    }
    {
        uint64_t ra = 0, rb = 0, rr = 0;
        double w = 0;
        nodus_headless_get_module_timing(ga, made.module.at("tone_a"), &ra, &w);
        nodus_headless_get_module_timing(gb, made.module.at("tone_b"), &rb, &w);
        const int holder = module_named(room, argc > 3 ? "machine_a" : "rack");
        nodus_headless_get_module_timing(room, holder, &rr, &w);
        std::printf("runs: holder %llu, tone_a %llu, tone_b %llu\n", (unsigned long long)rr, (unsigned long long)ra,
                    (unsigned long long)rb);
    }
    CHECK(packets > 0);
    if (packets > 0) std::printf("ok   tone A into tone B across the rack's two machines: %d packets out\n", packets);

    const std::string file = (work / "rack-bench.canvas").string();
    CHECK(nodus_headless_save_file(g, file.c_str()));
    NodusHeadlessGraph* again = nodus_headless_create();
    CHECK(nodus_headless_load_file(again, file.c_str()));
    int room_holder = module_named(again, "room");
    NodusHeadlessGraph* room2 = room_holder >= 0 ? nodus_headless_row_canvas(again, room_holder, 0) : nullptr;
    const int rack2 = room2 ? module_named(room2, "rack") : -1;
    CHECK(rack2 >= 0 && nodus_headless_get_module_row_count(room2, rack2) == 6);
    NodusHeadlessGraph* a2 = rack2 >= 0 ? nodus_headless_row_canvas(room2, rack2, 2) : nullptr;
    CHECK(a2 && module_named(a2, "tone_a") >= 0);
    if (a2 && module_named(a2, "tone_a") >= 0) std::printf("ok   saved and loaded, the rack holds its machines and their tables\n");
    nodus_headless_destroy(again);
    nodus_headless_destroy(g);
    std::printf("%d failures\n", failures);
    return failures ? 1 : 0;
}
