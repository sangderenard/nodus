#pragma once
// Groups of tables that would do well as one unit: much passes among them, little across their surface, and few cables
// have to cross it. A group is grown from one table, a neighbour at a time, always the one most bound to what is there;
// where the surface was quietest on the way is where it is cut. Nothing here knows what the tables do.
#include <algorithm>
#include <cstdint>
#include <vector>

namespace nodus::graph_cluster {

struct Link { int32_t from, to; double packets; bool inside; };           // packets a second; may it become a queue inside?
struct Group {
    std::vector<int32_t> tables;      // in the order they were taken in, the seed first
    double inside = 0, across = 0;    // packets a second among them, and over their surface
    int32_t cables = 0;               // that cross the surface
    double quiet() const { return inside + across > 0 ? inside / (inside + across) : 0; }
};
struct Limits { int32_t tables = 32, cables = 48; double quiet = .5; int32_t groups = 24; };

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
                if (other >= 0 && in[size_t(other)]) { now.inside += weight(l); now.across -= weight(l); --now.cables; }
                else { now.across += weight(l); ++now.cables; }
            }
            const double size = double(now.tables.size());
            if (size >= 2 && now.cables <= limits.cables && now.quiet() >= limits.quiet && now.quiet() * (1 - 1 / size) > score) { score = now.quiet() * (1 - 1 / size); best = now; }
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
    std::vector<Group> out;
    while (int32_t(out.size()) < limits.groups) {
        Group best;
        for (size_t t = 0; t < n; ++t) if (able[t] && !taken[t] && !at[t].empty()) {
            auto g = grow(int32_t(t));
            if (!g.tables.empty() && (best.tables.empty() || g.inside * g.quiet() > best.inside * best.quiet())) best = std::move(g);
        }
        if (best.tables.empty()) break;
        for (const int32_t t : best.tables) taken[size_t(t)] = true;
        out.push_back(std::move(best));
    }
    return out;
}
}  // namespace nodus::graph_cluster
