#pragma once
// The search the graph solver row (graph_solver.cpp) makes for the run settings that make a running graph fastest:
// each table's run mode, the ticks it skips and the clock it keeps when Free. A cable's declared delay is not tuned:
// it is the number of packets seeding a loop, and another number is another result (docs/INDEPENDENT_TABLE_MODE.md).
//
// Nothing here talks to a graph. `next` names a state to measure, `measured` takes what it gave; the caller applies it.
#include "graph_policy.h"
#include "graph_view_model.h"
#include "row_batch.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace studio::graph_solver {
using graph_view::Reading;
constexpr int leave = nodus::graph_policy::kLeave;

// One table's settings; `leave` keeps what the graph had.
struct Setting {
    std::int32_t mode = leave, skip = leave, clock = leave;
    std::int32_t batch = leave;   // the most of what waits it takes in one run (row_batch.h)
    std::int32_t workers = leave; // of one that holds a canvas: how many threads share that canvas's tick
    auto operator<=>(const Setting&) const = default;
    // It may run less often than the frame. A Free clock is microseconds, but 0 is as its ports allow and 1 once a frame.
    bool slower() const { return skip > 0 || clock > frame; }
    static constexpr int feed = 7;   // in `options`: the table's own `Candidate::feed`
    static constexpr int frame = 16667;
};
using State = std::map<int, Setting>;   // by table; a table not named is as the graph had it

// Explicitly asking for a value the graph already has is the same configuration as leaving it alone.
inline State changes_from(const State& requested, std::span<const Setting> baseline) {
    State changes;
    const auto keep = [](int32_t value, int32_t was) { return value == was ? leave : value; };
    for (const auto& [table, value] : requested) {
        const Setting was = table >= 0 && size_t(table) < baseline.size() ? baseline[size_t(table)] : Setting{};
        const Setting change{keep(value.mode, was.mode), keep(value.skip, was.skip), keep(value.clock, was.clock),
                             keep(value.batch, was.batch), keep(value.workers, was.workers)};
        if (change != Setting{}) changes.emplace(table, change);
    }
    return changes;
}

struct Candidate {
    double weight = 0;      // its share of the work, how often it is tried
    bool may_slow = false;
    std::vector<int> group; // what it holds, when it holds canvases
    bool holds = false;     // a canvas whose tick has tables enough to share among threads
    int feed = 0;           // the clock that follows its busiest path in: a run for each packet, and none without; 0 none
    std::vector<int> near;  // the tables a path joins it to: where settings are likeliest to act on one another
};

struct Measure {
    double cost = 0;        // milliseconds a tick, with the charge for work off the tick
    double tick = 0;        // milliseconds a tick
    double work = 0;        // milliseconds of table work a tick, on the tick or off it
    double fresh = 1;       // the share of freshness the ends still have (freshness below), by the worse of its two contracts
    double fresh_ticks = 1; // by the contract in ticks: how many ticks later a result is taken
    double fresh_time = 1;  // by the contract in time: how many milliseconds, with what the graph has fallen behind its clock
    double response = 0;    // milliseconds from a player's input to the camera that shows it, when players are on
    double frame = 0;       // milliseconds between the frames they are given
    double pace = 0;        // metres a second they got, walking
    bool sound = true;      // everything that was delivered still is
    std::string why;        // what was not
    bool refused = false;   // the policy rejected this configuration before it ran
    std::optional<std::size_t> failed_path;
    std::optional<double> minimum_reads;
    std::optional<double> scheduled_tick_ms, output_fps;
};

// ---- the score ---------------------------------------------------------------------------------------------------------
constexpr double cpu_charge = .1;       // of a millisecond of table work anywhere: work moved off the tick is not free
constexpr double least_share = .85;     // of the least a path carried, or a table ran, a tick before
constexpr double enough = 20;           // packets or runs in a window, for one path or table to be judged by itself

inline double tick_ms(const Reading& r) {
    double all = 0;
    for (const auto& t : r.tables) if (!t.supply && t.canvas == 0) all += t.seconds;
    return r.ticks > 0 ? 1e3 * all / r.ticks : 0;
}
// What the untouched graph does, over several windows: traffic comes in bursts, so each path and table has a range.
struct Usual {
    Reading all;                                            // the windows taken together
    std::vector<double> reads, refused, dropped, waits, runs;   // a tick: the least reads and runs, the most of the rest
    std::map<int, double> due;                              // ticks an end's results may be later, where one is given
    std::map<int, double> due_ms;                           // and milliseconds: another contract, kept or broken by itself
};
// Ticks a packet lay there, whether it was taken or overwritten: both leave the queue.
inline double waited(const nodus::canvas_hook::PathReading& r) { return r.reads + r.dropped ? double(r.occupancy_sum) / double(r.reads + r.dropped) : 0; }
template<class Windows> Usual usual(const Windows& windows) {
    Usual u;
    for (const Reading& w : windows) {
        if (w.ticks <= 0) continue;
        const auto range = [&](std::vector<double>& v, std::size_t n, bool least, auto&& of) {
            const bool first = v.empty();
            v.resize(n);
            for (std::size_t i = 0; i < n; ++i) { const double x = of(i); v[i] = first ? x : least ? std::min(v[i], x) : std::max(v[i], x); }
        };
        range(u.reads, w.paths.size(), true, [&](std::size_t i) { return double(w.paths[i].r.reads) / w.ticks; });
        range(u.refused, w.paths.size(), false, [&](std::size_t i) { return double(w.paths[i].r.refused) / w.ticks; });
        range(u.dropped, w.paths.size(), false, [&](std::size_t i) { return double(w.paths[i].r.dropped) / w.ticks; });
        range(u.waits, w.paths.size(), false, [&](std::size_t i) { return waited(w.paths[i].r); });
        range(u.runs, w.tables.size(), true, [&](std::size_t t) { return double(w.tables[t].runs) / w.ticks; });
        if (u.all.tables.empty()) { u.all = w; continue; }
        u.all.run += w.run; u.all.ticks += w.ticks;
        for (std::size_t t = 0; t < w.tables.size(); ++t) { u.all.tables[t].runs += w.tables[t].runs; u.all.tables[t].seconds += w.tables[t].seconds; }
        for (std::size_t i = 0; i < w.paths.size(); ++i) {
            auto& a = u.all.paths[i].r;
            const auto& b = w.paths[i].r;
            a.feeds += b.feeds; a.writes += b.writes; a.reads += b.reads; a.bytes += b.bytes; a.refused += b.refused; a.dropped += b.dropped;
            a.occupancy_sum += b.occupancy_sum;
        }
    }
    return u;
}
// Meowdoku's copy link sends a burst of topology when the child appears. Its traffic is not House work.
inline void disregard_copy_view_packets(Reading& reading) {
    const auto viewer = [&](int t) {
        const auto& table = reading.tables[std::size_t(t)];
        return table.canvas == 0 && table.name.starts_with("link copy.Tuning-copy ");
    };
    for (auto& path : reading.paths)
        if (viewer(path.a) || viewer(path.b)) path.r = {};
}

// How much later what each table gets is than it was, in ticks: the most that `waits` along one way to it add up to. Lines
// side by side are late together, not one after the other. A loop is gone round once.
inline std::vector<double> lateness(const Reading& r, const std::vector<double>& waits) {
    std::vector<std::vector<std::size_t>> in(r.tables.size());
    for (std::size_t i = 0; i < r.paths.size(); ++i) if (!r.paths[i].supply && !r.paths[i].pace_optional && r.paths[i].r.reads) in[std::size_t(r.paths[i].b)].push_back(i);   // nothing comes late over a path that carried nothing
    std::vector<double> far(r.tables.size());
    std::vector<char> seen(r.tables.size());                // 1: on the way being walked, 2: known
    for (std::size_t start = 0; start < in.size(); ++start) {
        std::vector<std::pair<std::size_t, std::size_t>> way;
        if (!seen[start]) { seen[start] = 1; way.push_back({start, 0}); }
        while (!way.empty()) {
            auto& [t, next] = way.back();
            if (next == in[t].size()) { seen[t] = 2; way.pop_back(); continue; }
            const auto i = in[t][next];
            const auto from = std::size_t(r.paths[i].a);
            if (!seen[from]) { seen[from] = 1; way.push_back({from, 0}); continue; }   // and this path again after it
            far[t] = std::max(far[t], waits[i] + (seen[from] == 2 ? far[from] : 0));
            ++next;
        }
    }
    return far;
}
// How fresh what the graph's ends get is, as a share: 1 while it comes within its due date, and the due date over the
// lateness past that. An end is a table nothing leaves from. Its due date is the one given for it, else the time between
// two of its packets: what is less late than that is still the newest there is when it is used. Ends count alike, so a
// branch nobody waits for says so by a longer due date and not by being left out. One that got fewer than `enough` packets
// counts by the share it got, unless it has a date of its own: a link that carried two answers is no witness that all is on time.
//
// Ticks are ticks and time is time, and each is a contract of its own (the owner, 2026-12-25). In ticks `late_tick`,
// `due_tick` and `behind` stay as they are. In time a tick of lateness is as long as a tick now is, one that is due as
// long as it was, and `behind` is what the whole graph has fallen behind its clock: a graph whose every tick is too long
// is as fresh as ever in ticks, and stale in time.
inline double freshness(const Reading& r, const std::vector<double>& waits, const std::map<int, double>& due = {}, double late_tick = 1, double due_tick = 1, double behind = 0) {
    const auto late = lateness(r, waits);
    std::vector<char> leaves(r.tables.size());
    std::vector<double> most(r.tables.size());
    for (const auto& p : r.paths) if (!p.supply && !p.pace_optional && p.a != p.b) {
        if (p.r.reads) leaves[std::size_t(p.a)] = 1;
        most[std::size_t(p.b)] = std::max(most[std::size_t(p.b)], double(p.r.reads));
    }
    double sum = 0, ends = 0;
    for (std::size_t t = 0; t < r.tables.size(); ++t) {
        if (leaves[t] || most[t] <= 0) continue;
        const auto given = due.find(int(t));
        const double within = given != due.end() ? given->second : due_tick * std::max(1., r.ticks / most[t]);
        const double is = late_tick * late[t] + behind;
        const double counts = given != due.end() ? 1 : std::min(1., most[t] / enough);
        sum += counts * (is <= within ? 1 : within / is);
        ends += counts;
    }
    return ends > 0 ? sum / ends : 1;
}
inline Measure judge(const Reading& now, const Usual& before, const State& state) {
    Measure m;
    if (now.ticks <= 0 || before.all.ticks <= 0 || !now.same_graph(before.all)) { m.sound = false; m.why = "no ticks"; return m; }
    double work = 0;
    for (const auto& t : now.tables) if (!t.supply && t.kids.empty()) work += t.seconds;
    m.tick = tick_ms(now);
    m.work = 1e3 * work / now.ticks;
    m.cost = m.tick + cpu_charge * m.work;
    // Some of what a graph does goes by its ticks and some by the time: a state that ticks faster owes no more a second.
    const double owed = std::min(now.ticks, now.run * before.all.ticks / before.all.run);
    double few = 0, few_due = 0;
    std::vector<double> later(now.paths.size());
    const auto miss = [&](const std::string& what) { if (m.sound) m.why = what; m.sound = false; };
    for (std::size_t i = 0; i < now.paths.size(); ++i) {
        if (now.paths[i].supply) continue;
        const auto& p = now.paths[i].r;
        const double due = before.reads[i] * owed;
        const auto name = [&] { return now.tables[std::size_t(now.paths[i].a)].name + " -> " + now.tables[std::size_t(now.paths[i].b)].name; };
        if (!now.paths[i].pace_optional && due >= enough) {
            if (double(p.reads) < least_share * due) {
                if (m.sound) { m.failed_path = i; m.minimum_reads = least_share * due; }
                miss("fewer packets on " + name());
            }
            later[i] = std::clamp(waited(p) - before.waits[i], 0., 20.);
        } else if (!now.paths[i].pace_optional) {
            const double mean = double(before.all.paths[i].r.reads) / before.all.ticks * owed;
            few += std::min(double(p.reads), mean); few_due += mean;
        }
        // Refusals and losses a path had already are its own; new ones are the change's. One whose writer met a full queue
        // most ticks before meets it as often as it tries, which is more often in a faster state.
        const auto worse = [&](double a, double most) { return most < .5 && a > enough / 4 && a > 1.5 * most * now.ticks + 4; };
        if (worse(double(p.refused), before.refused[i]) || (!p.keep && worse(double(p.dropped), before.dropped[i]))) {
            if (m.sound) m.failed_path = i;
            miss("packets refused on " + name());
        }
    }
    // A graph that had time to spare kept a clock, and falls behind it when its ticks no longer fit: by the window's middle,
    // half of what the window took too long. One that ran as fast as it could has no clock to be behind.
    const double each = 1e3 * now.run / now.ticks, was = 1e3 * before.all.run / before.all.ticks;
    const double behind = tick_ms(before.all) < .95 * was ? std::max(0., each - was) * now.ticks / 2 : 0;
    m.fresh_ticks = freshness(now, later, before.due);
    m.fresh_time = freshness(now, later, before.due_ms, each, was, behind);
    m.fresh = std::min(m.fresh_ticks, m.fresh_time);
    m.cost /= m.fresh;
    if (few_due >= enough && few < .3 * few_due) miss("fewer of the rare packets");
    // A table whose paths were judged may run less often and still deliver. (Owner, 2026-12-23: "it doesn't necessarily matter
    // if some nodes are visited less often".)
    std::vector<char> delivers(now.tables.size());
    for (std::size_t i = 0; i < now.paths.size(); ++i) if (!now.paths[i].supply && before.reads[i] * owed >= enough) delivers[std::size_t(now.paths[i].a)] = 1;
    for (std::size_t t = 0; t < now.tables.size(); ++t) {
        if (delivers[t] || now.tables[t].supply || now.tables[t].suppression_allowed) continue;
        const auto set = state.find(int(t));
        if (set != state.end() && set->second.slower()) continue;   // judged by what its paths carry
        const double due = std::min(before.runs[t], 1.) * owed;
        if (due >= enough && double(now.tables[t].runs) < least_share * due) miss(now.tables[t].name + " runs less");
    }
    return m;
}
// With players on, the score is what they feel: the wait from an input to the camera that shows it, halfway from the
// middle one to the slowest tenth, and the time between frames, which are as many as the table on their route that ran
// least: a table moved off the tick may miss frames the tick does not. The graph's own cost counts for less, so of two states
// that feel the same the lighter is better. `waits` are every player's in the window, in milliseconds.
constexpr double work_share = .25;
inline double response_of(std::vector<double> waits) {
    if (waits.empty()) return 0;
    std::sort(waits.begin(), waits.end());
    const auto at = [&](double share) { return waits[std::min(waits.size() - 1, std::size_t(share * double(waits.size())))]; };
    return (at(.5) + at(.9)) / 2;
}
inline void feel(Measure& m, const Reading& now, const Usual& before, const std::vector<int>& on_route, const std::vector<double>& waits) {
    m.response = response_of(waits);
    double frames = now.ticks;
    for (const int t : on_route) if (before.runs[std::size_t(t)] > .9) frames = std::min(frames, double(now.tables[std::size_t(t)].runs));
    m.frame = 1e3 * now.run / std::max(frames, 1.);
    m.cost = m.response + m.frame + work_share * m.cost;
}
// A world that runs fast or slow for its players is not the same world, however smooth. `usual` is their pace in it
// untouched, and `quicker` how many times the ticks a second it has now: a world short of ticks was slow to begin with.
inline double middle(std::vector<double> v) {
    if (v.empty()) return 0;
    std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(v.size() / 2), v.end());
    return v[v.size() / 2];
}
inline double mean(const std::vector<double>& v) {   // of players some of whom may be against a wall
    double all = 0;
    for (const double x : v) all += x;
    return v.empty() ? 0 : all / double(v.size());
}
inline void walked(Measure& m, const std::vector<double>& paces, double usual, double quicker = 1) {
    m.pace = mean(paces);
    const double share = usual > 0 ? m.pace / usual : 1;
    if ((share < least_share || share > (2 - least_share) * std::max(quicker, 1.)) && m.sound) { m.sound = false; m.why = "the players do not walk at their usual pace"; }
}
// The tables between two, on the shortest ways along the paths and those up to two longer (what a table hands to another
// and has back), and the tables that hold them. Named by the ends of their names.
inline std::vector<int> route(const Reading& r, const std::string& from, const std::string& to) {
    const int n = int(r.tables.size()), far = 1 << 20;
    const auto named = [&](const std::string& end) {
        for (int t = 0; t < n; ++t) if (!end.empty() && r.tables[std::size_t(t)].name.ends_with(end)) return t;
        return -1;
    };
    const auto steps = [&](int start, bool along) {
        std::vector<int> d(std::size_t(n), far);
        std::deque<int> next;
        if (start >= 0) { d[std::size_t(start)] = 0; next.push_back(start); }
        for (; !next.empty(); next.pop_front())
            for (const auto& p : r.paths) {
                const int a = along ? p.a : p.b, b = along ? p.b : p.a;
                if (a == next.front() && d[std::size_t(b)] == far) { d[std::size_t(b)] = d[std::size_t(a)] + 1; next.push_back(b); }
            }
        return d;
    };
    const int first = named(from), last = named(to);
    const auto after = steps(first, true), before = steps(last, false);
    std::vector<int> out;
    if (first < 0 || last < 0 || after[std::size_t(last)] >= far) return out;
    std::vector<bool> on(std::size_t(n), false);
    for (int t = 0; t < n; ++t) on[std::size_t(t)] = after[std::size_t(t)] + before[std::size_t(t)] <= after[std::size_t(last)] + 2;
    for (bool more = true; more;) {
        more = false;
        for (int t = 0; t < n; ++t)
            for (const int kid : r.tables[std::size_t(t)].kids)
                for (std::size_t k = std::size_t(r.canvases[std::size_t(kid)]); !on[std::size_t(t)] && k < r.tables.size() && r.tables[k].canvas == kid; ++k)
                    if (on[k]) on[std::size_t(t)] = more = true;
    }
    for (int t = 0; t < n; ++t) if (on[std::size_t(t)]) out.push_back(t);
    return out;
}
// What may be tried, from what the graph did untouched. The root canvas's own tables stay as they are: its tick is the
// yardstick, and its ports are how the solver is heard. A table is slowed only if every input of it carried something:
// one that is idle now may be a control nobody is touching, and slowing it would be felt only when somebody does.
// Those on the players' route matter for the wait they add, whatever they cost, and are never slowed.
inline std::vector<Candidate> candidates(const Reading& r, const std::vector<int>& on_route = {}) {
    std::vector<Candidate> out(r.tables.size());
    std::vector<int> ins(r.tables.size()), idle(r.tables.size()), outs(r.tables.size());
    std::vector<std::uint64_t> busiest(r.tables.size());
    for (const auto& p : r.paths) {
        if (p.supply) continue;
        ++ins[std::size_t(p.b)];
        if (!p.r.metered || !p.r.reads) ++idle[std::size_t(p.b)];
        if (p.r.reads) ++outs[std::size_t(p.a)];
        if (p.a != p.b && !p.inst && p.canvas >= -1 && p.r.writes > busiest[std::size_t(p.b)]) {
            busiest[std::size_t(p.b)] = p.r.writes;
            out[std::size_t(p.b)].feed = nodus::graph_policy::follow_path(p.canvas, p.index);
        }
        if (p.a != p.b) { out[std::size_t(p.a)].near.push_back(p.b); out[std::size_t(p.b)].near.push_back(p.a); }
    }
    double all = 1e-12;
    for (const auto& t : r.tables) if (!t.supply && t.kids.empty()) all += t.seconds;
    for (std::size_t t = r.tables.size(); t-- > 0;) {
        const auto& of = r.tables[t];
        auto& c = out[t];
        if (of.supply) continue;
        std::size_t inside = 0;
        for (const int kid : of.kids) for (std::size_t k = std::size_t(r.canvases[std::size_t(kid)]); k < r.tables.size() && r.tables[k].canvas == kid; ++k) ++inside;
        c.holds = inside > 2 && !of.inst;
        if (of.canvas == 0) continue;
        if (!of.runs) continue;   // asleep: a fused unit does its work, or it is paused
        c.weight = std::sqrt(of.seconds / all) + 1e-3;
        c.may_slow = of.kids.empty() && (of.suppression_allowed || (ins[t] > 0 && !idle[t] && outs[t] > 0));
        for (const int kid : of.kids)
            for (std::size_t k = std::size_t(r.canvases[std::size_t(kid)]); k < r.tables.size() && r.tables[k].canvas == kid; ++k) {
                c.group.push_back(int(k));
                c.group.insert(c.group.end(), out[k].group.begin(), out[k].group.end());
            }
    }
    for (const int t : on_route) if (out[std::size_t(t)].weight > 0) { out[std::size_t(t)].weight += .25; out[std::size_t(t)].may_slow = false; }
    return out;
}
// What a stopwatch says to try first: the stations that do most of the work off the tick, the heaviest alone, then those
// that do four fifths and nineteen twentieths of it; each looking 250 times a second, or woken by what comes in.
inline std::vector<State> first_to_try(const Reading& r, const std::vector<Candidate>& tables) {
    std::vector<int> order;
    double all = 0;
    for (std::size_t t = 0; t < tables.size(); ++t) if (tables[t].weight > 0 && r.tables[t].kids.empty()) { order.push_back(int(t)); all += r.tables[t].seconds; }
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return r.tables[std::size_t(a)].seconds > r.tables[std::size_t(b)].seconds; });
    std::vector<State> out;
    for (const double share : {0., .8, .95}) for (const bool woken : {false, true}) {
        State s;
        double got = 0;
        for (const int t : order) {
            if (!s.empty() && got >= share * all) break;
            got += r.tables[std::size_t(t)].seconds;
            const int feed = tables[std::size_t(t)].feed;
            s[t] = {3, 0, woken && feed ? feed : 4000};
        }
        if (!s.empty() && std::find(out.begin(), out.end(), s) == out.end()) out.push_back(std::move(s));
    }
    return out;
}

// The path the untouched graph now has packets refused on, more than it ever had before the trials, or none: a trial's
// undoing puts the settings back, not always what they stopped.
inline std::string broken(const Usual& before, const Usual& now) {
    if (now.all.ticks <= 0 || !now.all.same_graph(before.all)) return {};
    for (std::size_t i = 0; i < now.all.paths.size(); ++i) {
        const auto& p = now.all.paths[i];
        if (p.supply) continue;
        if (double(p.r.refused) / now.all.ticks > 1.5 * before.refused[i] + .2)
            return now.all.tables[std::size_t(p.a)].name + " -> " + now.all.tables[std::size_t(p.b)].name;
    }
    return {};
}

// A kit carries the graph's own tables and cables. External links belong to their owning instance.
inline std::string copy_shape_difference(const Reading& graph, const Reading& copy) {
    const auto own = [](const Reading& r) { std::size_t n = 0; while (n < r.tables.size() && !r.tables[n].inst) ++n; return n; };
    if (own(graph) != own(copy)) return "it has " + std::to_string(own(copy)) + " tables and not " + std::to_string(own(graph));
    for (std::size_t t = 0; t < own(graph); ++t)
        if (graph.tables[t].name != copy.tables[t].name || graph.tables[t].canvas != copy.tables[t].canvas || graph.tables[t].module != copy.tables[t].module)
            return "it has " + copy.tables[t].name + " for " + graph.tables[t].name;
    const auto connections = [](const Reading& r) {
        std::multiset<std::array<int, 6>> paths;
        for (const auto& p : r.paths)
            if (!p.inst && !p.link && !r.tables[std::size_t(p.a)].name.starts_with("link ") && !r.tables[std::size_t(p.b)].name.starts_with("link "))
                paths.insert({p.canvas, p.a, p.from, p.b, p.to, p.plugged});
        return paths;
    };
    return connections(graph) == connections(copy) ? "" : "its own cables differ from the graph";
}

// A saved kit can lose the packets that seed a closed feedback loop. Look for
// a whole active lossless cycle that stayed silent throughout copy warm-up.
// Outside that case the copy is free to run at its own traffic rates.
inline bool missing_feedback(const Reading& graph, const Reading& copy) {
    using Ends = std::array<int, 5>;
    std::set<Ends> silent;
    for (const auto& p : copy.paths)
        if (!p.inst && !p.link && !p.supply && !p.r.keep && p.r.metered && p.r.feeds && !p.r.reads && !p.r.writes)
            silent.insert({p.canvas,p.a,p.from,p.b,p.to});
    std::vector<std::vector<int>> next(graph.tables.size());
    for (const auto& p : graph.paths)
        if (!p.inst && !p.link && !p.supply && !p.r.keep && p.r.reads >= enough &&
            silent.contains({p.canvas,p.a,p.from,p.b,p.to}))
            next[std::size_t(p.a)].push_back(p.b);
    std::vector<unsigned char> seen(next.size());
    const auto cycle = [&](auto&& visit, int at) -> bool {
        auto& mark = seen[std::size_t(at)];
        if (mark) return mark == 1;
        mark = 1;
        for (const auto end : next[std::size_t(at)]) if (visit(visit,end)) return true;
        mark = 2;
        return false;
    };
    for (std::size_t i = 0; i < next.size(); ++i) if (cycle(cycle,int(i))) return true;
    return false;
}

// ---- the search --------------------------------------------------------------------------------------------------------
// Settings in different places act on one another, so the best state is not reached by keeping whatever helped by itself.
// Populations of states evolve side by side on their own islands. A child is a parent with settings of tables joined by
// paths changed together, given back or their delays moved by any amount, or regions of two parents joined; it lives if it
// is no worse than the worst of its island. An island that gets nowhere is settled again. The best is replaced only by a
// state that beat it over several readings, so the wandering costs it nothing.
//
// Every state is measured between two readings of the best, so a graph that drifts drifts for both.
class Search {
public:
    static constexpr Setting options[]{{1, 0, leave}, {3, 0, 1}, {0, 0, leave}, {2, 0, leave}, {3, 0, 0}, {leave, 1, leave},
                                       {leave, 3, leave}, {leave, 7, leave}, {3, 0, Setting::feed}, {3, 0, 33333}, {3, 0, 100000}, {leave, leave, leave, 4},
                                       {leave, leave, leave, nodus::kBatchAll}, {3, 0, 4000}};
    static constexpr int kinds = int(std::size(options)), islands = 4, crowd = 8;
    static constexpr int greedy = 4, greedy_most = 6;   // Free as its ports allow keeps a core busy: never many at once
    static constexpr double least_delay = 200, most_delay = 1e6;   // microseconds

    static constexpr int shared[]{1, 2, 3, 4, 6, 8, 12, 16};   // threads to a canvas's tick

    // `batches`: how much a table takes in one run is tried too, and how many threads share a canvas's tick. The solver
    // row's record and saved states name neither.
    Search(std::vector<Candidate> tables, std::uint64_t seed, std::vector<State> start = {}, bool batches = false,
           bool cover_graph = false, std::span<const Setting> baseline = {})
        : tables_(std::move(tables)), batches_(batches), random_(seed), cover_graph_(cover_graph), baseline_(baseline.begin(), baseline.end()) {
        // Try both kinds of starting point early. A graph with many canvases can spend the whole visit on thread counts
        // if every canvas goes before the first run-mode trial.
        if (batches_) for (std::size_t t = 0; t < tables_.size(); ++t) if (tables_[t].holds) holders_.push_back(int(t));
        if (!holders_.empty() && !cover_graph_) {
            heaviest(holders_);
            std::vector<State> mixed;
            mixed.reserve(start.size() + 3 * holders_.size());
            std::size_t next = 0;
            for (const int t : holders_) for (const int n : {4, 2, 8}) {
                if (next < start.size()) mixed.push_back(std::move(start[next++]));
                State s;
                s[t].workers = n;
                mixed.push_back(std::move(s));
            }
            for (; next < start.size(); ++next) mixed.push_back(std::move(start[next]));
            start = std::move(mixed);
        }
        for (std::size_t t = 0; t < tables_.size(); ++t) if (tables_[t].weight > 0) order_.push_back(int(t));
        heaviest(order_);
        for (const int t : order_) fed_ |= tables_[std::size_t(t)].feed != 0;
        for (auto& i : island_) { i.members = {{{}, 0, 4}}; broad(i); }
        // Earlier searches' states have to prove themselves again.
        for (std::size_t n = 0; n < start.size(); ++n) island_[n % islands].arrivals.push_back(std::move(start[n]));
        if (cover_graph_) begin_sweep();
        choose();
        now_ = Now::reference;
    }
    // A state somebody else thinks worth a trial: it takes its turn, and has to prove itself as any other.
    void suggest(State s) {
        for (auto it = s.begin(); it != s.end();) it = it->first < 0 || std::size_t(it->first) >= tables_.size() || (tables_[std::size_t(it->first)].weight <= 0 && !tables_[std::size_t(it->first)].holds) ? s.erase(it) : std::next(it);
        auto& to = island_[suggested_++ % islands].arrivals;
        if (!s.empty() && to.size() < 4) to.push_back(std::move(s));
    }
    // The state to measure now.
    const State& next() const { return now_ == Now::reference ? against() : trying_.state; }
    struct Decision {
        int offer;
        State state, reference;
        const char* stage;
        bool retained;
        std::string why;
        std::vector<double> differences;
    };
    int offer() const { return offer_; }
    const std::optional<Decision>& decision() const { return decision_; }
    bool on_reference() const { return now_ == Now::reference; }
    // A reference that lost work cannot complete the open comparison. Repeat it on an untouched copy.
    void repeat_reference() { open_ = false; last_ = 0; again_ = 0; }
    void measured(const Measure& m) {
        decision_.reset();
        ++windows_;
        if (done_) return;
        if (now_ == Now::reference) {
            const double before = last_;
            last_ = m.cost;
            if (before > 0) { drift_.push_back(std::fabs(m.cost - before) / m.cost); if (drift_.size() > 40) drift_.pop_front(); }
            // Two readings of one state that differ this much are the machine standing still, whatever was tried between
            // them: that pair is measured again. It goes by the readings of the reference alone, so no candidate gains by it.
            if (open_ && before > 0 && std::max(before, m.cost) > (2 + 6 * noise()) * std::min(before, m.cost) && again_ < 3) {
                ++again_; ++spoiled_;
                open_ = false;
            } else again_ = 0;
            // The most a pair can gain is all of the cost, so the most it can lose is as much: one reading that stalled
            // does not outweigh all the others.
            if (open_) pair(std::min(1., (trial_cost_ - (before > 0 ? (before + m.cost) / 2 : m.cost)) / m.cost));
            if (!done_) now_ = Now::candidate;
            return;
        }
        // Traffic has its lulls: a state that looks much faster is not turned down for one of them.
        const bool delivery_changed = m.failed_path || m.output_fps || !(m.cost > 0);
        if (!m.sound && m.cost > 0 && m.cost < .9 * last_ && lulls_++ < (job_ == Job::finish ? 2 : 1)) {
            if (delivery_changed) now_ = Now::reference;
            return;
        }
        if (!m.sound) {
            why_ = m.why;
            if (cover_graph_ && trying_sweep_ && !m.refused && !(m.cost > 0) && ++lost_sweep_measurements_ < 3) return;
            sweep_delivery_failed_ = trying_sweep_ && (m.refused || m.cost > 0);
            settle(false, m.why.empty() ? "the window was not sound" : m.why);
            if (!done_ && delivery_changed) now_ = Now::reference;
            return;
        }
        // Plainly worse than its parent: no second look.
        if (job_ == Job::breed && differences_.empty() && !arrived_ && m.cost / last_ - 1 > std::expm1(parent_) + 2.5 * noise()) {
            why_ = "slower";
            settle(false, "slower than the parent in the first window");
            return;
        }
        trial_cost_ = m.cost;
        open_ = true;
        now_ = Now::reference;
    }
    // The time is up. The best first sheds what it does not need: groups of its settings are taken back, and stay so when
    // it is no slower without them. Then it is measured against the untouched graph, `pairs` times.
    void finish() {
        if (ending_) return;
        // A state that is ahead and only waits to be sure of it is settled first: that is a few pairs, not a search.
        if (double m = 0, e = 0; job_ == Job::breed && !differences_.empty()) {
            mean(differences_, m, e);
            if (m < -2 * noise()) { wanted_ = true; return; }
        }
        wanted_ = false;
        ending_ = true;
        drop();
        std::map<Setting, std::vector<int>> alike;
        for (const auto& [t, s] : best_) alike[s].push_back(t);
        // The many light ones first, nine tenths at a time.
        for (auto& [s, on] : alike)
            for (heaviest(on); !on.empty();) {
                const auto from = std::ptrdiff_t(on.size() / 10);
                shed_.emplace_back(on.begin() + from, on.end());
                on.resize(std::size_t(from));
            }
        shed();
    }
    bool finishing() const { return ending_ || wanted_; }
    bool done() const { return done_; }
    const State& best() const { return best_; }
    double gain() const { return gain_; }           // the share of the untouched graph's cost saved, once done
    double doubt() const { return doubt_; }         // its standard error
    int tried() const { return tried_; }
    int kept() const { return kept_; }              // times the best was replaced
    int restarts() const { return restarts_; }      // times an island was settled again
    int windows() const { return windows_; }
    int spoiled() const { return spoiled_; }        // pairs measured again because the machine stood still
    int sweep_passes() const { return sweep_passes_; }
    std::size_t sweep_remaining() const { return sweep_.size() + (trying_sweep_ ? 1 : 0); }
    int unmeasured_in_sweep() const { return unmeasured_in_sweep_; }
    const std::string& why() const { return why_; }
    double noise() const {                          // of one reading, as a share of it
        if (drift_.size() < 4) return .04;
        std::vector<double> d(drift_.begin(), drift_.end());
        std::nth_element(d.begin(), d.begin() + std::ptrdiff_t(d.size() / 2), d.end());
        return std::max(.003, d[d.size() / 2] / .954);   // the median of |a - b| for two normal readings
    }

private:
    enum class Now { reference, candidate };
    enum class Job { breed, shed, finish };
    struct Move { State state; int kind; std::vector<int> on; };
    struct One { State state; double fit; double looks; };  // fit: the logarithm of its cost over the best's; looks fade
    struct Island { std::vector<One> members; std::deque<Move> queue; std::deque<State> arrivals; int idle = 0; };
    static constexpr int pairs = 8, looks = 7, patience = 60, sheds = 160;
    static constexpr double fades = .95;                    // what a reading still counts for after each turn of its island
    std::vector<Candidate> tables_;
    std::vector<int> order_, holders_;
    bool batches_ = false;
    std::mt19937_64 random_;
    bool cover_graph_ = false, trying_sweep_ = false, sweep_delivery_failed_ = false;
    bool take_sweep_ = true;
    int sweep_passes_ = 0, lost_sweep_measurements_ = 0, unmeasured_in_sweep_ = 0;
    std::vector<Setting> baseline_;
    std::deque<Move> sweep_;
    State base_, best_;
    Island island_[islands];
    int at_{};
    std::size_t suggested_{};
    bool fed_{};             // some table has a path in to follow
    bool arrived_{};
    double parent_{};        // the fit of what is tried's parent
    Move trying_;
    Job job_ = Job::breed;
    Now now_ = Now::reference;
    bool open_{}, done_{}, ending_{};
    bool wanted_{};          // the end was asked for while a state was ahead
    std::deque<std::vector<int>> shed_;
    int shed_until_{};
    double last_{}, trial_cost_{}, gain_{}, doubt_{};
    std::vector<double> differences_;
    std::deque<double> drift_;
    double wins_[kinds]{}, tries_[kinds]{};
    int tried_{}, kept_{}, windows_{}, restarts_{}, lulls_{}, again_{}, spoiled_{};
    std::string why_;
    int offer_ = 0;
    std::optional<Decision> decision_;

    // How much worse than an island's worst a state may be and still get in, one time in e: as much as two readings of the
    // same state differ, more while the search is young. It never gets to nothing, so the search stays able to move.
    double heat() const { return noise() * (1 + 3. / (1 + tried_ / 20.)); }
    double chance() { return std::uniform_real_distribution<double>(0, 1)(random_); }
    const State& against() const { return job_ == Job::finish ? base_ : best_; }
    void heaviest(std::vector<int>& of) const {
        std::stable_sort(of.begin(), of.end(), [&](int a, int b) { return tables_[std::size_t(a)].weight > tables_[std::size_t(b)].weight; });
    }
    std::vector<int> allowed(const std::vector<int>& of, int kind) const {
        std::vector<int> out;
        if ((kind == greedy && of.size() > greedy_most) || (options[kind].batch != leave && !batches_)) return out;
        for (const int t : of) if (tables_[std::size_t(t)].weight > 0 && (options[kind].clock != Setting::feed || tables_[std::size_t(t)].feed) && (!options[kind].slower() || tables_[std::size_t(t)].may_slow)) out.push_back(t);
        return out;
    }
    void put(State& s, int table, int kind) const {
        auto& at = s[table];
        const auto& o = options[kind];
        const bool follows = o.clock == Setting::feed;
        if (follows && !tables_[std::size_t(table)].feed) return;
        if (o.mode != leave) { at.mode = o.mode; at.clock = follows ? tables_[std::size_t(table)].feed : o.clock; }
        if (o.skip != leave) at.skip = o.skip;
        if (o.batch != leave) at.batch = o.batch;
    }
    State with(State s, const std::vector<int>& on, int kind) const { for (const int t : on) put(s, t, kind); return s; }
    void begin_sweep() {
        ++sweep_passes_;
        sweep_.clear();
        for (int kind = 0; kind < kinds; ++kind) {
            std::deque<std::vector<int>> groups;
            if (kind == greedy) {
                std::vector<int> on;
                for (const int t : order_) if (!allowed({t}, kind).empty()) {
                    if (on.size() == greedy_most) { groups.push_back(std::move(on)); on.clear(); }
                    on.push_back(t);
                }
                if (!on.empty()) groups.push_back(std::move(on));
            } else if (auto all = allowed(order_, kind); !all.empty()) groups.push_back(std::move(all));
            while (!groups.empty()) {
                auto on = std::move(groups.front());
                groups.pop_front();
                if (on.size() <= 32) sweep_.push_back({{}, kind, std::move(on)});
                else {
                    auto [one, other] = halves(on);
                    groups.push_back(std::move(one));
                    groups.push_back(std::move(other));
                }
            }
        }
        for (const int holder : holders_) for (const int workers : {4, 2, 8}) {
            State state;
            state[holder].workers = workers;
            sweep_.push_back({std::move(state), -1, {}});
        }
    }
    // Every table at once for each kind, in an order of the island's own; one that fails goes on by halves.
    void broad(Island& i) {
        for (int k = 0; k < kinds; ++k) if (auto all = allowed(order_, k); !all.empty()) i.queue.push_back({{}, k, std::move(all)});
        if (&i != &island_[0]) std::shuffle(i.queue.begin(), i.queue.end(), random_);
    }
    double share(const Move& m) const {
        double all = 0;
        for (const int t : m.on) all += tables_[std::size_t(t)].weight * tables_[std::size_t(t)].weight;
        return all;
    }
    // Half of a group's work, spread along the paths from its heaviest table, and the rest: what is joined stays together.
    std::pair<std::vector<int>, std::vector<int>> halves(const std::vector<int>& on) const {
        std::set<int> left(on.begin(), on.end());
        std::vector<int> one, other;
        const auto work = [&](int t) { return tables_[std::size_t(t)].weight * tables_[std::size_t(t)].weight; };
        double all = 0, got = 0;
        for (const int t : on) all += work(t);
        for (std::size_t next = 0; left.size() > 1 && (one.empty() || got < all / 2); ++next) {
            int t = -1;
            if (next < one.size()) {
                for (const int n : tables_[std::size_t(one[next])].near)
                    if (left.size() > 1 && left.erase(n)) { one.push_back(n); got += work(n); }
                continue;
            }
            for (const int n : on) if (left.count(n)) { t = n; break; }
            left.erase(t); one.push_back(t); got += work(t);
            --next;
        }
        for (const int t : on) if (left.count(t)) other.push_back(t);
        heaviest(one);
        return {one, other};
    }
    static void mean(const std::vector<double>& d, double& m, double& error) {
        m = 0;
        for (const double x : d) m += x / double(d.size());
        double s = 0;
        for (const double x : d) s += (x - m) * (x - m);
        error = d.size() > 1 ? std::sqrt(s / double(d.size() - 1) / double(d.size())) : 1e9;
    }
    void pair(double difference) {
        open_ = false;
        differences_.push_back(difference);
        double m, e;
        mean(differences_, m, e);
        const int n = int(differences_.size());
        if (job_ == Job::finish) {
            gain_ = -m; doubt_ = e;
            // A gain these pairs show and cannot settle gets as many again, once.
            done_ = n >= 2 * pairs || (n >= pairs && (-m < .05 || -m >= 3 * e));
            if (done_) {
                const bool passed = gain_ >= .05 && gain_ >= 3 * doubt_;
                compared(passed, passed ? "confirmed against the original settings" :
                         gain_ < .05 ? "gain below five percent" : "gain did not clear confirmation uncertainty");
            }
            return;
        }
        if (job_ == Job::shed) {
            // A hundredth slower is no slower, for one setting less to trust.
            const double spread = std::max(n > 1 ? e : 0, noise() * 1.22 / std::sqrt(double(n)));
            if (m > .01 + 2 * spread || n >= 6) settle(m < .01);
            else if (n >= 3 && m < .01 - spread) settle(true);
            return;
        }
        // Few differences understate their own spread: it is never taken as less than the readings' noise.
        e = std::max(e > 1e8 ? 0 : e, noise() * 1.22 / std::sqrt(double(n)));
        // It may be the new best: that takes three differences at the least, and to be well clear of chance.
        if (n >= 3 && m < -2.6 * e) { settle(true); return; }
        if (m < -(n >= 3 ? .8 : 0.) * e && n < looks) return;
        // Otherwise only its place among the island's is wanted, and whether what was changed helped its parent.
        const double over = std::log1p(std::max(m, -.95)) - parent_;
        if (n == 1 && over < 0 && over > -1.5 * e) return;
        settle(false);
    }
    void drop() { open_ = false; lulls_ = 0; differences_.clear(); last_ = 0; }
    void compared(bool retained, const std::string& reason) {
        decision_ = Decision{offer_, trying_.state, against(),
                             job_ == Job::finish ? "confirmation" : job_ == Job::shed ? "simplification" : "search",
                             retained, reason, differences_};
    }
    void settle(bool yes, const std::string& failure = {}) {
        compared(yes, !failure.empty() ? failure :
                 job_ == Job::shed ? (yes ? "fewer settings with comparable cost" : "removing settings increased cost") :
                 yes ? "paired gains cleared search uncertainty" : "paired gains did not clear search uncertainty");
        double m = 0, e = 0;
        if (!differences_.empty()) mean(differences_, m, e);
        const int seen = int(differences_.size());
        const auto job = job_;
        if (job == Job::finish) { why_ = why_.empty() ? "not sound" : why_; done_ = true; gain_ = 0; best_.clear(); return; }
        ++tried_;
        const bool from_sweep = std::exchange(trying_sweep_, false);
        if (from_sweep && lost_sweep_measurements_ >= 3) ++unmeasured_in_sweep_;
        lulls_ = 0;
        open_ = false;
        differences_.clear();
        if (job == Job::shed) {
            if (yes) best_ = trying_.state;
            else if (trying_.on.size() > 1) {
                auto [one, other] = halves(trying_.on);
                shed_.push_back(std::move(one));
                shed_.push_back(std::move(other));
            }
            const double stands = yes ? 0 : last_;   // the best's own reading, when it is still the best
            shed();
            if (job_ == Job::shed && stands > 0) { last_ = stands; now_ = Now::candidate; }
            return;
        }
        auto& i = island_[at_];
        for (auto& x : i.members) x.looks *= fades;
        const double fit = std::log1p(std::max(m, -.95));
        if (seen || yes) {
            if (!arrived_) { tries_[trying_.kind] += 1; wins_[trying_.kind] += fit < parent_ - .5 * noise(); }
            const auto same = std::find_if(i.members.begin(), i.members.end(), [&](const One& x) { return x.state == trying_.state; });
            const auto worst = std::max_element(i.members.begin(), i.members.end(), [](const One& a, const One& b) { return a.fit < b.fit; });
            const bool ahead = std::all_of(i.members.begin(), i.members.end(), [&](const One& x) { return fit < x.fit; });
            if (same != i.members.end()) { same->fit = (same->fit * same->looks + fit * seen) / (same->looks + seen); same->looks += seen; }
            else if (int(i.members.size()) < crowd) i.members.push_back({trying_.state, fit, double(seen)});
            else if (fit < worst->fit || chance() < std::exp((worst->fit - fit) / heat())) *worst = {trying_.state, fit, double(seen)};
            i.idle = ahead ? 0 : i.idle + 1;
        } else if (!arrived_) { tries_[trying_.kind] += 1; ++i.idle; }
        // A group that did not help as a whole may hold some that do.
        if (!arrived_ && !(seen && fit < parent_ - .5 * noise()) && trying_.on.size() > 1 && i.queue.size() < 64) {
            auto [one, other] = halves(trying_.on);
            i.queue.push_back({{}, trying_.kind, std::move(one)});
            i.queue.push_back({{}, trying_.kind, std::move(other)});
            std::stable_sort(i.queue.begin(), i.queue.end(), [&](const Move& a, const Move& b) { return share(a) > share(b); });
        }
        if (yes) {   // the new best is what all are measured against
            best_ = trying_.state;
            ++kept_;
            why_.clear();
            for (auto& any : island_) for (auto& x : any.members) x.fit -= fit;
            if (cover_graph_) begin_sweep();
        } else if (from_sweep && trying_.on.size() > 1 && sweep_delivery_failed_) {
            auto [one, other] = halves(trying_.on);
            sweep_.push_back({{}, trying_.kind, std::move(one)});
            sweep_.push_back({{}, trying_.kind, std::move(other)});
        }
        at_ = (at_ + 1) % islands;
        const double stands = yes ? 0 : last_;
        choose();
        if (ending_ || done_) return;
        // The best's own reading still stands when the best has not changed.
        last_ = stands;
        now_ = stands > 0 ? Now::candidate : Now::reference;
        if (wanted_) finish();
    }
    void shed() {
        if (!shed_until_) shed_until_ = windows_ + std::clamp(windows_ / 4, 12, sheds);   // a quarter of what the search took
        while (!shed_.empty() && windows_ < shed_until_) {
            Move m{best_, 0, std::move(shed_.front())};
            shed_.pop_front();
            for (const int t : m.on) m.state.erase(t);
            if (m.state.empty() || m.state == best_) { if (m.on.size() > 1) { auto [one, other] = halves(m.on); shed_.push_back(std::move(one)); shed_.push_back(std::move(other)); } continue; }
            job_ = Job::shed;
            ++offer_;
            trying_ = std::move(m);
            last_ = 0;
            now_ = Now::reference;
            return;
        }
        job_ = Job::finish;
        ++offer_;
        drop();
        trying_ = {best_, 0, {}};
        now_ = Now::reference;
        done_ = best_.empty();
    }
    int some(const std::vector<int>& of) {
        double all = 0;
        for (const int t : of) all += tables_[std::size_t(t)].weight;
        double at = chance() * all;
        for (const int t : of) if ((at -= tables_[std::size_t(t)].weight) <= 0) return t;
        return of.back();
    }
    int some_kind() {   // what has worked is tried more, nothing is given up
        double all = 0, p[kinds];
        for (int k = 0; k < kinds; ++k) all += p[k] = (options[k].clock == Setting::feed && !fed_) || (options[k].batch != leave && !batches_) ? 0 : (wins_[k] + .5) / (tries_[k] + 2);
        double at = chance() * all;
        for (int k = 0; k < kinds; ++k) if ((at -= p[k]) <= 0) return k;
        return 0;
    }
    // Tables joined by paths, spreading from one.
    std::vector<int> patch(int from, std::size_t most) {
        std::vector<int> on{from};
        for (std::size_t tries = 0; on.size() < most && tries < 4 * most; ++tries) {
            const auto& near = tables_[std::size_t(on[std::size_t(chance() * double(on.size()))])].near;
            if (near.empty()) continue;
            const int t = near[std::size_t(chance() * double(near.size()))];
            if (tables_[std::size_t(t)].weight > 0 && std::find(on.begin(), on.end(), t) == on.end()) on.push_back(t);
        }
        return on;
    }
    static void copy(State& to, const State& from, int table) {
        const auto at = from.find(table);
        if (at == from.end()) to.erase(table); else to[table] = at->second;
    }
    // Regions of another state in place of its own.
    void cross(State& to, const State& other, int regions) {
        for (int n = 0; n < regions; ++n) for (const int t : patch(some(order_), 12)) copy(to, other, t);
    }
    // One of an island's, the fitter the likelier; one seen once has to look better for it.
    const One& parent(const Island& i) {
        const One* chosen = nullptr;
        const auto worth = [&](const One& x) { return x.fit + .7 * noise() / std::sqrt(std::max(x.looks, .1)); };
        for (int n = 0; n < 3; ++n) {
            const auto& x = i.members[std::size_t(chance() * double(i.members.size()))];
            if (!chosen || worth(x) < worth(*chosen)) chosen = &x;
        }
        return *chosen;
    }
    // Settled again: from nothing, from the best with part of it undone, or from the best with regions of the others'.
    void restart(Island& i) {
        ++restarts_;
        i = {};
        broad(i);
        i.members = {{{}, best_.empty() ? 0 : 1., 1}};
        if (best_.empty() || chance() < .3) return;
        for (int n = 0; n < 3; ++n) {
            State to = best_;
            if (n) cross(to, parent(island_[std::size_t(chance() * islands)]).state, 12);
            else for (auto it = to.begin(); it != to.end();) it = chance() < .6 ? std::next(it) : to.erase(it);
            i.arrivals.push_back(std::move(to));
        }
    }
    // A delay is a number: it moves by a share of itself, either way, and is no longer than the table may wait.
    void move_delay(State& s, int table, double by) {
        const bool slow = tables_[std::size_t(table)].may_slow;
        auto& at = s[table];
        if (at.skip > 0) { at.skip = std::clamp(int(std::lround((at.skip + 1) * std::exp(by))) - 1, 0, 60); return; }
        const double now = at.mode == 3 && at.clock > 1 ? at.clock : Setting::frame;
        const auto workers = at.workers;
        double to = std::clamp(now * std::exp(by), least_delay, slow ? most_delay : double(Setting::frame));
        // A little slower than what comes in saves next to nothing and fills the queue, too slowly for a short window to see.
        if (to > Setting::frame && to * least_share < Setting::frame) to = Setting::frame;
        at = {3, 0, std::int32_t(to)};
        at.workers = workers;
    }
    void choose() {
        ++offer_;
        now_ = Now::candidate;
        job_ = Job::breed;
        arrived_ = false;
        if (order_.empty()) { trying_ = {}; return; }
        if (cover_graph_ && std::exchange(take_sweep_, !take_sweep_)) {
            const auto current = changes_from(best_, baseline_);
            while (!sweep_.empty()) {
                auto move = std::move(sweep_.front());
                sweep_.pop_front();
                if (move.kind < 0) {
                    auto workers = std::move(move.state);
                    move.state = best_;
                    for (const auto& [table, setting] : workers) move.state[table].workers = setting.workers;
                    move.kind = 0;
                } else move.state = with(best_, move.on, move.kind);
                if (changes_from(move.state, baseline_) == current) continue;
                trying_ = std::move(move);
                trying_sweep_ = true;
                lost_sweep_measurements_ = 0;
                sweep_delivery_failed_ = false;
                arrived_ = true;
                parent_ = 1;
                return;
            }
            finish();
            return;
        }
        auto& i = island_[at_];
        if (i.idle >= patience) restart(i);
        if (!i.arrivals.empty()) {
            trying_ = {std::move(i.arrivals.front()), 0, {}};
            i.arrivals.pop_front();
            arrived_ = true;
            parent_ = 1;
            return;
        }
        const auto normal = [&] { return std::normal_distribution<double>()(random_); };
        for (int n = 0; n < 50; ++n) {
            const auto& from = parent(i);
            parent_ = from.fit;
            Move m{from.state, 0, {}};
            const double how = chance();
            if (!holders_.empty() && chance() < .08) {   // more or fewer threads to one canvas's tick
                const int t = holders_[std::size_t(chance() * double(holders_.size()))];
                m.state[t].workers = shared[std::size_t(chance() * std::size(shared))];
                m.on = {};
                if (m.state == from.state) continue;
                trying_ = std::move(m);
                return;
            }
            if (!i.queue.empty() && how < .5) {
                auto group = std::move(i.queue.front());
                i.queue.pop_front();
                m.kind = group.kind; m.on = std::move(group.on);
                m.state = with(m.state, m.on, m.kind);
            } else if (how < .6 && !m.state.empty()) {
                // Some joined tables back as the graph had them: an earlier choice that is in the way is let go.
                auto it = m.state.begin();
                std::advance(it, std::ptrdiff_t(chance() * double(m.state.size())));
                for (const int t : patch(it->first, 1 + std::size_t(chance() * 4))) m.state.erase(t);
            } else if (how < .7) {
                // Two parents, the other often of another island.
                cross(m.state, parent(island_[chance() < .5 ? std::size_t(at_) : std::size_t(chance() * islands)]).state, 1 + int(chance() * 12));
            } else if (how < .8) {
                // Delays moved together: every one the state has, those of joined tables, or new ones.
                const double by = 1.2 * normal(), which = chance();
                std::vector<int> has;
                for (const auto& [t, x] : m.state) if (x.skip > 0 || x.clock > 1) has.push_back(t);
                if (has.empty() || which < .3) for (const int t : patch(some(order_), 1 + std::size_t(chance() * chance() * 8))) move_delay(m.state, t, by + .2 * normal());
                else if (which < .6) for (const int t : has) move_delay(m.state, t, by);
                else for (const int t : patch(has[std::size_t(chance() * double(has.size()))], 1 + std::size_t(chance() * 6))) move_delay(m.state, t, by + .2 * normal());
                m.kind = kinds - 1;
            } else if (how < .92) {
                // Joined tables together, alike or each its own way.
                const bool alike = chance() < .6;
                m.kind = some_kind();
                for (const int t : patch(some(order_), 2 + std::size_t(chance() * chance() * 6))) {
                    const int k = alike ? m.kind : some_kind();
                    if (!options[k].slower() || tables_[std::size_t(t)].may_slow) put(m.state, t, k);
                }
            } else {
                const int first = some(order_);
                m.kind = some_kind();
                std::vector<int> on{first};
                if (chance() < .4) on.insert(on.end(), tables_[std::size_t(first)].group.begin(), tables_[std::size_t(first)].group.end());
                for (int more = int(chance() * 6) - 2; more > 0; --more) on.push_back(some(order_));   // and any others, joined or not
                std::sort(on.begin(), on.end());
                on.erase(std::unique(on.begin(), on.end()), on.end());
                m.on = allowed(on, m.kind);
                heaviest(m.on);
                m.state = with(std::move(m.state), m.on, m.kind);
            }
            if (m.state == from.state) continue;
            trying_ = std::move(m);
            return;
        }
        trying_ = {parent(i).state, 0, {}};
    }
};
}  // namespace studio::graph_solver
