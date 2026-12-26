// Tunes a running graph's run settings: it asks the graph for its readings and settings and puts each state of its
// search (graph_solver.h) on trial through the root canvas's hook port (canvas_hook.h, graph_policy.h), one request out at
// a time. Every state is a trial, so whatever happens to this row the graph goes back to its own settings by itself.
// Nothing is kept at the end unless the settings say so.
//
// With players on, what their inputs waited for a camera comes in on its own pin, and a state is scored by that
// (graph_solver.h, `feel`).
//
// Told to stand by (`rest`), it never ends: it keeps what it proved, then reads the graph now and then, and searches again
// when a tick comes to cost something else than it did, or the graph is another. It gives way to whoever is using the graph: the
// paths named by `yield` carrying more than their quiet number of packets a second put the graph back and hold every trial
// until they have been quiet for a while. States come in on the suggestions pin too, from a model that learns from the
// record (graph_model.py). (Owner, 2026-12-25: "we can run a nodus instance whose whole job is to model another nodus
// instance and tune manual timings to it".)
//
// Every reading goes out on the record pin, as a line of JSON: the graph once, then for each window the state, what each
// table cost and what each path carried. That is what a model of the graph would be trained on.
#include "graph_solver.h"
#include "canvas_timing_snapshot.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "row_settings.h"
#include "tool_api.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <sstream>

namespace studio::graph_solver {
namespace {
namespace hook = nodus::canvas_hook;
namespace policy = nodus::graph_policy;
using Clock = std::chrono::steady_clock;

std::string quoted(const std::string& s) {
    std::string out = "\"";
    for (const char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        out += static_cast<unsigned char>(c) < 32 ? ' ' : c;
    }
    return out + '"';
}

class GraphSolver final : public ITool {
public:
    enum Pin { in_answer, out_request, out_record, in_waits, in_suggestions, out_lesson, pins };
    ~GraphSolver() override { if (waiting_) nodus_tensor_destroy(waiting_); for (const auto h : lines_) nodus_tensor_destroy(h); }
    const char* id_cstr() const noexcept override { return "graph_solver"; }
    const char* name_cstr() const noexcept override { return "Graph solver"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return pins; }
    ToolRowPort row_port(int32_t pin) const override {
        static constexpr const char* names[pins]{"graph answer", "graph request", "record", "player waits", "suggestions", "lesson"};
        if (pin < 0 || pin >= pins) return {};
        const bool in = pin == in_answer || pin == in_waits || pin == in_suggestions;
        return {in ? ToolPortKind::Argument : ToolPortKind::Return, in ? 0.f : 1.f, .15f + .17f * float(pin), names[pin], 8};
    }
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w, house::magic("GSLV"), 3) && w(seconds_)(window_)(settle_)(seed_)(std::uint8_t(keep_))(start_)(from_)(to_)(std::uint8_t(players_))(std::uint8_t(rest_))(yielding_).ok;
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        double seconds, window, settle;
        std::uint64_t seed;
        std::uint8_t keep, players;
        std::string from, to;
        std::vector<std::string> start;
        std::uint8_t rest;
        std::vector<std::string> yielding;
        if (!house::open_settings(r, house::magic("GSLV"), 3) || !r(seconds)(window)(settle)(seed)(keep)(start)(from)(to)(players)(rest)(yielding).ok ||
            !(seconds > 0) || !(window >= .1 && window <= 10) || !(settle >= 0 && settle <= 5)) return false;
        seconds_ = seconds; window_ = window; settle_ = settle; seed_ = seed; keep_ = keep != 0; start_ = std::move(start);
        from_ = std::move(from); to_ = std::move(to); players_ = players != 0; rest_ = rest != 0; yielding_ = std::move(yielding);
        yield_.clear();
        for (const auto& y : yielding_) {
            const auto a = y.find('|'), b = y.rfind('|');
            if (a == std::string::npos || b == a) return false;
            yield_.push_back({y.substr(0, a), y.substr(a + 1, b - a - 1), std::atof(y.c_str() + b + 1)});
        }
        return true;
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        port_ = context.row_ports;
        std::uint64_t handle = 0;
        std::size_t n = 0;
        while (port_->consume(port_->host, in_answer, &handle, sizeof(handle), &n) && n == sizeof(handle)) {
            answer(bytes_of(handle));
            if (handle) nodus_tensor_destroy(handle);
        }
        while (port_->consume(port_->host, in_waits, &handle, sizeof(handle), &n) && n == sizeof(handle)) {
            // Pairs: a wait in milliseconds, and the pace the player had, in metres a second. Those of an open window are its own.
            NodusTensorDesc d{};
            if (handle && nodus_tensor_describe(handle, &d) == NODUS_OK && d.dtype == NODUS_DTYPE_F64 && d.rank == 1 && d.shape[0] % 2 == 0 && d.shape[0] <= 4096 && first_) {
                std::vector<double> heard(std::size_t(d.shape[0]));
                if (nodus_tensor_read(handle, 0, heard.data(), heard.size() * sizeof(double)) == std::int64_t(heard.size() * sizeof(double)))
                    for (std::size_t i = 0; i < heard.size(); i += 2) { waits_.push_back(heard[i]); paces_.push_back(heard[i + 1]); }
            }
            if (handle) nodus_tensor_destroy(handle);
        }
        while (port_->consume(port_->host, in_suggestions, &handle, sizeof(handle), &n) && n == sizeof(handle)) {
            suggested(bytes_of(handle));
            if (handle) nodus_tensor_destroy(handle);
        }
        // The model gets each line too, a packet of its own. A line it has no room for it goes without.
        const bool pupil = port_->connected && port_->connected(port_->host, out_lesson), kept = !port_->connected || port_->connected(port_->host, out_record);
        while (!lines_.empty()) {
            const auto h = lines_.front();
            if (pupil && !told_) {
                const auto line = bytes_of(h);
                const auto copy = tensor_of(line.data(), line.size());
                if (copy && !put(out_lesson, copy)) nodus_tensor_destroy(copy);
                told_ = true;
            }
            if (kept && !put(out_record, h)) break;
            if (!kept) nodus_tensor_destroy(h);
            lines_.pop_front();
            told_ = false;
        }
        if (waiting_ || phase_ != Phase::over) ask();
    }

private:
    struct Start { int state = 0; Setting set; std::string name; int canvas = -1, module = -1; };
    double seconds_ = 1200, window_ = 2, settle_ = .4;
    std::uint64_t seed_ = 1;
    bool keep_ = false;
    std::vector<std::string> start_;        // states to start from: "which canvas module mode skip clock name"; a graph laid anew numbers its tables anew, so the name goes first
    static Start read(const std::string& line) {
        std::istringstream in(line);
        Start s;
        if (!(in >> s.state >> s.canvas >> s.module >> s.set.mode >> s.set.skip >> s.set.clock)) s.state = -1;
        std::getline(in >> std::ws, s.name);
        return s;
    }
    struct Yield {                          // the ends of the names of the tables a path joins (to: empty for any), and its packets a second when nobody is there
        std::string from, to;
        double quiet = 0;
    };
    bool rest_ = false;                     // it stands by when it is done; else it ends
    std::vector<std::string> yielding_;     // as saved: "from|to|packets a second"
    std::vector<Yield> yield_;
    std::string from_, to_;                 // the ends of the names of the tables an input comes in at and its camera goes out at
    bool players_ = false;
    std::vector<double> waits_, paces_, usual_paces_;
    std::vector<int> way_;                  // the tables between them
    int silent_{};

    const ToolRowPortAccess* port_{};
    bool put(int pin, std::uint64_t h) { return port_->publish(port_->host, pin, &h, sizeof(h)) != 0; }
    static std::uint64_t tensor_of(const void* data, std::size_t size) {
        const std::uint64_t shape[1]{size};
        const auto h = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
        if (h) nodus_tensor_write(h, 0, data, size);
        return h;
    }
    static std::vector<std::uint8_t> bytes_of(std::uint64_t handle) {
        NodusTensorDesc d{};
        std::vector<std::uint8_t> b;
        if (!handle || nodus_tensor_describe(handle, &d) != NODUS_OK || d.dtype != NODUS_DTYPE_U8 || d.rank != 1) return b;
        b.resize(std::size_t(d.shape[0]));
        if (nodus_tensor_read(handle, 0, b.data(), b.size()) != std::int64_t(b.size())) b.clear();
        return b;
    }
    std::deque<std::uint64_t> lines_;
    bool told_{};                           // the model has the first of them
    void say(const std::string& line) { if (const auto h = tensor_of(line.data(), line.size())) lines_.push_back(h); }

    // ---- one thing after another -------------------------------------------------------------------------------------
    enum class Phase { settings, baseline, search, keep, over, busy, watch };
    enum class Kind { meter, settings, undo, apply, confirm, first, last };
    static constexpr int longest_trial = 480, untouched = 10, remembered = 30;   // ticks (at most 8 s); windows of the graph as it was
    Phase phase_ = Phase::settings;
    std::optional<Kind> out_;
    std::uint64_t tag_{}, waiting_{}, topology_{};
    Clock::time_point sent_{}, metered_{}, not_before_{}, trial_end_{}, began_{};
    bool trial_{};                          // `on_` is on trial
    State on_;
    std::optional<State> wanted_;           // what the open window measures
    std::optional<Reading> first_;
    policy::Policy present_;
    std::deque<Reading> before_;            // windows of the untouched graph, the newest few
    Usual usual_;                           // those taken together
    int mending_{};                         // looks at a graph that still refuses what it did not before
    Usual first_usual_;                     // before any trial
    int fresh_{};                           // taken since the baseline began
    int same_{};                            // trials in a row that failed over the same thing,
    std::string failed_;                    // and what it was
    std::vector<graph_view::Table> tables_; // the graph's, from its first reading
    std::unique_ptr<Search> search_;
    int odd_{};

    static bool past(Clock::time_point t) { return Clock::now() >= t; }
    static Clock::time_point in(double s) { return Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(s)); }
    void send(Kind kind, const std::vector<std::uint8_t>& bytes) {
        waiting_ = tensor_of(bytes.data(), bytes.size());
        if (!waiting_) return;
        out_ = kind;
        sent_ = Clock::now();
        if (put(out_request, waiting_)) waiting_ = 0;
    }
    void order(Kind kind, policy::Policy change = {}) {
        auto& h = change.head;
        h.command = std::uint32_t(kind == Kind::settings ? policy::Command::current : kind == Kind::apply ? policy::Command::apply :
                                  kind == Kind::confirm ? policy::Command::confirm : policy::Command::revert);
        h.topology = kind == Kind::settings ? 0 : topology_;
        h.trial_ticks = kind == Kind::apply ? longest_trial : 0;
        send(kind, policy::request(tag_, change));
    }
    // ---- standing by -------------------------------------------------------------------------------------------------
    static constexpr double look = 10, hush = 45, shift = .15;   // seconds between looks; seconds of quiet before a trial; the share the cost has to move
    Clock::time_point heard_{};
    double level_{};                        // the cost it found when it came to rest
    int moved_{};
    bool fusing_{};
    void suggested(const std::vector<std::uint8_t>& b) {      // "table mode skip clock;table mode skip clock;..."
        if (!search_) return;
        std::istringstream in(std::string(b.begin(), b.end()));
        State s;
        Setting x;
        char semi = 0;
        for (int t; in >> t >> x.mode >> x.skip >> x.clock; in >> semi) s[t] = x;
        if (!s.empty()) search_->suggest(std::move(s));
    }
    // Whether somebody uses the graph, by the paths that say so.
    bool used(const Reading& r) const {
        const auto ends = [](const std::string& s, const std::string& end) { return s.size() >= end.size() && s.compare(s.size() - end.size(), end.size(), end) == 0; };
        for (const auto& p : r.paths) for (const auto& y : yield_)
            if (r.run > 0 && double(p.r.writes) / r.run > y.quiet && ends(r.tables[std::size_t(p.a)].name, y.from) && ends(r.tables[std::size_t(p.b)].name, y.to)) return true;
        return false;
    }
    // What was best is saved with the row, by its tables' names, and is the state the next search starts from.
    void found() {
        if (!search_ || search_->best().empty()) return;
        start_.clear();
        for (const auto& [t, s] : search_->best()) {
            const auto& at = tables_[std::size_t(t)];
            start_.push_back("0 " + std::to_string(at.canvas) + " " + std::to_string(at.module) + " " + std::to_string(s.mode) + " " +
                             std::to_string(s.skip) + " " + std::to_string(s.clock) + " " + at.name);
        }
    }
    // From the beginning.
    void again(const std::string& why) {
        found();
        say("{\"kind\":\"again\",\"why\":" + quoted(why) + "}");
        search_.reset(); tables_.clear(); before_.clear(); way_.clear(); usual_paces_.clear();
        first_.reset(); wanted_.reset();
        usual_ = first_usual_ = {};
        fresh_ = same_ = odd_ = mending_ = silent_ = moved_ = 0;
        level_ = 0;
        ++seed_;
        phase_ = Phase::settings;
    }
    void ask() {
        if (waiting_) { if (put(out_request, waiting_)) waiting_ = 0; return; }
        if (out_) {
            if (Clock::now() - sent_ < std::chrono::seconds(8)) return;
            const auto lost = *out_;
            out_.reset();
            if (lost == Kind::meter) metered_ = {};
            // A state the graph is too slow to answer in is no state to keep. The trial ends by itself.
            if (wanted_ && (trial_ || lost == Kind::apply)) fail("no answer in time");
            // An apply that was not answered may have been done all the same: it is undone before anything else.
            if (lost == Kind::apply) trial_ = true;
            first_.reset();
            not_before_ = in(1);
        }
        if (!past(not_before_)) return;
        ++tag_;
        if (past(metered_)) {
            metered_ = in(5);
            send(Kind::meter, hook::request(hook::Op::MeterEdges, tag_, -1, -1, 1800, -1, "live page", nullptr, 0));   // the pages' lease and this are one
            return;
        }
        if ((phase_ == Phase::settings || phase_ == Phase::busy || phase_ == Phase::watch) && trial_) { order(Kind::undo); return; }
        if (phase_ == Phase::settings) { order(Kind::settings); return; }
        if (phase_ == Phase::keep) {
            if (trial_ && on_ == search_->best()) order(Kind::confirm); else change(search_->best());
            return;
        }
        if (!wanted_) {
            if (phase_ == Phase::search) {
                if (std::chrono::duration<double>(Clock::now() - began_).count() > seconds_) search_->finish();
                if (search_->done()) { conclude(); return; }
                wanted_ = search_->next();
            } else wanted_ = State{};
            first_.reset();
        }
        const bool ends_soon = trial_ && trial_end_ < in(settle_ + window_ + 1.5);
        if (!first_ && ((trial_ ? on_ : State{}) != *wanted_ || ends_soon)) { change(*wanted_); return; }
        send(first_ ? Kind::last : Kind::first, hook::timing_request(tag_, true, true));
    }
    void change(const State& to) {
        if (trial_) { order(Kind::undo); return; }
        policy::Policy p;
        for (const auto& [t, s] : to) {
            if (t < 0 || std::size_t(t) >= tables_.size()) continue;
            policy::Table r;
            r.canvas = tables_[std::size_t(t)].canvas; r.module = tables_[std::size_t(t)].module;
            r.mode = s.mode; r.skip = s.skip; r.clock = s.clock; r.batch = s.batch; r.workers = s.workers;
            p.tables.push_back(r);
        }
        on_ = to;
        order(Kind::apply, std::move(p));
    }
    void fail(const std::string& why) {
        Measure m;
        m.sound = false; m.why = why;
        if (phase_ == Phase::search) { note(m, nullptr); if (!search_->on_reference() || search_->finishing()) search_->measured(m); }
        wanted_.reset();
    }
    void answer(const std::vector<std::uint8_t>& b) {
        hook::Result result;
        if (b.size() < sizeof(result)) return;
        std::memcpy(&result, b.data(), sizeof(result));
        if (!out_ || result.tag != tag_) return;
        const Kind kind = *out_;
        out_.reset();
        if (kind == Kind::meter || phase_ == Phase::over) return;
        if (kind == Kind::first || kind == Kind::last) {
            hook::TimingSnapshot s;
            if (!hook::decode_timing_snapshot(b.data(), b.size(), result, s) || s.edge_readings.size() != s.edges.size()) { not_before_ = in(.5); return; }
            fusing_ = !s.fusing.now.empty();   // the graph is busy compiling itself, and times what it made
            auto now = graph_view::read(s);
            // The graph may have changed between two windows as well: the search is of the tables it began with.
            if (!tables_.empty() && !std::equal(tables_.begin(), tables_.end(), now.tables.begin(), now.tables.end(),
                                                [](const auto& a, const auto& b) { return a.name == b.name; })) { end("the graph changed"); return; }
            if (kind == Kind::first) { first_ = std::move(now); waits_.clear(); paces_.clear(); not_before_ = in(window_); return; }
            if (!first_) return;
            if (!first_->same_graph(now)) { end("the graph changed"); return; }
            const auto window = graph_view::between(*first_, std::move(now));
            first_.reset();
            taken(window);
            return;
        }
        policy::Receipt receipt;
        policy::Policy got;
        const bool read = policy::decode_answer(b.data(), b.size(), result, receipt, &got);
        const auto status = read ? policy::Status(receipt.status) : policy::Status::failed;
        const bool done = status == policy::Status::done;
        if (kind == Kind::settings) {
            if (!done) { not_before_ = in(1); return; }
            present_ = std::move(got); topology_ = receipt.topology;
            phase_ = Phase::baseline;
        } else if (kind == Kind::undo) {
            trial_ = false;   // undone now, or by itself already
            if (status == policy::Status::stale) end("the graph changed");
            not_before_ = in(phase_ == Phase::keep || (wanted_ && !wanted_->empty()) ? 0 : settle_);
        } else if (kind == Kind::apply) {
            if (done) { trial_ = true; trial_end_ = in(longest_trial / 60.); not_before_ = in(phase_ == Phase::keep ? 0 : settle_); }
            else if (status == policy::Status::trial_open) not_before_ = in(2);   // somebody else's change is on trial
            else if (status == policy::Status::stale) end("the graph changed");
            else if (phase_ == Phase::keep) end("the best state was refused");
            else fail("refused");
        } else if (kind == Kind::confirm) {
            trial_ = false;
            say(std::string("{\"kind\":\"kept\",\"done\":") + (done ? "true}" : "false}"));
            rests();
        }
    }

    // ---- a window ----------------------------------------------------------------------------------------------------
    void taken(const Reading& r) {
        if (tables_.empty()) { tables_ = r.tables; describe(r); }
        if (players_ && waits_.size() < 4) {
            // The players come and settle first. Later a state they hear too little in is none to keep.
            if (phase_ == Phase::search && !wanted_->empty() && !search_->on_reference()) { fail("the players waited in vain"); return; }
            wanted_.reset();
            if (++silent_ > 30) end("no player is heard");
            return;
        }
        silent_ = 0;
        if (rest_ && phase_ != Phase::keep && (fusing_ || used(r))) {
            heard_ = Clock::now();
            if (phase_ == Phase::baseline || phase_ == Phase::search) { say("{\"kind\":\"gives way\"}"); phase_ = Phase::busy; }
        }
        if (phase_ == Phase::busy) {
            wanted_.reset();
            // What was usual may not be any more: it is looked at again before the search goes on.
            if (std::chrono::duration<double>(Clock::now() - heard_).count() > hush) { phase_ = Phase::baseline; fresh_ = search_ ? untouched / 2 : 0; }
            else not_before_ = in(look);
            return;
        }
        if (phase_ == Phase::watch) {
            wanted_.reset();
            not_before_ = in(look);
            const double cost = judge(r, usual(std::array{r}), {}).cost;
            note(judge(r, usual(std::array{r}), {}), &r);
            if (std::chrono::duration<double>(Clock::now() - heard_).count() < hush) return;
            if (!level_) { level_ = cost; return; }
            moved_ = std::fabs(cost / level_ - 1) > shift ? moved_ + 1 : 0;
            if (moved_ >= 6) again("a tick costs something else now");
            return;
        }
        if (phase_ == Phase::baseline) {
            auto m = judge(r, usual(std::array{r}), {});
            if (players_ && way_.empty()) way_ = route(r, from_, to_);
            if (players_) { feel(m, r, usual(std::array{r}), way_, waits_); walked(m, paces_, 0); usual_paces_.push_back(m.pace); }
            note(m, &r);
            remember(r);
            wanted_.reset();
            if (++fresh_ < untouched) return;
            if (search_) {
                const std::vector<Reading> lately(before_.end() - std::min<std::ptrdiff_t>(untouched / 2, std::ptrdiff_t(before_.size())), before_.end());
                if (const auto where = broken(first_usual_, usual(lately)); where.empty()) mending_ = 0;
                // A backlog a trial left drains by itself, but slowly where the reader takes just what arrives.
                else if (++mending_ <= 6) { fresh_ = untouched / 2; return; }
                else { end("the graph did not come back from a trial: packets refused on " + where); return; }
            }
            usual_ = usual(before_);
            if (!search_) first_usual_ = usual_;
            if (!search_) {
                std::vector<State> from;
                std::map<std::pair<int, int>, int> at;
                std::map<std::string, int> named;
                for (std::size_t t = 0; t < tables_.size(); ++t) { at[{tables_[t].canvas, tables_[t].module}] = int(t); named[tables_[t].name] = int(t); }
                for (const auto& line : start_) {
                    const auto s = read(line);
                    if (s.state < 0 || s.state > 1000 || (s.set.clock < leave && s.set.clock != leave)) continue;   // what a clock followed is numbered anew too
                    if (from.size() <= std::size_t(s.state)) from.resize(std::size_t(s.state) + 1);
                    if (const auto n = named.find(s.name); n != named.end()) from[std::size_t(s.state)][n->second] = s.set;
                    else if (const auto t = at.find({s.canvas, s.module}); s.name.empty() && t != at.end()) from[std::size_t(s.state)][t->second] = s.set;
                }
                if (players_) {
                    std::string line = "{\"kind\":\"route\",\"tables\":[";
                    for (const int t : way_) line += (line.back() == '[' ? "" : ",") + std::to_string(t);
                    say(line + "]}");
                }
                search_ = std::make_unique<Search>(candidates(usual_.all, way_), seed_, std::move(from));
                began_ = Clock::now();
            }
            phase_ = Phase::search;
            return;
        }
        auto m = judge(r, usual_, *wanted_);
        if (players_) {
            feel(m, r, usual_, way_, waits_);
            if (wanted_->empty()) usual_paces_.push_back(mean(paces_));
            if (usual_paces_.size() > 12) usual_paces_.erase(usual_paces_.begin(), usual_paces_.end() - 12);
            walked(m, paces_, middle(usual_paces_), r.ticks / r.run / (usual_.all.ticks / usual_.all.run));
        }
        const bool reference = search_->on_reference();
        note(m, &r);
        if (wanted_->empty()) { remember(r); usual_ = usual(before_); }
        wanted_.reset();
        if (reference && !m.sound) {
            // What the graph carries changes with who is in it: when even the state compared against keeps looking
            // unsound, what is usual is measured again.
            if (++odd_ >= 3) { odd_ = 0; fresh_ = untouched / 2; phase_ = Phase::baseline; }
            return;
        }
        if (reference) odd_ = 0;
        // One state after another failing over the same path may be the graph itself having changed: work that was under way
        // in the baseline is over. The untouched graph is looked at again.
        if (!reference) {
            same_ = !m.sound && m.why == failed_ ? same_ + 1 : m.sound ? 0 : 1;
            failed_ = m.why;
            if (same_ >= 4 && !search_->finishing()) { same_ = 0; fresh_ = untouched / 2; phase_ = Phase::baseline; }
        }
        const int kept = search_->kept();
        search_->measured(m);
        if (search_->kept() != kept) { best("best", search_->best()); if (rest_) found(); }
    }
    void remember(const Reading& r) { before_.push_back(r); if (int(before_.size()) > remembered) before_.pop_front(); }

    // ---- the record --------------------------------------------------------------------------------------------------
    static std::string settings_of(const State& s) {
        std::string out = "[";
        char b[96];
        for (const auto& [t, x] : s) {
            std::snprintf(b, sizeof b, "%s[%d,%d,%d,%d]", out.size() > 1 ? "," : "", t, x.mode, x.skip, x.clock);
            out += b;
        }
        return out + "]";
    }
    void describe(const Reading& r) {
        std::map<std::pair<int, int>, const policy::Table*> set;
        for (const auto& t : present_.tables) set[{t.canvas, t.module}] = &t;
        std::string out = "{\"kind\":\"graph\",\"tables\":[";
        for (std::size_t t = 0; t < r.tables.size(); ++t) {
            const auto& at = r.tables[t];
            const auto p = set.find({at.canvas, at.module});
            const policy::Table now = p == set.end() ? policy::Table{} : *p->second;
            out += (t ? ",[" : "[") + std::to_string(at.canvas) + "," + std::to_string(at.module) + "," + quoted(at.name) + "," + quoted(at.rows);
            for (const int v : {now.mode, now.skip, now.clock}) out += "," + std::to_string(v);
            out += "]";
        }
        out += "],\"paths\":[";
        for (std::size_t i = 0; i < r.paths.size(); ++i) {
            const auto& p = r.paths[i];
            out += (i ? ",[" : "[") + std::to_string(p.a) + "," + std::to_string(p.b) + "," + std::to_string(p.canvas) + "," + std::to_string(p.r.slots) + "," + std::to_string(p.r.keep) + "]";
        }
        say(out + "]}");
    }
    void note(const Measure& m, const Reading* r) {
        char b[256];
        std::snprintf(b, sizeof b, "{\"kind\":\"window\",\"phase\":\"%s\",\"cost\":%.4f,\"tick\":%.4f,\"sound\":%s,",
                      phase_ == Phase::baseline ? "baseline" : phase_ == Phase::watch ? "watch" : search_->finishing() ? "finish" : search_->on_reference() ? "reference" : "trial",
                      m.cost, m.tick, m.sound ? "true" : "false");
        std::string out = b;
        out += "\"why\":" + quoted(m.why) + ",\"state\":" + settings_of(wanted_ ? *wanted_ : State{});
        if (r) {
            std::snprintf(b, sizeof b, ",\"response\":%.2f,\"frame\":%.2f,\"pace\":%.3f,\"heard\":%d,\"run\":%.3f,\"ticks\":%.0f,\"us\":[", m.response, m.frame, m.pace, int(waits_.size()), r->run, r->ticks);
            out += b;
            for (std::size_t t = 0; t < r->tables.size(); ++t) {
                std::snprintf(b, sizeof b, "%s%.3g", t ? "," : "", r->ticks > 0 ? 1e6 * r->tables[t].seconds / r->ticks : 0.);
                out += b;
            }
            out += "],\"runs\":[";
            for (std::size_t t = 0; t < r->tables.size(); ++t) out += (t ? "," : "") + std::to_string(r->tables[t].runs);
            out += "],\"reads\":[";
            for (std::size_t i = 0; i < r->paths.size(); ++i) out += (i ? "," : "") + std::to_string(r->paths[i].r.reads);
            out += "],\"refused\":[";
            for (std::size_t i = 0; i < r->paths.size(); ++i) out += (i ? "," : "") + std::to_string(r->paths[i].r.refused);
            out += "],\"waits\":[";
            for (std::size_t i = 0; i < r->paths.size(); ++i) { std::snprintf(b, sizeof b, "%s%.3g", i ? "," : "", waited(r->paths[i].r)); out += b; }
            out += "]";
        }
        say(out + "}");
    }
    void best(const char* kind, const State& s, const std::string& more = {}) {
        std::string out = std::string("{\"kind\":\"") + kind + "\",\"tried\":" + std::to_string(search_->tried()) + ",\"windows\":" + std::to_string(search_->windows()) +
                          ",\"restarts\":" + std::to_string(search_->restarts()) + more + ",\"set\":[";
        bool any = false;
        for (const auto& [t, x] : s) {
            const auto& at = tables_[std::size_t(t)];
            out += (any ? ",[" : "[") + std::to_string(at.canvas) + "," + std::to_string(at.module) + "," + std::to_string(x.mode) + "," + std::to_string(x.skip) + "," +
                   std::to_string(x.clock) + "," + quoted(at.name) + "]";
            any = true;
        }
        say(out + "]}");
    }
    void conclude() {
        char b[128];
        std::snprintf(b, sizeof b, ",\"gain\":%.4f,\"doubt\":%.4f,\"noise\":%.4f", search_->gain(), search_->doubt(), search_->noise());
        best("result", search_->best(), b);
        if (keep_ && !search_->best().empty() && search_->gain() > 3 * search_->doubt()) { phase_ = Phase::keep; return; }
        end("");
    }
    void end(const std::string& why) {
        say("{\"kind\":\"end\",\"why\":" + quoted(why) + "}");
        if (rest_) {
            // A graph that changed is another graph: it is learned from the beginning, once it has been left alone a while.
            if (why.empty()) rests(); else { again(why); not_before_ = in(hush); }
            return;
        }
        if (trial_ && !out_ && !waiting_) { ++tag_; order(Kind::undo); trial_ = false; }
        phase_ = Phase::over;
    }
    void rests() {
        phase_ = rest_ ? Phase::watch : Phase::over;
        level_ = 0; moved_ = 0; wanted_.reset(); first_.reset();
    }
};
}  // namespace
ITool* make_graph_solver() { return new GraphSolver; }
}  // namespace studio::graph_solver
