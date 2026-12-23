#pragma once
// What the head's graph view (graph_view.cpp) draws: two samples of the running graph's own snapshot made into rates, and
// the binary tree of canvases and tables on a band around a sphere with every path's curve along its branches. The page
// (include/nodus_graph_edges_page.h) places the same graph by the same rules, so both show one shape.
#include "canvas_abi.h"
#include "canvas_timing_snapshot.h"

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
    std::string name, rows;          // rows: the plugins on it, for reading
    std::vector<int> kids;           // the canvases its rows hold
    std::uint64_t runs{};
    double seconds{};                // its own work, the measuring taken out
};
struct Path {
    int a{}, b{};                    // tables
    int from{}, to{};                // contacts
    int canvas{-1}, index{};         // the house's own numbering; canvas -1 a wire between canvases
    bool plugged{true};
    nodus::canvas_hook::PathReading r;
};
// The counts so far, or, after `between`, of one interval.
struct Reading {
    std::string label;
    double run{};                    // seconds
    std::vector<int> canvases;       // each canvas's first table
    std::vector<Table> tables;
    std::vector<Path> paths;
    double looking{}, observe{}, ticks{};
    double pps(const Path& p) const { return run > 0. ? double(p.r.writes) / run : 0.; }
    double bps(const Path& p) const { return run > 0. ? double(p.r.bytes) / run : 0.; }
    // All the time a table used in a game tick of the house, however many passes it made, in milliseconds.
    double per_tick(const Table& t) const { return ticks > 0. ? 1e3 * t.seconds / ticks : 0.; }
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
        if (tables.size() != o.tables.size() || paths.size() != o.paths.size()) return false;
        for (std::size_t i = 0; i < tables.size(); ++i) if (tables[i].name != o.tables[i].name) return false;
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
    const auto measuring = measuring_ns(s);
    std::size_t row = 0;
    for (const auto& t : s.tables) {
        if (std::size_t(t.head.canvas) == out.canvases.size()) out.canvases.push_back(int(out.tables.size()));
        Table made;
        made.canvas = t.head.canvas; made.module = t.head.module; made.mode = t.head.mode; made.runs = t.head.runs;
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
    double all = double(s.wires_meter_ns) + (s.canvas_meter_ns.empty() ? 0. : double(s.canvas_meter_ns[0]));
    for (std::size_t t = 0; t < s.tables.size() && s.tables[t].head.canvas == 0; ++t) {
        all += measuring[t] + double(s.tables[t].head.runs) * s.clock_ns;
        out.ticks = std::max(out.ticks, double(s.tables[t].head.runs));
    }
    out.looking = all * 1e-9;
    return out;
}

// One interval: the later sample less the earlier of the same graph. A meter that began again in between is taken whole.
inline Reading between(const Reading& a, Reading b) {
    const auto less = [](auto& v, const auto& w) { v = v > w ? v - w : 0; };
    less(b.run, a.run); less(b.looking, a.looking); less(b.ticks, a.ticks);
    for (std::size_t i = 0; i < b.tables.size(); ++i) { less(b.tables[i].runs, a.tables[i].runs); less(b.tables[i].seconds, a.tables[i].seconds); }
    for (std::size_t i = 0; i < b.paths.size(); ++i) {
        auto& r = b.paths[i].r;
        const auto& q = a.paths[i].r;
        if (r.feeds < q.feeds) continue;
        less(r.feeds, q.feeds); less(r.writes, q.writes); less(r.reads, q.reads); less(r.bytes, q.bytes); less(r.refused, q.refused);
        less(r.dropped, q.dropped); less(r.occupancy_sum, q.occupancy_sum); less(r.full_ticks, q.full_ticks);
        less(r.turns, q.turns); less(r.several, q.several); less(r.left, q.left); less(r.found, q.found); less(r.taken, q.taken);
    }
    return b;
}

// A node of the tree: one table, or a branch of one or two.
struct Node { int table{-1}, kids[2]{-1, -1}, holder{-1}, up{-1}, depth{}, size{1}; bool canvas{}; V p{}; };
inline constexpr float band = .6f;
inline constexpr int steps = 40;

struct Shape {
    std::vector<Node> nodes;
    std::vector<int> leaf;                          // each table's node
    int root{-1};
    std::vector<std::array<V, steps + 1>> curves;   // one a path

    explicit Shape(const Reading& g) : graph(g), leaf(g.tables.size(), -1), links(g.tables.size()) {
        if (g.canvases.empty() || g.tables.empty()) return;
        for (const auto& p : g.paths) if (p.a != p.b) { ++links[std::size_t(p.a)][p.b]; ++links[std::size_t(p.b)][p.a]; }
        root = canvas(0);
        if (root < 0) return;
        int deep = 1;
        walk(root, 0, -1, deep);
        put(root, deep, -1.5707963f, 4.7123890f, -band, band);
        std::map<std::pair<int, int>, int> lanes;
        for (const auto& p : g.paths) {
            const int j = ++lanes[std::minmax(p.a, p.b)];
            curves.push_back(curve(leaf[std::size_t(p.a)], leaf[std::size_t(p.b)], float(((j - 1) % 2 ? -1 : 1) * std::min(6, j / 2))));
        }
    }
private:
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
    // The leaves fill a band around the sphere's rim, each branch a patch of it, halved along its longer side.
    void put(int n, int deep, float l0, float l1, float b0, float b1) {
        auto& x = nodes[std::size_t(n)];
        const float l = (l0 + l1) / 2, b = (b0 + b1) / 2, f = x.table >= 0 ? 1.f : .9f * std::pow(float(x.depth) / float(deep), .8f);
        x.p = {f * std::cos(b) * std::cos(l), f * std::cos(b) * std::sin(l), f * std::sin(b)};
        if (x.table >= 0) return;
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
