#pragma once
// The head's buds (graph_view.cpp), the twin of the page's (include/nodus_graph_buds_page.h), by the same rules and numbers:
// a group of tables that would do well as one is shown as its own branches mirrored in the sphere's surface, growing out
// table by table and closing to one stem. Cables that would be cut stand open in a ring round the stem's foot, the graft;
// with a machine linked, the best bud bends over to its sphere and roots there, one root an open cable. A unit that
// stands for its tables is the same bud made small, in a gold sphere.
#include "graph_view_model.h"

#include <cctype>

namespace studio::graph_view {
using Ink3 = std::array<float, 3>;
inline constexpr Ink3 gold_ink{255 / 255.f, 196 / 255.f, 62 / 255.f}, mint_ink{176 / 255.f, 240 / 255.f, 204 / 255.f},
                      into_ink{112 / 255.f, 200 / 255.f, 255 / 255.f}, away_ink{255 / 255.f, 164 / 255.f, 120 / 255.f};
inline constexpr int bud_steps = 14;

struct Strip { std::vector<V> pts; float b0{}, b1{}; Ink3 ink{}; float w0{}, w1{}; };
struct Bud {
    int group{};                            // which of the reading's
    std::vector<Strip> strips;
    std::vector<std::pair<V, float>> dots;  // the mirrored tables, and when in the growth each comes
    V mid{}, seat{};                        // the middle of the full-sized bud; where it sits once small
    std::string name, key;
    bool unit{};
};

inline V unit_of(V a) { return a * (1.f / length(a)); }
inline V bend(V a, V b, V c, V d, float u) { const float v = 1 - u; return a * (v * v * v) + b * (3 * u * v * v) + c * (3 * u * u * v) + d * (u * u * u); }

// One bud's strips. `ball` is the sphere it grows on, `bed` the one it roots in or null.
inline Bud bud_of(const Reading& g, const Shape& shape, int which, const Ball& ball, const Ball* bed) {
    const auto& group = g.groups[std::size_t(which)];
    Bud out;
    out.group = which; out.unit = group.unit >= 0; out.key = group.key();
    const int n = int(group.tables.size());
    const Ink3 ink = out.unit ? gold_ink : mint_ink;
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
    // Every cable that crosses the surface: a strand from its table up to the stem's foot. One quiet way in and out
    // closes; more stand open.
    struct Cut { int leaf; bool leaves; };
    std::vector<Cut> who;
    if (!out.unit)
        for (const auto& p : g.paths) {
            if (p.link || who.size() >= 24) continue;
            const auto in = [&](int t) { const auto f = std::find(group.tables.begin(), group.tables.end(), t); return f == group.tables.end() ? -1 : int(f - group.tables.begin()); };
            const int a = in(p.a), b = in(p.b);
            if ((a >= 0) != (b >= 0)) who.push_back({a >= 0 ? a : b, a >= 0});
        }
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
        // Each root an open cable, all of them ending at the table there that runs rows sent to it; a clean bud has the one.
        const int roots = clean ? 0 : int(std::min<std::size_t>(10, who.size()));
        for (int i = 0; i < std::max(roots, 1); ++i) {
            const float q = 2 * pi * float(i) / float(std::max(roots, 1)) + .4f, fan = roots > 1 ? 1.f : 0.f;
            const V away = s2 * std::cos(q) + u2 * std::sin(q);
            strip(L - lean * (bed->r * .04f), L - lean * (bed->r * .12f) + away * (bed->r * .16f * fan), L - lean * (bed->r * .34f) + away * (bed->r * .26f * fan), bed->to, .88f, 1, roots ? mouth[std::size_t(i)] : ink, 1.7f, .8f);
        }
    } else strip(T, T + A * (ball.r * .03f), T + A * (ball.r * .05f), T + A * (ball.r * (clean ? .09f : .05f)), .7f, 1, ink, 1.6f + .5f * std::sqrt(float(n)), clean ? .6f : 1.6f);
    out.mid = at(A, top.h * .55f); out.seat = at(A, .17f);
    if (out.unit) {
        circle(out.seat, A, side, ball.r * .15f, 2, 2, gold_ink, 2.2f, 8);
        circle(out.seat, side, up, ball.r * .15f, 2, 2, gold_ink, 2.2f, 8);
        circle(out.seat, up, A, ball.r * .15f, 2, 2, gold_ink, 2.2f, 8);
        // The table that stands for them, tied to it.
        const V u = shape.nodes[std::size_t(shape.leaf[std::size_t(group.unit)])].p, d = unit_of(u - ball.c);
        strip(u, at(d, .1f), out.seat + (at(d, .1f) - out.seat) * .5f, out.seat, 2, 2, gold_ink, 1.2f, 1.2f);
    }
    out.name = std::to_string(n) + (out.unit ? (group.to.empty() ? " tables as one" : " handed to " + group.to) : (group.moving > 0 ? " tables would do as one" : " tables could be one, idle now"));
    return out;
}

// Each group's bud; the best one here that is not yet a unit roots in the first linked machine that has a table to run rows
// sent to it (a row worker), at that table.
inline std::vector<Bud> buds_of(const Reading& g, const Shape& shape) {
    std::vector<Bud> out;
    const auto same = [](const std::string& a, const std::string& b) {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y)); });
    };
    bool rooted = false;
    auto balls = shape.balls;
    std::size_t able = 0;
    for (std::size_t t = 0; t < g.tables.size(); ++t) {
        const auto k = std::size_t(g.tables[t].inst);
        if (!k || k >= balls.size() || balls[k].worker || g.tables[t].rows.find("nodus.row.worker") == std::string::npos) continue;
        balls[k].worker = true; balls[k].to = shape.nodes[std::size_t(shape.leaf[t])].p;
    }
    for (std::size_t k = balls.size(); k-- > 1;) if (balls[k].worker) able = k;
    for (std::size_t i = 0; i < g.groups.size(); ++i) {
        const auto& group = g.groups[i];
        const std::size_t at = std::min(std::size_t(group.inst), balls.size() - 1);
        const Ball* bed = nullptr;
        if (group.unit >= 0 && !group.to.empty()) {
            std::size_t named = able;
            for (std::size_t k = 0; k < g.joined.size(); ++k) if (same(g.joined[k].name, group.to)) named = k + 1;
            if (named && named < balls.size()) bed = &balls[named];
        } else if (group.unit < 0 && at == 0 && !rooted && able) { bed = &balls[able]; rooted = true; }
        out.push_back(bud_of(g, shape, int(i), balls[at], bed && bed->worker && bed != &balls[at] ? bed : nullptr));
    }
    return out;
}
}  // namespace studio::graph_view
