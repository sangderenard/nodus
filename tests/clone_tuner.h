#pragma once
// Tuning a running graph on a clone of it. The running graph keeps its pace on a thread of its own (Live). Its state is
// copied to a file, and the clone is that file and nothing else: a burst is a process of its own, run only where nobody
// else wants the machine, that loads the state, takes one set of settings, runs a few dozen ticks, writes down what it
// read and is gone (Clone, burst). Between two bursts nothing runs. The search is graph_solver.h's.
#include "mock_networks.h"
#include "canvas_timing_snapshot.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "graph_solver.h"


#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <set>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#endif

namespace clone_tuner {
namespace fs = std::filesystem;
namespace hook = nodus::canvas_hook;
namespace gp = nodus::graph_policy;
namespace solve = studio::graph_solver;
namespace view = studio::graph_view;
using Clock = std::chrono::steady_clock;
constexpr double frame = 1. / 60;
// Nodus's own graph page (HOUSE_RUN_GRAPH's) of whatever runs here, one entry a graph, when MOCK_PAGE names a file.
inline bool on_a_page() { const char* p = std::getenv("MOCK_PAGE"); return p && *p; }
inline void page(NodusHeadlessGraph* top, const std::string& label) {
    if (on_a_page() && !nodus_headless_graph_report_begin(top, std::getenv("MOCK_PAGE"), label.c_str(), label.c_str())) std::printf("%s has no page\n", label.c_str());
}
inline void off_the_page(NodusHeadlessGraph* top) { nodus_headless_graph_report_finish(top, 1); }

// Said since the counts were corrected; a build from before does not say it, and can be put to the same test.
template <class R> bool unread(const R& r) { if constexpr (requires { r.unread; }) return r.unread; else return false; }
inline double ms_since(Clock::time_point a) { return std::chrono::duration<double, std::milli>(Clock::now() - a).count(); }
inline double middle(std::vector<double> v) { if (v.empty()) return 0; std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(v.size() / 2), v.end()); return v[v.size() / 2]; }
inline double mean(const std::vector<double>& v) { double a = 0; for (const double x : v) a += x; return v.empty() ? 0 : a / double(v.size()); }
inline double error_of(const std::vector<double>& v) { const double m = mean(v); double s = 0; for (const double x : v) s += (x - m) * (x - m); return v.size() > 1 ? std::sqrt(s / double(v.size() - 1) / double(v.size())) : 0; }
inline bool run_of(NodusHeadlessGraph* g, int m, std::uint64_t* runs) { double s = 0; return nodus_headless_get_module_timing(g, m, runs, &s) != 0; }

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
            r.mode = s.mode; r.skip = s.skip; r.clock = s.clock; r.batch = s.batch; r.workers = s.workers;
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

// ---- the running graph and its clone -----------------------------------------------------------------------------------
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

inline std::vector<std::uint8_t> file_bytes(const fs::path& p) { return mock::file_bytes(p.string()); }
inline void to_file(const fs::path& p, const std::vector<std::uint8_t>& bytes) { std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size())); }

// The clone from its file, with the settings it was given. Low in the machine's esteem: whoever else wants it goes first.
inline void wake(Graph& g, const fs::path& job) {
#ifdef _WIN32
    SetPriorityClass(GetCurrentProcess(), IDLE_PRIORITY_CLASS);
#endif
    g.top = nodus_headless_create();
    mock::must(nodus_headless_load_file(g.top, (job / "clone.canvas").string().c_str()), "the clone does not load");
    if (const auto bytes = file_bytes(job / "policy.bin"); !bytes.empty()) {
        gp::Policy p;
        mock::must(gp::decode(bytes.data(), bytes.size(), p) && g.put(p, 0).status == int(gp::Status::done), "the clone refused a state");
    }
    std::ifstream drags(job / "drag.txt");
    for (int m = 0, us = 0; drags >> m >> us;) mock::must(nodus_headless_set_module_drag(mock::inside(g.top), m, us), "a table cannot be held up");
}
// One burst, in a process of its own that runs only where nobody else wants the machine: it loads the state, runs it with
// the settings it was given, measures `ticks` of it, and is gone.
inline void burst(const fs::path& job, int warm, int ticks) {
    Graph g;
    wake(g, job);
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
    std::map<int, int> drag;                           // tables of the inside canvas held up on purpose, and by how many us
    // The program again, for one thing to do with the clone under these settings; it has to leave `made` behind.
    void run(const std::string& what, const solve::State& state, const view::Reading& of, const std::string& how, const fs::path& made) {
        const auto job = fs::path(file).parent_path();
        to_file(job / "policy.bin", state.empty() ? std::vector<std::uint8_t>{} : gp::encode(Graph::as_policy(state, of)));
        fs::remove(made);
        busy = true;
        const auto quoted = [](const std::string& s) { return '"' + s + '"'; };
        const int ended = std::system(quoted(quoted(program) + " " + quoted(library) + " " + what + " " + quoted(job.string()) + " " + how +
                                             " > " + quoted((job / (what + ".log")).string()) + " 2>&1").c_str());
        busy = false;
        mock::must(!ended && fs::exists(made), "a " + what + " ended with " + std::to_string(ended));
    }
    view::Reading burst(const solve::State& state, const view::Reading& of, int warm = 8, int ticks = 36) {
        const auto began = Clock::now();
        const auto job = fs::path(file).parent_path();
        { std::ofstream drags(job / "drag.txt"); for (const auto& [m, us] : drag) drags << m << ' ' << us << '\n'; }
        run("burst", state, of, std::to_string(warm) + " " + std::to_string(ticks), job / "last.bin");
        auto window = view::between(view::read(Graph::snapshot(file_bytes(job / "first.bin"))), view::read(Graph::snapshot(file_bytes(job / "last.bin"))));
        ++bursts;
        const double took = ms_since(began);
        worked += took;
        std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(took * (1 / share - 1)));
        return window;
    }
};
// Which tables the graph waits for: each is held up by `us` in every run, on the clone, and what the tick loses is set
// against that. 1: every microsecond of it is one of the tick's; 0: nobody waits for it, however busy it is.
struct Pull { int table; double ms, pull, doubt; };
inline std::vector<Pull> pulls(Clone& clone, const solve::State& state, const solve::Usual& usual, std::size_t most, int us) {
    std::vector<int> order;
    const auto& of = usual.all;
    for (std::size_t t = 0; t < of.tables.size(); ++t) if (of.tables[t].kids.empty() && of.tables[t].canvas > 0 && of.tables[t].runs) order.push_back(int(t));
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return of.tables[std::size_t(a)].seconds > of.tables[std::size_t(b)].seconds; });
    order.resize(std::min(order.size(), most));
    std::vector<Pull> out;
    std::vector<double> plain{solve::tick_ms(clone.burst(state, of))};
    std::vector<std::pair<double, double>> held;       // the tick, and the runs in one
    for (const int t : order) {
        clone.drag = {{of.tables[std::size_t(t)].module, us}};
        const auto r = clone.burst(state, of);
        clone.drag.clear();
        held.push_back({solve::tick_ms(r), double(r.tables[std::size_t(t)].runs) / r.ticks});
        plain.push_back(solve::tick_ms(clone.burst(state, of)));   // the untouched before and after each
    }
    const double wide = error_of(plain) * std::sqrt(double(plain.size()));
    for (std::size_t k = 0; k < order.size(); ++k) {
        const double by = us / 1000. * std::max(held[k].second, 1e-3);
        out.push_back({order[k], 1e3 * of.tables[std::size_t(order[k])].seconds / of.ticks, (held[k].first - (plain[k] + plain[k + 1]) / 2) / by, 1.22 * wide / by});
    }
    return out;
}
inline std::string told(const solve::State& s, const view::Reading& of) {
    std::string out;
    for (const auto& [t, set] : s) {
        const auto& name = of.tables[std::size_t(t)].name;
        if (set.workers != solve::leave) out += (out.empty() ? "" : ", ") + name + " " + std::to_string(set.workers) + " threads to its tick";
        if (auto rest = set; (rest.workers = solve::leave), rest == solve::Setting{}) continue;
        out += (out.empty() ? "" : ", ") + name + " " + (set.mode == 3 ? "Free" : set.mode == solve::leave ? "as it was" : "mode " + std::to_string(set.mode)) +
               (set.mode == 3 && set.clock != solve::leave ? set.clock == 0 ? " as ports allow" : set.clock == 1 ? " each frame" : set.clock > 1 ? " every " + std::to_string(set.clock) + " us" : " with its input" : "") +
               (set.skip > 0 ? " skipping " + std::to_string(set.skip) : "") + (set.batch > 1 ? " up to " + std::to_string(set.batch) + " a run" : "");
    }
    return out.empty() ? "nothing" : out;
}
// Whether the untouched clone does what the running graph does: every path carries about as many packets a tick. If it does
// not, nothing it shows is worth anything here.
inline std::string differs(const view::Reading& live, const view::Reading& clone) {
    if (!live.same_graph(clone)) return "another graph";
    for (std::size_t i = 0; i < live.paths.size(); ++i) {
        const double a = double(live.paths[i].r.reads), b = double(clone.paths[i].r.reads) / clone.ticks * live.ticks;
        if (std::max(a, b) >= solve::enough && std::min(a, b) < solve::least_share * std::max(a, b))
            return live.tables[std::size_t(live.paths[i].a)].name + " -> " + live.tables[std::size_t(live.paths[i].b)].name + " carries " + std::to_string(int(a)) + " live and " + std::to_string(int(b)) + " in the copy";
    }
    return {};
}
}  // namespace clone_tuner
