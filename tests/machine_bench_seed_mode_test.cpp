// A seeded machine bench runs in Free only (docs/INDEPENDENT_TABLE_MODE.md, turing docs/MACHINE_PRODUCT_CONTRACT.md):
// a scheduled mode subscribes Input at the newest packet, so the silent packets add_machine_bench primes on a cable
// into a delayed input would be skipped and the loop would starve. add_machine_bench refuses such a bench, by name,
// before it changes the graph; the same bench in Free builds, its cable primed with one silent packet per frame of
// delay, and a bench with no seeded cable builds in any mode.
//
// Usage: machine_bench_seed_mode_test   (no arguments; prints PASS/FAIL per case, exits non-zero on any FAIL)
#include "machine_table.h"
#include "nodus_headless_abi.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {
using nodus::machine::MachineBench;
using nodus::machine::MachineTable;

// Two machines, deck > monitor; the monitor's "return" input reads its cable `delay` frames late (0: not delayed).
// Each kind is a valid table with no stages: one input and one output, its class one field per socket. The process's
// tool registry keeps every kind's rows, so each bench names its kinds afresh (deck1, monitor1, deck2, ...); the
// placements, and so the cable, keep their names.
MachineBench two_machine_bench(int delay, bool cabled = true) {
    static int made = 0;
    const std::string n = std::to_string(++made);
    MachineBench b;
    b.identity = "seed-mode-test";
    b.frame = 4;
    auto kind = [&](const std::string& machine, const std::string& input) {
        MachineTable t;
        t.machine = machine + n;
        t.frame = b.frame;
        t.inputs = {{input, input}};
        t.outputs = {{"out", "out"}};
        t.class_text = "nodus.table-class.v1\nclass " + t.machine + "\nfield " + input + " float64 4\nfield out float64 4\n";
        return t;
    };
    MachineTable deck = kind("deck", "in"), monitor = kind("monitor", "return");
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

// What add_machine_bench made of a bench in one mode. The primed silent packets are read here (each `frame` f64
// zeros) and then destroyed, as a host does when it is done with the bench.
struct Built {
    bool ok = false;
    std::string why;
    std::size_t modules = 0;
    std::vector<bool> primed_silent;   // one entry per primed packet: frame f64 values, all zero
    std::vector<std::string> inputs, outputs;
};

Built build(const MachineBench& bench, int32_t mode) {
    auto* graph = nodus_headless_create();
    nodus::machine::BenchGraph made;
    Built r;
    r.ok = nodus::machine::add_machine_bench(graph, bench, mode, 4, made, &r.why);
    r.modules = made.module.size();
    r.inputs = made.inputs;
    r.outputs = made.outputs;
    for (std::uint64_t h : made.primed) {
        std::vector<double> v(bench.frame, 1.0);
        const auto bytes = static_cast<std::int64_t>(v.size() * sizeof(double));
        const bool read = nodus_tensor_read(h, 0, v.data(), static_cast<std::uint64_t>(bytes)) == bytes;
        const bool extra = nodus_tensor_read(h, static_cast<std::uint64_t>(bytes), v.data(), sizeof(double)) != 0;
        r.primed_silent.push_back(read && !extra && std::all_of(v.begin(), v.end(), [](double x) { return x == 0.0; }));
        nodus_tensor_destroy(h);
    }
    nodus_headless_destroy(graph);
    return r;
}

std::string mode_name(int32_t mode) { return "mode " + std::to_string(mode); }

// A build that succeeded: true, no reason, both machines added.
bool built(const Built& r) { return r.ok && r.why.empty() && r.modules == 2; }
}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    // Negatives: the default (< 0) and every scheduled mode refuse a seeded bench, naming the cable, before any table,
    // edge or primed packet is added.
    for (int32_t mode : {-1, 0, 1, 2}) {
        const Built r = build(two_machine_bench(1), mode);
        expect(!r.ok && r.why.find(kRefusal) != std::string::npos &&
                   r.why.find("deck_a/out > monitor_a/return") != std::string::npos,
               "seeded bench, " + mode_name(mode) + ": refused [" + r.why + "]");
        expect(r.modules == 0 && r.primed_silent.empty() && r.inputs.empty() && r.outputs.empty(),
               "  refused before any table was added (" + mode_name(mode) + ")");
    }
    // Positive control: the same bench in Free builds, and its one cable (into a 1-frame delayed input) starts with
    // exactly one silent packet. A 2-frame delay primes two, so the count is the delay and not a constant.
    for (int delay : {1, 2}) {
        const Built r = build(two_machine_bench(delay), 3);
        expect(built(r), "seeded bench (delay " + std::to_string(delay) + "), mode 3 (Free): built [" + r.why + "]");
        expect(r.primed_silent.size() == static_cast<std::size_t>(delay) &&
                   std::all_of(r.primed_silent.begin(), r.primed_silent.end(), [](bool s) { return s; }),
               "  deck_a/out > monitor_a/return primed with " + std::to_string(delay) + " silent packet(s) (got " +
                   std::to_string(r.primed_silent.size()) + ")");
        expect(r.inputs == std::vector<std::string>{"deck_a/in"} && r.outputs == std::vector<std::string>{"monitor_a/out"},
               "  ports: deck_a/in and monitor_a/out; the cabled sockets are not ports");
    }
    // Positive controls: a bench with no delayed input builds in every mode, with nothing primed.
    for (int32_t mode : {-1, 0, 1, 2, 3}) {
        const Built r = build(two_machine_bench(0), mode);
        expect(built(r) && r.primed_silent.empty(),
               "undelayed bench, " + mode_name(mode) + ": built, nothing primed [" + r.why + "]");
    }
    // A delayed input no cable reaches is a port the host feeds: it builds in a scheduled mode and nothing is primed.
    {
        const Built r = build(two_machine_bench(1, false), 0);
        expect(built(r) && r.primed_silent.empty(), "delayed but uncabled input, mode 0: built, nothing primed [" +
                                                        r.why + "]");
        expect(r.inputs == std::vector<std::string>{"deck_a/in", "monitor_a/return"} &&
                   r.outputs == std::vector<std::string>{"deck_a/out", "monitor_a/out"},
               "  monitor_a/return is an input port the host feeds; every socket is a port");
    }
    std::printf("%s\n", failures ? "FAIL" : "PASS all");
    return failures ? 1 : 0;
}
