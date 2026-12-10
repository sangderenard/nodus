// A seeded machine bench runs in Free only (docs/INDEPENDENT_TABLE_MODE.md, turing docs/MACHINE_PRODUCT_CONTRACT.md):
// a scheduled mode subscribes Input at the newest packet, so the silent packets add_machine_bench primes on a cable
// into a delayed input would be skipped and the loop would starve. add_machine_bench refuses such a bench, by name,
// before it changes the graph; the same bench in Free, and a bench with no seeded cable in any mode, are not refused.
//
// Usage: machine_bench_seed_mode_test   (no arguments; prints PASS/FAIL per case, exits non-zero on any FAIL)
#include "machine_table.h"
#include "nodus_headless_abi.h"

#include <cstdio>
#include <string>

namespace {
using nodus::machine::MachineBench;
using nodus::machine::MachineTable;

// Two machines, deck > monitor; the monitor's "return" input reads its cable `delay` frames late (0: not delayed).
// The tables carry only what the mode check reads (sockets and the delayed line); they have no stages.
MachineBench two_machine_bench(int delay, bool cabled = true) {
    MachineBench b;
    b.identity = "seed-mode-test";
    b.frame = 4;
    MachineTable deck, monitor;
    deck.machine = "deck";
    deck.frame = monitor.frame = b.frame;
    deck.outputs = {{"out", "out"}};
    monitor.machine = "monitor";
    monitor.inputs = {{"return", "return"}};
    if (delay > 0) monitor.delayed["return"] = delay;
    b.kinds.emplace("deck", deck);
    b.kinds.emplace("monitor", monitor);
    b.machines.push_back({"deck_a", "deck", "", {}});
    b.machines.push_back({"monitor_a", "monitor", "", {}});
    if (cabled) b.cables.push_back({"deck_a", "out", "monitor_a", "return"});
    return b;
}

const char* kRefusal = "runs in Free only";

int failures = 0;
void expect(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}

// Returns the refusal text (empty when add_machine_bench went past the mode check, whatever it then said).
std::string mode_refusal(const MachineBench& bench, int32_t mode) {
    auto* graph = nodus_headless_create();
    nodus::machine::BenchGraph made;
    std::string why;
    const bool ok = nodus::machine::add_machine_bench(graph, bench, mode, 4, made, &why);
    const bool refused = !ok && why.find(kRefusal) != std::string::npos;
    if (refused) expect(made.module.empty() && made.primed.empty(), "  refused before any table was added (mode " +
                                                                         std::to_string(mode) + ")");
    nodus_headless_destroy(graph);
    return refused ? why : std::string();
}
}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const MachineBench seeded = two_machine_bench(1);
    // Negatives: the default (< 0) and every scheduled mode refuse a seeded bench, naming the cable.
    for (int32_t mode : {-1, 0, 1, 2}) {
        const std::string why = mode_refusal(seeded, mode);
        expect(!why.empty() && why.find("deck_a/out > monitor_a/return") != std::string::npos,
               "seeded bench, mode " + std::to_string(mode) + ": refused [" + why + "]");
    }
    // Positive controls: the same bench in Free, and benches with no seeded cable, are not refused for their mode.
    expect(mode_refusal(seeded, 3).empty(), "seeded bench, mode 3 (Free): not refused for its mode");
    for (int32_t mode : {-1, 0, 1, 2, 3})
        expect(mode_refusal(two_machine_bench(0), mode).empty(),
               "undelayed bench, mode " + std::to_string(mode) + ": not refused for its mode");
    // A delayed input no cable reaches is a port the host feeds: nothing is primed, so no mode is refused.
    expect(mode_refusal(two_machine_bench(1, false), 0).empty(), "delayed but uncabled input, mode 0: not refused");
    std::printf("%s\n", failures ? "FAIL" : "PASS all");
    return failures ? 1 : 0;
}
