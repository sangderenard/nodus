// A unit's bud keeps what its tables were joined to (graph_view_buds.h): each cable from outside goes on from the table it came
// to, thinner, over the shell and onto the bud's ball, which stands clear of the shell with the tables in it. With an argument the tendrils' points are printed, to hold against
// the page's (include/nodus_graph_buds_page.h).
#undef NDEBUG
#include <cassert>
#include <cstdio>

#include "graph_view_buds.h"

using namespace studio::graph_view;

int main(int argc, char**) {
    Reading g;
    g.canvases = {0};
    for (int i = 0; i < 24; ++i) { Table t; t.module = i; t.name = "table " + std::to_string(i); t.runs = 10; g.tables.push_back(t); }
    const auto cable = [&](int a, int b) { Path p; p.a = a; p.b = b; p.from = p.to = 20000 + int(g.paths.size()); p.canvas = 0; p.index = int(g.paths.size()); g.paths.push_back(p); };
    for (int i = 0; i + 1 < 24; ++i) cable(i, i + 1);
    for (int i = 0; i < 24; i += 3) cable(i, (i * 7 + 5) % 24);
    cable(20, 4);                                                 // the unit's own: its table has a tie of its own
    Reading::Unit unit;
    unit.tables = {3, 4, 5, 6}; unit.unit = 20;
    cable(9, 20); unit.ports.push_back({g.paths.back().to, 5, false});    // and two it took over from the tables inside
    cable(20, 11); unit.ports.push_back({g.paths.back().from, 3, true});
    g.groups = {unit};
    const Shape shape(g);
    const auto inside = [&](int t) { return t >= 3 && t <= 6; };
    std::vector<int> into, away;                                  // the tables inside, one a cable
    for (const auto& p : g.paths) if (inside(p.a) != inside(p.b) && p.a != 20 && p.b != 20) (inside(p.a) ? away : into).push_back(inside(p.a) ? p.a : p.b);
    into.push_back(5); away.push_back(3);
    assert(into.size() >= 2 && away.size() >= 2);
    for (std::size_t k = g.paths.size() - 2; k < g.paths.size(); ++k) {   // each of those is drawn to the table it was of, not to the unit's
        const V at = shape.nodes[std::size_t(shape.leaf[k == g.paths.size() - 2 ? 5 : 3])].p, end = k == g.paths.size() - 2 ? shape.curves[k].back() : shape.curves[k].front();
        assert(std::hypot(at[0] - end[0], at[1] - end[1], at[2] - end[2]) < 1e-4f);
    }
    const auto buds = buds_of(g, shape);
    assert(buds.size() == 1 && buds[0].unit && !buds[0].shell);
    const Bud& bud = buds[0];
    std::vector<int> found_into, found_away;
    std::vector<V> ends;
    const float high = length(bud.seat);                          // the ball stands clear of its soil, and the tables are in it
    assert(high - ball_out > 1 + soil_out && bud.lifted.size() == unit.tables.size());
    for (const V& t : bud.lifted) assert(length(t - bud.seat) < ball_out);
    const V A = bud.seat * (1 / high);
    const auto [side, up] = across(A);
    const auto flat = [&, side = side, up = up](V p) { const V d = unit_of(p); const float far = std::acos(std::clamp(dot3(d, A), -1.f, 1.f)), q = std::atan2(dot3(d, up), dot3(d, side)); return std::array<float, 2>{far * std::cos(q), far * std::sin(q)}; };
    std::vector<std::vector<std::array<float, 2>>> soil;           // each as it lies on the shell, seen from over the bud
    for (const Strip& s : bud.strips) {
        if (s.b0 <= 2.f) continue;
        assert(s.b1 < 3.f && s.b1 > s.b0 && s.w1 < s.w0);         // they reach out, thinner and thinner
        const bool out = s.ink == away_ink;
        assert(out || s.ink == into_ink);
        int table = -1;
        for (int t : unit.tables) if (length(s.pts.front() - shape.nodes[std::size_t(shape.leaf[std::size_t(t)])].p) == 1.f || std::equal(s.pts.front().begin(), s.pts.front().end(), shape.nodes[std::size_t(shape.leaf[std::size_t(t)])].p.begin())) table = t;
        assert(table >= 0);                                       // from the table itself
        (out ? found_away : found_into).push_back(table);
        assert(std::fabs(length(s.pts.back() - bud.seat) - ball_out) < 1e-4f);   // onto the bud's ball
        for (std::size_t i = 1; i < s.pts.size(); ++i) {
            assert(length(s.pts[i]) > .999f && (i > 26 || length(s.pts[i]) < 1.0005f + soil_out));   // on the shell, no higher than the soil
            assert(length(s.pts[i] - s.pts[i - 1]) < .25f);
        }
        for (const V& e : ends) assert(length(e - s.pts.back()) > .01f);     // no two at one place
        ends.push_back(s.pts.back());
        soil.emplace_back();
        for (std::size_t i = 0; i <= 26; ++i) soil.back().push_back(flat(s.pts[i]));
        if (argc > 1) for (const V& p : s.pts) std::printf("%.5f %.5f %.5f\n", p[0], p[1], p[2]);
    }
    const auto turn = [](auto a, auto b, auto c) { return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]); };
    int crossed = 0;
    for (std::size_t a = 0; a < soil.size(); ++a) for (std::size_t b = a + 1; b < soil.size(); ++b) for (int i = 0; i < 26; ++i) for (int j = 0; j < 26; ++j) {
        const auto p = soil[a][std::size_t(i)], q = soil[a][std::size_t(i) + 1], r = soil[b][std::size_t(j)], t = soil[b][std::size_t(j) + 1];
        crossed += turn(p, q, r) * turn(p, q, t) < -1e-12f && turn(r, t, p) * turn(r, t, q) < -1e-12f;
    }
    assert(!crossed);
    for (auto* v : {&into, &away, &found_into, &found_away}) std::sort(v->begin(), v->end());
    assert(into == found_into && away == found_away);             // every one, and no other
    std::fprintf(stderr, "graph_view_buds_test: %zu cables kept, 0 failures\n", ends.size());
}
