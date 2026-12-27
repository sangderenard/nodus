// Whether the graph timing can be believed, on test graphs whose true numbers every station counts for itself, and whether
// what is found on a clone holds on the running graph it was copied from.
//
//   mock_network_test <work folder> rows                  compiles the two rows, so that the others need not
//   mock_network_test <work folder> counts [network]...   the meter's counts against the true ones, every table on the tick
//                                                         and then every table Free; and a tick with timing off, on, off
//   mock_network_test <work folder> hurry [network]...    the timing lent and taken away as fast as can be, tables Free
//   mock_network_test <work folder> tune [network]...     a live graph runs at 60 ticks a second. Its state is copied to a
//                                                         file; the tuner loads that state, runs a burst of ticks, measures,
//                                                         stops and rests, for each thing it tries. What it finds is put on
//                                                         the live graph in turns with what it had, each time undoing itself,
//                                                         and judged there by the stations' own counts and a stopwatch.
//   mock_network_test <work folder> solve:<nodus_graph_solve>[:minutes] [network]...   the same with the program that is deployed: it
//                                                         is started beside the live graph and told to keep what it proves. The graph
//                                                         has a link for it, on which it offers itself for tuning; some dial the tuner
//                                                         and some are dialled. Before and after are judged here.
//   mock_network_test <work folder> direct:<nodus_graph_solve>[:minutes] [network]...   the same with --direct: no child, over a policy port
#include "../tools/house_build/policy_port.h"   // first: winsock2.h before windows.h
#include "nodus_link.h"
#undef near
#undef far
#include "clone_tuner.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <mutex>
#include <set>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#endif

using namespace clone_tuner;
namespace {
int failures = 0;
// ---- counts ------------------------------------------------------------------------------------------------------------
struct Row { std::string network, mode; int cables = 0, wrong = 0; std::string first; double off = 0, on = 0, again = 0, dearer = 0, doubt = 0, left = 0, unsure = 0; bool gone = false; };

Row counts(const mock::Network& n, const mock::Rows& rows, const std::string& folder, bool free) {
    Row out{n.name, free ? "Free" : "on the tick"};
    Graph g;
    g.top = mock::build(n, rows, folder);
    page(g.top, n.name + ", counts " + out.mode);
    auto* net = mock::inside(g.top);
    if (free) for (int m = 0; m < int(n.stations.size()); ++m) mock::must(nodus_headless_set_module_exec_mode(net, m, 3) && nodus_headless_set_module_free_clock(net, m, 1), "not Free");
    for (int k = 0; k < 30; ++k) g.step();
    using All = std::vector<mock::Counts>;
    All before, began, late, ended;
    std::uint64_t runs = 0;
    bool quiet = !run_of(net, 0, &runs);
    before = mock::truth(net, n);
    g.listen(4000, [&] { began = mock::truth(net, n); });
    for (int k = 0; k < 180; ++k) g.step();
    late = mock::truth(net, n);
    const auto s = g.look([&] { ended = mock::truth(net, n); });
    const All after = mock::truth(net, n);
    int canvas = -1;
    for (std::size_t c = 0; c < s.canvases.size(); ++c) if (s.canvases[c].parent_canvas == 0) canvas = int(c);
    std::size_t at = 0;
    for (std::size_t e = 0; e < s.edges.size(); ++e) {
        if (s.edges[e].canvas != canvas) continue;
        const auto& c = n.cables[at++];
        const auto& r = s.edge_readings[e];
        const auto a = std::size_t(c.a), b = std::size_t(c.b), o = std::size_t(c.out), i = std::size_t(c.in);
        const bool reads = i < n.stations[b].settings.inputs;
        const auto sent = [&](const All& x) { return x[a].sent[o]; };
        const auto taken = [&](const All& x) { return x[b].taken[i]; };
        const auto lost = [&](const All& x) { return x[b].missed[i]; };
        const auto refused = [&](const All& x) { return x[a].refused[o]; };
        ++out.cables;
        // On the tick a boundary is one moment and the numbers are the same. With tables Free they lie between what was
        // counted just before and just after the two moments.
        const auto same = [&](std::uint64_t counted, const auto& of, const char* what) {
            const auto low = free ? of(late) - std::min(of(late), of(began)) : of(ended) - of(began), high = free ? of(after) - of(before) : low;
            if (counted >= low && counted <= high) return true;
            if (out.first.empty()) out.first = n.stations[a].name + " -> " + n.stations[b].name + ": " + what + " counted " + std::to_string(counted) + ", true " + std::to_string(low) + (high != low ? " to " + std::to_string(high) : "");
            return false;
        };
        bool right = same(r.writes, sent, "sent") && same(r.reads, taken, "taken") && same(r.refused, refused, "refused");
        if (right && reads) {
            // Of those not taken, some wait. The gaps a reader has met are all overwritten; the rest it has not come to.
            const auto left = std::int64_t(r.writes) - std::int64_t(r.reads) - std::int64_t(r.dropped);
            const auto gaps = free ? std::uint64_t(0) : lost(ended) - lost(began);
            if (left > c.slots || left < -c.slots || (!c.keep && r.dropped) || (!free && r.dropped + std::uint64_t(c.slots) < gaps)) {
                right = false;
                if (out.first.empty()) out.first = n.stations[a].name + " -> " + n.stations[b].name + ": sent less taken less overwritten is " + std::to_string(left);
            }
        }
        // A table that has the cable and never takes from it is a reader all the same: nothing taken, all else overwritten
        // or waiting.
        if (right && !reads && (unread(r) ? r.dropped != 0 : r.writes > r.dropped + std::uint64_t(c.slots) || r.dropped > r.writes + std::uint64_t(c.slots))) { right = false; if (out.first.empty()) out.first = "what became of " + n.stations[a].name + " -> " + n.stations[b].name; }
        if (right && reads && unread(r) && taken(ended) > 0) { right = false; if (out.first.empty()) out.first = "nobody seen to read " + n.stations[a].name + " -> " + n.stations[b].name; }
        out.wrong += !right;
    }
    if (at != n.cables.size()) { ++out.wrong; out.first = "cables missing from the reading"; }

    // Off, on and off again, in turns: how long a tick takes, by a stopwatch outside the graph.
    const auto ticks = [&](int k) { std::vector<double> v; g.stepped = [&](double ms) { v.push_back(ms * 1000); }; while (k--) g.step(); g.stepped = {}; return middle(v); };
    g.ask(hook::request(hook::Op::MeterEdges, 1, -1, -1, 0, -1, "", nullptr, 0));
    g.step();
    out.gone = quiet && !run_of(net, 0, &runs) && !run_of(g.top, 0, &runs);
    std::vector<double> off, on, again, dearer, left;
    for (int k = 0; k < 12; ++k) {
        off.push_back(ticks(25));
        g.listen(4000);
        on.push_back(ticks(25));
        g.ask(hook::request(hook::Op::MeterEdges, 1, -1, -1, 0, -1, "", nullptr, 0));
        again.push_back(ticks(25));
        dearer.push_back(on.back() - (off.back() + again.back()) / 2);
        left.push_back(again.back() - off.back());
    }
    // Pair by pair, so that what drifts over the minute falls out. 3.1 standard errors: 99 in 100 for twelve pairs.
    out.off = middle(off); out.on = middle(on); out.again = middle(again);
    out.dearer = mean(dearer); out.doubt = 3.1 * error_of(dearer); out.left = mean(left); out.unsure = 3.1 * error_of(left);
    off_the_page(g.top);
    nodus_headless_destroy(g.top);
    return out;
}

// Lent and taken away again and again, readings between, while every table runs Free: whatever a run and a loan could
// both be in the middle of, they are. The packets are still numbered right at the end.
int hurry(const mock::Network& n, const mock::Rows& rows, const std::string& folder, double seconds) {
    Graph g;
    g.top = mock::build(n, rows, folder);
    page(g.top, n.name + ", hurry");
    auto* net = mock::inside(g.top);
    for (int m = 0; m < int(n.stations.size()); ++m) mock::must(nodus_headless_set_module_exec_mode(net, m, 3) && nodus_headless_set_module_free_clock(net, m, m % 2), "not Free");
    g.hurried = true;
    int loans = 0;
    for (const auto a = Clock::now(); ms_since(a) < 1000 * seconds; ++loans) {
        g.listen(loans % 3 ? 4000 : 3);
        if (loans % 2) g.look();
        g.ask(hook::request(hook::Op::MeterEdges, 1, -1, -1, 0, -1, "", nullptr, 0));
        if (loans % 5 == 0) g.step();
    }
    off_the_page(g.top);
    nodus_headless_destroy(g.top);
    return loans;
}

// ---- tune --------------------------------------------------------------------------------------------------------------
struct Verdict {
    std::string network, state;
    double clone_gain = 0, clone_doubt = 0, live_gain = 0, live_doubt = 0, delivered = 1, later = 0, beside = 0;
    int pairs_better = 0, pairs = 0, bursts = 0;
    bool attractive = false, right = false;
    std::string unlike;
};
Verdict tune(const mock::Network& n, const mock::Rows& rows, const std::string& folder, int tries, const std::string& program, const std::string& library) {
    Verdict v;
    v.network = n.name;
#ifdef _WIN32
    _putenv_s("MOCK_NAME", n.name.c_str());            // for the bursts' processes
#endif
    std::atomic<bool> busy{false};
    Live live(mock::build(n, rows, folder), busy, n.name);
    std::this_thread::sleep_for(std::chrono::seconds(2));
    Clone clone{folder + "/clone.canvas", program, library, busy};
    live.between_ticks([&](Graph& g) { mock::must(nodus_headless_save_file(g.top, clone.file.c_str()), "the live graph's state is not copied"); });
    std::vector<view::Reading> plain;
    for (int k = 0; k < 5; ++k) plain.push_back(clone.burst({}, {}));
    const auto usual = solve::usual(plain);
    if (tries == 0) {   // "tune:0": only which tables the graph waits for, by holding each up on the clone
        for (const auto& p : pulls(clone, {}, usual, 10, 6000))
            std::printf("held up | %s | %-10s works %.2f ms, a tick loses %.2f +- %.2f of what it is held up by\n", n.name.c_str(), usual.all.tables[std::size_t(p.table)].name.c_str(), p.ms, p.pull, p.doubt);
        std::fflush(stdout);
        std::_Exit(0);
    }
    // The running graph is looked at once, for two seconds, and is then left as it was.
    view::Reading here;
    live.between_ticks([&](Graph& g) { g.listen(600); here = view::read(g.look()); });
    std::this_thread::sleep_for(std::chrono::seconds(2));
    live.between_ticks([&](Graph& g) { here = view::between(here, view::read(g.look())); g.ask(hook::request(hook::Op::MeterEdges, 1, -1, -1, 0, -1, "", nullptr, 0)); });
    v.unlike = solve::copy_shape_difference(here, usual.all);
    if (v.unlike.empty() && solve::missing_feedback(here, usual.all))
        v.unlike = "a lossless feedback loop never started";
    v.bursts = clone.bursts;
    if (!v.unlike.empty()) { v.right = n.answer == mock::Answer::refuse; return v; }
    const auto may = solve::candidates(usual.all);
    solve::Search search(may, 5, solve::first_to_try(usual.all, may), true);
    for (int k = 0; !search.done(); ++k) {
        if (k == tries) search.finish();
        if (search.done()) break;
        const auto state = search.next();
        const bool against = search.on_reference();
        const auto m = solve::judge(clone.burst(state, usual.all), usual, state);
        search.measured(m);
        std::printf("try %d | %s | cost %.3f, a tick %.3f ms, work %.3f, fresh %.2f in ticks %.2f in time | %s | tried %d, kept %d, noise %.3f%s%s | %s\n", k + 1, against ? "best so far" : "candidate  ", m.cost, m.tick, m.work, m.fresh_ticks, m.fresh_time, m.sound ? "sound" : m.why.c_str(),
                    search.tried(), search.kept(), search.noise(), search.finishing() ? ", finishing" : "", search.done() ? ", done" : "", told(state, usual.all).c_str());
    }
    const auto best = search.best();
    v.state = told(best, usual.all);
    v.clone_gain = search.gain(); v.clone_doubt = search.doubt(); v.bursts = clone.bursts;
    v.attractive = !best.empty() && v.clone_gain >= .05 && v.clone_gain >= 3 * v.clone_doubt;
    const auto [beside, alone] = live.beside_and_alone();
    v.beside = middle(beside) / std::max(middle(alone), 1e-9) - 1;

    // On the live graph, in turns. A trial undoes itself, so whatever happens to this program it has its own settings back.
    struct Turn { double tick = 0, delivered = 0, age = 0; };
    const auto turn = [&](bool changed) {
        if (changed) live.between_ticks([&](Graph& g) { const auto r = g.put(Graph::as_policy(best, usual.all), 600); mock::must(r.status == int(gp::Status::done), "the live graph refused the state, " + std::to_string(r.status)); });
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        std::vector<mock::Counts> a, b;
        live.between_ticks([&](Graph& g) { a = mock::truth(mock::inside(g.top), n); });
        live.ticks();
        std::this_thread::sleep_for(std::chrono::milliseconds(2500));
        Turn t;
        t.tick = mean(live.ticks());
        live.between_ticks([&](Graph& g) { b = mock::truth(mock::inside(g.top), n); });
        if (changed) live.between_ticks([](Graph& g) { g.revert(); });
        double ages = 0, us = 0;
        for (std::size_t m = 0; m < n.stations.size(); ++m) if (n.stations[m].settings.role == mock::sink) {
            t.delivered += double(b[m].jobs - a[m].jobs); ages += double(b[m].ages - a[m].ages); us += double(b[m].age_us - a[m].age_us);
        }
        t.age = us / std::max(ages, 1.) / 1000;
        return t;
    };
    if (v.attractive) {
        std::vector<double> gains, shares, later;
        for (int k = 0; k < 4; ++k) {
            const auto was = turn(false), is = turn(true);
            gains.push_back(1 - is.tick / std::max(was.tick, 1e-9));
            shares.push_back(is.delivered / std::max(was.delivered, 1.));
            later.push_back(is.age - was.age);
            v.pairs_better += gains.back() > 0;
            ++v.pairs;
        }
        v.live_gain = mean(gains); v.live_doubt = error_of(gains); v.delivered = mean(shares); v.later = mean(later);
    }
    v.right = n.answer == mock::Answer::leave ? !v.attractive : n.answer == mock::Answer::gain && v.attractive && v.pairs_better == v.pairs && v.live_gain >= .05 && v.delivered >= .95;
    return v;
}
Verdict solved(const mock::Network& n, const mock::Rows& rows, const std::string& stream, const fs::path& folder, const std::string& solver, double minutes, int port) {
    Verdict v;
    v.network = n.name;
    fs::create_directories(folder);
    auto* top = mock::build(n, rows, folder.string());
    // Odd ones dial the tuner, even ones are dialled by it; a third may not be held, a third when asked, a third when the program in it says so.
    const bool dials = (port / 10) % 2, reports = stream.empty() && (port / 10) % 5 == 0;   // every fifth only wants to be told
    const int hold = (port / 10) % 3;
    const auto key = (folder / "link.key").generic_string();
    { nodus::link::Key k{}; nodus::link::random_bytes(k.data(), k.size()); std::ofstream(key, std::ios::binary).write(reinterpret_cast<const char*>(k.data()), std::streamsize(k.size())); }
    if (!stream.empty()) {                             // the old way: only a policy port, and every state on this very graph
        auto link = house_build::solver_policy;
        link.port = std::uint16_t(port);
        const auto [table, row] = house_build::lay_policy_stream(top, link, stream.c_str(), false);
        house_build::connect_policy_port(top, table, row, link);
    } else {
    mock::must(dials ? nodus_headless_open_link_dial(top, "tuner", "ws", "127.0.0.1", std::uint16_t(port), "tuning", key.c_str()) :
                       nodus_headless_open_link_host(top, "tuner", "tuning", std::uint16_t(port), 0, key.c_str()) == port, "no link");
    mock::must(nodus_headless_offer_tuning(top, "tuner", (folder / "kit").string().c_str(), hold, !reports, 600), "tuning is not offered");
    if (hold == 2) {
        const std::uint64_t one[1] = {1};
        const std::uint8_t yes = 1;
        const auto word = nodus_tensor_create(NODUS_DTYPE_U8, 1, one);
        nodus_tensor_write(word, 0, &yes, 1);
        mock::must(nodus_headless_canvas_port_publish(top, "tuner.may_hold", &word, sizeof word), "the graph's word on being held");
    }
    }
    std::atomic<bool> none{false};
    Live live(top, none, n.name);
    std::this_thread::sleep_for(std::chrono::seconds(2));
    struct Seen { double tick = 0, delivered = 0, age = 0; std::vector<std::array<int, 6>> set; };
    const auto look = [&] {
        Seen s;
        std::vector<mock::Counts> a, b;
        live.between_ticks([&](Graph& g) { a = mock::truth(mock::inside(g.top), n); });
        live.ticks();
        std::this_thread::sleep_for(std::chrono::seconds(6));
        s.tick = mean(live.ticks());
        live.between_ticks([&](Graph& g) {
            b = mock::truth(mock::inside(g.top), n);
            std::vector<std::uint8_t> out(1 << 20);
            const auto ask = gp::encode(gp::Policy{});
            const auto size = nodus_headless_graph_policy(g.top, ask.data(), std::int64_t(ask.size()), out.data(), std::int64_t(out.size()));
            gp::Policy now;
            mock::must(size > std::int64_t(sizeof(gp::Receipt)) && gp::decode(out.data() + sizeof(gp::Receipt), std::size_t(size) - sizeof(gp::Receipt), now), "the settings are not read");
            for (const auto& t : now.tables) s.set.push_back({t.module, t.mode, t.skip, t.clock, t.batch, t.workers});
        });
        double ages = 0, us = 0;
        for (std::size_t m = 0; m < n.stations.size(); ++m) if (n.stations[m].settings.role == mock::sink) {
            s.delivered += double(b[m].jobs - a[m].jobs); ages += double(b[m].ages - a[m].ages); us += double(b[m].age_us - a[m].age_us);
        }
        s.age = us / std::max(ages, 1.) / 1000;
        return s;
    };
    const auto was = look();
    const auto quoted = [](const std::string& s) { return '"' + s + '"'; };
    const auto log = folder / "solve.log";
    std::string command = quoted(solver) + " --nodus-root=" + quoted(NODUS_REPO_ROOT) + " --module-library-root=" + quoted(NODUS_REPO_ROOT "/module_library") + " --out=" + quoted((folder / "solve").string()) +
                          " --keep --minutes=" + std::to_string(minutes) +
                          (!stream.empty() ? " --direct --policy-port=" + std::to_string(port) : dials ? " --open-link=tuning:" + std::to_string(port) + ":" + key : " --keep-link=ws:127.0.0.1:" + std::to_string(port) + ":tuning:" + key) + " --label=" + quoted(n.name + ", solved");
    if (stream.empty() && hold) command += " --hold";
    if (on_a_page()) command += " --page=" + quoted(std::getenv("MOCK_PAGE"));
#ifdef _WIN32
    command = quoted(command + " > " + quoted(log.string()) + " 2>&1");
#else
    command += " > " + quoted(log.string()) + " 2>&1";
#endif
    const int ended = std::system(command.c_str());
    std::ifstream said_by(log);
    const std::string said{std::istreambuf_iterator<char>(said_by), {}};
    std::this_thread::sleep_for(std::chrono::seconds(2));
    const auto is = look();
    const bool kept = said.find("\"kept\",\"done\":true") != std::string::npos, refused = said.find("not like the graph") != std::string::npos, touched = was.set != is.set;
    v.live_gain = 1 - is.tick / std::max(was.tick, 1e-9);
    v.delivered = is.delivered / std::max(was.delivered, 1.);
    v.later = is.age - was.age;
    v.attractive = kept;
    const auto from = said.rfind("on the running graph:");
    v.state = std::string(kept ? "kept" : refused ? "copy refused" : ended ? "NO ANSWER" : "left alone") + (from == std::string::npos ? "" : " | " + said.substr(from, said.find('\n', from) - from));
    // What was found has to have reached the graph it is about, and nothing may be left standing still.
    std::string told;
    int still = 0;
    live.between_ticks([&](Graph& g) {
        std::vector<char> b(1 << 16);
        if (nodus_headless_tuning_findings(g.top, "tuner", b.data(), std::int64_t(b.size())) > 0) told = b.data();
        for (int m = 0; m < nodus_headless_get_module_count(g.top); ++m) { std::int32_t p = 0; still += nodus_headless_get_module_paused(g.top, m, &p) && p; }
    });
    if (!stream.empty()) { v.right = !still && !ended && (n.answer == mock::Answer::gain ? touched && v.live_gain >= .05 && v.delivered >= .95 : v.delivered >= .95); return v; }
    v.state += std::string(" | ") + (dials ? "dials" : "is dialled") + (hold ? hold == 1 ? ", held when asked" : ", held by its own word" : ", never held") + (reports ? ", only told" : "") +
               (said.find("the graph stands still") != std::string::npos ? ", stood still" : "") + (still ? ", LEFT STANDING" : "") + " | told: " + told.substr(0, 90);
    const bool in_order = !told.empty() && !still && (!hold || refused || said.find("the graph stands still") != std::string::npos);
    if (!kept && (v.delivered < .9 || v.delivered > 1.1)) { v.state += ", NOT AS IT WAS"; still = 1; }
    v.right = in_order && !(still && !kept) && (reports && n.answer == mock::Answer::gain ? !ended && !kept && !touched && told.find("keeps nothing") != std::string::npos :
              n.answer == mock::Answer::leave ? !ended && !kept && !touched : n.answer == mock::Answer::refuse ? ended && refused && !touched :
              !ended && kept && touched && v.live_gain >= .05 && v.delivered >= .95);
    return v;
}
// The two rows, from one library for a work folder: Nodus compiles them once, and several networks can be tried side by side.
mock::Rows rows_of(const fs::path& folder) {
    const mock::Rows rows{headless_rows::build_named("mock_station", folder / "module_library"), headless_rows::build_named("canvas_row", folder / "module_library")};
    mock::must(!rows.station.empty() && !rows.canvas.empty(), "a row did not build");
    return rows;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) { std::printf("usage: mock_network_test <work folder> rows|counts|hurry|tune [network]...\n"); return 2; }
    const auto work = fs::path(argv[1]) / ("mock_" + std::to_string(std::chrono::system_clock::now().time_since_epoch().count()));
    std::string what = argv[2];
    int tries = 90;                                    // "tune:12" tries twelve states
    std::string solver;
    double minutes = 6;
    if (what.starts_with("solve:") || what.starts_with("direct:")) {
        const auto kind = what.substr(0, what.find(':'));
        solver = what.substr(kind.size() + 1);
        if (const auto at = solver.rfind(':'); at != std::string::npos && at > 1) { minutes = std::atof(solver.c_str() + at + 1); solver.resize(at); }
        what = kind;
    }
    if (const auto at = what.find(':'); at != std::string::npos) { tries = std::max(0, std::atoi(what.c_str() + at + 1)); what.resize(at); }
    if (what != "burst") fs::create_directories(work);
    const std::set<std::string> only(argv + 3, argv + argc);
    try {
        const mock::Rows rows = rows_of(argv[1]);
        if (what == "rows") return 0;
        if (what == "burst") { burst(argv[3], std::atoi(argv[4]), std::atoi(argv[5])); return 0; }
        std::printf("%u cores, %.0f rounds a microsecond\n", std::thread::hardware_concurrency(), mock::rounds_a_microsecond());
        const auto stream = what == "direct" ? headless_rows::build_named("tcp_byte_stream", fs::path(argv[1]) / "module_library") : std::string();
        int nth = 0;
        for (const auto& n : mock::networks()) {
            ++nth;
            if (!only.empty() && !only.count(n.name)) continue;
            try {
                if (what == "solve" || what == "direct") {
                    const auto v = solved(n, rows, stream, work / std::to_string(nth), solver, minutes, 21000 + 10 * nth);
                    failures += !v.right;
                    std::printf("proof | %-15s | %s | live tick %.1f %% shorter, delivered %.0f %%, later by %.2f ms | %s\n", v.network.c_str(), v.right ? "ok  " : "MISS", 100 * v.live_gain, 100 * v.delivered, v.later, v.state.c_str());
                    std::fflush(stdout);
                } else if (what == "hurry") {
                    std::printf("proof | %-15s | %d loans given and taken back in 20 s\n", n.name.c_str(), hurry(n, rows, work.string(), 20));
                    std::fflush(stdout);
                } else if (what == "counts") for (const bool free : {false, true}) {
                    const auto r = counts(n, rows, work.string(), free);
                    const bool matches = std::fabs(r.left) <= r.unsure;
                    failures += r.wrong || !r.gone || !matches;
                    std::printf("proof | %-15s | %-11s | %2d cables, %2d wrong | gone after: %s | us a tick: off %.1f, on %.1f, off again %.1f | on costs %+.1f +- %.1f | left behind %+.1f +- %.1f%s%s%s\n", r.network.c_str(), r.mode.c_str(), r.cables, r.wrong,
                                r.gone ? "yes" : "NO", r.off, r.on, r.again, r.dearer, r.doubt, r.left, r.unsure, matches ? "" : " DIFFER", r.first.empty() ? "" : " | ", r.first.c_str());
                    std::fflush(stdout);
                } else {
                    const auto v = tune(n, rows, work.string(), tries, fs::absolute(argv[0]).string(), fs::absolute(argv[1]).string());
                    failures += !v.right;
                    std::printf("proof | %-15s | %s | clone %.1f %% +- %.1f in %d bursts | %s | live %.1f %% +- %.1f, better in %d of %d, delivered %.0f %%, later by %.2f ms | a live tick beside the clone %+.1f %% | %s\n",
                                v.network.c_str(), v.right ? "ok  " : "MISS", 100 * v.clone_gain, 100 * v.clone_doubt, v.bursts, !v.unlike.empty() ? ("copy refused: " + v.unlike).c_str() : v.attractive ? "tried" : "left alone", 100 * v.live_gain, 100 * v.live_doubt,
                                v.pairs_better, v.pairs, 100 * v.delivered, v.later, 100 * v.beside, v.state.c_str());
                    std::fflush(stdout);
                }
            } catch (const std::exception& e) { ++failures; std::printf("proof | %-15s | FAILED: %s\n", n.name.c_str(), e.what()); std::fflush(stdout); }
        }
    } catch (const std::exception& e) { std::printf("FAIL %s\n", e.what()); return 1; }
    std::printf("%d failures\n", failures);
    return failures ? 1 : 0;
}
