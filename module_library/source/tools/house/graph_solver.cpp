// Tunes a running graph's run settings: it asks the graph for its readings and settings and puts each state of its
// search (graph_solver.h) on trial through the root canvas's hook port (canvas_hook.h, graph_policy.h), one request out at
// a time. Every state is a trial, so whatever happens to this row the graph goes back to its own settings by itself.
// Nothing is kept at the end unless the settings say so.
//
// On a copy (`copying`, what tools/graph_solve does unless told otherwise) the running graph is not tried on at all until there
// is something to show it (graph_tuning.h). It is looked at once, for one window; it hands over the full kit, its state and its
// row libraries, which are laid in a child instance, a process of this row's own; and every state of the search runs there: a
// burst of a few dozen ticks from that same state, and between bursts the child stands still. The graph may stand still
// meanwhile, if it lets itself be held; if not, the child works a third of the time at most. A child that does not do what the
// graph does is refused. What is clearly better there is then put on the running graph in turns with what it had, each a
// trial that undoes itself, and only what is better there every time may be kept. The findings go to the graph, and the
// child is shut down.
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
#include "graph_tuning.h"
#include "row_program.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "row_settings.h"
#include "tool_api.h"
#include "exec_pipe.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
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
        return house::open_settings(w, house::magic("GSLV"), 5) && w(seconds_)(window_)(settle_)(seed_)(std::uint8_t(keep_))(start_)(from_)(to_)(std::uint8_t(players_))(std::uint8_t(rest_))(yielding_)
                   (std::uint8_t(copying_))(folder_)(program_)(page_)(label_)(rate_)(std::uint8_t(holding_)).ok;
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
        std::uint8_t copying;
        std::string folder, program, page, label;
        double rate;
        std::uint8_t holding;
        if (!house::open_settings(r, house::magic("GSLV"), 5) || !r(seconds)(window)(settle)(seed)(keep)(start)(from)(to)(players)(rest)(yielding)
                (copying)(folder)(program)(page)(label)(rate)(holding).ok || !(rate >= 1 && rate <= 1000) || (copying && (folder.empty() || program.empty() || players)) ||
            !(seconds > 0) || !(window >= .1 && window <= 10) || !(settle >= 0 && settle <= 5)) return false;
        seconds_ = seconds; window_ = window; settle_ = settle; seed_ = seed; keep_ = keep != 0; start_ = std::move(start);
        from_ = std::move(from); to_ = std::move(to); players_ = players != 0; rest_ = rest != 0; yielding_ = std::move(yielding);
        copying_ = copying != 0; folder_ = std::move(folder); program_ = std::move(program); page_ = std::move(page); label_ = std::move(label); rate_ = rate; holding_ = holding != 0;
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
        if (waiting_ || out_ || held_ || !findings_.empty() || phase_ != Phase::over) ask();
    }

private:
    struct Start { int state = 0; Setting set; std::string name; int canvas = -1, module = -1; };
    double seconds_ = 1200, window_ = 2, settle_ = .4;
    std::uint64_t seed_ = 1;
    bool keep_ = false;
    std::vector<std::string> start_;        // states to start from: "which canvas module mode skip clock [b=batch] [w=workers] name"; a graph laid anew numbers its tables anew, so the name goes first
    static Start read(const std::string& line) {
        std::istringstream in(line);
        Start s;
        if (!(in >> s.state >> s.canvas >> s.module >> s.set.mode >> s.set.skip >> s.set.clock)) s.state = -1;
        std::getline(in >> std::ws, s.name);
        for (int n = 0, v = 0; s.name.size() > 2 && s.name[1] == '=' && (s.name[0] == 'b' || s.name[0] == 'w') && std::sscanf(s.name.c_str() + 2, "%d%n", &v, &n) == 1;) {
            (s.name[0] == 'b' ? s.set.batch : s.set.workers) = v;
            s.name.erase(0, std::min(s.name.size(), std::size_t(n) + 3));
        }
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
    enum class Phase { settings, baseline, search, keep, over, busy, watch, look, copy, turns };   // the last three only with a copy
    enum class Kind { meter, settings, undo, apply, confirm, first, last, kit, pieces, part, taken, hold, findings };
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
    std::vector<Reading> seen_;             // the newest looks at the graph, before it was copied,
    int looks_{};                           // and how many it took
    int settling_ = settles;                // ticks a burst of the copy runs before it is read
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
    // ---- the child ---------------------------------------------------------------------------------------------------
    static constexpr int settles = 8, settles_most = 512, looks_least = 3, looks_most = 24, burst_ticks = 36, copies_usual = 5, pairs = 4, spoilt = 3;
    static constexpr double worth = .05, rests_for = 2;     // the least gain that is put on the running graph; a burst's rest, in its own lengths,
    static constexpr double matters = .01;                  // and the least part of the time a tick has: a graph with next to nothing to do is left alone
    static constexpr double held_rests_for = .1;            // and while the graph stands still
    static constexpr int lease = 12;                        // seconds a hold is asked for at a time
    bool copying_ = false, holding_ = false;                // `holding_`: the graph is asked to stand still while the child works
    std::string folder_, program_, page_, label_;           // where the kit goes, what the child is (graph_solve --child)
    double rate_ = 60;                                      // the graph's ticks a second
    struct Piece { std::uint64_t bytes = 0; std::string hash, name, path; bool here = false; };
    std::vector<Piece> pieces_;                             // the kit's: the state, then the row libraries
    enum class Step { ask, list, take, thank, lay } step_ = Step::ask;
    std::size_t piece_{};
    int part_{}, refused_{};
    std::vector<std::uint8_t> parts_;                       // of the piece on its way
    std::future<std::string> work_;                         // what is done with files, on a thread of its own: why it failed, or nothing
    std::shared_ptr<std::vector<Piece>> looked_;
    std::future<void> sweeping_;                            // the last child's state goes, before another comes
    nodus::exec::Child child_;
    bool up_{}, bursting_{}, held_{};
    std::string said_;                                      // what the child handed back so far
    std::string findings_, closing_;                        // on their way to the graph; the line that ends the record once they are there
    Clock::time_point burst_{}, hold_next_{};
    int lost_{};                                            // bursts in a row that came to nothing
    Reading here_;                                          // the running graph, in the one window it was looked at
    Phase after_ = Phase::look;                             // where it goes on when the graph is left alone again
    std::vector<double> calm_;                              // what lay on each path before any trial, in ticks
    bool draining_{}, drain_{}, leaving_{};                 // a trial's backlog is being taken; is to be; nothing more is tried
    int drained_{};
    std::vector<Reading> plain_;                            // on the running graph, its own settings: one before each trial
    std::vector<double> gains_, saves_;                     // shorter by, of the tick itself and of the time from one tick to the next
    int better_{}, spoiled_{};
    bool on_copy() const { return copying_ && (phase_ == Phase::baseline || phase_ == Phase::search); }

    static std::string hash_of(const std::vector<std::uint8_t>& bytes) { return nodus::graph_tuning::piece_hash(bytes.data(), bytes.size()); }
    static bool write_file(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes) {
        std::error_code e;
        std::filesystem::create_directories(path.parent_path(), e);
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
        out.close();
        return bool(out);
    }
    // One piece as it arrived, put where it belongs: a row library under its own hash, kept for the next visit; the state unpacked.
    static std::string put_away(const Piece& p, const std::vector<std::uint8_t>& bytes, const std::string& folder) {
        if (bytes.size() != p.bytes || hash_of(bytes) != p.hash) return p.name + " did not arrive whole";
        if (!p.path.empty()) return write_file(p.path + ".new", bytes) && (std::filesystem::rename(p.path + ".new", p.path), true) ? "" : p.name + " could not be written";
        nodus::link::Reader r(bytes);
        if (r.u(4) != nodus::graph_tuning::kKitMagic) return "its state is of another version";
        for (std::uint64_t i = 0, n = r.u(); i < n && r.ok; ++i) {
            const auto name = r.str();
            const auto file = r.blob();
            if (!r.ok || !nodus::work::row_file_name_ok(name)) return "its state could not be read";
            if (!write_file(std::filesystem::path(folder) / name, file)) return name + " could not be written";
        }
        return r.ok ? "" : "its state could not be read";
    }
    static void sweep(const std::string& folder) {          // the state; the row libraries stay
        std::error_code e;
        const std::filesystem::path at(folder);
        std::filesystem::remove(at / "copy.canvas", e);
        std::filesystem::remove(at / "start.args", e);
        std::filesystem::remove(at / "rows.list", e);
        std::filesystem::remove_all(at / "copy.canvas.modules", e);
    }
    template <class F> void work(F f) {                     // a throw is a reason like any other
        work_ = std::async(std::launch::async, [f = std::move(f)]() -> std::string { try { return f(); } catch (const std::exception& e) { return e.what(); } });
    }
    bool working() {                                        // true while there is nothing to go on with
        if (!work_.valid()) return false;
        if (work_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) { not_before_ = in(.03); return true; }
        const auto why = work_.get();
        if (!why.empty()) { end("the kit: " + why); return true; }
        return false;
    }
    void kit(int a, Kind kind, int row = -1, int b = -1) {
        send(kind, hook::request(hook::Op::InstanceKit, tag_, -1, row, a, b, a ? "" : folder_ + "/from", nullptr, 0));
    }
    // The kit, one request after another: written over there, listed, each piece this side has not, part by part.
    void assemble() {
        if (sweeping_.valid() && sweeping_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) { not_before_ = in(.05); return; }
        if (working()) return;
        if (looked_) { pieces_ = std::move(*looked_); looked_.reset(); }
        if (step_ == Step::take) while (piece_ < pieces_.size() && pieces_[piece_].here) ++piece_;
        if (step_ == Step::take && piece_ == pieces_.size()) step_ = Step::thank;
        switch (step_) {
        case Step::ask: return kit(0, Kind::kit);
        case Step::list: return kit(1, Kind::pieces);
        case Step::take: return kit(2, Kind::part, int(piece_), part_);
        case Step::thank: return kit(3, Kind::taken);
        case Step::lay: phase_ = Phase::baseline; fresh_ = 0; settling_ = settles; before_.clear(); hold_next_ = {}; return;
        }
    }
    void assembled(Kind kind, const hook::Result& result, const std::vector<std::uint8_t>& b) {
        const std::string text(b.begin() + sizeof(result), b.end());
        if (phase_ != Phase::copy) return;
        if (kind == Kind::taken) { step_ = Step::lay; return; }
        if (result.status != 1) {
            // The last kit may still be on its way out over there.
            if (kind == Kind::kit && ++refused_ < 90) { not_before_ = in(1); return; }
            end("no kit: " + (text.empty() ? "step " + std::to_string(int(step_)) + ", piece " + std::to_string(piece_) + " part " + std::to_string(part_) + " was refused with " +
                std::to_string(result.status) + " after " + std::to_string(refused_) + " tries: op " + std::to_string(result.op) + " value " + std::to_string(result.value) + " tag " + std::to_string(result.tag) + " of " + std::to_string(tag_) + ", " + std::to_string(b.size()) + " bytes" : text));
            return;
        }
        if (kind == Kind::kit) { step_ = Step::list; not_before_ = in(.1); return; }
        if (kind == Kind::pieces) {
            if (!result.value) { not_before_ = in(.2); return; }
            std::istringstream lines(text);
            std::string line;
            std::getline(lines, line);
            if (line != nodus::graph_tuning::platform()) { end("the graph runs on " + line + ", and this is " + nodus::graph_tuning::platform()); return; }
            pieces_.clear();
            while (std::getline(lines, line)) {
                std::istringstream l(line);
                Piece p;
                l >> p.bytes >> p.hash;
                std::getline(l >> std::ws, p.name);
                if (p.name.empty() || p.hash.size() != 32 || p.hash.find_first_not_of("0123456789abcdef") != std::string::npos ||
                    !nodus::work::row_file_name_ok(p.name) || p.name.find('/') != std::string::npos) { end("no kit: its list cannot be read"); return; }
                if (!pieces_.empty()) p.path = folder_ + "/rows/" + p.hash + "/" + p.name;
                pieces_.push_back(std::move(p));
            }
            if (int(pieces_.size()) != result.value) { end("no kit: its list is not whole"); return; }
            step_ = Step::take; piece_ = 0; part_ = 0; parts_.clear();
            looked_ = std::make_shared<std::vector<Piece>>(pieces_);
            work([pieces = looked_, folder = folder_]() -> std::string {
                sweep(folder);
                std::filesystem::create_directories(folder);
                std::ofstream list(folder + "/rows.list", std::ios::binary);
                for (auto& p : *pieces) if (!p.path.empty()) {
                    std::error_code e;
                    p.here = std::filesystem::file_size(p.path, e) == p.bytes && !e;
                    list << p.path << "\n";
                }
                list.close();
                return list ? "" : "the list of its row libraries could not be written";
            });
            return;
        }
        parts_.insert(parts_.end(), b.begin() + sizeof(result), b.end());
        if (parts_.size() > pieces_[piece_].bytes) { end("no kit: " + pieces_[piece_].name + " is longer than it said"); return; }
        if (++part_ < result.value) return;
        work([p = pieces_[piece_], bytes = std::move(parts_), folder = folder_] { return put_away(p, bytes, folder); });
        parts_ = {};
        part_ = 0;
        ++piece_;
    }
    void shut() {                                           // the child is gone, and the state it had
        const bool was = up_;
        child_.stop();
        up_ = bursting_ = false;
        said_.clear();
        if (was) sweeping_ = std::async(std::launch::async, sweep, folder_);
    }
    // The graph stands still while the child works, if it will, a few seconds at a time.
    void hold(int seconds) { hold_next_ = in(4); send(Kind::hold, hook::request(hook::Op::Hold, tag_, -1, -1, seconds, -1, "", nullptr, 0)); }
    void holds(const hook::Result& result, const std::string& text) {
        const bool stands = result.status == 1 && result.value > 0;
        if (stands != held_) say(std::string("{\"kind\":\"hold\",\"held\":") + (stands ? "true" : "false") + ",\"why\":" + quoted(text) + "}");
        if (held_ && !stands && !on_copy()) not_before_ = in(2);     // it finds its pace again first
        held_ = stands;
        if (!stands) hold_next_ = in(30);
    }
    // One burst at a time, and a rest after each. What it needs goes in at the child's standard input, its readings come out at the
    // standard output; this row waits for neither.
    void burst() {
        if (bursting_) {
            child_.take(said_);
            const double took = std::chrono::duration<double>(Clock::now() - burst_).count();
            const auto whole = whole_answer(said_);
            if (!whole && !child_.finished() && took < 900) return;
            if (!whole) shut_child();
            bursting_ = false;
            not_before_ = in((held_ ? held_rests_for : rests_for) * took);
            std::string got;
            got.swap(said_);
            hook::TimingSnapshot a, b;
            if (!whole || !handed_back(got, a, b)) {
                if (++lost_ >= 3) { end("the copy does not run"); return; }
                if (phase_ == Phase::baseline) wanted_.reset(); else fail("its burst came to nothing");
                return;
            }
            lost_ = 0;
            burst_taken(graph_view::between(graph_view::read(a), graph_view::read(b)));
            return;
        }
        if (!wanted_) {
            if (phase_ == Phase::search) {
                if (std::chrono::duration<double>(Clock::now() - began_).count() > seconds_) search_->finish();
                if (search_->done()) { conclude(); return; }
                wanted_ = search_->next();
            } else wanted_ = State{};
        }
        if (!up_) {
            nodus::exec::Program p;
            p.path = program_;
            p.working_dir = folder_;
            p.arguments = {"--child=" + folder_ + "/copy.canvas", "--rows=" + folder_ + "/rows.list", "--settling=" + std::to_string(settling_), "--ticks=" + std::to_string(burst_ticks), "--rate=" + std::to_string(rate_)};
            if (!page_.empty()) { p.arguments.push_back("--page=" + page_); p.arguments.push_back("--label=" + label_); }
            std::string why;
            if (!child_.start(p, why)) { end("no child: " + why); return; }
            up_ = true;
        }
        const auto bytes = wanted_->empty() ? std::vector<std::uint8_t>{} : policy::encode(as_policy(*wanted_));
        const std::uint64_t n = bytes.size();
        std::string order(reinterpret_cast<const char*>(&n), sizeof n);
        order.append(bytes.begin(), bytes.end());
        child_.send(std::move(order));
        bursting_ = true;
        burst_ = Clock::now();
    }
    void shut_child() { child_.stop(); up_ = false; }       // it starts again with the next burst
    // "NGSB", then the two readings, each after its length in 8 bytes; "NGSX" and nothing more for a burst that failed.
    static bool whole_answer(const std::string& all) {
        std::size_t at = 4;
        if (all.compare(0, 4, "NGSX") == 0) return true;
        for (int k = 0; k < 2; ++k) {
            std::uint64_t n = 0;
            if (all.size() < at + sizeof n) return false;
            std::memcpy(&n, all.data() + at, sizeof n);
            at += sizeof n;
            if (n > all.size() - at) return false;
            at += std::size_t(n);
        }
        return true;
    }
    static bool handed_back(const std::string& all, hook::TimingSnapshot& a, hook::TimingSnapshot& b) {
        std::size_t at = 4;
        if (all.compare(0, 4, "NGSB")) return false;
        for (auto* s : {&a, &b}) {
            std::uint64_t n = 0;
            std::memcpy(&n, all.data() + at, sizeof n);
            at += sizeof n;
            hook::Result head;
            if (!hook::decode_timing_snapshot(reinterpret_cast<const std::uint8_t*>(all.data()) + at, std::size_t(n), head, *s) ||
                s->edge_readings.size() != s->edges.size()) return false;
            at += std::size_t(n);
        }
        return true;
    }
    void burst_taken(const Reading& r) {
        if (phase_ == Phase::baseline) {
            note(judge(r, usual(std::array{r}), {}), &r);
            wanted_.reset();
            before_.push_back(r);
            ++fresh_;
            usual_ = usual(before_);
            if (const auto why = unlike(seen_, usual_.all); !why.empty()) {
                // Every burst begins with what its rows tell each other once at a start, such as a whole ground. So the copy
                // is given longer before it is read, from now on in every burst.
                if (settling_ >= settles_most) { end("the copy is not like the graph: " + why); return; }
                settling_ *= 4;
                say("{\"kind\":\"settling\",\"ticks\":" + std::to_string(settling_) + ",\"why\":\"" + why + "\"}");
                shut_child();
                before_.clear();
                fresh_ = 0;
                return;
            }
            if (fresh_ < copies_usual) return;
            const auto may = candidates(usual_.all);
            auto from = starts();
            for (auto& s : first_to_try(usual_.all, may)) from.push_back(std::move(s));
            search_ = std::make_unique<Search>(may, seed_, std::move(from), true);
            began_ = Clock::now();
            phase_ = Phase::search;
            return;
        }
        const auto m = judge(r, usual_, *wanted_);
        note(m, &r);
        wanted_.reset();
        const int kept = search_->kept();
        search_->measured(m);
        if (search_->kept() != kept) { best("best", search_->best()); if (rest_) found(); }
    }
    // On the running graph: a window of its own settings, then one of the state on trial, `pairs` times. What it delivers is
    // judged against its own windows, so a pair spoilt by a lull is taken again, a few times.
    void turn(const Reading& r) {
        if (draining_) { note(judge(r, usual(std::array{r}), *wanted_), &r); wanted_.reset(); draining_ = false; return; }
        if (wanted_->empty()) {
            note(judge(r, usual(std::array{r}), {}), &r);
            wanted_.reset();
            if (calm_.empty()) calm_ = usual(here_.same_graph(r) ? std::vector{here_, r} : std::vector{r}).waits;
            else if (backed_up(r) && drained_ < drains) { ++drained_; drain_ = true; return; }
            if (leaving_) { end(""); return; }
            plain_.push_back(r);
            return;
        }
        auto as_was = usual(plain_);
        as_was.waits = calm_;             // a trial can leave packets lying: what came later for them is no yardstick
        const auto m = judge(r, as_was, *wanted_);
        note(m, &r);
        wanted_.reset();
        if (!m.sound) {
            plain_.pop_back();
            if (++spoiled_ > spoilt) { spoiled_ = 0; proved(false, m.why); }
            return;
        }
        gains_.push_back(1 - m.cost / std::max(judge(plain_.back(), usual(std::array{plain_.back()}), {}).cost, 1e-9));
        better_ += gains_.back() > 0;
        saves_.push_back((tick_ms(plain_.back()) - m.tick) / std::max(1e3 * plain_.back().run / plain_.back().ticks, 1e-9));
        if (int(gains_.size()) < pairs) return;
        double mean = 0, saved = 0;
        for (const double g : gains_) mean += g / pairs;
        for (const double s : saves_) saved += s / pairs;
        proved(better_ == pairs && mean >= worth && saved >= matters, better_ < pairs ? "not better every time" : mean < worth ? "it gains too little" :
                                                                      saved < matters ? "it saves too little of the time a tick has" : "");
    }
    void fresh_turns() { calm_.clear(); draining_ = drain_ = leaving_ = false; drained_ = 0; }
    void proved(bool yes, const std::string& why) {
        double mean = 0, wide = 0;
        for (const double g : gains_) mean += g / double(gains_.size());
        for (const double g : gains_) wide += (g - mean) * (g - mean);
        const double doubt = gains_.size() > 1 ? std::sqrt(wide / double(gains_.size() - 1) / double(gains_.size())) : 0;
        char b[160];
        std::snprintf(b, sizeof b, "{\"kind\":\"turns\",\"proved\":%s,\"gain\":%.4f,\"doubt\":%.4f,\"better\":%d,\"pairs\":%d,\"why\":", yes ? "true" : "false", mean, doubt, better_, int(gains_.size()));
        say(b + quoted(why) + "}");
        if (yes && keep_) { phase_ = Phase::keep; return; }
        verdict_ = yes ? "better" : "not better on the running graph" + (why.empty() ? "" : ": " + why);
        if (leaving_ || calm_.empty()) { end(""); return; }
        leaving_ = true;                  // one more look at the graph as it was: nothing a trial left lying stays there
    }
    // A table that takes one packet a run never catches up with what a trial made wait: it would stay late for good.
    static constexpr int drains = 6;
    bool backed_up(const Reading& r) const {
        for (std::size_t i = 0; i < r.paths.size() && i < calm_.size(); ++i)
            if (double(r.paths[i].r.reads) >= enough && waited(r.paths[i].r) > calm_[i] + .5) return true;
        return false;
    }
    State all_at_once() const {           // every table takes what waits for it, for one window
        State s;
        for (std::size_t t = 0; t < tables_.size(); ++t) if (tables_[t].canvas != 0 && !tables_[t].inst && tables_[t].kids.empty()) s[int(t)].batch = nodus::kBatchAll;
        return s;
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
                             std::to_string(s.skip) + " " + std::to_string(s.clock) + (s.batch == leave ? "" : " b=" + std::to_string(s.batch)) + (s.workers == leave ? "" : " w=" + std::to_string(s.workers)) + " " + at.name);
        }
    }
    // The states it was given to start from, by this graph's tables.
    std::vector<State> starts() const {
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
        return from;
    }
    // From the beginning.
    void again(const std::string& why) {
        found();
        shut();
        verdict_.clear();
        looked_.reset();
        plain_.clear(); gains_.clear(); saves_.clear();
        better_ = spoiled_ = lost_ = 0;
        fresh_turns();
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
            if (lost == Kind::findings) { told(); return; }
            if (lost == Kind::hold) { held_ = false; return; }      // it ends by itself
            if (lost == Kind::kit || lost == Kind::part || lost == Kind::pieces || lost == Kind::taken) { if (++refused_ > 20) end("no kit: the graph does not answer"); return; }
            // A state the graph is too slow to answer in is no state to keep. The trial ends by itself.
            if (wanted_ && (trial_ || lost == Kind::apply)) fail("no answer in time");
            // An apply that was not answered may have been done all the same: it is undone before anything else.
            if (lost == Kind::apply) trial_ = true;
            first_.reset();
            not_before_ = in(1);
        }
        if (!past(not_before_)) return;
        ++tag_;
        if (held_ && !on_copy()) { hold(0); return; }
        if (on_copy()) {                            // nothing else is asked of the running graph, and its timing goes home by itself
            if (holding_ && past(hold_next_)) hold(lease); else burst();
            return;
        }
        if (!findings_.empty()) { send(Kind::findings, hook::request(hook::Op::Findings, tag_, -1, -1, -1, -1, findings_, nullptr, 0)); return; }
        if (phase_ == Phase::over) return;
        if (phase_ == Phase::copy) { assemble(); return; }
        if (past(metered_)) {
            metered_ = in(5);
            send(Kind::meter, hook::request(hook::Op::MeterEdges, tag_, -1, -1, copying_ ? 600 : 1800, -1, "live page", nullptr, 0));   // the pages' lease and this are one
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
            } else if (phase_ == Phase::turns && drain_) { drain_ = false; draining_ = true; wanted_ = all_at_once(); }
            else wanted_ = phase_ == Phase::turns && !leaving_ && plain_.size() > gains_.size() ? search_->best() : State{};
            first_.reset();
        }
        const bool ends_soon = trial_ && trial_end_ < in(settle_ + window_ + 1.5);
        if (!first_ && ((trial_ ? on_ : State{}) != *wanted_ || ends_soon)) { change(*wanted_); return; }
        send(first_ ? Kind::last : Kind::first, hook::timing_request(tag_, true, true, false, true));
    }
    void change(const State& to) {
        if (trial_) { order(Kind::undo); return; }
        on_ = to;
        order(Kind::apply, as_policy(to));
    }
    policy::Policy as_policy(const State& to) const {
        policy::Policy p;
        for (const auto& [t, s] : to) {
            if (t < 0 || std::size_t(t) >= tables_.size()) continue;
            policy::Table r;
            r.canvas = tables_[std::size_t(t)].canvas; r.module = tables_[std::size_t(t)].module;
            r.mode = s.mode; r.skip = s.skip; r.clock = s.clock; r.batch = s.batch; r.workers = s.workers;
            p.tables.push_back(r);
        }
        return p;
    }
    void fail(const std::string& why) {
        Measure m;
        m.sound = false; m.why = why;
        if (phase_ == Phase::search) { note(m, nullptr); if (!search_->on_reference() || search_->finishing()) search_->measured(m); }
        wanted_.reset();
        draining_ = false;
        if (phase_ == Phase::turns && ++spoiled_ > spoilt) { if (leaving_) end(""); else { spoiled_ = 0; proved(false, why); } }
    }
    void answer(const std::vector<std::uint8_t>& b) {
        hook::Result result;
        if (b.size() < sizeof(result)) return;
        std::memcpy(&result, b.data(), sizeof(result));
        // The graph looks at whoever is linked to it (graph_peer.h Look), on this same cable and with tags of its own.
        if (result.magic != hook::kResultMagic || !out_ || result.tag != tag_) return;
        const Kind kind = *out_;
        out_.reset();
        if (kind == Kind::findings) { told(); return; }
        if (kind == Kind::hold) { holds(result, std::string(b.begin() + sizeof(result), b.end())); return; }
        if (kind == Kind::meter || phase_ == Phase::over) return;
        if (kind == Kind::kit || kind == Kind::pieces || kind == Kind::part || kind == Kind::taken) { assembled(kind, result, b); return; }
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
            // Somebody else had the meter begin again in between: these counts are only a part of the window's.
            if (first_->loan != now.loan) { first_.reset(); return; }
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
            phase_ = copying_ ? Phase::look : Phase::baseline;
        } else if (kind == Kind::undo) {
            trial_ = false;   // undone now, or by itself already
            if (status == policy::Status::stale) end("the graph changed");
            not_before_ = in(phase_ == Phase::keep || (wanted_ && !wanted_->empty()) ? 0 : settle_);
        } else if (kind == Kind::apply) {
            if (done) { trial_ = true; trial_end_ = in(longest_trial / 60.); not_before_ = in(phase_ == Phase::keep ? 0 : settle_); }
            else if (status == policy::Status::trial_open) not_before_ = in(2);   // somebody else's change is on trial
            else if (status == policy::Status::stale) end("the graph changed");
            else if (phase_ == Phase::keep || phase_ == Phase::turns) end("the best state was refused");
            else fail("refused");
        } else if (kind == Kind::confirm) {
            trial_ = !done;                // what is not kept is still on trial: it is taken back now, and not when its time is up
            const auto line = std::string("{\"kind\":\"kept\",\"done\":") + (done ? "true}" : "false}");
            if (!copying_) { say(line); if (trial_) { ++tag_; order(Kind::undo); trial_ = false; } rests(); return; }
            verdict_ = done ? "kept" : read ? "better, and could not be kept" : "better, and this graph keeps nothing it is shown";
            if (!done) { leaving_ = true; phase_ = Phase::turns; wanted_.reset(); first_.reset(); return; }
            finish(line);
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
            if (phase_ == Phase::baseline || phase_ == Phase::search || phase_ == Phase::look || phase_ == Phase::turns) { say("{\"kind\":\"gives way\"}"); after_ = phase_; phase_ = Phase::busy; }
        }
        if (phase_ == Phase::busy) {
            wanted_.reset();
            // What was usual may not be any more: it is looked at again before the search goes on.
            if (std::chrono::duration<double>(Clock::now() - heard_).count() > hush) {
                if (copying_) { phase_ = after_; plain_.clear(); gains_.clear(); saves_.clear(); better_ = spoiled_ = 0; fresh_turns(); }
                else { phase_ = Phase::baseline; fresh_ = search_ ? untouched / 2 : 0; }
            }
            else not_before_ = in(look);
            return;
        }
        if (phase_ == Phase::watch) {
            wanted_.reset();
            not_before_ = in(copying_ ? 6 * look : look);       // one that tunes on a copy leaves the graph's timing off between looks
            const double cost = judge(r, usual(std::array{r}), {}).cost;
            note(judge(r, usual(std::array{r}), {}), &r);
            if (std::chrono::duration<double>(Clock::now() - heard_).count() < hush) return;
            if (!level_) { level_ = cost; return; }
            moved_ = std::fabs(cost / level_ - 1) > shift ? moved_ + 1 : 0;
            if (moved_ >= (copying_ ? 3 : 6)) again("a tick costs something else now");
            return;
        }
        if (phase_ == Phase::look) {
            note(judge(r, usual(std::array{r}), {}), &r);
            wanted_.reset();
            // A graph called upon as it starts is still telling its own tables where they are, and its paths swing by themselves:
            // it is looked at until a look shows nothing the few before it did not, or often enough.
            const bool steady = seen_.size() >= looks_least && unlike(seen_, r).empty();
            if (seen_.size() >= looks_least) seen_.erase(seen_.begin());
            seen_.push_back(r);
            if (!steady && ++looks_ < looks_most) { not_before_ = in(2); return; }
            looks_ = 0;
            here_ = r; step_ = Step::ask; refused_ = 0; phase_ = Phase::copy;
            return;
        }
        if (phase_ == Phase::turns) { turn(r); return; }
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
                if (players_) {
                    std::string line = "{\"kind\":\"route\",\"tables\":[";
                    for (const int t : way_) line += (line.back() == '[' ? "" : ",") + std::to_string(t);
                    say(line + "]}");
                }
                search_ = std::make_unique<Search>(candidates(usual_.all, way_), seed_, starts());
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
    std::string settings_of(const State& s) const {       // on a copy with two more numbers a table: batch and threads
        std::string out = "[";
        char b[96];
        for (const auto& [t, x] : s) {
            std::snprintf(b, sizeof b, "%s[%d,%d,%d,%d", out.size() > 1 ? "," : "", t, x.mode, x.skip, x.clock);
            out += b;
            if (copying_) out += "," + std::to_string(x.batch) + "," + std::to_string(x.workers);
            out += "]";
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
                      phase_ == Phase::baseline ? "baseline" : phase_ == Phase::watch ? "watch" : phase_ == Phase::look ? "look" : phase_ == Phase::turns ? "turn" : search_->finishing() ? "finish" : search_->on_reference() ? "reference" : "trial",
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
                   std::to_string(x.clock) + "," + (copying_ ? std::to_string(x.batch) + "," + std::to_string(x.workers) + "," : "") + quoted(at.name) + "]";
            any = true;
        }
        say(out + "]}");
    }
    void conclude() {
        char b[128];
        std::snprintf(b, sizeof b, ",\"gain\":%.4f,\"doubt\":%.4f,\"noise\":%.4f", search_->gain(), search_->doubt(), search_->noise());
        best("result", search_->best(), b);
        if (copying_) {
            shut();
            if (search_->best().empty() || search_->gain() < worth || search_->gain() < 3 * search_->doubt()) { end(""); return; }
            plain_.clear(); gains_.clear(); saves_.clear();
            better_ = spoiled_ = 0;
            fresh_turns();
            wanted_.reset(); first_.reset();
            phase_ = Phase::turns;
            return;
        }
        if (keep_ && !search_->best().empty() && search_->gain() > 3 * search_->doubt()) { phase_ = Phase::keep; return; }
        end("");
    }
    // What it found, for the graph it is about: the answer in words, what it gained there and on the copy, and the settings.
    std::string verdict_;
    void finish(const std::string& line) {
        shut();
        char b[256];
        double mean = 0;
        for (const double g : gains_) mean += g / double(gains_.size());
        findings_ = "{\"answer\":" + quoted(verdict_.empty() ? "nothing better was found" : verdict_);
        if (search_) {
            std::snprintf(b, sizeof b, ",\"gain\":%.4f,\"better\":%d,\"pairs\":%d,\"copy_gain\":%.4f,\"copy_doubt\":%.4f,\"tried\":%d", mean, better_, int(gains_.size()), search_->gain(), search_->doubt(), search_->tried());
            findings_ += b;
            findings_ += ",\"set\":[";
            bool any = false;
            for (const auto& [t, x] : search_->best()) {
                const auto& at = tables_[std::size_t(t)];
                std::snprintf(b, sizeof b, "%s[%d,%d,%d,%d,%d,%d,%d,", any ? "," : "", at.canvas, at.module, x.mode, x.skip, x.clock, x.batch, x.workers);
                findings_ += b + quoted(at.name) + "]";
                any = true;
            }
            findings_ += "]";
        }
        findings_ += "}";
        closing_ = line;
    }
    void told() { findings_.clear(); if (!closing_.empty()) say(closing_); closing_.clear(); }
    void end(const std::string& why) {
        const auto line = "{\"kind\":\"end\",\"why\":" + quoted(why) + "}";
        if (copying_) { if (!why.empty()) verdict_ = why; finish(line); } else say(line);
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
