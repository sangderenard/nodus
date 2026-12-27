// The graph solver's search on made-up graphs whose best state is known, with readings as noisy as a real house's, and
// its score on readings where something stopped being delivered.
#include "graph_solver.h"

#include <cstdio>
#include <numeric>
using namespace studio::graph_solver;

namespace {
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

// Each table costs its own time in line; Pooled costs `pooled` of it, once a frame off the tick costs only the charge.
// Some stop delivering when they are Free, and any that is slowed does.
struct Made {
    std::vector<double> ms;
    std::vector<bool> breaks_free;
    double pooled = .6, off = .1, fixed = 4, noise = .05;
    double stalls = 0;       // how often the machine stands still over a reading, or over the next two
    int stalled = 0;
    // Two joined tables: Free one at a time costs more, both together saves; and Pooled, which helps each alone, is
    // the choice in the way.
    struct Pair { int a, b; double alone, both; };
    std::vector<Pair> joined;
    std::mt19937_64 random{7};
    // Tables a player's input goes through. Each keeps it for the period it is Free at, and costs more the shorter that is:
    // the best period is a number between the frame and none.
    std::vector<int> timed;
    static constexpr double held = .2, spun = .8;   // of the period in milliseconds; over it
    double one(std::size_t t, const Setting& s, bool& sound) const {
        if (s.mode == 3 && s.clock > 1 && !s.slower() && std::find(timed.begin(), timed.end(), int(t)) != timed.end())
            return held * s.clock / 1000 + spun * 1000 / s.clock;
        if (s.slower() || (s.mode == 3 && breaks_free[t])) sound = false;
        if (s.mode == 3) return ms[t] * off + (s.clock == 0 ? 1.5 : 0);   // greedy: a core spinning
        return s.mode == 1 ? ms[t] * pooled : ms[t];
    }
    double exact(const State& s, bool& sound) const {
        double all = fixed;
        for (std::size_t t = 0; t < ms.size(); ++t) { const auto at = s.find(int(t)); all += one(t, at == s.end() ? Setting{} : at->second, sound); }
        const auto is_free = [&](int t) { const auto at = s.find(t); return at != s.end() && at->second.mode == 3; };
        for (const int t : timed) if (!is_free(t) || s.at(t).clock <= 1) all += held * 1000 / 60;
        for (const auto& p : joined) if (is_free(p.a) != is_free(p.b)) all += p.alone; else if (is_free(p.a)) all -= p.both;
        return all;
    }
    Measure measure(const State& s) {
        Measure m;
        m.cost = exact(s, m.sound) * (1 + noise * std::normal_distribution<double>()(random));
        if (chance() < .03) m.cost *= 1.6;   // a hiccup of the machine
        if (stalls > 0 && !stalled && chance() < stalls) stalled = chance() < .5 ? 1 : 2;
        if (stalled) { --stalled; m.cost *= 100; }   // late in time: the freshness it lost is in the cost
        return m;
    }
    double chance() { return std::uniform_real_distribution<double>(0, 1)(random); }
    double best() const {
        double all = fixed;
        const auto is_timed = [&](std::size_t t) { return std::find(timed.begin(), timed.end(), int(t)) != timed.end(); };
        for (std::size_t t = 0; t < ms.size(); ++t) all += is_timed(t) ? 2 * std::sqrt(held * spun) : ms[t] * (breaks_free[t] ? pooled : off);
        for (const auto& p : joined) all -= p.both;
        return all;
    }
};
double run(Search& search, Made& made, int windows) {
    for (int w = 0; w < windows; ++w) search.measured(made.measure(search.next()));
    bool sound = true;
    const double before_finish = made.exact(search.best(), sound);
    CHECK(sound);
    State selected = search.best();
    search.finish();
    for (int w = 0; w < 240 && !search.done(); ++w) {
        search.measured(made.measure(search.next()));
        if (const auto& decision = search.decision()) {
            const std::string_view stage = decision->stage;
            if (stage == "search" && decision->retained) selected = decision->state;
            if (stage == "confirmation") CHECK(decision->state == selected);
        }
    }
    return before_finish;
}
std::vector<Candidate> all_of(const Made& m) {
    std::vector<Candidate> c(m.ms.size());
    double sum = 0;
    for (const double x : m.ms) sum += x;
    for (std::size_t t = 0; t < c.size(); ++t) c[t] = {std::sqrt(m.ms[t] / sum) + 1e-3, t % 3 == 0, {}, {}};
    for (const int t : m.timed) { c[std::size_t(t)].weight += .25; c[std::size_t(t)].may_slow = false; }
    for (const auto& p : m.joined) { c[std::size_t(p.a)].near.push_back(p.b); c[std::size_t(p.b)].near.push_back(p.a); }
    return c;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--scale") {
        std::puts("tables,paired_tables,windows,mean_share_of_known_gain,min_share,max_share,mean_offers,mean_share_before_finish");
        for (const int size : {32, 256, 1024}) for (const bool coupled : {false, true})
            for (const int windows : {400, 1500}) {
                Made made;
                const auto unit = 60. / size;
                made.ms.assign(std::size_t(size), unit);
                made.breaks_free.assign(std::size_t(size), false);
                if (coupled) for (int i = 0; i < size; i += 2)
                    made.joined.push_back({i, i + 1, 1.2 * unit, .6 * unit});
                std::array<double, 5> shares{};
                double offers = 0, before_finish = 0;
                for (std::size_t i = 0; i < shares.size(); ++i) {
                    made.random.seed((i + 1) * 101);
                    Search search(all_of(made), i + 1);
                    const double searched = run(search, made, windows);
                    bool sound = true;
                    const double start = made.exact({}, sound), found = made.exact(search.best(), sound);
                    CHECK(search.done() && sound);
                    const double available = start - made.best();
                    shares[i] = (start - found) / available;
                    before_finish += (start - searched) / available;
                    offers += search.tried();
                }
                const auto [low, high] = std::minmax_element(shares.begin(), shares.end());
                std::printf("%d,%d,%d,%.3f,%.3f,%.3f,%.1f,%.3f\n", size, coupled ? size : 0, windows,
                            std::accumulate(shares.begin(), shares.end(), 0.) / shares.size(),
                            *low, *high, offers / shares.size(), before_finish / shares.size());
            }
        return failures ? 1 : 0;
    }
    // The whole result is confirmed even when omitting one setting has the same measured cost.
    {
        const Setting pooled{1, 0, leave};
        const State full{{0, pooled}, {1, pooled}};
        const std::vector<Candidate> tables{{1, false, {}, {}}, {.5, false, {}, {}}};
        Search search(tables, 1, {full});
        const auto measure = [&] {
            const auto& state = search.next();
            Measure reading;
            reading.cost = state.contains(0) ? 5. : 10.;
            search.measured(reading);
        };
        for (int w = 0; w < 20 && search.best().empty(); ++w) measure();
        CHECK(search.best() == full);
        search.finish();
        for (int w = 0; w < 40 && !search.done(); ++w) {
            CHECK(search.on_reference() ? search.next().empty() : search.next() == full);
            measure();
        }
        CHECK(search.done() && search.best() == full && search.gain() >= .49);
    }
    {
        Reading start;
        start.run = 1;
        start.ticks = 60;
        start.tables.resize(3);
        start.tables[0].name = "ROOT";
        start.tables[1].name = "link copy.Tuning-copy bulk send";
        start.tables[1].canvas = 0;
        start.tables[2].name = "Avatar";
        start.paths.resize(2);
        start.paths[0].a = 0; start.paths[0].b = 1;
        start.paths[1].a = 0; start.paths[1].b = 2;
        start.paths[0].r.reads = 36;
        start.paths[1].r.reads = 60;
        auto through = start;
        through.paths[0].r.reads = 1;
        CHECK(!judge(through, usual(std::array{start}), {}).sound);
        disregard_copy_view_packets(start);
        disregard_copy_view_packets(through);
        CHECK(judge(through, usual(std::array{start}), {}).sound);
        through.paths[1].r.reads = 1;
        const auto failed = judge(through, usual(std::array{start}), {});
        CHECK(!failed.sound && failed.failed_path == 1 && failed.minimum_reads == least_share * 60);
        through.paths[1].pace_optional = true;
        CHECK(judge(through, usual(std::array{start}), {}).sound);
        through.paths[1].r.refused = 50;
        CHECK(!judge(through, usual(std::array{start}), {}).sound);
        through.paths[1].r.refused = 0;
        through.paths[1].pace_optional = false;
        CHECK(!judge(through, usual(std::array{start}), {}).sound);
        start.tables[2].supply = through.tables[2].supply = true;
        start.paths[1].supply = through.paths[1].supply = true;
        through.tables[2].seconds = 1;
        through.paths[1].r.refused = 50;
        const auto without_supply = judge(through, usual(std::array{start}), {});
        CHECK(without_supply.sound && without_supply.fresh == 1 && without_supply.work == 0);
        CHECK(broken(usual(std::array{start}), usual(std::array{through})).empty());
        CHECK(copy_shape_difference(start, through).empty());
        through.paths[1].r.reads = 100;
        CHECK(copy_shape_difference(start, through).empty());
        through.paths[1].plugged = false;
        CHECK(!copy_shape_difference(start, through).empty());
        through.paths[1].plugged = true;
        through.tables[2].name = "another table";
        CHECK(!copy_shape_difference(start, through).empty());
    }
    {
        std::vector<Candidate> tables(2);
        for (auto& table : tables) { table.weight = 1; table.holds = true; table.may_slow = true; }
        Search search(tables, 1, {}, true, true);
        Measure unchanged;
        unchanged.cost = 10.;
        std::set<std::pair<int, int>> workers;
        for (int window = 0; window < 400 && !search.done(); ++window) {
            if (!search.on_reference()) for (const auto& [id, setting] : search.next())
                if (setting.workers != leave) workers.emplace(id, setting.workers);
            search.measured(unchanged);
        }
        CHECK(search.done() && search.best().empty() && search.unmeasured_in_sweep() == 0);
        Search missing(tables, 1, {}, true, true);
        Measure absent;
        absent.sound = false;
        absent.why = "no usable trial window";
        Search refresh(tables, 1, {}, true, false);
        refresh.measured(unchanged);
        CHECK(!refresh.on_reference());
        refresh.measured(absent);
        CHECK(refresh.on_reference() && !refresh.done());
        for (int window = 0; window < 400 && !missing.done(); ++window)
            missing.measured(missing.on_reference() ? unchanged : absent);
        CHECK(missing.done() && missing.unmeasured_in_sweep() > 0 && missing.tried() > 1);
        CHECK(search.sweep_passes() == 1 && search.sweep_remaining() == 0 && workers.size() >= 6);
    }
    {
        const Setting baseline[]{{1, 0, 1, 2, 4}, {0, 0, 0, 0, 0}};
        const State explicit_defaults{{0, {1, 0, leave, 2, 4}}, {1, {3, 0, 1}}};
        const State implicit_defaults{{1, {3, leave, 1}}};
        CHECK(changes_from(explicit_defaults, baseline) == implicit_defaults);
        CHECK(changes_from(implicit_defaults, baseline) == implicit_defaults);
    }
    {
        std::vector<Candidate> tables(16);
        for (auto& table : tables) { table.weight = 1; table.holds = true; }
        State mode;
        mode[0] = {1, 0, leave};
        Search search(tables, 1, {mode}, true);
        Measure reference;
        reference.cost = 10.;
        search.measured(reference);
        CHECK(search.next() == mode);
        const int offer = search.offer();
        Measure slower = reference;
        slower.cost = 20.;
        search.measured(slower);
        search.measured(reference);
        CHECK(search.decision() && search.decision()->offer == offer && search.decision()->state == mode &&
              search.decision()->reference.empty() && !search.decision()->retained &&
              search.decision()->differences.size() == 1 && !search.decision()->why.empty());
        CHECK(search.next().size() == 1 && search.next().begin()->second.workers == 4);
    }
    // Few tables carry most of the work, as in the house.
    Made made;
    for (int t = 0; t < 300; ++t) { made.ms.push_back(12. * std::pow(.8, t)); made.breaks_free.push_back(t % 4 == 1); }
    const auto trials = [&](const char* name, Made& m, int windows, double least, double well) {
        bool ok = true;
        const double from = m.exact({}, ok), to = m.best();
        double sum = 0, set = 0;
        for (int seed = 1; seed <= 10; ++seed) {
            m.random.seed(std::uint64_t(seed) * 101);
            Search search(all_of(m), std::uint64_t(seed));
            run(search, m, windows);
            ok = true;
            const double found = m.exact(search.best(), ok), share = (from - found) / (from - to);
            sum += share / 10;
            CHECK(search.done() && ok && share > least);
            set += double(search.best().size()) / 10;
            CHECK(std::fabs(search.gain() - (from - found) / from) < 5 * search.doubt() + .1);
            int solved = 0;
            for (const auto& p : m.joined) {
                const auto a = search.best().find(p.a), b = search.best().find(p.b);
                solved += a != search.best().end() && b != search.best().end() && a->second.mode == 3 && b->second.mode == 3;
            }
            std::printf("%s %d: %.1f -> %.1f ms, best %.1f (%.0f%% of the gain) with %d set, pairs %d/%d, %d tried, %d best, %d restarts, told %.0f%% +- %.0f%%\n", name, seed,
                        from, found, to, 100 * share, int(search.best().size()), solved, int(m.joined.size()), search.tried(), search.kept(), search.restarts(), 100 * search.gain(), 100 * search.doubt());
        }
        std::printf("%s: %.0f%% of the gain on average, %.0f set\n", name, 100 * sum, set);
        CHECK(sum > well);
    };
    trials("separate", made, 1500, .5, .8);
    // The same graph where the tables act on one another.
    Made joined = made;
    joined.joined = {{0, 2, 9, 5}, {3, 4, 7, 5}, {6, 7, 6, 4}, {8, 10, 5, 4}};
    trials("joined", joined, 1500, .5, .8);

    trials("separate, a short search", made, 400, .3, .6);
    trials("joined, a short search", joined, 400, .3, .6);
    // Where the best delays are numbers no list has.
    Made timed = made;
    for (int t = 30; t < 60; t += 3) if (!timed.breaks_free[std::size_t(t)]) timed.timed.push_back(t);
    trials("timed", timed, 1500, .5, .75);

    // Where the machine stands still now and then: one such reading is not the end of a good state.
    Made stalling = made;
    stalling.stalls = .02;
    trials("stalling", stalling, 1500, .5, .75);
    trials("stalling, a short search", stalling, 400, .3, .55);

    // Where no setting helps, nothing is claimed.
    Made flat = made;
    flat.pooled = 1.02; flat.off = 1.05;
    int claimed = 0;
    for (int seed = 1; seed <= 20; ++seed) {
        flat.random.seed(std::uint64_t(seed) * 77);
        Search search(all_of(flat), std::uint64_t(seed));
        run(search, flat, 600);
        claimed += !search.best().empty() && search.gain() > 2.6 * search.doubt();
    }
    std::printf("no gain to find: claimed in %d of 20\n", claimed);
    CHECK(claimed <= 2);
    // Nor by more pairs, on a machine that stands still now and then.
    flat.stalls = .02;
    claimed = 0;
    for (int seed = 1; seed <= 100; ++seed) {
        flat.random.seed(std::uint64_t(seed) * 79);
        flat.stalled = 0;
        Search search(all_of(flat), std::uint64_t(seed));
        run(search, flat, 300);
        claimed += !search.best().empty() && search.gain() >= .05 && search.gain() >= 3 * search.doubt();
    }
    std::printf("no gain to find, stalling: claimed in %d of 100\n", claimed);
    CHECK(claimed <= 2);

    // An earlier best is where a new search starts.
    Search again(all_of(made), 3, {State{{0, {3, 0, 1}}, {2, {3, 0, 1}}}});
    run(again, made, 60);
    CHECK(again.best().count(0));

    // The score: a control that is idle is not slowed, and packets or runs lost are not a gain.
    Reading r;
    r.run = 10; r.ticks = 600;
    r.canvases = {0, 1};
    const auto table = [&](int canvas, int module, const char* name, std::vector<int> kids, double seconds) {
        studio::graph_view::Table t;
        t.canvas = canvas; t.module = module; t.name = name; t.kids = std::move(kids); t.runs = 600; t.seconds = seconds;
        r.tables.push_back(t);
    };
    table(0, 0, "House", {1}, 6); table(1, 0, "controls", {}, 1); table(1, 1, "walk", {}, 3); table(1, 2, "display", {}, 2);
    const auto path = [&](int a, int b, std::uint64_t reads) {
        studio::graph_view::Path p;
        p.a = a; p.b = b; p.canvas = 1; p.r.metered = true; p.r.reads = p.r.writes = reads; p.r.slots = 8;
        r.paths.push_back(p);
    };
    path(1, 2, 0); path(2, 3, 600); path(3, 1, 600);
    const auto c = candidates(r);
    CHECK(c[0].weight == 0 && c[1].weight > 0 && !c[2].may_slow && c[3].may_slow);
    CHECK(c[3].feed == nodus::graph_policy::follow_path(1, 0) && !c[2].feed);
    auto asleep = r; asleep.tables[2].runs = 0;
    CHECK(candidates(asleep)[2].weight == 0);
    Search told(c, 1);
    told.suggest({{1, {3, 0, 1}}, {77, {3, 0, 1}}});            // from a model: it takes its turn, and only what is there
    Measure plain;
    plain.cost = 10;
    bool came = false;
    for (int n = 0; n < 12 && !came; ++n) { came = !told.on_reference() && told.next() == State{{1, {3, 0, 1}}}; told.measured(plain); }
    CHECK(came);
    const auto u = usual(std::vector{r});
    CHECK(judge(r, u, {}).sound && std::fabs(judge(r, u, {}).tick - 10) < 1e-9 && std::fabs(judge(r, u, {}).cost - 11) < 1e-9);
    auto less = r;
    less.paths[1].r.reads = 400;
    CHECK(!judge(less, u, {}).sound);
    CHECK(judge(less, usual(std::vector{r, less}), {}).sound);   // it does that untouched, too
    less = r; less.tables[3].runs = 300;
    CHECK(judge(less, u, {}).sound);                             // visited less often, and it still delivers
    less = r; less.tables[1].runs = 300;
    CHECK(!judge(less, u, {}).sound && judge(less, u, {{1, {leave, 1, leave}}}).sound);   // nothing says what this one delivers
    less = r; less.paths[2].r.refused = 50;
    CHECK(!judge(less, u, {}).sound);
    less = r; less.paths[2].r.occupancy_sum = 600;               // each packet a tick later: still the newest when it is used
    CHECK(judge(less, u, {}).sound && judge(less, u, {}).fresh == 1 && std::fabs(judge(less, u, {}).cost - 11) < 1e-9);
    less.paths[2].r.occupancy_sum = 1200;                        // two ticks later, where one was due: half as fresh
    CHECK(judge(less, u, {}).sound && judge(less, u, {}).fresh == .5 && std::fabs(judge(less, u, {}).cost - 22) < 1e-9);
    auto patient = u; patient.due[1] = 2;                        // unless that end may wait two
    CHECK(judge(less, patient, {}).fresh_ticks == 1 && judge(less, patient, {}).fresh == .5);   // in ticks; its contract in time is another
    patient.due_ms[1] = 34;
    CHECK(judge(less, patient, {}).fresh == 1);
    less.paths[1].r.occupancy_sum = 600;                          // and one before it: the two follow one another
    CHECK(std::fabs(judge(less, u, {}).cost - 33) < 1e-9);
    auto beside = r;                                             // the same two side by side: one end is fresh, the other half
    beside.paths[2].a = 2; beside.paths[2].b = 1;
    const auto was_beside = usual(std::vector{beside});
    beside.paths[1].r.occupancy_sum = 600; beside.paths[2].r.occupancy_sum = 1200;
    CHECK(judge(beside, was_beside, {}).fresh == .75);
    auto told_too = beside;                                      // a third that got two packets, on time, hardly tells
    told_too.tables[0].canvas = 0;
    { auto p = beside.paths[1]; p.b = 0; p.r.reads = p.r.writes = 2; p.r.occupancy_sum = 0; told_too.paths.push_back(p); }
    CHECK(judge(told_too, usual(std::vector{told_too}), {}).fresh == 1);
    CHECK(freshness(told_too, {0, 1, 2, 0}) < .78 && freshness(told_too, {0, 1, 2, 0}, {{0, 5}}) > .83);
    less = r; less.run *= 1.1;                                   // as many ticks, each a tenth too long: behind the clock by a second
    const auto slow = judge(less, u, {});                         // at the end and half of one in the middle, a tick being due
    CHECK(slow.sound && slow.fresh_ticks == 1 && std::fabs(slow.fresh_time - 1 / 30.) < 1e-6 && slow.fresh == slow.fresh_time);
    auto leisure = u; leisure.due_ms[1] = 600;                    // unless that end's contract in time allows it
    CHECK(judge(less, leisure, {}).fresh == 1);
    auto flat_out = u; flat_out.all.tables[0].seconds = 10;       // a graph with no time to spare keeps no clock
    CHECK(judge(less, flat_out, {}).fresh_time == 1);
    // How much a run takes is tried only by a search that is told to.
    for (const bool batches : {false, true}) {
        Search s(c, 7, {}, batches);
        bool any = false;
        for (int n = 0; n < 400; ++n) { for (const auto& [t, x] : s.next()) any |= x.batch != leave; s.measured(plain); }
        CHECK(any == batches);
    }
    // Threads to a canvas's tick: a move of the same search, found when fewer of them are quicker.
    for (const bool all : {false, true}) {
        auto held = c;
        held[0].holds = true;
        Search s(held, 7, {}, all);
        for (int n = 0; n < 400 && !s.done(); ++n) {
            if (n == 200) s.finish();
            auto m = plain;
            if (const auto at = s.next().find(0); at != s.next().end() && at->second.workers != leave) m.cost *= at->second.workers == 1 ? 1.4 : at->second.workers > 8 ? 1. : .6;
            s.measured(m);
        }
        CHECK(all ? s.best().size() == 1 && s.best().begin()->second.workers > 1 && s.gain() > .3 : s.best().empty());
    }
    const auto first = first_to_try(r, c);
    CHECK((!first.empty() && first[0] == State{{2, {3, 0, 4000}}}));
    // The players' route, with what is handed round on the way and the tables that hold it.
    CHECK((route(r, "controls", "display") == std::vector<int>{0, 1, 2, 3}) && route(r, "controls", "nothing").empty());
    CHECK((candidates(r, {3})[3].may_slow == false) && candidates(r, {3})[3].weight > c[3].weight);
    auto felt = judge(r, u, {});
    feel(felt, r, u, {2, 3}, {50, 40, 50, 50, 90, 50, 45, 50, 50, 90});
    CHECK(felt.response == 70 && std::fabs(felt.cost - (70 + 1000. / 60 + 11 * work_share)) < 1e-9);
    less = r; less.tables[2].runs = 300;   // it was given half the frames
    Measure same, slowed;
    walked(same, {1.6, 1.7, .5}, 1.3);
    walked(slowed, {.37, .36, .38}, 1.65);
    CHECK(same.sound && !slowed.sound);
    Measure mended, racing;
    walked(mended, {1.95}, 1.6, 1.2);   // it has the ticks it lacked
    walked(racing, {1.95}, 1.6, 1);
    CHECK(mended.sound && !racing.sound);
    feel(felt, less, u, {2, 3}, {50});
    CHECK(std::fabs(felt.frame - 1000. / 30) < 1e-9);
    std::printf("%d failures\n", failures);
    return failures ? 1 : 0;
}
