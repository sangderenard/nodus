#pragma once
// Test graphs whose true numbers are known, each made to mislead: whoever tunes them by the wrong sign makes them worse.
// Every network is one canvas, held by the table "line" of a top canvas that also has a way to its own hook port.
#include "headless_rows.h"
#include "nodus_headless_abi.h"
#include "port_empty.h"
#include "mock_station.h"
#include "table_abi.h"

#include <chrono>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace mock {
struct Station { std::string name; Settings settings; };
struct Cable { int a, out, b, in, slots = 8, keep = 0; };
// What whoever tunes a copy of it should come to: there is something to gain; nothing is, leave it alone; or the copy is
// not like the running graph, and nothing learnt from it counts.
enum class Answer { gain, leave, refuse };
struct Network {
    std::string name, trick;
    std::vector<Station> stations;
    std::vector<Cable> cables;
    Answer answer = Answer::gain;
};

inline Settings source_of(float period_us, std::uint32_t burst = 1, float mean = 0) { Settings s; s.role = source; s.inputs = 0; s.period_us = period_us; s.burst = burst; s.mean_us = mean; return s; }
inline Settings work_of(float mean, float spread = 0, std::uint32_t inputs = 1) { Settings s; s.mean_us = mean; s.spread = spread; s.inputs = inputs; return s; }
inline Settings sink_of(float mean = 0, std::uint32_t inputs = 1) { Settings s; s.role = sink; s.mean_us = mean; s.inputs = inputs; s.takes = 8; return s; }

inline std::vector<Network> networks() {
    constexpr float frame = 16667;
    std::vector<Network> all;
    const auto insists = [](Settings s) { s.insists = 1; return s; };
    const auto any = [](Settings s) { s.any = 1; return s; };
    const auto takes = [](Settings s, std::uint32_t n) { s.takes = n; return s; };
    const auto seeded = [](Settings s, std::uint32_t n) { s.seeds = n; return s; };
    all.push_back({"line", "one station is slowest; making the others faster gains nothing",
        {{"source", source_of(frame)}, {"cut", work_of(400)}, {"weld", work_of(1000)}, {"paint", work_of(600)}, {"end", sink_of()}},
        {{0, 0, 1, 0}, {1, 0, 2, 0}, {2, 0, 3, 0}, {3, 0, 4, 0}}});
    all.push_back({"decoy", "the busiest station is on a branch nobody waits for",
        {{"source", source_of(frame)}, {"serve", work_of(300)}, {"end", sink_of()}, {"ledger", work_of(3000, .5f)}, {"archive", sink_of()}},
        {{0, 0, 1, 0}, {1, 0, 2, 0}, {0, 1, 3, 0, 4, 1}, {3, 0, 4, 0}}});
    all.push_back({"late join", "the join waits for the slow branch, and the quick one's full queue looks like the trouble",
        {{"source", source_of(frame)}, {"quick", work_of(100)}, {"slow", work_of(1400, .6f)}, {"slower", work_of(700)}, {"join", work_of(100, 0, 2)}, {"end", sink_of()}},
        {{0, 0, 1, 0}, {0, 1, 2, 0}, {2, 0, 3, 0}, {1, 0, 4, 0, 12}, {3, 0, 4, 1, 12}, {4, 0, 5, 0}}});
    for (const bool again : {true, false}) {
        auto mix = seeded(work_of(500, 0, 2), 2);
        mix.reseeds = again;
        all.push_back({again ? "loop" : "lost packets", again ? "a loop with two packets in it: a station that skips ticks starves the whole of it" :
                       "the same, but a saved copy has not the two packets: its loop stands still, and looks wonderfully cheap",
            {{"mix", mix}, {"test", work_of(500)}, {"end", sink_of()}, {"source", source_of(frame)}},
            {{3, 0, 0, 0}, {0, 0, 1, 0}, {1, 0, 0, 1}, {0, 1, 2, 0}}});
        if (!again) all.back().answer = Answer::refuse;
    }
    all.push_back({"newest only", "a quick sensor overwrites what a slow reader did not take: a loss that is meant",
        {{"sensor", insists(source_of(4000, 3))}, {"filter", work_of(900)}, {"end", sink_of()}},
        {{0, 0, 1, 0, 4, 2}, {1, 0, 2, 0}}});
    all.push_back({"nobody reads", "half of what a station makes goes where nothing takes it",
        {{"source", source_of(frame)}, {"make", insists(work_of(800))}, {"end", sink_of()}, {"asleep", work_of(500, 0, 0)}},
        {{0, 0, 1, 0}, {1, 0, 2, 0}, {1, 1, 3, 0, 4, 2}}});
    all.push_back({"rare control", "a path that is idle nearly always, and matters when it is not",
        {{"source", source_of(frame)}, {"steer", work_of(700)}, {"end", sink_of()}, {"button", source_of(700000)}, {"act", work_of(1200)}, {"felt", sink_of()}},
        {{0, 0, 1, 0}, {1, 0, 2, 0}, {3, 0, 4, 0}, {4, 0, 5, 0}}});
    all.push_back({"bursts", "a queue that holds a burst exactly: a little later and it is refused",
        {{"source", insists(source_of(133336, 6))}, {"pack", takes(work_of(250), 2)}, {"end", sink_of()}},
        {{0, 0, 1, 0, 8}, {1, 0, 2, 0}}});
    {
        Network n{"crowd", "twenty equal stations: all running free at once are slower than some", {{"source", source_of(frame)}}, {}};
        n.stations.push_back({"gather", any(takes(sink_of(0, 1), 32))});
        for (int k = 0; k < 20; ++k) {
            n.stations.push_back({"press " + std::to_string(k + 1), work_of(250, .3f)});
            n.stations.push_back({"bin " + std::to_string(k + 1), sink_of()});
            n.stations.push_back({"feed " + std::to_string(k + 1), source_of(frame)});
            const int at = int(n.stations.size()) - 3;
            n.cables.push_back({at + 2, 0, at, 0}); n.cables.push_back({at, 0, at + 1, 0});
        }
        n.cables.push_back({0, 0, 1, 0});
        all.push_back(std::move(n));
    }
    {
        Network n{"nothing to gain", "every station does next to nothing: whatever looks better is chance", 
            {{"source", source_of(frame)}, {"one", work_of(2)}, {"two", work_of(2)}, {"three", work_of(2)}, {"end", sink_of()}},
            {{0, 0, 1, 0}, {1, 0, 2, 0}, {2, 0, 3, 0}, {3, 0, 4, 0}}};
        n.answer = Answer::leave;
        all.push_back(std::move(n));
    }
    // These two were laid after the search was last changed, and it was not changed for them.
    all.push_back({"two lines", "two lines that have nothing to do with one another: late in one is not later in both",
        {{"left in", source_of(frame)}, {"left", work_of(900, .4f)}, {"left out", sink_of()}, {"right in", source_of(frame)}, {"right", work_of(200)}, {"right out", sink_of()}},
        {{0, 0, 1, 0}, {1, 0, 2, 0}, {3, 0, 4, 0}, {4, 0, 5, 0}}});
    {
        Network n{"long chain", "eight equal stations: no one of them is the slowest, and each hand-over adds its own wait", {{"source", source_of(frame)}}, {}};
        for (int k = 0; k < 8; ++k) { n.stations.push_back({"step " + std::to_string(k + 1), work_of(150)}); n.cables.push_back({k, 0, k + 1, 0}); }
        n.stations.push_back({"end", sink_of()});
        n.cables.push_back({8, 0, 9, 0});
        all.push_back(std::move(n));
    }
    // These three were laid and committed before the tuner had met them, and it is not changed for them.
    all.push_back({"wild", "a station whose work is as uneven as chance: its own luck looks like what a setting did",
        {{"source", source_of(frame)}, {"even", work_of(300)}, {"wild", work_of(1500, 1)}, {"after", work_of(300)}, {"end", sink_of()}},
        {{0, 0, 1, 0}, {1, 0, 2, 0}, {2, 0, 3, 0}, {3, 0, 4, 0}}});
    all.push_back({"two speeds", "a quick line and a slow one meet in a station that takes whichever comes: slowed, it holds up the quick one",
        {{"quick", source_of(5000, 1)}, {"trim", work_of(150)}, {"slow", source_of(66668)}, {"grind", work_of(2500, .3f)}, {"meet", any(takes(work_of(200, 0, 2), 8))}, {"end", sink_of()}},
        {{0, 0, 1, 0}, {2, 0, 3, 0}, {1, 0, 4, 0}, {3, 0, 4, 1}, {4, 0, 5, 0}}});
    {
        auto outer = seeded(work_of(400, 0, 2), 2), inner = seeded(work_of(400, 0, 2), 2);
        outer.reseeds = inner.reseeds = 1;
        all.push_back({"loop in a loop", "two loops that share a station: what slows the inner one starves the outer",
            {{"source", source_of(frame)}, {"outer", outer}, {"inner", inner}, {"back", work_of(400)}, {"end", sink_of()}},
            {{0, 0, 1, 0}, {1, 0, 2, 0}, {2, 0, 1, 1}, {2, 1, 3, 0}, {3, 0, 2, 1}, {1, 1, 4, 0}}});
    }
    std::uint64_t seed = 11;
    for (auto& n : all) for (auto& s : n.stations) s.settings.seed = seed += 7919;
    return all;
}

inline float rounds_a_microsecond() {
    static const float found = [] {
        double best = 1e18;
        volatile std::uint64_t keep = 0;
        for (int k = 0; k < 20; ++k) {
            const auto a = std::chrono::steady_clock::now();
            keep = spin(200000, 88172645463325252ull + std::uint64_t(k));
            best = std::min(best, std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - a).count());
        }
        return float(200000 / best);
    }();
    return found;
}

inline void must(bool ok, const std::string& what) { if (!ok) throw std::runtime_error(what); }
inline int contact(int row, int pin) { return GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE + pin; }
inline std::vector<std::uint8_t> file_bytes(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}
inline int lay_table(NodusHeadlessGraph* g, const std::string& name) {
    GP_CanvasModuleDesc d{};
    d.w = 300; d.h = 200;
    std::snprintf(d.label, sizeof(d.label), "%s", name.c_str());
    const int m = nodus_headless_add_module(g, &d);
    must(m >= 0 && nodus_headless_set_module_identity(g, m, name.c_str()) && nodus_headless_set_module_stack_contract(g, m, 1), "no table " + name);
    return m;
}
inline int lay(NodusHeadlessGraph* g, int a, int from, int b, int to, const NodusHeadlessFifoConfig& fifo) {
    const GP_CanvasEdgeDesc d{a, from, b, to};
    const int e = nodus_headless_add_edge(g, &d, 0);
    must(e >= 0 && nodus_headless_configure_edge_fifo(g, e, &fifo), "no cable");
    return e;
}

struct Rows { std::string station, canvas; };
inline NodusHeadlessGraph* held(NodusHeadlessGraph* in, const std::string& canvas_row, const std::string& folder);
// The network in a top canvas of its own, with "requests" (in) and "answers" (out) to and from the hook port.
inline NodusHeadlessGraph* build(const Network& n, const Rows& rows, const std::string& folder) {
    auto* in = nodus_headless_create();
    for (const auto& s : n.stations) {
        const int m = lay_table(in, s.name);
        const int row = nodus_headless_bind_plugin_tool(in, m, rows.station.c_str());
        State state;
        state.settings = s.settings;
        state.settings.loops_us = rounds_a_microsecond();
        MemoryOutputArchive bytes;
        must(row == 0 && state.write(bytes) && nodus_headless_set_row_state(in, m, row, bytes.bytes.data(), bytes.bytes.size()) &&
             nodus_headless_set_module_empty_input(in, m, 1), "no station " + s.name);
    }
    for (const auto& c : n.cables) {
        lay(in, c.a, contact(0, kIns + c.out), c.b, contact(0, c.in), {8, c.slots, c.keep, 0, 0, 0, 0});
        must(nodus_headless_set_port_empty(in, c.b, contact(0, c.in), nodus::kPortEmptySkip), "no empty port");
    }
    return held(in, rows.canvas, folder);
}
// Any canvas (it is taken, and gone after) held by the table "line" of a top canvas, as `build` says.
inline NodusHeadlessGraph* held(NodusHeadlessGraph* in, const std::string& canvas_row, const std::string& folder) {
    const std::string path = folder + "/inside.canvas";
    must(nodus_headless_save_file(in, path.c_str()), "the network is not saved");
    nodus_headless_destroy(in);
    const auto canvas = file_bytes(path);
    const std::uint32_t head[2] = {0x3152434E, 1};          // a canvas row's state (canvas_row.cpp)
    const std::uint64_t size = canvas.size();
    std::vector<std::uint8_t> held(sizeof(head) + sizeof(size));
    std::memcpy(held.data(), head, sizeof(head));
    std::memcpy(held.data() + sizeof(head), &size, sizeof(size));
    held.insert(held.end(), canvas.begin(), canvas.end());

    auto* top = nodus_headless_create();
    const int line = lay_table(top, "line"), row = nodus_headless_bind_plugin_tool(top, line, canvas_row.c_str());
    must(row == 0 && nodus_headless_set_row_state(top, line, row, held.data(), held.size()), "the network is not held");
    const NodusHeadlessFifoConfig tensors{8, 4, 0, nodus_headless_abstract_tensor_type_id(), 2, 0, 0};
    const int hooks = nodus_headless_declare_canvas_port(top, "hooks", GP_CANVAS_PORT_HOOK, 0), requests = nodus_headless_declare_canvas_port(top, "requests", GP_CANVAS_PORT_IN, 0),
              answers = nodus_headless_declare_canvas_port(top, "answers", GP_CANVAS_PORT_OUT, 0), root = nodus_headless_canvas_root_module(top);
    for (const char* name : {"asker", "hearer"}) {
        const int m = lay_table(top, name);
        const GP_CanvasModuleRowDesc pass[2] = {{0, 0, 1, 0, nullptr}, {2, 0, 1, 0, nullptr}};
        must(nodus_headless_set_module_rows(top, m, pass, 2) && nodus_headless_set_module_empty_input(top, m, 1), "no pass table");
        const bool asks = name[0] == 'a';
        lay(top, root, asks ? requests : hooks, m, 0, tensors);
        lay(top, m, 1, root, asks ? hooks : answers, tensors);
        must(nodus_headless_set_port_empty(top, m, 0, nodus::kPortEmptySkip), "no empty port");
    }
    return top;
}
inline NodusHeadlessGraph* inside(NodusHeadlessGraph* top) { return nodus_headless_row_canvas(top, 0, 0); }
inline State station(NodusHeadlessGraph* net, int m) {
    std::size_t size = 0;
    nodus_headless_get_row_state(net, m, 0, nullptr, 0, &size);
    std::vector<std::uint8_t> bytes(size);
    State s;
    must(size && nodus_headless_get_row_state(net, m, 0, bytes.data(), bytes.size(), &size), "no station state");
    MemoryInputArchive in(bytes);
    must(s.read(in), "a station's state does not read back");
    return s;
}
inline std::vector<Counts> truth(NodusHeadlessGraph* net, const Network& n) {
    std::vector<Counts> out;
    for (std::size_t m = 0; m < n.stations.size(); ++m) out.push_back(station(net, int(m)).counts);
    return out;
}
}  // namespace mock
