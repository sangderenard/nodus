#pragma once
// Groups of tables that would do well as one unit: much passes among them, little across their surface, and few cables
// have to cross it. A group is grown from one table, a neighbour at a time, always the one most bound to what is there;
// where the surface was quietest on the way is where it is cut. Nothing here knows what the tables do.
#include "canvas_timing_snapshot.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace nodus::graph_cluster {

struct Link { int32_t from, to; double packets; bool inside; };           // packets a second; may it become a queue inside?
struct Group {
    std::vector<int32_t> tables;      // in the order they were taken in, the seed first
    double inside = 0, across = 0;    // packets a tick among them, and over their surface, a cable at rest counting a little
    double moving = 0;                // packets a tick that really passed among them
    int32_t cables = 0;               // that cross the surface
    double quiet() const { return inside + across > 0 ? inside / (inside + across) : 0; }
};
struct Limits { int32_t tables = 32, cables = 48; double quiet = .5; int32_t groups = 24; double moving = 0; };

inline std::vector<Group> groups_of(const std::vector<bool>& able, const std::vector<Link>& links, const Limits& limits = {}) {
    constexpr double kIdle = .05;     // a cable at rest is still surface
    const size_t n = able.size();
    std::vector<std::vector<int32_t>> at(n);
    for (size_t l = 0; l < links.size(); ++l) {
        if (links[l].from == links[l].to) continue;
        for (const int32_t t : {links[l].from, links[l].to}) if (t >= 0 && size_t(t) < n) at[size_t(t)].push_back(int32_t(l));
    }
    const auto weight = [&](int32_t l) { return links[size_t(l)].packets + kIdle; };
    std::vector<bool> taken(n, false);
    const auto grow = [&](int32_t seed) {
        std::vector<bool> in(n, false);
        Group now, best;
        double score = 0;
        for (int32_t next = seed; next >= 0;) {
            in[size_t(next)] = true;
            now.tables.push_back(next);
            for (const int32_t l : at[size_t(next)]) {
                const int32_t other = links[size_t(l)].from == next ? links[size_t(l)].to : links[size_t(l)].from;
                if (other >= 0 && in[size_t(other)]) { now.inside += weight(l); now.across -= weight(l); --now.cables; now.moving += links[size_t(l)].packets; }
                else { now.across += weight(l); ++now.cables; }
            }
            const double size = double(now.tables.size());
            if (size >= 2 && now.cables <= limits.cables && now.quiet() >= limits.quiet && now.moving >= limits.moving && now.quiet() * (1 - 1 / size) > score) { score = now.quiet() * (1 - 1 / size); best = now; }
            if (int32_t(size) >= limits.tables) break;
            // The neighbour with the largest share of its own traffic already inside.
            next = -1;
            double most = 0;
            for (const int32_t t : now.tables) for (const int32_t l : at[size_t(t)]) {
                const auto& k = links[size_t(l)];
                const int32_t c = k.from == t ? k.to : k.from;
                if (c < 0 || size_t(c) >= n || in[size_t(c)] || taken[size_t(c)] || !able[size_t(c)]) continue;
                double bound = 0, all = 0;
                bool may = true;
                for (const int32_t x : at[size_t(c)]) {
                    const auto& y = links[size_t(x)];
                    const int32_t o = y.from == c ? y.to : y.from;
                    all += weight(x);
                    if (o >= 0 && in[size_t(o)]) { bound += weight(x); may = may && y.inside; }
                }
                if (may && bound / all > most) { most = bound / all; next = c; }
            }
        }
        return best;
    };
    // Each table's own best group once; one that lost a table to a better group is grown again when its turn comes.
    std::vector<Group> from(n), out;
    for (size_t t = 0; t < n; ++t) if (able[t] && !at[t].empty()) from[t] = grow(int32_t(t));
    const auto worth = [](const Group& g) { return g.inside * g.quiet(); };
    while (int32_t(out.size()) < limits.groups) {
        size_t best = n;
        for (size_t t = 0; t < n; ++t) if (!from[t].tables.empty() && !taken[t] && (best == n || worth(from[t]) > worth(from[best]))) best = t;
        if (best == n) break;
        auto& g = from[best];
        if (std::any_of(g.tables.begin(), g.tables.end(), [&](int32_t t) { return taken[size_t(t)]; })) { g = grow(int32_t(best)); continue; }
        for (const int32_t t : g.tables) taken[size_t(t)] = true;
        out.push_back(g);
    }
    return out;
}

// What a snapshot with readings has of them: the units there are already, then the groups that would do well as one, the
// best first: those something passes among before those that only could be one. Tables are module numbers of `canvas`.
struct Found : Group {
    int32_t canvas = 0;
    int32_t unit = -1;                // the table that stands for them: several compiled into one row, or handed over
    std::string to;                   // the link they were handed over by; empty: they run here
};
// The modules an acting table stands for, by its name: "fused 3,4,9" or "shift 7 to <link>".
inline std::vector<int32_t> stands_for(const std::string& name, const std::string& row, std::string& to) {
    std::vector<int32_t> out;
    int32_t m = -1;
    if (row.rfind("nodus.fused.", 0) == 0 && name.rfind("fused ", 0) == 0) {
        for (size_t at = 6; at < name.size();) {
            int used = 0;
            if (std::sscanf(name.c_str() + at, "%d%n", &m, &used) != 1 || m < 0) return {};
            out.push_back(m);
            at += size_t(used);
            if (at < name.size() && name[at++] != ',') return {};
        }
    } else if (row.rfind("nodus.work.shift", 0) == 0) {
        char link[64] = {};
        if (std::sscanf(name.c_str(), "shift %d to %63s", &m, link) == 2 && m >= 0) { out.push_back(m); to = link; }
    }
    return out;
}
inline std::vector<Found> found_in(const canvas_hook::TimingSnapshot& s, const Limits& limits = {14, 48, .5, 10, 0}) {
    using namespace canvas_hook;
    std::vector<Found> units, groups;
    const auto listed = [&](int32_t c, int32_t m) { return std::any_of(s.units.begin(), s.units.end(), [&](const auto& u) { return u.table.canvas == c && u.table.module == m; }); };
    if (s.edge_readings.size() != s.edges.size() || s.wire_readings.size() != s.wires.size()) return units;
    std::vector<int32_t> first{0};
    for (const auto& c : s.canvases) first.push_back(first.back() + int32_t(c.module_count));
    std::vector<bool> able(s.tables.size());
    std::vector<size_t> row{0};
    for (size_t t = 0; t < s.tables.size(); ++t) { able[t] = (s.tables[t].head.flags & timing_table_joinable) != 0; row.push_back(row.back() + s.tables[t].head.row_count); }
    // A table with a wire to another canvas, or with one contact on several cables, cannot be part of a unit.
    for (const auto& w : s.wires) {
        if (w.from_canvas >= 0) able[size_t(first[size_t(w.from_canvas)] + w.from_module)] = false;
        if (w.to_canvas >= 0) able[size_t(first[size_t(w.to_canvas)] + w.to_module)] = false;
    }
    std::map<std::tuple<int32_t, int32_t, bool>, int> uses;
    for (const auto& e : s.edges)
        for (const bool out : {true, false}) {
            const int32_t t = first[size_t(e.canvas)] + (out ? e.from_module : e.to_module);
            if (++uses[{t, out ? e.from_contact : e.to_contact, out}] > 1) able[size_t(t)] = false;
        }
    for (size_t c = 0; c < s.canvases.size(); ++c) {
        const int32_t at = first[c], n = int32_t(s.canvases[c].module_count);
        std::map<int32_t, std::vector<Link>> by_mode;          // only tables that run alike can run as one
        for (size_t i = 0; i < s.edges.size(); ++i) {
            const auto& e = s.edges[i];
            if (size_t(e.canvas) != c) continue;
            const auto& r = s.edge_readings[i];
            const int32_t a = s.tables[size_t(at + e.from_module)].head.mode, b = s.tables[size_t(at + e.to_module)].head.mode;
            const Link l{e.from_module, e.to_module, r.feeds ? double(r.writes) / double(r.feeds) : 0., a == b && !r.delay && !r.on_change};
            by_mode[a].push_back(l);
            if (b != a) by_mode[b].push_back(l);
        }
        for (const auto& [mode, links] : by_mode) {
            std::vector<bool> may(size_t(n), false);
            for (int32_t m = 0; m < n; ++m) may[size_t(m)] = able[size_t(at + m)] && s.tables[size_t(at + m)].head.mode == mode;
            for (auto& g : groups_of(may, links, limits)) { Found f; static_cast<Group&>(f) = std::move(g); f.canvas = int32_t(c); groups.push_back(std::move(f)); }
        }
        for (int32_t m = 0; m < n; ++m) {
            const auto& t = s.tables[size_t(at + m)];
            if ((t.head.flags & timing_table_paused) || listed(int32_t(c), m)) continue;      // the reading says itself what those stand for
            Found f;
            for (size_t r = row[size_t(at + m)]; r < row[size_t(at + m) + 1] && f.tables.empty(); ++r) f.tables = stands_for(t.name, s.rows[r].name, f.to);
            if (f.tables.empty() || std::any_of(f.tables.begin(), f.tables.end(), [&](int32_t x) { return x >= n; })) continue;
            f.canvas = int32_t(c); f.unit = m;
            for (size_t i = 0; i < s.edges.size(); ++i) if (size_t(s.edges[i].canvas) == c && (s.edges[i].from_module == m || s.edges[i].to_module == m)) {
                ++f.cables;
                const auto& r = s.edge_readings[i];
                f.across += r.feeds ? double(r.writes) / double(r.feeds) : 0.;
            }
            units.push_back(std::move(f));
        }
    }
    std::stable_sort(groups.begin(), groups.end(), [](const Found& x, const Found& y) { return x.moving > 0 != y.moving > 0 ? x.moving > 0 : x.inside * x.quiet() > y.inside * y.quiet(); });
    if (int32_t(groups.size()) > limits.groups) groups.resize(size_t(limits.groups));
    units.insert(units.end(), std::make_move_iterator(groups.begin()), std::make_move_iterator(groups.end()));
    return units;
}
}  // namespace nodus::graph_cluster
