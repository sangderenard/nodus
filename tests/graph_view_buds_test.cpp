// A unit's bud keeps what its tables were joined to (graph_view_buds.h): each cable from outside goes on from the table it came
// to, thinner, over the shell and onto the bud's sphere. With an argument the tendrils' points are printed, to hold against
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
    g.groups = {unit};
    const Shape shape(g);
    const auto inside = [&](int t) { return t >= 3 && t <= 6; };
    std::vector<int> into, away;                                  // the tables inside, one a cable
    for (const auto& p : g.paths) if (inside(p.a) != inside(p.b) && p.a != 20 && p.b != 20) (inside(p.a) ? away : into).push_back(inside(p.a) ? p.a : p.b);
    assert(into.size() >= 2 && away.size() >= 2);
    const auto buds = buds_of(g, shape);
    assert(buds.size() == 1 && buds[0].unit && !buds[0].shell);
    const Bud& bud = buds[0];
    std::vector<int> found_into, found_away;
    std::vector<V> ends;
    for (const Strip& s : bud.strips) {
        if (s.b0 <= 2.f) continue;
        assert(s.b1 < 3.f && s.b1 > s.b0 && s.w1 < s.w0);         // they reach out, thinner and thinner
        const bool out = s.ink == away_ink;
        assert(out || s.ink == into_ink);
        int table = -1;
        for (int t : unit.tables) if (length(s.pts.front() - shape.nodes[std::size_t(shape.leaf[std::size_t(t)])].p) == 1.f || std::equal(s.pts.front().begin(), s.pts.front().end(), shape.nodes[std::size_t(shape.leaf[std::size_t(t)])].p.begin())) table = t;
        assert(table >= 0);                                       // from the table itself
        (out ? found_away : found_into).push_back(table);
        assert(std::fabs(length(s.pts.back() - bud.seat) - .15f) < 1e-4f);   // onto the bud's sphere
        for (std::size_t i = 1; i < s.pts.size(); ++i) {
            assert(length(s.pts[i]) > .999f);                     // over the shell, never through it
            assert(length(s.pts[i] - s.pts[i - 1]) < .25f);
        }
        for (const V& e : ends) assert(length(e - s.pts.back()) > .01f);     // no two at one place
        ends.push_back(s.pts.back());
        if (argc > 1) for (const V& p : s.pts) std::printf("%.5f %.5f %.5f\n", p[0], p[1], p[2]);
    }
    for (auto* v : {&into, &away, &found_into, &found_away}) std::sort(v->begin(), v->end());
    assert(into == found_into && away == found_away);             // every one, and no other
    std::fprintf(stderr, "graph_view_buds_test: %zu cables kept, 0 failures\n", ends.size());
}
