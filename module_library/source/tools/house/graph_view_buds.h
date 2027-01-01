#pragma once
// The head's buds (graph_view.cpp), the twin of the page's (include/nodus_graph_buds_page.h), by the same rules and numbers:
// a bud is a kit (kit_records.h), a group of tables compiled as one row for another instance, drawn only as far as the kit
// has really got: its mirrored branches and one stem once compiled here, the stem over to the other sphere as its source
// travels and is built there, in through that surface once laid, a root for each link that is really open, gold once
// handed over; a kit of this instance curls back into its own sphere and ends at its table beside the group. A group that could become a kit has a label and no bud. A unit that stands for its tables here is a whole
// bud made small, in a steel sphere; one of many tables, or across canvases, is a steel shell over the part of the sphere its
// tables are on, open where each of its cables goes through, the tables asleep inside. A copy of the whole instance is a bud of the whole sphere: the shell of another, a
// meridian for each row library done, closed when its canvas is written, tied by the link hosted for it, and round that
// instance's own sphere once its graph is seen.
#include "graph_view_model.h"

#include <algorithm>
#include <cctype>
#include <map>

namespace studio::graph_view {
using Ink3 = std::array<float, 3>;
inline constexpr Ink3 gold_ink{255 / 255.f, 196 / 255.f, 62 / 255.f}, steel_ink{191 / 255.f, 207 / 255.f, 224 / 255.f}, mint_ink{176 / 255.f, 240 / 255.f, 204 / 255.f},
                      into_ink{112 / 255.f, 200 / 255.f, 255 / 255.f}, away_ink{255 / 255.f, 164 / 255.f, 120 / 255.f};
inline constexpr int bud_steps = 14;

struct Strip { std::vector<V> pts; float b0{}, b1{}; Ink3 ink{}; float w0{}, w1{}; };
struct Bud {
    std::vector<int> tables;                // the tables it clones or stands for
    int unit_table{-1};                     // the table that stands for them, when it is a unit
    bool kit{}, hint{}, handed{}, copy{};
    float want{1};                          // how far it is drawn
    double moved[2]{};                      // tensors that have crossed its roots: out to it, and back
    Ink3 ink{};
    std::vector<Strip> strips;
    std::vector<V> lifted;                  // where each of a unit's tables stands once its bud is grown
    std::vector<std::pair<V, float>> dots;  // the mirrored tables, and when in the growth each comes
    V over{};                               // the way its stem stands
    std::array<float, 4> base{};            // the sphere it grows on
    float pack{.26f};                       // how small its branches are, in the ball
    V mid{}, seat{};                        // the middle of the full-sized bud; where it sits once small
    std::string name, key;
    bool unit{}, shell{};
};

inline V unit_of(V a) { return a * (1.f / length(a)); }
inline V bend(V a, V b, V c, V d, float u) { const float v = 1 - u; return a * (v * v * v) + b * (3 * u * v * v) + c * (3 * u * u * v) + d * (u * u * u); }

// A unit's bud flowers out of the shell. What its tables were joined to it keeps: every cable that comes to one of them from
// outside goes on from where it ends, thinner and thinner, like a tendril. Together they are its soil: they lie on the shell round
// it and crest at the radius of the unit test's sphere (soil_out). From a ring round the bud they rise to its ball, which stands
// clear of them with the tables in it. The ring is as wide as so many need side by side, and they come to it in the order they lie
// round it, so none crosses another. They reach out while the bud draws in (way 2 to 3).
inline constexpr float soil_out = .055f, ball_out = .15f, seat_out = soil_out + .05f + ball_out, strand_wide = .012f, two_pi = 6.2831853f;
struct Held { bool away; V p; };
struct Ground { V c, A; float R; };
inline float dot3(V a, V b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
inline float sway(float x) { x = std::clamp(x, 0.f, 1.f); return x * x * (3 - 2 * x); }
inline std::array<V, 2> across(V A) { const V side = unit_of(cross(A, std::fabs(A[2]) < .9f ? V{0, 0, 1} : V{1, 0, 0})); return {side, cross(A, side)}; }
inline float ring_of(std::size_t n) { return std::clamp(float(n) * strand_wide / two_pi, .2f, .6f); }
// Once it runs, most of them hang on the unit's own table, each at the contact of the table inside whose cable it was.
inline std::vector<Held> held_by(const Reading& g, const Shape& shape, const Reading::Unit& group) {
    std::vector<Held> out;
    const auto of = [&](int table, int contact) {
        if (table != group.unit) return std::find(group.tables.begin(), group.tables.end(), table) != group.tables.end() ? table : -1;             // -1: outside; -2: the unit's own tie
        const auto port = std::find_if(group.ports.begin(), group.ports.end(), [&](const auto& p) { return p.contact == contact; });
        return port != group.ports.end() ? port->table : -2;
    };
    for (const Path& e : g.paths) {
        const int a = of(e.a, e.from), b = of(e.b, e.to);
        if (a == -2 || b == -2 || (a < 0) == (b < 0) || out.size() >= 240) continue;
        out.push_back({a >= 0, shape.nodes[std::size_t(shape.leaf[std::size_t(std::max(a, b))])].p});
    }
    return out;
}
inline std::vector<Strip> tendrils_of(const std::vector<Held>& held, const Ball& ball, V A) {
    const auto [side, up] = across(A);
    const float n = float(held.size()), R = ring_of(held.size());
    const V seat = ball.c + A * (ball.r * (1 + seat_out));
    const auto way = [&, side = side, up = up](float q) { return side * std::cos(q) + up * std::sin(q); };
    struct End { bool away; V p; float far, q; };
    std::vector<End> ends;
    for (const Held& e : held) {
        const V f = e.p - ball.c, d = length(f) > 1e-4f ? unit_of(f) : A;
        ends.push_back({e.away, e.p, std::acos(std::clamp(dot3(d, A), -1.f, 1.f)), std::atan2(dot3(d, up), dot3(d, side))});
    }
    std::stable_sort(ends.begin(), ends.end(), [](const End& a, const End& b) { return a.q < b.q; });
    float sx = 0, sy = 0;
    for (std::size_t i = 0; i < ends.size(); ++i) { const float q = ends[i].q - two_pi * float(i) / n; sx += std::cos(q); sy += std::sin(q); }
    const float turn = std::atan2(sy, sx);
    std::vector<Strip> out;
    for (std::size_t i = 0; i < ends.size(); ++i) {
        const End& t = ends[i];
        float by = two_pi * float(i) / n + turn - t.q;
        by -= two_pi * std::round(by / two_pi);
        const float wide = t.far > R ? std::min(t.far, 4 * R) : t.far, high = soil_out * (.55f + .15f * float(i % 4));
        Strip s{{t.p}, 2.02f, 2.98f, t.away ? away_ink : into_ink, 1.7f, .35f};
        for (int k = 1; k <= 26; ++k) {
            const float f = float(k) / 26, r = t.far + (R - t.far) * f, span = wide - R, q = t.q + by * sway((wide - r) / (span != 0 ? span : 1e-6f));
            s.pts.push_back(ball.c + (A * std::cos(r) + way(q) * std::sin(r)) * (ball.r * (1 + high * sway(f * 5))));
        }
        const std::array<float, 3> leans{.35f, .8f, -.1f};
        const float lean = leans[i % 3];
        const V S = s.pts[26], round = way(t.q + by), L = seat + (round * std::cos(lean) - A * std::sin(lean)) * (ball.r * ball_out);
        const V k1 = S + round * (ball.r * .03f) + A * (ball.r * .05f), k2 = L + (L - seat) * .5f;
        for (int k = 1; k <= 10; ++k) s.pts.push_back(bend(S, k1, k2, L, float(k) / 10));
        out.push_back(std::move(s));
    }
    return out;
}
// Where a unit's bud stands: over its tables, or as near as leaves the ones before it their ground.
inline V ground_for(V A, std::size_t n, const Ball& ball, std::vector<Ground>& taken) {
    const float R = std::max(ring_of(n) + .02f, .16f);
    for (int k = 0; k < 40; ++k) {
        bool moved = false;
        for (const Ground& o : taken) {
            if (o.c != ball.c) continue;
            const float c = std::clamp(dot3(A, o.A), -1.f, 1.f), need = R + o.R - std::acos(c);
            if (need <= 1e-4f) continue;
            const V off = A - o.A * c, w = std::sqrt(dot3(off, off)) > 1e-4f ? unit_of(off) : across(A)[0];
            A = unit_of(A * std::cos(need) + unit_of(w - A * dot3(w, A)) * std::sin(need));
            moved = true;
        }
        if (!moved) break;
    }
    taken.push_back({ball.c, A, R});
    return A;
}

// One bud's strips. `ball` is the sphere it grows on, `bed` the one it roots in or null.
inline std::string kit_words(const Reading::Kit& k, int n, const std::string& to_name) {
    const std::string to = to_name.empty() ? "the other instance" : to_name, kit = "kit of " + std::to_string(n);
    // A root is one link: an input, an output, or both.
    std::map<int, std::array<bool, 3>> roots;
    for (const auto& e : k.ends) { auto& r = roots.try_emplace(e.root, std::array<bool, 3>{true, false, false}).first->second; r[0] = r[0] && e.up; r[e.out ? 2 : 1] = true; }
    int up = 0, both = 0, into = 0, away = 0;
    for (const auto& [_, r] : roots) { up += r[0]; (r[1] && r[2] ? both : r[1] ? into : away) += 1; }
    std::string ways;
    for (const auto& [count, word] : {std::pair{both, " both ways"}, std::pair{into, " in"}, std::pair{away, " out"}}) if (count) ways += (ways.empty() ? "" : ", ") + std::to_string(count) + word;
    if (k.handed) return std::to_string(n) + (k.local ? " tables running as one here" : " tables running on " + to);
    // A kit carried whole takes its row libraries' sources with it: how many are packed here, and built there, so far.
    if (k.parts && k.stage < 4 && !k.lifted)
        return kit + (k.packed < k.parts ? ": " + std::to_string(k.packed) + " of " + std::to_string(k.parts) + " row sources packed" + (k.built ? ", " + std::to_string(k.built) + " built on " + to : std::string())
                                         : ": " + std::to_string(k.built) + " of " + std::to_string(k.parts) + " rows built on " + to);
    if (k.stage == 5) return kit + " refused" + (k.parts ? " with " + std::to_string(k.built) + " of " + std::to_string(k.parts) + " rows built" : std::string()) + (k.said.empty() ? "" : ": " + k.said.substr(0, 160));
    if (k.lifted || k.stage == 6) return kit + " taken back";
    if (k.stage == 4 && k.local) return kit + " laid here, beside them";
    if (k.stage == 4) return kit + " laid on " + to + (roots.empty() ? ", no roots needed" : ", " + std::to_string(up) + " of " + std::to_string(roots.size()) + (roots.size() > 1 ? " roots" : " root") + " linked (" + ways + ")");
    if (k.stage == 3) return kit + " built on " + to;
    if (k.stage == 2) return kit + ": source on its way to " + to;
    return kit + " compiled here";
}

inline Bud bud_of(const Reading& g, const Shape& shape, const Reading::Unit& group, const Reading::Kit* kit, const Ball& ball, const Ball* bed, const std::string& to_name, std::vector<Ground>& taken) {
    Bud out;
    out.tables = group.tables; out.unit_table = group.unit; out.unit = group.unit >= 0; out.key = group.key(); out.kit = kit != nullptr; out.handed = kit && kit->handed;
    const int n = int(group.tables.size());
    const Ink3 ink = out.unit ? steel_ink : out.handed ? steel_ink : kit && kit->stage == 5 ? Ink3{.59f, .59f, .63f} : mint_ink;
    out.ink = ink;
    const auto at = [&](V d, float h) { return ball.c + d * (ball.r * (1 + h)); };
    const auto strip = [&](V a, V b, V c, V d, float b0, float b1, Ink3 col, float w0, float w1, int m = bud_steps) {
        Strip s{{}, b0, b1, col, w0, w1};
        for (int i = 0; i <= m; ++i) s.pts.push_back(bend(a, b, c, d, float(i) / float(m)));
        out.strips.push_back(std::move(s));
    };
    const float high = .2f + .26f * std::sqrt(std::min(1.f, float(n) / 12));
    struct Knot { V d{}, p{}; int n{1}; float h{.05f}, when{}; };
    std::vector<Knot> knots, leaves;
    for (int i = 0; i < n; ++i) {
        Knot x;
        x.d = unit_of(shape.nodes[std::size_t(shape.leaf[std::size_t(group.tables[std::size_t(i)])])].p - ball.c);
        x.when = .06f + .8f * float(i) / float(n);
        x.p = at(x.d, x.h);
        const V foot = at(x.d, 0);
        strip(foot, foot, x.p, x.p, x.when - .05f, x.when, ink, 1.1f, 1.1f);   // the table's own thread to its mirrored self
        out.dots.emplace_back(x.p, x.when);
        knots.push_back(x);
    }
    leaves = knots;
    // Branch by branch, the nearest two at a time, up to one stem.
    while (knots.size() > 1) {
        float best = 9;
        std::size_t bi = 0, bj = 1;
        for (std::size_t i = 0; i < knots.size(); ++i)
            for (std::size_t j = i + 1; j < knots.size(); ++j)
                if (const V d = knots[i].d - knots[j].d; std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) < best) { best = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]); bi = i; bj = j; }
        const Knot a = knots[bi], b = knots[bj];
        Knot c;
        c.d = unit_of(a.d * float(a.n) + b.d * float(b.n)); c.n = a.n + b.n; c.when = std::max(a.when, b.when) + .07f;
        const float share = float(c.n - 1) / float(std::max(1, n - 1));
        c.h = std::max(a.h, b.h) + .02f + (high - .05f) * std::pow(share, .7f) * .5f;
        c.h = std::max(c.h, .05f + (high - .05f) * std::pow(share, .6f));
        c.p = at(c.d, c.h);
        for (const Knot& x : {a, b})
            strip(x.p, at(x.d, x.h + (c.h - x.h) * .6f), at(c.d, c.h - (c.h - x.h) * .35f), c.p, x.when, c.when, ink, 1 + .55f * std::sqrt(float(x.n)), 1 + .55f * std::sqrt(float(c.n)));
        knots.erase(knots.begin() + std::ptrdiff_t(bj)); knots.erase(knots.begin() + std::ptrdiff_t(bi));
        knots.push_back(c);
    }
    const Knot top = knots[0];
    const V A = top.d, T = top.p, side = unit_of(cross(A, std::fabs(A[2]) < .9f ? V{0, 0, 1} : V{1, 0, 0})), up = cross(A, side);
    const float fit = .62f / top.when;
    for (auto& s : out.strips) { s.b0 *= fit; s.b1 *= fit; }
    for (auto& d : out.dots) d.second *= fit;
    // Every cable the kit has with the rest, one for each of its ports: a strand from its table up to the stem's foot. One
    // way in and out closes; more stand open.
    struct Cut { int leaf; bool leaves, up; int root; };
    std::vector<Cut> who;
    if (kit)
        for (const auto& e : kit->ends)
            if (const auto f = std::find(group.tables.begin(), group.tables.end(), e.table); f != group.tables.end()) who.push_back({int(f - group.tables.begin()), e.out, e.up, e.root});
    const bool clean = who.size() <= 2;
    const float ring = clean ? 0.f : ball.r * (.035f + .0022f * float(who.size())), pi = 3.1415927f;
    const V foot = T + A * (ball.r * .03f);
    std::vector<Ink3> mouth;
    for (std::size_t i = 0; i < who.size(); ++i) {
        const auto& x = leaves[std::size_t(who[i].leaf)];
        const float q = 2 * pi * float(i) / float(who.size());
        const V o = foot + side * (ring * std::cos(q)) + up * (ring * std::sin(q));
        const Ink3 col = who[i].leaves ? away_ink : into_ink;
        mouth.push_back(col);
        strip(x.p, at(x.d, top.h * .8f), o - A * (ball.r * top.h * .3f), o, .56f, .7f, col, 1.2f, 1.2f);
    }
    const auto circle = [&](V mid, V x, V y, float R, float b0, float b1, Ink3 col, float wide, int m) {
        const float f = .5523f * R;
        const auto P = [&](float q, float l) { return mid + x * (R * std::cos(q) - l * std::sin(q)) + y * (R * std::sin(q) + l * std::cos(q)); };
        for (int k = 0; k < 4; ++k) { const float c = float(k) * pi / 2; strip(P(c, 0), P(c, f), P(c + pi / 2, -f), P(c + pi / 2, 0), b0, b1, col, wide, wide, m); }
    };
    if (!clean) circle(foot, side, up, ring, .66f, .7f, ink, 1.6f, 6);
    if (bed) {   // over to the other sphere, landing at its own angle, and in through its surface
        const V over = unit_of(ball.c - bed->c), lean = unit_of(over + V{0, 0, .75f} + cross({0, 0, 1}, over) * .45f), L = bed->c + lean * bed->r;
        const float k = .3f * length(L - T), w = 2 + .4f * std::sqrt(float(n));
        strip(T, T + A * k, L + lean * k, L, .7f, .88f, ink, w, w, 28);
        const V s2 = unit_of(cross(lean, {.3f, .9f, .2f})), u2 = cross(lean, s2), end = L - lean * (bed->r * .12f);
        strip(L, L, end, end, .86f, .9f, ink, w, 1.4f);
        // Each root a link of its own, drawn once it is open, ending at the kit's table over there: one strand in for an
        // input it carries, one out for an output, side by side when it carries both. A unit that is not a kit has the one.
        struct Root { bool up{true}, into{}, away{}; };
        std::map<int, Root> by;
        for (const Cut& c : who) { auto& r = by[c.root]; r.up = r.up && c.up; (c.leaves ? r.away : r.into) = true; }
        std::vector<Root> roots;
        for (const auto& [_, r] : by) if (roots.size() < 10) roots.push_back(r);
        if (!kit) roots.assign(1, Root{});
        for (std::size_t i = 0; i < roots.size(); ++i) {
            if (!roots[i].up) continue;
            const float q = 2 * pi * float(i) / float(roots.size()) + .4f, fan = roots.size() > 1 ? 1.f : 0.f;
            const V away = s2 * std::cos(q) + u2 * std::sin(q), beside = cross(lean, away);
            const auto lay = [&](Ink3 col, float s) {
                const V o = beside * (bed->r * .016f * s);
                strip(L - lean * (bed->r * .04f) + o, L - lean * (bed->r * .12f) + away * (bed->r * .16f * fan) + o, L - lean * (bed->r * .34f) + away * (bed->r * .26f * fan) + o, bed->to + o, .88f, 1, col, 1.7f, .8f);
            };
            if (roots[i].into && roots[i].away) { lay(into_ink, 1); lay(away_ink, -1); } else lay(roots[i].into ? into_ink : roots[i].away ? away_ink : ink, 0);
        }
    } else if (kit && kit->local && kit->table >= 0) {   // a kit of this instance: the stem curls back in through its own sphere's surface, to the kit's table
        const V tp = shape.nodes[std::size_t(shape.leaf[std::size_t(kit->table)])].p, d = unit_of(tp - ball.c), L = ball.c + d * ball.r;
        const float k = .3f * length(L - T), w = 2 + .4f * std::sqrt(float(n));
        strip(T, T + A * k, L + d * k, L, .7f, .88f, ink, w, w, 28);
        strip(L, L - d * (ball.r * .05f), tp + d * (ball.r * .05f), tp, .86f, 1, ink, w, .8f);
    } else strip(T, T + A * (ball.r * .03f), T + A * (ball.r * .05f), T + A * (ball.r * (clean ? .09f : .05f)), .7f, 1, ink, 1.6f + .5f * std::sqrt(float(n)), clean ? .6f : 1.6f);
    const std::vector<Held> held = out.unit ? held_by(g, shape, group) : std::vector<Held>{};
    const V over = out.unit ? ground_for(A, held.size(), ball, taken) : A;
    out.mid = at(A, top.h * .55f); out.seat = at(over, out.unit ? seat_out : .17f);
    out.over = over; out.base = {ball.c[0], ball.c[1], ball.c[2], ball.r};
    if (out.unit) {
        for (const Knot& x : leaves) { const V o = x.p - out.mid; out.pack = std::min(out.pack, ball.r * ball_out * .82f / std::max(1e-6f, std::sqrt(dot3(o, o)))); }
        for (const Knot& x : leaves) out.lifted.push_back(out.seat + (x.p - out.mid) * out.pack);
    }
    if (out.unit) {
        circle(out.seat, A, side, ball.r * ball_out, 2, 2, steel_ink, 2.2f, 8);
        circle(out.seat, side, up, ball.r * ball_out, 2, 2, steel_ink, 2.2f, 8);
        circle(out.seat, up, A, ball.r * ball_out, 2, 2, steel_ink, 2.2f, 8);
        // The table that stands for them, tied to it.
        const V u = shape.nodes[std::size_t(shape.leaf[std::size_t(group.unit)])].p, d = unit_of(u - ball.c);
        strip(u, at(d, .1f), out.seat + (at(d, .1f) - out.seat) * .5f, out.seat, 2, 2, steel_ink, 1.2f, 1.2f);
        for (Strip& s : tendrils_of(held, ball, over)) out.strips.push_back(std::move(s));
    }
    if (kit) {
        out.name = kit_words(*kit, n, to_name);
        out.want = kit->stage == 4 ? 1.f : kit->parts ? (kit->packed < kit->parts ? .04f + .58f * float(kit->packed) / float(kit->parts) : .7f + .26f * float(kit->built) / float(kit->parts))
                 : kit->stage == 3 ? .88f : kit->stage == 2 ? .79f : .7f;
        for (const auto& e : kit->ends) out.moved[e.out ? 1 : 0] += e.moved;
    } else out.name = std::to_string(n) + (group.to.empty() ? " tables as one" : " handed to " + group.to);
    return out;
}

inline std::string copy_words(const Reading::Copy& c) {
    const std::string w = "copy " + c.name, of = std::to_string(c.built) + " of " + std::to_string(c.rows) + " row libraries built from source";
    if (c.stage == 6) return w + " refused" + (c.said.empty() ? "" : ": " + c.said.substr(0, 70));
    if (c.stage == 7) return w + ": its process ended";
    if (c.stage == 5) return w + " runs as an instance of its own (" + (c.child ? "child process" + (c.pid ? " " + std::to_string(c.pid) : "") : std::string("independent process")) + "; " + of + ")";
    if (c.stage == 4) return w + " has dialled in";
    if (c.stage == 3) return w + " started as a child" + (c.pid ? " (process " + std::to_string(c.pid) + ")" : "");
    if (c.stage == 2) return w + " written, " + of + "; it waits to be started";
    return w + ": " + std::to_string(c.done) + " of " + std::to_string(c.rows) + " row libraries done";
}

// A whole-instance copy's bud. `bed` is its own sphere once it is seen as an instance; until then its shell hangs off this
// one towards `away`, in the plane the spheres lie in.
inline Bud copy_bud(const Reading::Copy& c, const Ball& ball, const Ball* bed, V away) {
    Bud out;
    out.copy = out.hint = true; out.key = "copy:" + c.name; out.name = copy_words(c);
    out.ink = c.stage >= 6 ? Ink3{.59f, .59f, .63f} : mint_ink;
    out.want = c.stage == 5 ? 1.f : c.stage == 4 ? .85f : c.stage == 3 || c.stage == 7 ? .7f : c.stage == 2 ? .62f : .1f + .45f * (c.rows ? std::min(1.f, float(c.done) / float(c.rows)) : 0.f);
    const float pi = 3.1415927f;
    const auto strip = [&](V a, V b, V cc, V d, float b0, float b1, Ink3 col, float w, int m) {
        Strip s{{}, b0, b1, col, w, w};
        for (int i = 0; i <= m; ++i) s.pts.push_back(bend(a, b, cc, d, float(i) / float(m)));
        out.strips.push_back(std::move(s));
    };
    const V D = bed ? unit_of(bed->c - ball.c) : away;
    const float R = bed ? bed->r * 1.04f : ball.r * .34f, f = .5523f * R;
    const V C = bed ? bed->c : ball.c + D * (ball.r + R * 1.3f), side = unit_of(cross(D, std::fabs(D[2]) < .9f ? V{0, 0, 1} : V{1, 0, 0})), up = cross(D, side);
    const V P = ball.c + D * ball.r, landing = C - D * R;
    const float k = .3f * length(landing - P);
    // A circle of the shell through x and y, begun at -x (where the tie lands when x is the way over), a quarter at a time.
    const auto circle = [&](V x, V y, float b0, float b1, Ink3 col, float w) {
        const auto Q = [&](float q, float l) { return C + x * (R * std::cos(q) - l * std::sin(q)) + y * (R * std::sin(q) + l * std::cos(q)); };
        for (int j = 0; j < 4; ++j) { const float q = pi + float(j) * pi / 2; strip(Q(q, 0), Q(q, f), Q(q + pi / 2, -f), Q(q + pi / 2, 0), b0 + (b1 - b0) * float(j) / 4, b0 + (b1 - b0) * float(j + 1) / 4, col, w, 10); }
    };
    strip(P, P + D * k, landing - D * k, landing, 0, .1f, out.ink, 1.5f, 20);                           // the link hosted for it: there from the start
    const int M = std::clamp(c.rows ? c.rows : 3, 3, 12);
    for (int i = 0; i < M; ++i) { const float a = pi * float(i) / float(M); circle(D, side * std::cos(a) + up * std::sin(a), .1f + .45f * float(i) / float(M), .1f + .45f * float(i + 1) / float(M), out.ink, 1.2f); }   // a meridian a library
    circle(side, up, .56f, .62f, out.ink, 1.7f);                                                        // written: the shell closes
    const V by = side * (ball.r * .014f);
    strip(P + by, P + D * k + by, landing - D * k + by, landing + by, .62f, .7f, out.ink, 1.5f, 20);    // started: its process holds the other end
    strip(P - by, P + D * k - by, landing - D * k - by, landing - by, .7f, .85f, into_ink, 1.5f, 20);   // dialled in
    circle(unit_of(D + up), side, .85f, 1, into_ink, 1.5f);                                             // seen: an instance of its own
    out.mid = out.seat = C + up * (R * 1.18f);
    return out;
}

// A unit's shell. The sphere's band is taken as a grid; the cells its tables lie on are the part it covers. Its rim is where
// those end, and lighter ribs go over them, round and across.
inline Bud shell_of(const Shape& shape, const Reading::Unit& group, const Ball& ball) {
    constexpr int nl = nodus_shell_longitudes, nb = nodus_shell_latitudes;
    constexpr float l0 = -1.5707963f, dl = 6.2831853f / nl;
    const float latitude = ball.slice_band > 0 ? ball.slice_band : band, db = 2 * latitude / nb;
    Bud out;
    out.tables = group.tables; out.unit_table = group.unit; out.unit = out.shell = true; out.key = group.key(); out.ink = steel_ink;
    out.name = std::to_string(group.tables.size()) + " tables run as one row, asleep inside";
    if (group.forming) {
        out.want = group.forming >= 3 ? .8f : group.forming == 2 ? .5f : .2f;
        out.name = group.now + ", " + (group.seconds < 60 ? std::to_string(group.seconds) + " s" : std::to_string(group.seconds / 60) + " min " + std::to_string(group.seconds % 60) + " s");
    }
    const float R = ball.r * (1 + shell_out);
    const auto put = [&](float l, float b) { return ball.c + V{std::cos(b) * std::cos(l), std::cos(b) * std::sin(l), std::sin(b)} * R; };
    std::vector<unsigned char> on(nl * nb, 0);
    for (const auto* list : {&group.tables, &group.holders}) for (const int t : *list) {
        const auto& x = shape.nodes[std::size_t(shape.leaf[std::size_t(t)])].box;
        nodus_graph_shell_mark(on.data(), x[0], x[1], x[2], x[3], latitude);
    }
    const auto has = [&](int i, int j) { return j >= 0 && j < nb && on[std::size_t(((i + nl) % nl) * nb + j)]; };
    const auto line = [&](std::vector<V> pts, float f0, float f1, Ink3 ink, float w) { out.strips.push_back({std::move(pts), .05f + .8f * f0, .05f + .8f * f1, ink, w, w}); };
    const Ink3 dim{steel_ink[0] * .72f, steel_ink[1] * .72f, steel_ink[2] * .72f};
    // kind: 0 nothing here, 1 a rib, 2 the rim. Runs of one kind are one strip.
    const auto runs = [&](int n, const auto& kind, const auto& at, const auto& f) {
        for (int i = 0; i < n;) {
            const int k = kind(i);
            if (!k) { ++i; continue; }
            int e = i + 1;
            while (e < n && kind(e) == k && e - i < 30) ++e;
            std::vector<V> pts;
            for (int q = i; q <= e; ++q) pts.push_back(at(q));
            if (pts.size() < 3) pts.insert(pts.begin() + 1, (pts[0] + pts[1]) * .5f);
            line(std::move(pts), f(i), f(e), k == 2 ? steel_ink : dim, k == 2 ? 2.6f : 1.f);
            i = e;
        }
    };
    for (int j = 0; j <= nb; ++j)
        runs(nl, [&](int i) { return has(i, j - 1) != has(i, j) ? 2 : has(i, j) && j % 3 == 0 ? 1 : 0; }, [&](int i) { return put(l0 + float(i) * dl, -latitude + float(j) * db); }, [](int i) { return float(i) / nl; });
    for (int i = 0; i < nl; ++i)
        runs(nb, [&](int j) { return has(i - 1, j) != has(i, j) ? 2 : has(i, j) && i % 5 == 0 ? 1 : 0; }, [&](int j) { return put(l0 + float(i) * dl, -latitude + float(j) * db); }, [&](int) { return float(i) / nl; });
    // Its openings, one a cable: into it, out of it.
    for (const auto& p : group.ports) {
        const V at = shape.opening(p.table), d = unit_of(at - ball.c), side = unit_of(cross(d, std::fabs(d[2]) < .9f ? V{0, 0, 1} : V{1, 0, 0})), up = cross(d, side);
        std::vector<V> pts;
        for (int k = 0; k <= 8; ++k) pts.push_back(at + side * (ball.r * .012f * std::cos(float(k) * .7853982f)) + up * (ball.r * .012f * std::sin(float(k) * .7853982f)));
        line(std::move(pts), 1.02f, 1.18f, p.out ? away_ink : into_ink, 1.8f);
    }
    // The one table that runs, tied to the shell where that is nearest.
    const V u = group.unit < 0 ? ball.c + V{0, 0, ball.r} : shape.nodes[std::size_t(shape.leaf[std::size_t(group.unit)])].p, du = unit_of(u - ball.c);
    V near_at = ball.c + du * R;
    float best = -2;
    for (int i = 0; i < nl; ++i) for (int j = 0; j < nb; ++j) if (on[std::size_t(i * nb + j)]) {
        const V q = put(l0 + (float(i) + .5f) * dl, -latitude + (float(j) + .5f) * db), c = unit_of(q - ball.c);
        if (const float dot = c[0] * du[0] + c[1] * du[1] + c[2] * du[2]; dot > best) { best = dot; near_at = q; }
    }
    const V lift = ball.c + du * (R * 1.02f);
    std::vector<V> tie;
    for (int k = 0; k <= bud_steps; ++k) tie.push_back(bend(u, lift, lift, near_at, float(k) / bud_steps));
    if (group.unit >= 0) line(std::move(tie), .95f, 1.18f, steel_ink, 2.2f);
    out.mid = out.seat = ball.c + unit_of(near_at - ball.c) * (R * 1.03f);
    return out;
}

// Each kit's bud, rooting in the sphere of the instance it is for, at its own table there once that is laid; each unit's;
// and for a group that could become a kit, its label.
inline std::vector<Bud> buds_of(const Reading& g, const Shape& shape) {
    std::vector<Bud> out;
    std::vector<Ground> taken;
    const auto same = [](const std::string& a, const std::string& b) {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y)); });
    };
    auto balls = shape.balls;
    for (std::size_t t = 0; t < g.tables.size(); ++t) {
        const auto k = std::size_t(g.tables[t].inst);
        if (!k || k >= balls.size() || balls[k].worker || g.tables[t].rows.find("nodus.row.worker") == std::string::npos) continue;
        balls[k].worker = true; balls[k].to = shape.nodes[std::size_t(shape.leaf[t])].p;
    }
    const auto named = [&](const std::string& to) -> std::size_t {
        for (std::size_t k = 0; k < g.joined.size() && !to.empty(); ++k) if (g.joined[k].link == to || same(g.joined[k].name, to)) return k + 1;
        return 0;
    };
    std::vector<std::string> had;
    for (const auto& kit : g.kits) {
        if (kit.inst) continue;                      // another instance's own: its bud would root where this reading does not see
        Reading::Unit as;
        as.tables = kit.tables;
        had.push_back(as.key());
        const std::size_t i = named(kit.peer);
        Ball bed{};
        bool there = false;
        if (i && i < balls.size()) {
            bed = balls[i]; there = bed.worker;
            for (std::size_t t = 0; t < g.tables.size(); ++t)
                if (std::size_t(g.tables[t].inst) == i && g.tables[t].name.ends_with("kit " + kit.name)) { bed.to = shape.nodes[std::size_t(shape.leaf[t])].p; there = true; }
        }
        out.push_back(bud_of(g, shape, as, &kit, balls[0], there ? &bed : nullptr, i ? g.joined[i - 1].name : std::string(), taken));
    }
    for (const auto& group : g.groups) {
        if (std::find(had.begin(), had.end(), group.key()) != had.end()) continue;
        // A fitted group belongs to its member's band, even when the
        // transport and the clock still belong to the outer instance.
        const int table = !group.tables.empty() ? group.tables.front()
                        : !group.holders.empty() ? group.holders.front() : group.unit;
        const std::size_t at = table >= 0 ? std::size_t(shape.nodes[std::size_t(shape.leaf[std::size_t(table)])].on)
                                         : std::min(std::size_t(group.inst), balls.size() - 1);
        if (group.shell || group.forming) { out.push_back(shell_of(shape, group, balls[at])); continue; }
        if (group.unit >= 0) {
            const std::size_t i = named(group.to);
            out.push_back(bud_of(g, shape, group, nullptr, balls[at], i && i < balls.size() && i != at && balls[i].worker ? &balls[i] : nullptr, {}, taken));
            continue;
        }
        Bud hint;
        hint.tables = group.tables; hint.key = group.key(); hint.hint = true; hint.ink = mint_ink; hint.want = 0;
        V d{};
        for (const int t : group.tables) d = d + unit_of(shape.nodes[std::size_t(shape.leaf[std::size_t(t)])].p - balls[at].c);
        hint.mid = hint.seat = balls[at].c + unit_of(d) * (balls[at].r * 1.07f);
        hint.name = std::to_string(group.tables.size()) + (group.moving > 0 ? " tables would do as one" : " tables could be one, idle now");
        out.push_back(std::move(hint));
    }
    // An unseen copy hangs away from the other spheres, each a turn further round.
    V clear{};
    for (std::size_t i = 1; i < balls.size() && i <= g.joined.size(); ++i) clear = clear + unit_of(balls[0].c - balls[i].c);
    const float lean = length(clear) > .2f ? std::atan2(clear[1], clear[0]) : .67f;
    int unseen = 0;
    for (const auto& c : g.copies) {
        const std::size_t i = c.stage == 5 ? named(c.name) : 0;
        const bool seen = i && i < balls.size();
        const float q = lean + .9f * float(seen ? 0 : unseen++);
        out.push_back(copy_bud(c, balls[0], seen ? &balls[i] : nullptr, V{std::cos(q), std::sin(q), 0}));
    }
    return out;
}
}  // namespace studio::graph_view
