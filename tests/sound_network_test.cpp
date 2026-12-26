// The open-space network (sound_network.h) live, on Nodus's own graph page from its first tick, with what its listener
// found every two seconds. The page's path is in MOCK_PAGE.
//
//   sound_network_test <work folder> <seconds> [step]
//   sound_network_test <work folder> tune [tries]     the network runs live; what makes its tick shortest is looked for on a
//                                                     clone of it (clone_tuner.h), has to keep the voices apart there as well
//                                                     as before, and is then tried on the live one in turns with what it had
#include "clone_tuner.h"
#include "sound_network.h"

#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <thread>

namespace {
using Clock = std::chrono::steady_clock;
struct Found { space::Heard heard; std::vector<space::Score> scores; };
int table(NodusHeadlessGraph* net, const char* name) {
    for (int m = 0; m < nodus_headless_get_module_count(net); ++m) {
        char is[256]{};
        if (nodus_headless_module_identity(net, m, is, sizeof(is)) && !std::strcmp(is, name)) return m;
    }
    return -1;
}
Found found(NodusHeadlessGraph* net) {
    const int m = table(net, "listener");
    std::size_t size = 0;
    nodus_headless_get_row_state(net, m, 0, nullptr, 0, &size);
    std::vector<std::uint8_t> bytes(size + 4096);
    Found f;
    if (m < 0 || !size || !nodus_headless_get_row_state(net, m, 0, bytes.data(), bytes.size(), &size)) return f;
    bytes.resize(size);
    MemoryInputArchive in(bytes);
    house::Reader r{in};
    std::string folder;
    if (!house::open_settings(r, space::kListenerTag, 1) || !r(folder)(f.heard)(f.scores).ok) f = {};
    return f;
}
// What the graph holds and where its time goes: live tensors, the tables that took longest since the last call, and the
// fullest cables.
void tell(NodusHeadlessGraph* net, std::vector<double>& before, long ticks) {
    NodusArenaStats a{};
    nodus_tensor_arena_stats(&a);
    std::printf("    %llu tensors alive, %.1f MB |", (unsigned long long)a.active_leases, double(a.active_leased_bytes) / 1048576);
    const int n = nodus_headless_get_module_count(net);
    before.resize(std::size_t(n));
    std::vector<std::pair<double, int>> took;
    const auto name = [&](int m) { char is[256]{}; nodus_headless_module_identity(net, m, is, sizeof(is)); return std::string(is); };
    for (int m = 0; m < n; ++m) {
        std::uint64_t runs = 0;
        double s = 0;
        nodus_headless_get_module_timing(net, m, &runs, &s);
        took.push_back({s - before[std::size_t(m)], m});
        before[std::size_t(m)] = s;
    }
    std::sort(took.rbegin(), took.rend());
    for (int k = 0; k < 5; ++k) std::printf(" %s %.2f", name(took[std::size_t(k)].second).c_str(), 1e3 * took[std::size_t(k)].first / double(ticks));
    std::vector<std::pair<int, int>> full;
    for (int e = 0; e < nodus_headless_get_edge_count(net); ++e) {
        std::int32_t unread = 0;
        if (nodus_headless_get_edge_unread(net, e, &unread)) full.push_back({unread, e});
    }
    std::sort(full.rbegin(), full.rend());
    std::printf(" ms |");
    for (std::size_t k = 0; k < std::min<std::size_t>(4, full.size()); ++k) std::printf(" cable %d holds %d", full[k].second, full[k].first);
    std::printf("\n");
}

// ---- tune --------------------------------------------------------------------------------------------------------------
// How well the voices are apart, in dB over all three, of the scores after the first `skip`; and gaps since.
struct Ear { double db = 0, late_ms = 0; std::uint64_t gaps = 0, packets = 0; int scores = 0; };
Ear ear(const Found& a, const Found& b, std::size_t skip) {
    Ear e;
    for (std::size_t k = a.scores.size() + skip; k < b.scores.size(); ++k, ++e.scores) for (const float x : b.scores[k].after) e.db += x / 3;
    e.db /= std::max(e.scores, 1);
    e.late_ms = b.heard.late_ms; e.gaps = b.heard.gaps - a.heard.gaps; e.packets = b.heard.packets - a.heard.packets;
    return e;
}
// The clone at its own pace for some seconds, only to be listened to.
void listen(const clone_tuner::fs::path& job, int seconds) {
    clone_tuner::Graph g;
    clone_tuner::wake(g, job);
    if (const char* name = std::getenv("MOCK_NAME")) clone_tuner::page(g.top, std::string(name) + ", clone, listened to");
    if (clone_tuner::on_a_page()) nodus_headless_meter_edges(g.top, 60 * seconds, "clone, listened to");
    const auto first = found(mock::inside(g.top));
    for (int k = 0; k < 60 * seconds; ++k) g.step();
    const auto e = ear(first, found(mock::inside(g.top)), 1);
    clone_tuner::off_the_page(g.top);
    nodus_headless_destroy(g.top);
    std::ofstream(job / "ear.txt") << e.db << ' ' << e.late_ms << ' ' << e.gaps << ' ' << e.packets << ' ' << e.scores;
}
int tune(NodusHeadlessGraph* top, const std::string& folder, int tries, const std::string& program, const std::string& library) {
    using namespace clone_tuner;
    const std::string name = "open space";
#ifdef _WIN32
    _putenv_s("MOCK_NAME", name.c_str());
#endif
    std::atomic<bool> busy{false};
    Live live(top, busy, name);
    std::this_thread::sleep_for(std::chrono::seconds(12));   // until the voices are apart: the clone starts from there
    Clone clone{folder + "/clone.canvas", program, library, busy};
    live.between_ticks([&](Graph& g) { mock::must(nodus_headless_save_file(g.top, clone.file.c_str()), "the live graph's state is not copied"); });
    std::vector<view::Reading> plain;
    for (int k = 0; k < 5; ++k) plain.push_back(clone.burst({}, {}));
    const auto usual = solve::usual(plain);
    view::Reading here;
    live.between_ticks([&](Graph& g) { g.listen(600); here = view::read(g.look()); });
    std::this_thread::sleep_for(std::chrono::seconds(2));
    live.between_ticks([&](Graph& g) { here = view::between(here, view::read(g.look())); g.ask(hook::request(hook::Op::MeterEdges, 1, -1, -1, 0, -1, "", nullptr, 0)); });
    if (const auto unlike = solve::copy_shape_difference(here, usual.all); !unlike.empty()) { std::printf("proof | open space | copy refused: %s\n", unlike.c_str()); return 1; }
    const auto waits_for = [&](const char* when, const solve::State& state) {
        for (const auto& p : pulls(clone, state, usual, 10, 6000))
            std::printf("held up | %s | %-10s works %.2f ms, a tick loses %.2f +- %.2f of what it is held up by\n", when, usual.all.tables[std::size_t(p.table)].name.c_str(), p.ms, p.pull, p.doubt);
    };
    if (tries == 0) { waits_for("as it is", {}); return 0; }
    const auto may = solve::candidates(usual.all);
    solve::Search search(may, 5, solve::first_to_try(usual.all, may), true);
    solve::Measure was, is;
    const auto began = Clock::now();
    for (int k = 0; !search.done(); ++k) {
        if (k == tries) search.finish();
        if (search.done()) break;
        const auto state = search.next();
        const bool against = search.on_reference();
        const auto m = solve::judge(clone.burst(state, usual.all), usual, state);
        search.measured(m);
        (state.empty() ? was : is) = m;
        const auto says = told(state, usual.all);
        std::printf("try %d | %s | cost %.3f, a tick %.3f ms, work %.3f, fresh %.2f in ticks %.2f in time | %s%s | tried %d, kept %d, noise %.3f%s | %zu tables: %.160s\n", k + 1, against ? "best so far" : "candidate  ", m.cost, m.tick, m.work, m.fresh_ticks, m.fresh_time,
                    m.sound ? "sound" : "NOT SOUND, ", m.why.c_str(), search.tried(), search.kept(), search.noise(), search.finishing() ? ", finishing" : "", state.size(), says.c_str());
    }
    const auto best = search.best();
    std::printf("clone | %.1f %% +- %.1f in %d bursts, %.0f s | a tick %.2f -> %.2f ms, work %.2f -> %.2f ms\n", 100 * search.gain(), 100 * search.doubt(), clone.bursts, ms_since(began) / 1000, was.tick, is.tick, was.work, is.work);
    std::printf("state | %s\n", told(best, usual.all).c_str());
    if (best.empty() || search.gain() < .05 || search.gain() < 3 * search.doubt()) { std::printf("proof | open space | left alone\n"); return 0; }

    // What it computes has to be as good, not only as quick: the clone is listened to with and without.
    const auto job = fs::path(clone.file).parent_path();
    const auto heard = [&](const solve::State& state) {
        clone.run("listen", state, usual.all, "12", job / "ear.txt");
        Ear e;
        std::ifstream(job / "ear.txt") >> e.db >> e.late_ms >> e.gaps >> e.packets >> e.scores;
        return e;
    };
    const auto keeps = [](const Ear& a, const Ear& b) { return b.scores && b.db > a.db - 1.5 && b.gaps <= a.gaps && b.packets > .95 * a.packets; };
    const auto before = heard({}), after = heard(best);
    std::printf("ear | clone | %.1f -> %.1f dB, %llu -> %llu gaps, %.0f -> %.0f ms later\n", before.db, after.db, (unsigned long long)before.gaps, (unsigned long long)after.gaps, before.late_ms, after.late_ms);
    if (!keeps(before, after)) { std::printf("proof | open space | turned down: quicker on the clone, but the voices are not as far apart\n"); return 0; }

    // On the live graph in turns; a trial undoes itself.
    std::vector<double> gains;
    int kept = 0;
    const auto turn = [&](bool changed) {
        if (changed) live.between_ticks([&](Graph& g) { mock::must(g.put(Graph::as_policy(best, usual.all), 1200).status == int(gp::Status::done), "the live graph refused the state"); });
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        Found a, b;
        live.between_ticks([&](Graph& g) { a = found(mock::inside(g.top)); });
        live.ticks();
        std::this_thread::sleep_for(std::chrono::seconds(8));
        const double tick = mean(live.ticks());
        live.between_ticks([&](Graph& g) { b = found(mock::inside(g.top)); });
        if (changed) live.between_ticks([](Graph& g) { g.revert(); });
        return std::pair{tick, ear(a, b, 1)};
    };
    for (int k = 0; k < 4; ++k) {
        const auto [t0, e0] = turn(false);
        const auto [t1, e1] = turn(true);
        gains.push_back(1 - t1 / t0);
        kept += keeps(e0, e1);
        std::printf("turn %d | live | a tick %.2f -> %.2f ms | %.1f -> %.1f dB | %llu -> %llu gaps | %.0f -> %.0f ms later\n", k + 1, t0, t1, e0.db, e1.db, (unsigned long long)e0.gaps, (unsigned long long)e1.gaps, e0.late_ms, e1.late_ms);
    }
    const auto [beside, alone] = live.beside_and_alone();
    std::printf("proof | open space | live %.1f %% +- %.1f | as good to the ear in %d of 4 | a live tick beside the clone %+.1f %%\n", 100 * mean(gains), 100 * error_of(gains), kept, 100 * (middle(beside) / std::max(middle(alone), 1e-9) - 1));
    return kept == 4 && mean(gains) > .05 ? 0 : 1;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) { std::printf("usage: sound_network_test <work folder> <seconds> [step]\n"); return 2; }
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    namespace fs = std::filesystem;
    const fs::path folder = argv[1], work = folder / "sound";
    const std::string what = argv[2];
    const int seconds = std::atoi(argv[2]);
    fs::create_directories(work);
    try {
        const auto rows = sound::rows_of(folder);
        if (what == "burst" && argc > 5) { clone_tuner::burst(argv[3], std::atoi(argv[4]), std::atoi(argv[5])); return 0; }
        if (what == "listen" && argc > 4) { listen(argv[3], std::atoi(argv[4])); return 0; }
        if (what == "tune") {
            sound::Setting set;
            set.folder = work.generic_string();
            set.stacked = std::getenv("SOUND_STACKED") != nullptr;
            return tune(mock::held(sound::lay(rows, set), rows.id.at("canvas_row"), work.string()), work.string(), argc > 3 ? std::atoi(argv[3]) : 60,
                        fs::absolute(argv[0]).string(), fs::absolute(folder).string());
        }
        sound::Setting set;
        set.folder = work.generic_string();
        set.stacked = std::getenv("SOUND_STACKED") != nullptr;   // the same program in fewer, deeper calls
        if (argc > 3) set.step = std::atof(argv[3]);
        auto* top = mock::held(sound::lay(rows, set), rows.id.at("canvas_row"), work.string());
        auto* net = mock::inside(top);
        std::printf("%d tables, %d cables\n", nodus_headless_get_module_count(net), nodus_headless_get_edge_count(net));
        const char* page = std::getenv("MOCK_PAGE");
        if (page && !nodus_headless_graph_report_begin(top, page, "open-space", "open space, live")) std::printf("no page\n");
        const auto began = Clock::now();
        auto due = began;
        nodus_headless_step(top, 1. / 60);
        nodus_headless_meter_edges(top, 60 * (seconds + 60), "open space, live");
        std::size_t told = 0;
        double busy = 0;
        long ticks = 0;
        std::vector<double> before;
        nodus_headless_set_module_timing_enabled(net, 1);
        if (const char* n = std::getenv("SOUND_WORKERS")) mock::must(nodus_headless_set_parallel_worker_limit(net, std::atoi(n)), "no worker limit");
        for (bool ok = true; ok && Clock::now() - began < std::chrono::seconds(seconds);) {
            std::this_thread::sleep_until(due);
            due = std::max(due + std::chrono::microseconds(16667), Clock::now());
            const auto a = Clock::now();
            ok = nodus_headless_step(top, 1. / 60) != 0;
            busy += std::chrono::duration<double, std::milli>(Clock::now() - a).count();
            if (++ticks % 60) continue;
            const auto f = found(net);
            for (; told < f.scores.size(); ++told) {
                const auto& s = f.scores[told];
                std::printf("%6.1f s | mic %5.1f %5.1f %5.1f dB | found %5.1f %5.1f %5.1f dB (outputs %u %u %u) | a tick %.2f ms | %.0f ms later | %llu gaps in %llu\n", s.seconds, s.before[0], s.before[1],
                            s.before[2], s.after[0], s.after[1], s.after[2], s.output[0] + 1, s.output[1] + 1, s.output[2] + 1, busy / double(ticks), f.heard.late_ms, (unsigned long long)f.heard.gaps, (unsigned long long)f.heard.packets);
            }
            if (ticks % 300 == 0) tell(net, before, 300);
            if (ticks % 600 == 0 && told == 0) std::printf("%ld ticks, %.2f ms each, %llu packets out\n", ticks, busy / double(ticks), (unsigned long long)f.heard.packets);
        }
        nodus_headless_meter_edges(top, 0, "");
        if (page) nodus_headless_graph_report_finish(top, 1);
        nodus_headless_destroy(top);
        std::printf("done, %zu scores\n", told);
        return told ? 0 : 1;
    } catch (const std::exception& e) { std::printf("FAIL %s\n", e.what()); return 1; }
}
