#pragma once
// The search the graph solver row (graph_solver.cpp) makes for the run settings that make a running graph fastest:
// each table's run mode, the ticks it skips and the clock it keeps when Free. A cable's declared delay is not tuned:
// it is the number of packets seeding a loop, and another number is another result (docs/INDEPENDENT_TABLE_MODE.md).
//
// Nothing here talks to a graph. `next` names a state to measure, `measured` takes what it gave; the caller applies it.
#include "graph_policy.h"
#include "graph_view_model.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace studio::graph_solver {
using graph_view::Reading;
constexpr int leave = nodus::graph_policy::kLeave;

// One table's settings; `leave` keeps what the graph had.
struct Setting {
    std::int32_t mode = leave, skip = leave, clock = leave;
    auto operator<=>(const Setting&) const = default;
    // It may run less often than the frame. A Free clock of 1 is once a frame.
    bool slower() const { return skip > 0 || clock > 1; }
};
using State = std::map<int, Setting>;   // by table; a table not named is as the graph had it

struct Candidate {
    double weight = 0;      // its share of the work, how often it is tried
    bool may_slow = false;
    std::vector<int> group; // what it holds, when it holds canvases
    std::vector<int> near;  // the tables a path joins it to: where settings are likeliest to act on one another
};

struct Measure {
    double cost = 0;        // milliseconds a tick, with the charge for work off the tick
    double tick = 0;        // milliseconds a tick
    bool sound = true;      // everything that was delivered still is
    std::string why;        // what was not
};

// ---- the score ---------------------------------------------------------------------------------------------------------
constexpr double cpu_charge = .1;       // of a millisecond of table work anywhere: work moved off the tick is not free
constexpr double wait_charge = .5;      // milliseconds for each tick longer a path's packets lie in it: later is slower too
constexpr double least_share = .85;     // of the least a path carried, or a table ran, a tick before
constexpr double enough = 20;           // packets or runs in a window, for one path or table to be judged by itself

inline double tick_ms(const Reading& r) {
    double all = 0;
    for (const auto& t : r.tables) if (t.canvas == 0) all += t.seconds;
    return r.ticks > 0 ? 1e3 * all / r.ticks : 0;
}
// What the untouched graph does, over several windows: traffic comes in bursts, so each path and table has a range.
struct Usual {
    Reading all;                                            // the windows taken together
    std::vector<double> reads, refused, dropped, waits, runs;   // a tick: the least reads and runs, the most of the rest
};
inline double waited(const nodus::canvas_hook::PathReading& r) { return r.reads ? double(r.occupancy_sum) / double(r.reads) : 0; }   // ticks a packet lay there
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
inline Measure judge(const Reading& now, const Usual& before, const State& state) {
    Measure m;
    if (now.ticks <= 0 || before.all.ticks <= 0 || !now.same_graph(before.all)) { m.sound = false; m.why = "no ticks"; return m; }
    double work = 0;
    for (const auto& t : now.tables) if (t.kids.empty()) work += t.seconds;
    m.tick = tick_ms(now);
    m.cost = m.tick + cpu_charge * 1e3 * work / now.ticks;
    double few = 0, few_due = 0;
    const auto miss = [&](const std::string& what) { if (m.sound) m.why = what; m.sound = false; };
    for (std::size_t i = 0; i < now.paths.size(); ++i) {
        const auto& p = now.paths[i].r;
        const double due = before.reads[i] * now.ticks;
        const auto name = [&] { return now.tables[std::size_t(now.paths[i].a)].name + " -> " + now.tables[std::size_t(now.paths[i].b)].name; };
        if (due >= enough) {
            if (double(p.reads) < least_share * due) miss("fewer packets on " + name());
            m.cost += wait_charge * std::clamp(waited(p) - before.waits[i], 0., 20.);
        } else {
            const double mean = double(before.all.paths[i].r.reads) / before.all.ticks * now.ticks;
            few += std::min(double(p.reads), mean); few_due += mean;
        }
        // Refusals and losses a path had already are its own; new ones are the change's.
        const auto worse = [&](double a, double most) { return a > enough / 4 && a > 1.5 * most * now.ticks + 4; };
        if (worse(double(p.refused), before.refused[i]) || (!p.keep && worse(double(p.dropped), before.dropped[i]))) miss("packets refused on " + name());
    }
    if (few_due >= enough && few < .3 * few_due) miss("fewer of the rare packets");
    for (std::size_t t = 0; t < now.tables.size(); ++t) {
        const auto set = state.find(int(t));
        if (set != state.end() && set->second.slower()) continue;   // judged by what its paths carry
        const double due = std::min(before.runs[t], 1.) * now.ticks;
        if (due >= enough && double(now.tables[t].runs) < least_share * due) miss(now.tables[t].name + " runs less");
    }
    return m;
}
// What may be tried, from what the graph did untouched. The root canvas's own tables stay as they are: its tick is the
// yardstick, and its ports are how the solver is heard. A table is slowed only if every input of it carried something:
// one that is idle now may be a control nobody is touching, and slowing it would be felt only when somebody does.
inline std::vector<Candidate> candidates(const Reading& r) {
    std::vector<Candidate> out(r.tables.size());
    std::vector<int> ins(r.tables.size()), idle(r.tables.size()), outs(r.tables.size());
    for (const auto& p : r.paths) {
        ++ins[std::size_t(p.b)];
        if (!p.r.metered || !p.r.reads) ++idle[std::size_t(p.b)];
        if (p.r.reads) ++outs[std::size_t(p.a)];
        if (p.a != p.b) { out[std::size_t(p.a)].near.push_back(p.b); out[std::size_t(p.b)].near.push_back(p.a); }
    }
    double all = 1e-12;
    for (const auto& t : r.tables) if (t.kids.empty()) all += t.seconds;
    for (std::size_t t = r.tables.size(); t-- > 0;) {
        const auto& of = r.tables[t];
        if (of.canvas == 0) continue;
        auto& c = out[t];
        c.weight = std::sqrt(of.seconds / all) + 1e-3;
        c.may_slow = of.kids.empty() && ins[t] > 0 && !idle[t] && outs[t] > 0;
        for (const int kid : of.kids)
            for (std::size_t k = std::size_t(r.canvases[std::size_t(kid)]); k < r.tables.size() && r.tables[k].canvas == kid; ++k) {
                c.group.push_back(int(k));
                c.group.insert(c.group.end(), out[k].group.begin(), out[k].group.end());
            }
    }
    return out;
}

// ---- the search --------------------------------------------------------------------------------------------------------
// Settings in different places act on one another, so the best state is not reached by keeping whatever helped by itself.
// Several walks go on side by side, each from its own state. A walk changes joined tables together, takes its own
// changes back, and early on accepts a worse state; when it gets nowhere it starts again: from nothing, from the best
// with part of it undone, or from the best and another walk's state joined. The best is replaced only by a state that
// beat it in a duel, so the wandering costs it nothing.
//
// A state is measured between two readings of the one it is compared with, so a graph that drifts drifts for both.
class Search {
public:
    static constexpr Setting options[]{{1, 0, leave}, {3, 0, 1}, {0, 0, leave}, {2, 0, leave}, {3, 0, 0},
                                       {leave, 1, leave}, {leave, 3, leave}, {leave, 7, leave}, {3, 0, 33333}, {3, 0, 100000}};
    static constexpr int kinds = int(std::size(options)), walks = 4;
    static constexpr int greedy = 4, greedy_most = 6;   // Free as its ports allow keeps a core busy: never many at once

    Search(std::vector<Candidate> tables, std::uint64_t seed, State start = {}) : tables_(std::move(tables)), random_(seed) {
        for (std::size_t t = 0; t < tables_.size(); ++t) if (tables_[t].weight > 0) order_.push_back(int(t));
        heaviest(order_);
        for (auto& w : walk_) broad(w);
        if (!start.empty()) { walk_[0].state = std::move(start); walk_[0].fresh = true; }   // an earlier search's best has to prove itself again
        choose();
        now_ = Now::reference;
    }
    // The state to measure now.
    const State& next() const { return now_ == Now::reference ? against() : trying_.state; }
    bool on_reference() const { return now_ == Now::reference; }
    void measured(const Measure& m) {
        ++windows_;
        if (done_) return;
        if (now_ == Now::reference) {
            const double before = last_;
            last_ = m.cost;
            if (before > 0) { drift_.push_back(std::fabs(m.cost - before) / m.cost); if (drift_.size() > 40) drift_.pop_front(); }
            if (open_) pair((trial_cost_ - (before > 0 ? (before + m.cost) / 2 : m.cost)) / m.cost);
            if (!done_) now_ = Now::candidate;
            return;
        }
        // Traffic has its lulls: a state that looks much faster is not turned down for one of them.
        if (!m.sound && m.cost > 0 && m.cost < .9 * last_ && lulls_++ < 1) return;
        if (!m.sound) { why_ = m.why; settle(false); return; }
        // Plainly worse than the reference before it: no second look.
        const double worse = m.cost / last_ - 1;
        if (job_ == Job::walk && differences_.empty() && worse > 2 * noise() + 2 * heat()) { why_ = "slower"; settle(false); return; }
        trial_cost_ = m.cost;
        open_ = true;
        now_ = Now::reference;
    }
    // The time is up. The best first sheds what it does not need: groups of its settings are taken back, and stay so when
    // it is no slower without them. Then it is measured against the untouched graph, `pairs` times.
    void finish() {
        if (ending_) return;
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
    bool finishing() const { return ending_; }
    bool done() const { return done_; }
    const State& best() const { return best_; }
    double gain() const { return gain_; }           // the share of the untouched graph's cost saved, once done
    double doubt() const { return doubt_; }         // its standard error
    int tried() const { return tried_; }
    int kept() const { return kept_; }              // times the best was replaced
    int restarts() const { return restarts_; }
    int windows() const { return windows_; }
    const std::string& why() const { return why_; }
    double noise() const {                          // of one reading, as a share of it
        if (drift_.size() < 4) return .04;
        std::vector<double> d(drift_.begin(), drift_.end());
        std::nth_element(d.begin(), d.begin() + std::ptrdiff_t(d.size() / 2), d.end());
        return std::max(.003, d[d.size() / 2] / .954);   // the median of |a - b| for two normal readings
    }

private:
    enum class Now { reference, candidate };
    enum class Job { walk, enter, duel, shed, finish };   // a step of a walk; its new start; it against the best; the end
    struct Move { State state; int kind; std::vector<int> on; };
    struct Walk { State state; std::deque<Move> queue; int age = 0, idle = 0, turns = 0; bool fresh = false, risen = false; };
    static constexpr int pairs = 8, looks = 7, turn = 12, patience = 45, sheds = 160;
    std::vector<Candidate> tables_;
    std::vector<int> order_;
    std::mt19937_64 random_;
    State base_, best_;
    Walk walk_[walks];
    int at_{};
    Move trying_;
    Job job_ = Job::walk;
    Now now_ = Now::reference;
    bool open_{}, done_{}, ending_{};
    std::deque<std::vector<int>> shed_;
    int shed_until_{};
    double last_{}, trial_cost_{}, gain_{}, doubt_{};
    std::vector<double> differences_;
    std::deque<double> drift_;
    double wins_[kinds]{}, tries_[kinds]{};
    int tried_{}, kept_{}, windows_{}, restarts_{}, lulls_{};
    std::string why_;

    double chance() { return std::uniform_real_distribution<double>(0, 1)(random_); }
    const State& against() const { return job_ == Job::finish ? base_ : job_ == Job::walk ? walk_[at_].state : best_; }
    // How much worse a step may be and still be taken, as a share: less as the walk ages.
    double heat() const { return job_ == Job::walk ? .03 * std::exp(-walk_[at_].age / 40.) : 0; }
    void heaviest(std::vector<int>& of) const {
        std::stable_sort(of.begin(), of.end(), [&](int a, int b) { return tables_[std::size_t(a)].weight > tables_[std::size_t(b)].weight; });
    }
    std::vector<int> allowed(const std::vector<int>& of, int kind) const {
        std::vector<int> out;
        if (kind == greedy && of.size() > greedy_most) return out;
        for (const int t : of) if (tables_[std::size_t(t)].weight > 0 && (!options[kind].slower() || tables_[std::size_t(t)].may_slow)) out.push_back(t);
        return out;
    }
    void put(State& s, int table, int kind) const {
        auto& at = s[table];
        const auto& o = options[kind];
        if (o.mode != leave) { at.mode = o.mode; at.clock = o.clock; }
        if (o.skip != leave) at.skip = o.skip;
    }
    State with(State s, const std::vector<int>& on, int kind) const { for (const int t : on) put(s, t, kind); return s; }
    // Every table at once for each kind, in an order of the walk's own; one that fails goes on by halves.
    void broad(Walk& w) {
        for (int k = 0; k < kinds; ++k) if (auto all = allowed(order_, k); !all.empty()) w.queue.push_back({{}, k, std::move(all)});
        if (&w != &walk_[0]) std::shuffle(w.queue.begin(), w.queue.end(), random_);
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
            done_ = n >= pairs;
            return;
        }
        if (job_ == Job::shed) {
            // A hundredth slower is no slower, for one setting less to trust.
            const double spread = std::max(n > 1 ? e : 0, noise() * 1.22 / std::sqrt(double(n)));
            if (m > .01 + 2 * spread || n >= 6) settle(m < .01);
            else if (n >= 3 && m < .01 - spread) settle(true);
            return;
        }
        if (job_ == Job::enter) { settle(m < .5); return; }   // a new start need not be good, only not hopeless
        // Few differences understate their own spread: it is never taken as less than the readings' noise.
        e = std::max(e > 1e8 ? 0 : e, noise() * 1.22 / std::sqrt(double(n)));
        const bool duel = job_ == Job::duel;
        if (n >= (duel ? 3 : 2) && m < -(duel ? 2.6 : 1.6) * e) { settle(true); return; }
        if (m > (n >= 3 ? -.5 * e : duel ? e : 0.) || n >= looks) {
            why_ = "no faster";
            settle(!duel && chance() < std::exp(-std::max(m, 0.) / std::max(heat(), 1e-9)) && heat() > .002);
        }
    }
    void drop() { open_ = false; lulls_ = 0; differences_.clear(); last_ = 0; }
    void settle(bool yes) {
        auto& w = walk_[at_];
        double m = 0, e = 0;
        if (!differences_.empty()) mean(differences_, m, e);
        const bool faster = yes && m < 0;
        const auto job = job_;
        if (job == Job::finish) { why_ = why_.empty() ? "not sound" : why_; done_ = true; gain_ = 0; best_.clear(); return; }
        ++tried_;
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
        if (job == Job::duel) {
            w.risen = false;
            if (yes) { best_ = w.state; ++kept_; why_.clear(); }
        } else if (job == Job::enter) {
            w.fresh = false;
            if (yes) { w.state = trying_.state; w.risen = true; } else restart(w);
        } else {
            tries_[trying_.kind] += 1;
            ++w.age;
            w.idle = faster ? 0 : w.idle + 1;
            if (yes) { w.state = trying_.state; w.risen |= faster; wins_[trying_.kind] += faster; }
            else if (trying_.on.size() > 1 && w.queue.size() < 64) {
                auto [one, other] = halves(trying_.on);
                w.queue.push_back({{}, trying_.kind, std::move(one)});
                w.queue.push_back({{}, trying_.kind, std::move(other)});
                std::stable_sort(w.queue.begin(), w.queue.end(), [&](const Move& a, const Move& b) { return share(a) > share(b); });
            }
        }
        const State was = job == Job::walk && !yes ? w.state : State{{-1, {}}};
        choose();
        // The reading of the reference still stands when the next is compared with the same state.
        if (against() == was && last_ > 0) now_ = Now::candidate; else { last_ = 0; now_ = Now::reference; }
    }
    void shed() {
        if (!shed_until_) shed_until_ = windows_ + sheds;
        while (!shed_.empty() && windows_ < shed_until_) {
            Move m{best_, 0, std::move(shed_.front())};
            shed_.pop_front();
            for (const int t : m.on) m.state.erase(t);
            if (m.state.empty() || m.state == best_) { if (m.on.size() > 1) { auto [one, other] = halves(m.on); shed_.push_back(std::move(one)); shed_.push_back(std::move(other)); } continue; }
            job_ = Job::shed;
            trying_ = std::move(m);
            last_ = 0;
            now_ = Now::reference;
            return;
        }
        job_ = Job::finish;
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
        for (int k = 0; k < kinds; ++k) all += p[k] = (wins_[k] + .5) / (tries_[k] + 2);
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
    void restart(Walk& w) {
        ++restarts_;
        w = {};
        broad(w);
        w.fresh = true;
        const double how = chance();
        if (best_.empty() || how < .3) { w.fresh = false; return; }   // from nothing
        w.state = best_;
        if (how < .6) {
            const double keep = .3 + .5 * chance();
            for (auto it = w.state.begin(); it != w.state.end();) it = chance() < keep ? std::next(it) : w.state.erase(it);
        } else {   // regions of another walk's state in place of the best's
            const auto& other = walk_[std::size_t(chance() * walks)].state;
            if (other.empty() || order_.empty()) { w.state.clear(); w.fresh = false; return; }
            for (int n = 0; n < 12; ++n) for (const int t : patch(some(order_), 12)) copy(w.state, other, t);
        }
    }
    void choose() {
        now_ = Now::candidate;
        if (order_.empty()) { trying_ = {}; return; }
        auto* w = &walk_[at_];
        if (w->idle >= patience && !w->risen) restart(*w);
        if (++w->turns >= turn || w->fresh) {
            // At the end of its turn a walk that got better meets the best.
            if (w->fresh) { job_ = Job::enter; trying_ = {w->state, 0, {}}; return; }
            if (w->risen && w->state != best_) { job_ = Job::duel; trying_ = {w->state, 0, {}}; w->turns = turn; w->risen = false; return; }
            w->turns = 0; w->risen = false;
            at_ = (at_ + 1) % walks;
            w = &walk_[at_];
            if (w->fresh) { job_ = Job::enter; trying_ = {w->state, 0, {}}; return; }
        }
        job_ = Job::walk;
        for (int n = 0; n < 50; ++n) {
            Move m{w->state, 0, {}};
            const double how = chance();
            if (!w->queue.empty() && how < .6) {
                auto from = std::move(w->queue.front());
                w->queue.pop_front();
                m.kind = from.kind; m.on = std::move(from.on);
                m.state = with(w->state, m.on, m.kind);
            } else if (!w->state.empty() && how < .7) {
                // Some joined tables back as the graph had them: an earlier choice that is in the way is let go.
                auto it = w->state.begin();
                std::advance(it, std::ptrdiff_t(chance() * double(w->state.size())));
                for (const int t : patch(it->first, 1 + std::size_t(chance() * 4))) m.state.erase(t);
            } else if (how < .9) {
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
                m.state = with(w->state, m.on, m.kind);
            }
            if (m.state == w->state) continue;
            trying_ = std::move(m);
            return;
        }
        trying_ = {w->state, 0, {}};
    }
};
}  // namespace studio::graph_solver
