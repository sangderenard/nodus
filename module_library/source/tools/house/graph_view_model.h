#pragma once
#include "nodus_graph_geometry.h"
// What the head's graph view (graph_view.cpp) draws: two samples of the running graph's own snapshot made into rates, and
// the binary tree of canvases and tables on a band around a sphere with every path's curve along its branches. The page
// (include/nodus_graph_edges_page.h) places the same graph by the same rules, so both show one shape.
#include "canvas_abi.h"
#include "canvas_timing_snapshot.h"
#include "graph_cluster.h"
#include "graph_peer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace studio::graph_view {
using V = std::array<float, 3>;
inline V operator+(V a, V b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
inline V operator-(V a, V b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
inline V operator*(V a, float s) { return {a[0] * s, a[1] * s, a[2] * s}; }
inline V cross(V a, V b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
inline float length(V a) { const float l = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); return l > 0.f ? l : 1.f; }

struct Table {
    int canvas{}, module{}, mode{-1};
    bool python{}, python_callout{}, gpu_work{};
    std::string name, rows;          // rows: the plugins on it, for reading
    std::vector<int> kids;           // the canvases its rows hold
    std::uint64_t runs{};
    double seconds{};                // its own work, the measuring taken out
    int inst{};                      // which of the reading's instances it runs in; 0 the one looked at
    bool paused{};
    bool supercanvas_member{};
    bool suppression_allowed{};
    bool supply{};
};
struct Path {
    int a{}, b{};                    // tables
    int from{}, to{};                // contacts
    int canvas{-1}, index{};         // the house's own numbering; canvas -1 a wire between canvases
    bool plugged{true};
    nodus::canvas_hook::PathReading r;
    int inst{};                      // a linked instance's path (canvas -2 for its wires), or one of the link to it
    bool link{};
    bool pace_optional{};
    bool supply{};
};
// A linked instance (graph_peer.h): its tables count over its own seconds and ticks.
struct Instance { std::string name; double run{}, ticks{}; int canvas{}; std::string link; };   // `link`: the link it is seen over, as this instance names it
// The counts so far, or, after `between`, of one interval.
struct Reading {
    std::string label;
    double run{};                    // seconds
    std::vector<int> canvases;       // each canvas's first table
    std::vector<Table> tables;
    std::vector<Path> paths;
    double looking{}, observe{}, ticks{}, scheduled_tick_ms{};
    std::uint64_t loan{};            // which of the edge meter's loans counted this, where it was asked for
    std::vector<Instance> joined;    // instance 1 and on
    std::vector<nodus::canvas_hook::TimingLink> connections; // table indices in the joined reading
    // Tables that would do well as one, or that a unit stands for already (graph_cluster.h), by this reading's numbers.
    struct Unit {
        std::vector<int> tables;     // in the order they were taken in
        double inside{}, across{}, moving{};
        int cables{}, unit{-1}, inst{};
        std::string to;              // the link they were handed over by
        // A unit the reading lists itself (TimingUnit): the canvas rows stopped with its tables, and its own cables: the
        // contact, the table inside whose cable that was, out or in. Many tables, or across canvases, are drawn as a shell.
        struct Port { int contact{}, table{}; bool out{}; };
        std::vector<int> holders;
        std::vector<Port> ports;
        bool shell{};
        // Tables being compiled into one row, as far as that has really got (TimingFusing): they still run.
        int forming{}, seconds{};
        std::string now;
        std::string key() const {
            if (forming) return "forming:" + std::to_string(inst);
            if (shell) return "unit:" + std::to_string(unit);
            auto sorted = tables;
            std::sort(sorted.begin(), sorted.end());
            std::string k;
            for (int t : sorted) k += std::to_string(t) + "|";
            return k;
        }
    };
    std::vector<Unit> groups;
    // A kit this instance has planted for another (kit_records.h), as far as it has really got; its tables, and each
    // port's table, as this reading numbers them.
    struct Kit {
        struct End { int table{}; bool out{}, up{}; double moved{}; int root{}; };   // a root: one link, an input, an output or both
        std::vector<int> tables;
        std::vector<End> ends;
        int stage{}, inst{};
        int parts{}, packed{}, built{};   // a kit carried whole: its row libraries, those packed here, those built there
        bool handed{}, lifted{};
        bool local{};                // its place is this instance: `table` is its own, beside the group
        int table{-1};
        std::string name, peer, said;
    };
    std::vector<Kit> kits;
    // A copy of this whole instance as a process of its own (kit_records.h CopyStage), as far as it has really got.
    struct Copy { int stage{}, rows{}, done{}, built{}, pid{}; bool child{}; std::string name, said; };
    std::vector<Copy> copies;
    // Bands identify local fusion and handed-over kits separately.
    std::vector<char> fusion_bands() const {
        std::vector<char> on(tables.size(), 0);
        for (const auto& k : kits) if (k.handed) for (int t : k.tables) on[std::size_t(t)] = 5;   // another instance runs them
        for (const auto& g : groups) if (g.unit >= 0) { on[std::size_t(g.unit)] = 1; if (!g.shell) for (int t : g.tables) on[std::size_t(t)] = 1; }
        return on;
    }
    // The tables asleep inside a shell.
    // An instance as a whole, for the clear ball in the middle of its sphere (the page's coresOf): ms a tick, ticks a second,
    // the share of its moving paths full or refusing, bytes a second, and its tables awake and in all.
    // And the work stacked on its tick (the page's stackOf): the time its top canvas's tables hold the tick for, those on their
    // own clock left out, and the tables below that take it, the most first.
    static constexpr double tick_ms = 1e3 / 60;
    struct Whole { double ms{}, pace{}, full{}, bytes{}; int awake{}, tables{}; double on_tick{}, off_tick{}; std::vector<std::pair<double, int>> stack; };
    std::vector<Whole> whole() const {
        std::vector<Whole> out(joined.size() + 1);
        const auto sleeps = asleep();
        for (std::size_t t = 0; t < tables.size(); ++t) if (tables[t].kids.empty()) {
            auto& o = out[std::size_t(tables[t].inst)];
            o.ms += per_tick(tables[t]); ++o.tables; o.awake += !sleeps[t];
        }
        std::vector<std::array<double, 2>> moving(out.size());
        for (const auto& p : paths) if (!p.link && pps(p) > 0) {
            const auto i = std::size_t(tables[std::size_t(p.a)].inst);
            out[i].bytes += bps(p); ++moving[i][0]; moving[i][1] += alert(p);
        }
        for (std::size_t i = 0; i < out.size(); ++i) {
            const double run = run_of(int(i));
            out[i].pace = run > 0 ? ticks_of(int(i)) / run : 0;
            out[i].full = moving[i][0] > 0 ? moving[i][1] / moving[i][0] : 0;
        }
        std::vector<std::vector<int>> on(1);
        std::vector<char> held;
        const auto room = [](auto& v, int at) { if (at >= int(v.size())) v.resize(std::size_t(at) + 1); };
        for (const auto& t : tables) for (int k : t.kids) { room(held, k); held[std::size_t(k)] = 1; }
        for (std::size_t t = 0; t < tables.size(); ++t) {
            const auto& at = tables[t];
            if (at.mode == 3) out[std::size_t(at.inst)].off_tick += per_tick(at);
            if (at.canvas < 0 || at.mode == 3 || per_tick(at) <= 0) continue;
            room(on, at.canvas);
            on[std::size_t(at.canvas)].push_back(int(t));
        }
        const auto down = [&](auto& self, int t, double ms) -> void {
            double sum = 0;
            for (int k : tables[std::size_t(t)].kids) if (k < int(on.size())) for (int in : on[std::size_t(k)]) sum += per_tick(tables[std::size_t(in)]);
            const double scale = sum > ms ? ms / sum : 1;
            out[std::size_t(tables[std::size_t(t)].inst)].stack.emplace_back(ms - sum * scale, t);
            for (int k : tables[std::size_t(t)].kids) if (k < int(on.size())) for (int in : on[std::size_t(k)]) self(self, in, per_tick(tables[std::size_t(in)]) * scale);
        };
        for (std::size_t c = 0; c < on.size(); ++c) if (c >= held.size() || !held[c]) for (int t : on[c]) {
            out[std::size_t(tables[std::size_t(t)].inst)].on_tick += per_tick(tables[std::size_t(t)]);
            down(down, t, per_tick(tables[std::size_t(t)]));
        }
        for (auto& o : out) std::sort(o.stack.rbegin(), o.stack.rend());
        return out;
    }
    std::vector<char> asleep() const {
        std::vector<char> on(tables.size(), 0);
        for (const auto& g : groups) if (g.shell) for (const auto* list : {&g.tables, &g.holders}) for (int t : *list) on[std::size_t(t)] = 1;
        return on;
    }
    double run_of(int inst) const { return inst ? joined[std::size_t(inst - 1)].run : run; }
    double ticks_of(int inst) const { return inst ? joined[std::size_t(inst - 1)].ticks : ticks; }
    double runs_a_tick(const Table& t) const { const double n = ticks_of(t.inst); return n > 0. ? double(t.runs) / n : 0.; }
    double pps(const Path& p) const { const double s = run_of(p.inst); return s > 0. ? double(p.r.writes) / s : 0.; }
    double bps(const Path& p) const { const double s = run_of(p.inst); return s > 0. ? double(p.r.bytes) / s : 0.; }
    // All the time a table used in a game tick of the house, however many passes it made, in milliseconds.
    double per_tick(const Table& t) const { const double n = ticks_of(t.inst); return n > 0. ? 1e3 * t.seconds / n : 0.; }
    static double full(const Path& p) { return p.r.feeds ? double(p.r.full_ticks) / double(p.r.feeds) : 0.; }
    // Full is a queue that would refuse the next packet; one kept at its latest few never does.
    static bool alert(const Path& p) { return p.r.refused > 0 || (full(p) > .5 && p.r.writes > 0 && !p.r.keep); }
    // How a table takes a queue, by its own runs and not by the house's tick: one that finds several packets waiting and
    // takes them all is greedy; one that leaves some, run after run, works through them serially.
    static double found(const Path& p) { return p.r.turns ? double(p.r.found) / double(p.r.turns) : 0.; }
    static double taken(const Path& p) { return p.r.turns ? double(p.r.taken) / double(p.r.turns) : 0.; }
    static double passed(const Path& p) { return p.r.found > p.r.taken ? double(p.r.found - p.r.taken) : 0.; }   // found and left
    static bool serial(const Path& p) { return p.r.several >= 8 && 2 * p.r.left >= p.r.several; }
    static const char* habit(const Path& p) {
        return !p.r.turns ? "no run took from it" : p.r.several < 8 ? "rarely more than one waiting" :
               20 * p.r.left <= p.r.several ? "greedy" : p.r.most == 1 ? "one at a time" :
               serial(p) ? "takes some, leaves some" : "mostly greedy";
    }
    bool same_graph(const Reading& o) const {
        if (tables.size() != o.tables.size() || paths.size() != o.paths.size() || joined.size() != o.joined.size()) return false;
        for (std::size_t i = 0; i < joined.size(); ++i) if (joined[i].name != o.joined[i].name) return false;
        for (std::size_t i = 0; i < tables.size(); ++i)
            if (tables[i].name != o.tables[i].name || tables[i].kids != o.tables[i].kids ||
                tables[i].supercanvas_member != o.tables[i].supercanvas_member) return false;
        for (std::size_t i = 0; i < paths.size(); ++i)
            if (paths[i].a != o.paths[i].a || paths[i].b != o.paths[i].b || paths[i].from != o.paths[i].from ||
                paths[i].to != o.paths[i].to) return false;
        return true;
    }
};

inline Reading read(const nodus::canvas_hook::TimingSnapshot& s) {
    using namespace nodus::canvas_hook;
    Reading out;
    out.run = double(s.header.monotonic_ns) * 1e-9;
    out.observe = double(s.observe_ns) * 1e-9;
    out.loan = s.loan;
    out.connections = s.links;
    const auto measuring = measuring_ns(s);
    std::size_t row = 0;
    for (const auto& t : s.tables) {
        if (std::size_t(t.head.canvas) == out.canvases.size()) out.canvases.push_back(int(out.tables.size()));
        Table made;
        made.canvas = t.head.canvas; made.module = t.head.module; made.mode = t.head.mode; made.runs = t.head.runs;
        made.paused = (t.head.flags & timing_table_paused) != 0;
        made.supercanvas_member = (t.head.flags & timing_table_supercanvas_member) != 0;
        made.python = (t.head.flags & timing_table_python) != 0;
        made.python_callout = (t.head.flags & timing_table_python_callout) != 0;
        made.gpu_work = (t.head.flags & timing_table_gpu_work) != 0;
        made.name = t.name.empty() ? "#" + std::to_string(t.head.module) : t.name;
        made.seconds = std::max(0., t.head.wall_seconds - measuring[out.tables.size()] * 1e-9);
        for (std::uint32_t k = 0; k < t.head.row_count; ++k) {
            const auto& r = s.rows[row++];
            const auto name = r.name.substr(0, r.name.find("_ver_"));
            made.rows += (made.rows.empty() ? "" : " | ") + (name.empty() ? std::string(r.head.kind == 0 ? "IN" : r.head.kind == 2 ? "OUT" : "row") : name);
        }
        out.tables.push_back(std::move(made));
    }
    // An empty canvas has no first table of its own.
    out.canvases.clear();
    int first = 0;
    for (const auto& c : s.canvases) { out.canvases.push_back(first); first += int(c.module_count); }
    for (std::size_t c = 1; c < s.canvases.size(); ++c)
        out.tables[std::size_t(out.canvases[std::size_t(s.canvases[c].parent_canvas)] + s.canvases[c].parent_module)].kids.push_back(int(c));
    const auto at = [&](int c, int m) { return out.canvases[std::size_t(c)] + m; };
    std::vector<int> index(s.canvases.size(), 0);
    for (std::size_t i = 0; i < s.edges.size(); ++i) {
        const auto& e = s.edges[i];
        Path p{at(e.canvas, e.from_module), at(e.canvas, e.to_module), e.from_contact, e.to_contact, e.canvas, index[std::size_t(e.canvas)]++, true, {}};
        if (i < s.edge_readings.size()) p.r = s.edge_readings[i];
        out.paths.push_back(p);
    }
    for (std::size_t i = 0; i < s.wires.size(); ++i) {
        const auto& w = s.wires[i];
        if (w.from_canvas < 0 || w.to_canvas < 0) continue;
        Path p{at(w.from_canvas, w.from_module), at(w.to_canvas, w.to_module), w.from_contact, w.to_contact, -1, int(i), w.plugged != 0, {}};
        if (i < s.wire_readings.size()) p.r = s.wire_readings[i];
        out.paths.push_back(p);
    }
    for (const auto& u : s.units) {
        Reading::Unit is;
        for (const auto& t : u.members) is.tables.push_back(at(t.canvas, t.module));
        for (const auto& t : u.holders) is.holders.push_back(at(t.canvas, t.module));
        for (const auto& p : u.ports) is.ports.push_back({p.contact, is.tables[std::size_t(p.member)], p.output != 0});
        is.shell = is.tables.size() > 24 || std::any_of(u.members.begin(), u.members.end(), [&](const auto& t) { return t.canvas != u.members[0].canvas; });
        is.unit = at(u.table.canvas, u.table.module); is.cables = int(u.ports.size());
        out.groups.push_back(std::move(is));
    }
    if (!s.fusing.members.empty()) {
        Reading::Unit u;
        for (const auto& t : s.fusing.members) u.tables.push_back(at(t.canvas, t.module));
        u.forming = int(s.fusing.stage); u.seconds = int(s.fusing.seconds); u.now = s.fusing.now;
        out.groups.push_back(std::move(u));
    }
    for (const auto& f : nodus::graph_cluster::found_in(s)) {
        Reading::Unit u;
        for (const std::int32_t m : f.tables) u.tables.push_back(at(f.canvas, m));
        u.inside = f.inside; u.across = f.across; u.moving = f.moving; u.cables = f.cables; u.unit = f.unit >= 0 ? at(f.canvas, f.unit) : -1; u.to = f.to;
        out.groups.push_back(std::move(u));
    }
    for (const auto& k : s.kits) {
        Reading::Kit kit;
        for (const std::int32_t m : k.tables) kit.tables.push_back(at(k.canvas, m));
        for (const auto& e : k.ends) kit.ends.push_back({at(k.canvas, e.table), e.output != 0, e.up != 0, double(e.moved), int(e.root)});
        kit.stage = int(k.stage); kit.handed = k.handed != 0; kit.lifted = k.lifted != 0; kit.local = k.local != 0; kit.table = k.table >= 0 ? at(k.canvas, k.table) : -1; kit.name = k.name; kit.peer = k.peer; kit.said = k.said;
        kit.parts = int(k.parts); kit.packed = int(k.packed); kit.built = int(k.built);
        out.kits.push_back(std::move(kit));
    }
    for (const auto& c : s.copies) out.copies.push_back({int(c.stage), int(c.libraries), int(c.done), int(c.built), int(c.pid), c.child != 0, c.name, c.said});
    double all = double(s.wires_meter_ns) + (s.canvas_meter_ns.empty() ? 0. : double(s.canvas_meter_ns[0]));
    for (std::size_t t = 0; t < s.tables.size() && s.tables[t].head.canvas == 0; ++t) {
        all += measuring[t] + double(s.tables[t].head.runs) * s.clock_ns;
        // A table on a clock of its own runs as often as that says; one on the tick runs once a tick at the most.
        if (s.tables[t].head.mode != 3) out.ticks = std::max(out.ticks, double(s.tables[t].head.runs));
    }
    if (s.header.flags & nodus::canvas_hook::timing_clock) out.ticks = double(s.ticks);     // the graph's own count
    out.looking = all * 1e-9;
    return out;
}

// Draw the four transport paths, including when the connection has no traffic.
inline void connect_link(Reading& to, int first, int own, int here, int tables, int theirs, int there,
                         const std::array<uint64_t, 9>& n, int inst, bool reported = false) {
    if (here < 0 || there < 0 || here >= own - first || there >= theirs - tables ||
        first + here == tables + there) return;
    const auto ends = [&](int first, int last, int sender, const char* kind) -> std::pair<int, int> {
        const auto rows = [&](int t) { std::vector<std::string> of; const auto& all = to.tables[std::size_t(t)].rows; for (std::size_t at = 0; at <= all.size();) { const auto end = std::min(all.find(" | ", at), all.size()); of.push_back(all.substr(at, end - at)); at = end + 3; } return of; };
        if (sender < 0 || first + sender >= last) return {-1, 0};
        std::string id;
        for (const auto& r : rows(first + sender)) if (r.ends_with(".bulk.send")) { id = r.substr(0, r.size() - 10); break; }
        if (!id.empty()) for (int t = first; t < last; ++t) { const auto of = rows(t); for (std::size_t r = 0; r < of.size(); ++r) if (of[r] == id + kind) return {t, int(r)}; }
        return {-1, 0};
    };
    bool connected = false;
    const auto lay = [&](bool out, const char* kind, std::uint64_t packets, std::uint64_t bytes, std::uint64_t refused, std::uint64_t dropped) {
        const std::string send = std::string(kind) + ".send", receive = std::string(kind) + ".receive";
        const auto a = out ? ends(first, own, here, send.c_str()) : ends(tables, theirs, there, send.c_str());
        const auto b = out ? ends(tables, theirs, there, receive.c_str()) : ends(first, own, here, receive.c_str());
        if (a.first < 0 || b.first < 0 || a == b) return;
        connected = true;
        if (std::any_of(to.paths.begin(), to.paths.end(), [&](const auto& p) {
            return p.link && p.a == a.first && p.b == b.first && p.from == a.second && p.to == b.second;
        })) return;
        Path p{a.first, b.first, a.second, b.second, -2, int(to.paths.size()), true, {}, inst, true};
        p.r.feeds = 1; p.r.slots = 1; p.r.metered = true; p.r.writes = p.r.reads = packets; p.r.bytes = bytes; p.r.refused = refused; p.r.dropped = dropped;
        to.paths.push_back(p);
    };
    lay(true, ".bulk", n[4], n[2], n[7], 0); lay(false, ".bulk", n[5], n[3], 0, n[8]);
    lay(true, ".control", n[0], 256 * n[0], n[6], 0); lay(false, ".control", n[1], 256 * n[1], 0, 0);
    // Known counterpart identities still connect when a snapshot omits transport rows.
    if (reported && !connected && here >= 0 && first + here < own && there >= 0 && tables + there < theirs) {
        const int a = first + here, b = tables + there;
        if (std::none_of(to.paths.begin(), to.paths.end(), [&](const auto& p) { return p.link && p.a == a && p.b == b; }))
            to.paths.push_back(Path{a, b, 0, 0, -2, int(to.paths.size()), true, {}, inst, true});
    }
}

// A linked instance's reading joins after this one's tables and canvases, whose numbers stay as they are. One that another
// passed on is joined to that other, which came before it.
inline void join(Reading& to, const nodus::graph_peer::Peer& peer) {
    const auto by = std::find_if(to.joined.begin(), to.joined.end(), [&](const auto& j) { return j.name == peer.link.via; });
    const bool have_hop = peer.link.via.empty() || by != to.joined.end();
    const std::size_t home = by == to.joined.end() ? 0 : std::size_t(by->canvas);
    auto from = read(peer.snapshot);
    const int tables = int(to.tables.size()), canvases = int(to.canvases.size()), inst = int(to.joined.size()) + 1;
    to.joined.push_back({peer.name, from.run, double(peer.snapshot.ticks), canvases});
    for (int c : from.canvases) to.canvases.push_back(c + tables);
    for (auto& t : from.tables) {
        t.name = peer.name + "/" + t.name; t.canvas += canvases; t.inst = inst;
        for (int& k : t.kids) k += canvases;
        to.tables.push_back(std::move(t));
    }
    for (auto& p : from.paths) {
        p.a += tables; p.b += tables; p.canvas = p.canvas < 0 ? -2 : p.canvas + canvases; p.inst = inst;
        to.paths.push_back(p);
    }
    for (auto& u : from.groups) {
        for (int& t : u.tables) t += tables;
        for (int& t : u.holders) t += tables;
        for (auto& p : u.ports) p.table += tables;
        if (u.unit >= 0) u.unit += tables;
        u.inst = inst;
        to.groups.push_back(std::move(u));
    }
    for (auto& k : from.kits) {
        for (int& t : k.tables) t += tables;
        for (auto& e : k.ends) e.table += tables;
        if (k.table >= 0) k.table += tables;
        k.inst = inst;
        to.kits.push_back(std::move(k));
    }
    const int first = to.canvases.empty() ? 0 : to.canvases[home], own = int(home) + 1 < canvases ? to.canvases[home + 1] : tables;
    // The link it is seen over, as this instance names it: what a kit planted for it says.
    if (have_hop && peer.link.here >= 0 && first + peer.link.here < own) {
        const auto& all = to.tables[std::size_t(first + peer.link.here)].rows;
        if (const auto end = all.find(".bulk.send"); end != std::string::npos) { const auto from_at = all.rfind(" | ", end); to.joined.back().link = all.substr(from_at == std::string::npos ? 0 : from_at + 3, end - (from_at == std::string::npos ? 0 : from_at + 3)); }
        if (!peer.link.via.empty()) to.joined.back().link = peer.link.via + "/" + to.joined.back().link;
    }
    const int theirs = from.canvases.size() > 1 ? from.canvases[1] + tables : int(to.tables.size());
    for (auto& link : from.connections) {
        link.table += tables;
        to.connections.push_back(link);
    }
    if (have_hop) connect_link(to, first, own, peer.link.here, tables, theirs, peer.snapshot.asked_by, peer.link.counts, inst);
}

// Connections belong to the transports, whether or not an observer looks across them.
inline void connect_reported_links(Reading& reading) {
    using Endpoints = std::array<const nodus::canvas_hook::TimingLink*, 2>;
    std::map<std::array<uint8_t, 16>, Endpoints> pairs;
    for (const auto& link : reading.connections) {
        if (!nodus::canvas_hook::valid_timing_link(link, uint32_t(reading.tables.size()))) continue;
        auto& end = pairs[link.connection][link.role - 1];
        if (!end) end = &link;
    }
    const auto first = [&](int table) { return reading.canvases[std::size_t(reading.tables[std::size_t(table)].canvas)]; };
    const auto limit = [&](int table) {
        const auto next = std::size_t(reading.tables[std::size_t(table)].canvas) + 1;
        return next < reading.canvases.size() ? reading.canvases[next] : int(reading.tables.size());
    };
    for (const auto& [_, pair] : pairs) {
        const auto* host = pair[0];
        const auto* dialer = pair[1];
        if (!host || !dialer || host->table == dialer->table) continue;
        const int a = first(host->table), b = first(dialer->table);
        connect_link(reading, a, limit(host->table), host->table - a, b, limit(dialer->table), dialer->table - b,
                     host->counts, reading.tables[std::size_t(host->table)].inst, true);
    }
}

// One interval: the later sample less the earlier of the same graph. A meter that began again in between is taken whole.
inline Reading between(const Reading& a, Reading b) {
    const auto less = [](auto& v, const auto& w) { v = v > w ? v - w : 0; };
    less(b.run, a.run); less(b.looking, a.looking); less(b.ticks, a.ticks);
    // A linked instance not heard from since, or begun again, is left counting from its own beginning.
    std::vector<char> on(b.joined.size() + 1, 1);
    for (std::size_t i = 0; i < b.joined.size(); ++i) {
        auto& now = b.joined[i];
        const auto& was = a.joined[i];
        if ((on[i + 1] = now.run > was.run && now.ticks >= was.ticks)) { now.run -= was.run; now.ticks -= was.ticks; }
    }
    for (std::size_t i = 0; i < b.tables.size(); ++i) if (on[std::size_t(b.tables[i].inst)]) { less(b.tables[i].runs, a.tables[i].runs); less(b.tables[i].seconds, a.tables[i].seconds); }
    for (std::size_t i = 0; i < b.paths.size(); ++i) {
        auto& r = b.paths[i].r;
        const auto& q = a.paths[i].r;
        if (r.feeds < q.feeds || !on[std::size_t(b.paths[i].inst)]) continue;
        if (!b.paths[i].link) less(r.feeds, q.feeds);
 less(r.writes, q.writes); less(r.reads, q.reads); less(r.bytes, q.bytes); less(r.refused, q.refused);
        less(r.dropped, q.dropped); less(r.occupancy_sum, q.occupancy_sum); less(r.full_ticks, q.full_ticks);
        less(r.turns, q.turns); less(r.several, q.several); less(r.left, q.left); less(r.found, q.found); less(r.taken, q.taken);
    }
    return b;
}

struct Ball { V c{}; float r{1}; V to{}; bool worker{}; float slice_band{}; };   // nonzero only for a supercanvas slice
// A node of the tree: one table, or a branch of one or two.
struct Node { int table{-1}, kids[2]{-1, -1}, holder{-1}, up{-1}, depth{}, size{1}; bool canvas{}; V p{}; int instance{-1}; bool apart{}; std::array<float, 4> box{}; int on{}; float core{}; bool through{}; };   // box: a leaf's patch of the band; on: its sphere
inline constexpr float band = .6f;
inline constexpr int steps = 40;
inline constexpr float sleep_in = .26f, shell_out = .1f;   // how far a sleeping table is drawn in, how far its shell stands off

struct Shape {
    std::vector<Node> nodes;
    std::vector<int> leaf;                          // each table's node
    int root{-1};
    std::vector<std::array<V, steps + 1>> curves;   // one a path
    std::vector<Ball> balls{Ball{}};                // one an instance, this one first

    const Ball& ball_of(const Node& x) const { return balls[std::min(std::size_t(x.on), balls.size() - 1)]; }
    // A sleeping table is drawn in toward the middle of its sphere.
    V inward(const Node& x, float k) const { return x.p + (ball_of(x).c - x.p) * (sleep_in * k); }
    V opening(int table) const { const auto& x = nodes[std::size_t(leaf[std::size_t(table)])]; const V c = ball_of(x).c; return c + (x.p - c) * (1 + shell_out); }

    explicit Shape(const Reading& g) : graph(g), leaf(g.tables.size(), -1), links(g.tables.size()) {
        if (g.canvases.empty() || g.tables.empty()) return;
        for (const auto& p : g.paths) if (p.a != p.b) { ++links[std::size_t(p.a)][p.b]; ++links[std::size_t(p.b)][p.a]; }
        root = canvas(0);
        std::vector<int> own;
        if (!g.joined.empty() && root >= 0) {   // each instance a tree of its own, under its name
            nodes[std::size_t(root)].instance = 0;
            std::vector<int> slices{root};
            for (std::size_t i = 0; i < g.joined.size(); ++i)
                if (const int n = canvas(g.joined[i].canvas); n >= 0) { nodes[std::size_t(n)].instance = int(i) + 1; slices.push_back(n); }
            own = slices;
            while (slices.size() > 1) {
                std::vector<int> next;
                for (std::size_t i = 0; i < slices.size(); i += 2)
                    if (i + 1 == slices.size()) next.push_back(slices[i]);
                    else { next.push_back(branch(slices[i], slices[i + 1])); nodes[std::size_t(next.back())].apart = true; }
                slices = std::move(next);
            }
            root = slices[0];
        }
        if (root < 0) return;
        int deep = 1;
        walk(root, 0, -1, deep);
        if (own.size() > 1) spread(own, deep);
        else put(root, deep, -1.5707963f, 4.7123890f, -band, band);
        place_stacks(own.empty() ? std::vector<int>{root} : own);
        place_nuclei();
        // A unit's cable runs from the opening in its shell, or from over the table in its bud whose cable it was; one from a sleeping table elsewhere from where that is drawn.
        const auto asleep = g.asleep();
        std::map<std::pair<int, int>, std::pair<int, bool>> open;
        for (const auto& u : g.groups) if (u.unit >= 0) for (const auto& p : u.ports) open[{u.unit, p.contact}] = {p.table, u.shell};
        const auto end = [&](int table, int contact, bool within) {
            const int at = leaf[std::size_t(table)];
            if (const auto o = open.find({table, contact}); o != open.end()) { const auto [inside, shell] = o->second; Node x = nodes[std::size_t(leaf[std::size_t(inside)])]; if (shell) x.p = opening(inside); return add(x); }
            if (!asleep[std::size_t(table)] || within) return at;
            Node x = nodes[std::size_t(at)];
            x.p = inward(x, 1);
            return add(x);
        };
        const std::size_t real = nodes.size();
        std::map<std::pair<int, int>, int> lanes;
        for (const auto& p : g.paths) {
            const int j = ++lanes[std::minmax(p.a, p.b)];
            const bool within = asleep[std::size_t(p.a)] && asleep[std::size_t(p.b)] && !p.inst;
            const int a = end(p.a, p.from, within), b = p.a == p.b ? a : end(p.b, p.to, within);
            curves.push_back(curve(a, b, float(((j - 1) % 2 ? -1 : 1) * std::min(6, j / 2))));
        }
        nodes.resize(real);
    }
private:
    void place_stacks(const std::vector<int>& own) {
        const auto collect = [&](auto&& self, int n, std::vector<int>& stack) -> void {
            const auto& x = nodes[std::size_t(n)];
            if (x.holder >= 0 && graph.tables[std::size_t(x.holder)].supercanvas_member) {
                stack.push_back(n);
                return;
            }
            for (int k : x.kids) if (k >= 0) self(self, k, stack);
        };
        const auto depth = [&](auto&& self, int n) -> int {
            const auto& x = nodes[std::size_t(n)];
            int result = x.depth;
            for (int k : x.kids) if (k >= 0) result = std::max(result, self(self, k));
            return result;
        };
        for (int instance : own) {
            std::vector<int> stack;
            collect(collect, instance, stack);
            if (stack.empty()) continue;
            std::sort(stack.begin(), stack.end(), [&](int a, int b) {
                return nodes[std::size_t(a)].holder < nodes[std::size_t(b)].holder;
            });
            const Ball center = ball_of(nodes[std::size_t(instance)]);
            const float radius = .72f * center.r;
            const float span = std::min(1.6f, .36f * float(stack.size() - 1)) * center.r;
            // Reserve half a pitch per face, including its raised shell. Keep
            // the same latitude grid for the leaves and for the shell mask.
            const float pitch = stack.size() > 1 ? span / float(stack.size() - 1) : 0.f;
            const float latitude = pitch > 0 ? std::asin(pitch / (2 * radius * (1 + shell_out))) : band;
            for (std::size_t i = 0; i < stack.size(); ++i) {
                const int n = stack[i];
                const float offset = stack.size() > 1 ? (float(i) / float(stack.size() - 1) - .5f) * span : 0.f;
                const V by = center.c + V{0.f, 0.f, offset};
                base = nodes[std::size_t(n)].depth;
                put(n, depth(depth, n), -1.5707963f, 4.7123890f, -latitude, latitude);
                sphere = int(balls.size());
                balls.push_back({by, radius});
                balls.back().slice_band = latitude;
                pull(n, radius, by);
            }
        }
    }
    void place_nuclei() {
        std::vector<std::vector<int>> roots(balls.size());
        for (std::size_t i = 0; i < graph.tables.size(); ++i) {
            const auto& table = graph.tables[i];
            if (leaf[i] < 0 || (table.name != "ROOT" && !table.name.ends_with("/ROOT"))) continue;
            auto& node = nodes[std::size_t(leaf[i])];
            roots[std::size_t(node.on)].push_back(leaf[i]);
            bool loop = false, runs_inside = false;
            for (const auto& path : graph.paths) {
                if (path.canvas != table.canvas) continue;
                const bool from = path.a == int(i), to = path.b == int(i);
                loop |= from && to;
                runs_inside |= from != to;
            }
            node.through = loop && !runs_inside;
        }
        for (std::size_t i = 0; i < roots.size(); ++i) {
            const int count = std::min(int(roots[i].size()), nodus_graph_nucleus_count());
            const auto& ball = balls[i];
            const float extent = ball.slice_band ? std::min(1.f, std::sin(ball.slice_band) / .06f) : 1.f;
            const float size = nodus_graph_nucleus_radius(count, ball.r * extent);
            for (int j = 0; j < count; ++j) {
                auto& node = nodes[std::size_t(roots[i][std::size_t(j)])];
                const V cell{nodus_graph_nucleus_point(j, 0), nodus_graph_nucleus_point(j, 1),
                             nodus_graph_nucleus_point(j, 2)};
                node.core = size;
                node.p = ball.c + cell * (size * .96f);
            }
        }
    }
    struct Part { int node; std::vector<int> set; };
    const Reading& graph;
    std::vector<std::map<int, int>> links;
    int add(Node n) { nodes.push_back(n); return int(nodes.size()) - 1; }
    int branch(int a, int b) { Node n; n.kids[0] = a; n.kids[1] = b; return add(n); }
    void leaves(int n, std::vector<int>& out) const {
        const auto& x = nodes[std::size_t(n)];
        if (x.table >= 0) out.push_back(x.table);
        for (int k : x.kids) if (k >= 0) leaves(k, out);
    }
    // Paired round by round, the most connected first, so tables that talk sit on near branches. Only which cables
    // exist counts, never their traffic: the same house keeps its shape between runs and settings.
    int pair(const std::vector<int>& items) {
        std::vector<Part> parts;
        for (int n : items) { parts.push_back({n, {}}); leaves(n, parts.back().set); }
        while (parts.size() > 1) {
            std::unordered_map<int, int> owner;
            for (std::size_t i = 0; i < parts.size(); ++i) for (int t : parts[i].set) owner[t] = int(i);
            std::map<std::pair<int, int>, int> weight;
            for (std::size_t i = 0; i < parts.size(); ++i)
                for (int t : parts[i].set)
                    for (const auto& [o, w] : links[std::size_t(t)])
                        if (const auto j = owner.find(o); j != owner.end() && j->second > int(i)) weight[{int(i), j->second}] += w;
            struct Order { double w; int i, j; };
            std::vector<Order> order;
            for (const auto& [at, w] : weight)
                order.push_back({w / std::sqrt(double(parts[std::size_t(at.first)].set.size() * parts[std::size_t(at.second)].set.size())), at.first, at.second});
            std::stable_sort(order.begin(), order.end(), [](const Order& x, const Order& y) { return x.w > y.w; });
            std::vector<int> mate(parts.size(), -1), loose;
            for (const auto& o : order)
                if (mate[std::size_t(o.i)] < 0 && mate[std::size_t(o.j)] < 0) { mate[std::size_t(o.i)] = o.j; mate[std::size_t(o.j)] = o.i; }
            for (std::size_t i = 0; i < mate.size(); ++i) if (mate[i] < 0) loose.push_back(int(i));
            for (std::size_t k = 0; k + 1 < loose.size(); k += 2) { mate[std::size_t(loose[k])] = loose[k + 1]; mate[std::size_t(loose[k + 1])] = loose[k]; }
            std::vector<Part> next;
            for (std::size_t i = 0; i < parts.size(); ++i) {
                const int j = mate[i];
                if (j < 0) next.push_back(std::move(parts[i]));
                else if (j > int(i)) {
                    Part made{branch(parts[i].node, parts[std::size_t(j)].node), parts[i].set};
                    made.set.insert(made.set.end(), parts[std::size_t(j)].set.begin(), parts[std::size_t(j)].set.end());
                    next.push_back(std::move(made));
                }
            }
            parts = std::move(next);
        }
        return parts.empty() ? -1 : parts[0].node;
    }
    int canvas(int c) {
        const int first = graph.canvases[std::size_t(c)];
        std::vector<int> items;
        for (int t = first; t < int(graph.tables.size()) && graph.tables[std::size_t(t)].canvas == c; ++t) {
            Node made; made.table = t;
            const int own = leaf[std::size_t(t)] = add(made);
            std::vector<int> held;
            for (int k : graph.tables[std::size_t(t)].kids) if (const int n = canvas(k); n >= 0) held.push_back(n);
            if (held.empty()) { items.push_back(own); continue; }
            const int inner = pair(held);
            nodes[std::size_t(inner)].holder = t;
            items.push_back(branch(own, inner));
        }
        const int made = pair(items);
        if (made >= 0 && nodes[std::size_t(made)].table < 0) nodes[std::size_t(made)].canvas = true;
        return made;
    }
    int walk(int n, int depth, int up, int& deep) {
        auto& x = nodes[std::size_t(n)];
        x.up = up; x.depth = depth; deep = std::max(deep, depth);
        int size = x.table >= 0 ? 1 : 0;
        for (int k : x.kids) if (k >= 0) size += walk(k, depth + 1, n, deep);
        return x.size = size;
    }
    void pull(int n, float r, const V& by) {
        auto& x = nodes[std::size_t(n)];
        x.p = x.p * r + by; x.on = sphere;
        for (int k : x.kids) if (k >= 0) pull(k, r, by);
    }
    // Each instance is a sphere of its own, sized by its tables: this one in the middle, its peers around it with space
    // between. The nodes that join them stay at this one's centre, so a link runs straight from centre to centre.
    void spread(const std::vector<int>& own, int deep) {
        int most = 1;
        for (int n : own) most = std::max(most, nodes[std::size_t(n)].size);
        const auto radius = [&](int n) { return std::max(.4f, std::sqrt(float(nodes[std::size_t(n)].size) / float(most))); };
        constexpr float gap = .6f;
        float wide = 0;
        for (std::size_t i = 1; i < own.size(); ++i) wide = std::max(wide, radius(own[i]));
        const float turn = 6.2831853f / float(own.size() - 1);
        const float away = std::max(radius(own[0]) + gap + wide, own.size() > 2 ? (wide + gap / 2) / std::sin(turn / 2) : 0.f);
        std::vector<std::array<float, 3>> at;
        float x0 = 9e9f, x1 = -9e9f, y0 = 9e9f, y1 = -9e9f;
        for (std::size_t i = 0; i < own.size(); ++i) {
            const float r = radius(own[i]), a = turn * float(i ? i - 1 : 0), d = i ? away : 0;
            at.push_back({d * std::cos(a), d * std::sin(a), r});
            x0 = std::min(x0, at[i][0] - r); x1 = std::max(x1, at[i][0] + r); y0 = std::min(y0, at[i][1] - r); y1 = std::max(y1, at[i][1] + r);
        }
        const float fit = 2 / std::max(x1 - x0, y1 - y0), mx = (x0 + x1) / 2, my = (y0 + y1) / 2;
        for (std::size_t i = 0; i < own.size(); ++i) {
            base = nodes[std::size_t(own[i])].depth;
            put(own[i], deep, -1.5707963f, 4.7123890f, -band, band);
            sphere = int(i);
            pull(own[i], at[i][2] * fit, {(at[i][0] - mx) * fit, (at[i][1] - my) * fit, 0});
            if (!i) balls.clear();
            balls.push_back({{(at[i][0] - mx) * fit, (at[i][1] - my) * fit, 0}, at[i][2] * fit});
        }
        for (auto& x : nodes) if (x.apart) x.p = {(at[0][0] - mx) * fit, (at[0][1] - my) * fit, 0};
    }
    int base{}, sphere{};   // the depth an instance's own tree begins at; the sphere being laid out
    // The leaves fill a band around the sphere's rim, each branch a patch of it, halved along its longer side.
    void put(int n, int deep, float l0, float l1, float b0, float b1) {
        auto& x = nodes[std::size_t(n)];
        const float l = (l0 + l1) / 2, b = (b0 + b1) / 2, f = x.table >= 0 ? 1.f : .9f * std::pow(float(x.depth - base) / float(std::max(1, deep - base)), .8f);
        x.p = {f * std::cos(b) * std::cos(l), f * std::cos(b) * std::sin(l), f * std::sin(b)};
        if (x.table >= 0) { x.box = {l0, l1, b0, b1}; return; }
        if (x.kids[1] < 0) { put(x.kids[0], deep, l0, l1, b0, b1); return; }
        const float q = float(nodes[std::size_t(x.kids[0])].size) / float(x.size);
        if (l1 - l0 >= b1 - b0) { const float m = l0 + (l1 - l0) * q; put(x.kids[0], deep, l0, m, b0, b1); put(x.kids[1], deep, m, l1, b0, b1); }
        else { const float m = b0 + (b1 - b0) * q; put(x.kids[0], deep, l0, l1, b0, m); put(x.kids[1], deep, l0, l1, m, b1); }
    }
    // Up its branch to where the two meet, down the other, pulled toward the straight line a little.
    std::array<V, steps + 1> curve(int a, int b, float lane) const {
        std::array<V, steps + 1> pts{};
        const auto& n = nodes;
        const V pa = n[std::size_t(a)].p, pb = n[std::size_t(b)].p;
        if (a == b) {
            const V c = cross({0, 0, 1}, pa);
            const float l = length(c), r = .022f + std::fabs(lane) * .01f;
            for (int i = 0; i <= steps; ++i) {
                const float q = float(i) / steps * 6.2831853f;
                pts[std::size_t(i)] = pa * (1 + r * (1 - std::cos(q))) + c * (r * std::sin(q) / l);
            }
            return pts;
        }
        std::vector<int> up, down;
        int x = a, y = b;
        while (n[std::size_t(x)].depth > n[std::size_t(y)].depth) { up.push_back(x); x = n[std::size_t(x)].up; }
        while (n[std::size_t(y)].depth > n[std::size_t(x)].depth) { down.push_back(y); y = n[std::size_t(y)].up; }
        while (x != y) { up.push_back(x); down.push_back(y); x = n[std::size_t(x)].up; y = n[std::size_t(y)].up; }
        if (up.size() + down.size() <= 3) up.push_back(x);
        up.insert(up.end(), down.rbegin(), down.rend());
        std::erase_if(up, [&](int i) { return n[std::size_t(i)].apart; });   // sphere to sphere: straight, not by the nodes that join them
        const int m = int(up.size());
        std::vector<V> g;
        for (int i = 0; i < m; ++i) {
            const float f = m > 1 ? float(i) / float(m - 1) : 0.f;
            g.push_back(n[std::size_t(up[std::size_t(i)])].p * .9f + (pa + (pb - pa) * f) * .1f);
        }
        for (int s = 0; s <= steps; ++s) {
            const float u = float(s) / steps * float(m + 1) - 1;
            const int i = std::min(int(std::floor(u)), m - 1);
            const float t = u - float(i), w[4]{(1 - t) * (1 - t) * (1 - t) / 6, (3 * t * t * t - 6 * t * t + 4) / 6, (-3 * t * t * t + 3 * t * t + 3 * t + 1) / 6, t * t * t / 6};
            V q{};
            for (int j = 0; j < 4; ++j) q = q + g[std::size_t(std::clamp(i - 1 + j, 0, m - 1))] * w[j];
            pts[std::size_t(s)] = q;
        }
        pts[0] = pa; pts[steps] = pb;
        if (lane != 0.f) {
            const auto line = pts;
            for (int s = 1; s < steps; ++s) {
                const V c = cross(line[std::size_t(s + 1)] - line[std::size_t(s - 1)], line[std::size_t(s)]);
                if (const float l = length(c); l > 1e-7f) pts[std::size_t(s)] = line[std::size_t(s)] + c * (lane * .011f * std::sin(3.1415927f * float(s) / steps) / l);
            }
        }
        return pts;
    }
};
}  // namespace studio::graph_view
