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
#include "mock_networks.h"
#include "canvas_timing_snapshot.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "graph_solver.h"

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

namespace {
namespace fs = std::filesystem;
namespace hook = nodus::canvas_hook;
namespace gp = nodus::graph_policy;
namespace solve = studio::graph_solver;
namespace view = studio::graph_view;
using Clock = std::chrono::steady_clock;
constexpr double frame = 1. / 60;
int failures = 0;
// Nodus's own graph page (HOUSE_RUN_GRAPH's) of whatever runs here, one entry a graph, when MOCK_PAGE names a file.
bool on_a_page() { const char* p = std::getenv("MOCK_PAGE"); return p && *p; }
void page(NodusHeadlessGraph* top, const std::string& label) {
    if (on_a_page() && !nodus_headless_graph_report_begin(top, std::getenv("MOCK_PAGE"), label.c_str(), label.c_str())) std::printf("%s has no page\n", label.c_str());
}
void off_the_page(NodusHeadlessGraph* top) { nodus_headless_graph_report_finish(top, 1); }

// Said since the counts were corrected; a build from before does not say it, and can be put to the same test.
template <class R> bool unread(const R& r) { if constexpr (requires { r.unread; }) return r.unread; else return false; }
double ms_since(Clock::time_point a) { return std::chrono::duration<double, std::milli>(Clock::now() - a).count(); }
double middle(std::vector<double> v) { if (v.empty()) return 0; std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(v.size() / 2), v.end()); return v[v.size() / 2]; }
double mean(const std::vector<double>& v) { double a = 0; for (const double x : v) a += x; return v.empty() ? 0 : a / double(v.size()); }
double error_of(const std::vector<double>& v) { const double m = mean(v); double s = 0; for (const double x : v) s += (x - m) * (x - m); return v.size() > 1 ? std::sqrt(s / double(v.size() - 1) / double(v.size())) : 0; }
bool run_of(NodusHeadlessGraph* g, int m, std::uint64_t* runs) { double s = 0; return nodus_headless_get_module_timing(g, m, runs, &s) != 0; }

// One graph stepped at its pace by whoever has it. An answer is that of the first boundary after the asking.
struct Graph {
    NodusHeadlessGraph* top{};
    Clock::time_point due = Clock::now();
    std::function<void(double)> stepped;       // the milliseconds a tick took
    bool hurried = false;                      // no pace: the next tick at once
    void step(bool paced = true) {
        if (paced && !hurried) { std::this_thread::sleep_until(due); due = std::max(due + std::chrono::microseconds(16667), Clock::now()); }
        const auto a = Clock::now();
        mock::must(nodus_headless_step(top, frame), "a tick did not run");
        const double ms = ms_since(a);
        if (stepped) stepped(ms);
    }
    std::vector<std::uint8_t> ask(const std::vector<std::uint8_t>& request, const std::function<void()>& at_boundary = {}) {
        const std::uint64_t shape[1] = {request.size()};
        std::uint64_t t = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
        mock::must(t && nodus_tensor_write(t, 0, request.data(), request.size()) == std::int64_t(request.size()) &&
                   nodus_headless_canvas_port_publish(top, "requests", &t, sizeof(t)), "the request was not taken");
        for (int k = 0; k < 40; ++k) {
            step();
            if (!k && at_boundary) at_boundary();
            std::size_t got = 0;
            if (!nodus_headless_canvas_port_consume(top, "answers", &t, sizeof(t), &got) || got != sizeof(t)) continue;
            NodusTensorDesc d{};
            std::vector<std::uint8_t> out;
            if (nodus_tensor_describe(t, &d) == NODUS_OK) { out.resize(d.total_bytes); nodus_tensor_read(t, 0, out.data(), out.size()); }
            nodus_tensor_destroy(t);
            return out;
        }
        throw std::runtime_error("no answer from the hook port");
    }
    void listen(int ticks, const std::function<void()>& at_boundary = {}) { ask(hook::request(hook::Op::MeterEdges, 1, -1, -1, ticks, -1, window.c_str(), nullptr, 0), at_boundary); }
    std::string window = "mock";                       // what a lent window is called on the page
    std::vector<std::uint8_t> look_bytes() { return ask(hook::timing_request(2, false, true)); }
    hook::TimingSnapshot look(const std::function<void()>& at_boundary = {}) { return snapshot(ask(hook::timing_request(2, false, true), at_boundary)); }
    static hook::TimingSnapshot snapshot(const std::vector<std::uint8_t>& bytes) {
        hook::Result head;
        hook::TimingSnapshot s;
        mock::must(hook::decode_timing_snapshot(bytes.data(), bytes.size(), head, s), "the reading does not decode");
        return s;
    }
    gp::Receipt policy(const gp::Policy& p) {
        const auto bytes = gp::encode(p);
        std::vector<std::uint8_t> out(1 << 20);
        mock::must(nodus_headless_graph_policy(top, bytes.data(), std::int64_t(bytes.size()), out.data(), std::int64_t(out.size())) >= std::int64_t(sizeof(gp::Receipt)), "no policy receipt");
        gp::Receipt r;
        std::memcpy(&r, out.data(), sizeof(r));
        return r;
    }
    gp::Receipt put(gp::Policy p, std::uint32_t trial) {
        p.head.topology = policy({}).topology;
        p.head.command = std::uint32_t(gp::Command::apply);
        p.head.trial_ticks = trial;
        return policy(p);
    }
    static gp::Policy as_policy(const solve::State& state, const view::Reading& of) {
        gp::Policy p;
        for (const auto& [t, s] : state) {
            gp::Table r;
            r.canvas = of.tables[std::size_t(t)].canvas; r.module = of.tables[std::size_t(t)].module;
            r.mode = s.mode; r.skip = s.skip; r.clock = s.clock;
            p.tables.push_back(r);
        }
        return p;
    }
    void revert() {
        gp::Policy p;
        p.head.topology = policy(p).topology;
        p.head.command = std::uint32_t(gp::Command::revert);
        const auto r = policy(p);
        mock::must(r.status == int(gp::Status::done) || r.status == int(gp::Status::no_trial), "the trial was not undone, " + std::to_string(r.status));
    }
};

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
// The running graph, on a thread of its own at its own pace. What is asked of it is done between two of its ticks.
class Live {
public:
    Live(NodusHeadlessGraph* top, std::atomic<bool>& clone_busy, const std::string& name) {
        g_.top = top;
        page(top, name + ", live");
        g_.window = name + ", live, first look";
        g_.stepped = [&](double ms) { std::lock_guard lock(mu_); ticks_.push_back(ms); (clone_busy ? beside_ : alone_).push_back(ms); };
        thread_ = std::thread([this, name] {
            for (std::uint64_t k = 0;; ++k) {
                // The page's times: ten seconds lent, over and over, in both halves of every comparison alike.
                if (on_a_page() && k % 660 == 0) nodus_headless_meter_edges(g_.top, 600, (name + ", live, last ten seconds").c_str());
                {
                    std::unique_lock lock(mu_);
                    if (over_) return;
                    if (auto work = std::move(work_)) { work_ = {}; lock.unlock(); try { work(g_); } catch (...) { failed_ = std::current_exception(); } lock.lock(); done_ = true; cv_.notify_all(); }
                }
                g_.step();
            }
        });
    }
    ~Live() { { std::lock_guard lock(mu_); over_ = true; } thread_.join(); off_the_page(g_.top); nodus_headless_destroy(g_.top); }
    void between_ticks(std::function<void(Graph&)> work) {
        std::unique_lock lock(mu_);
        done_ = false; work_ = std::move(work);
        cv_.wait(lock, [&] { return done_; });
        if (auto failed = std::exchange(failed_, nullptr)) std::rethrow_exception(failed);
    }
    std::vector<double> ticks() { std::lock_guard lock(mu_); return std::exchange(ticks_, {}); }
    std::pair<std::vector<double>, std::vector<double>> beside_and_alone() { std::lock_guard lock(mu_); return {beside_, alone_}; }
private:
    Graph g_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::function<void(Graph&)> work_;
    std::exception_ptr failed_;
    bool done_{}, over_{};
    std::vector<double> ticks_, beside_, alone_;
    std::thread thread_;
};

std::vector<std::uint8_t> file_bytes(const fs::path& p) { return mock::file_bytes(p.string()); }
void to_file(const fs::path& p, const std::vector<std::uint8_t>& bytes) { std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size())); }

// One burst, in a process of its own that runs only where nobody else wants the machine: it loads the state, runs it with
// the settings it was given, measures `ticks` of it, and is gone.
void burst(const fs::path& job, int warm, int ticks) {
#ifdef _WIN32
    SetPriorityClass(GetCurrentProcess(), IDLE_PRIORITY_CLASS);
#endif
    Graph g;
    g.top = nodus_headless_create();
    mock::must(nodus_headless_load_file(g.top, (job / "clone.canvas").string().c_str()), "the clone does not load");
    if (const auto bytes = file_bytes(job / "policy.bin"); !bytes.empty()) {
        gp::Policy p;
        mock::must(gp::decode(bytes.data(), bytes.size(), p) && g.put(p, 0).status == int(gp::Status::done), "the clone refused a state");
    }
    if (const char* name = std::getenv("MOCK_NAME")) { page(g.top, std::string(name) + ", clone"); g.window = std::string(name) + ", clone, measured"; }
    for (int k = 0; k < warm; ++k) g.step();
    g.listen(600);
    const auto first = g.look_bytes();
    for (int k = 0; k < ticks; ++k) g.step();
    const auto last = g.look_bytes();
    off_the_page(g.top);
    nodus_headless_destroy(g.top);
    to_file(job / "first.bin", first);
    to_file(job / "last.bin", last);
}

// The clone: a state in a file, and between two bursts nothing at all, for as long as keeps it to its share of the time.
struct Clone {
    std::string file, program, library;
    std::atomic<bool>& busy;
    double share = 1. / 3, worked = 0;
    int bursts = 0;
    view::Reading burst(const solve::State& state, const view::Reading& of, int warm = 8, int ticks = 36) {
        const auto began = Clock::now();
        const auto job = fs::path(file).parent_path();
        to_file(job / "policy.bin", state.empty() ? std::vector<std::uint8_t>{} : gp::encode(Graph::as_policy(state, of)));
        fs::remove(job / "last.bin");
        busy = true;
        const auto quoted = [](const std::string& s) { return '"' + s + '"'; };
        const int ended = std::system(quoted(quoted(program) + " " + quoted(library) + " burst " + quoted(job.string()) + " " + std::to_string(warm) + " " + std::to_string(ticks) +
                                             " > " + quoted((job / "burst.log").string()) + " 2>&1").c_str());
        busy = false;
        mock::must(!ended && fs::exists(job / "last.bin"), "a burst ended with " + std::to_string(ended));
        auto window = view::between(view::read(Graph::snapshot(file_bytes(job / "first.bin"))), view::read(Graph::snapshot(file_bytes(job / "last.bin"))));
        ++bursts;
        const double took = ms_since(began);
        worked += took;
        std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(took * (1 / share - 1)));
        return window;
    }
};
std::string told(const solve::State& s, const view::Reading& of) {
    std::string out;
    for (const auto& [t, set] : s) {
        const auto& name = of.tables[std::size_t(t)].name;
        out += (out.empty() ? "" : ", ") + name + " " + (set.mode == 3 ? "Free" : set.mode == solve::leave ? "as it was" : "mode " + std::to_string(set.mode)) +
               (set.mode == 3 && set.clock != solve::leave ? set.clock == 0 ? " as ports allow" : set.clock == 1 ? " each frame" : set.clock > 1 ? " every " + std::to_string(set.clock) + " us" : " with its input" : "") +
               (set.skip > 0 ? " skipping " + std::to_string(set.skip) : "");
    }
    return out.empty() ? "nothing" : out;
}
struct Verdict {
    std::string network, state;
    double clone_gain = 0, clone_doubt = 0, live_gain = 0, live_doubt = 0, delivered = 1, later = 0, beside = 0;
    int pairs_better = 0, pairs = 0, bursts = 0;
    bool attractive = false, right = false;
    std::string unlike;
};
// Whether the untouched clone does what the running graph does: every path carries about as many packets a tick. If it does
// not, nothing it shows is worth anything here.
std::string differs(const view::Reading& live, const view::Reading& clone) {
    if (!live.same_graph(clone)) return "another graph";
    for (std::size_t i = 0; i < live.paths.size(); ++i) {
        const double a = double(live.paths[i].r.reads), b = double(clone.paths[i].r.reads) / clone.ticks * live.ticks;
        if (std::max(a, b) >= solve::enough && std::min(a, b) < solve::least_share * std::max(a, b))
            return live.tables[std::size_t(live.paths[i].a)].name + " -> " + live.tables[std::size_t(live.paths[i].b)].name + " carries " + std::to_string(int(a)) + " live and " + std::to_string(int(b)) + " in the copy";
    }
    return {};
}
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
    // The running graph is looked at once, for two seconds, and is then left as it was.
    view::Reading here;
    live.between_ticks([&](Graph& g) { g.listen(600); here = view::read(g.look()); });
    std::this_thread::sleep_for(std::chrono::seconds(2));
    live.between_ticks([&](Graph& g) { here = view::between(here, view::read(g.look())); g.ask(hook::request(hook::Op::MeterEdges, 1, -1, -1, 0, -1, "", nullptr, 0)); });
    v.unlike = differs(here, usual.all);
    v.bursts = clone.bursts;
    if (!v.unlike.empty()) { v.right = n.answer == mock::Answer::refuse; return v; }
    const auto may = solve::candidates(usual.all);
    solve::Search search(may, 5, solve::first_to_try(usual.all, may));
    for (int k = 0; !search.done(); ++k) {
        if (k == tries) search.finish();
        if (search.done()) break;
        const auto state = search.next();
        const bool against = search.on_reference();
        const auto m = solve::judge(clone.burst(state, usual.all), usual, state);
        search.measured(m);
        std::printf("try %d | %s | cost %.3f, a tick %.3f ms, fresh %.2f | %s | tried %d, kept %d, noise %.3f%s%s | %s\n", k + 1, against ? "best so far" : "candidate  ", m.cost, m.tick, m.fresh, m.sound ? "sound" : m.why.c_str(),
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
    if (const auto at = what.find(':'); at != std::string::npos) { tries = std::max(1, std::atoi(what.c_str() + at + 1)); what.resize(at); }
    if (what != "burst") fs::create_directories(work);
    const std::set<std::string> only(argv + 3, argv + argc);
    try {
        const mock::Rows rows = rows_of(argv[1]);
        if (what == "rows") return 0;
        if (what == "burst") { burst(argv[3], std::atoi(argv[4]), std::atoi(argv[5])); return 0; }
        std::printf("%u cores, %.0f rounds a microsecond\n", std::thread::hardware_concurrency(), mock::rounds_a_microsecond());
        for (const auto& n : mock::networks()) {
            if (!only.empty() && !only.count(n.name)) continue;
            try {
                if (what == "hurry") {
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
