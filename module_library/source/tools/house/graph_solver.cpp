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
namespace tuning = nodus::graph_tuning;
using Clock = std::chrono::steady_clock;

std::string json_quote(const std::string& s) {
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
        return house::open_settings(w, house::magic("GSLV"), 9) && w(seconds_)(window_)(settle_)(seed_)(std::uint8_t(keep_))(start_)(from_)(to_)(std::uint8_t(players_))(std::uint8_t(rest_))(yielding_)
                   (std::uint8_t(copying_))(folder_)(program_)(page_)(label_)(rate_)(std::uint8_t(holding_))(std::uint8_t(report_only_))(std::uint8_t(detached_))(control_)(video_)(suppression_)(supply_).ok;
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
        std::uint8_t holding, report_only = 0, detached = 0;
        std::uint32_t magic = 0, version = 0;
        if (!r(magic)(version).ok || magic != house::magic("GSLV") || (version < 5 || version > 9) || !r(seconds)(window)(settle)(seed)(keep)(start)(from)(to)(players)(rest)(yielding)
                (copying)(folder)(program)(page)(label)(rate)(holding).ok || !(rate >= 1 && rate <= 1000) || (copying && (folder.empty() || program.empty() || players)) ||
            !std::isfinite(seconds) || seconds < 0 || !(window >= .1 && window <= 10) || !(settle >= 0 && settle <= 5)) return false;
        if (version >= 6 && !r(report_only).ok) return false;
        if (version >= 7 && !r(detached).ok) return false;
        control_.clear(); video_.clear(); suppression_.clear(); supply_.clear();
        if (version >= 8 && !r(control_)(video_)(suppression_).ok) return false;
        if (version >= 9 && !r(supply_).ok) return false;
        if ((!video_.empty() || !control_.empty() || !suppression_.empty() || !supply_.empty()) &&
            (!detached || control_.empty() || video_.empty())) return false;
        report_only_ = report_only != 0;
        detached_ = detached != 0;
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
    enum class Kind { meter, settings, undo, apply, confirm, first, last, kit, pieces, part, taken, hold, findings, original, release_original, live_settings };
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
    std::vector<Setting> coverage_baseline_;
    std::set<State> measured_configurations_;
    std::deque<Reading> before_;            // windows of the untouched graph, the newest few
    Usual usual_;                           // those taken together
    int mending_{};                         // looks at a graph that still refuses what it did not before
    Usual first_usual_;                     // before any trial
    int fresh_{};                           // taken since the baseline began
    int offer_round_ = 0;
    std::string control_, video_;
    std::vector<std::string> suppression_, supply_;
    int child_windows_ = 0;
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
        const bool reading = kind == Kind::settings || kind == Kind::live_settings;
        h.command = std::uint32_t(reading ? policy::Command::current : kind == Kind::apply ? policy::Command::apply :
                                  kind == Kind::confirm ? policy::Command::confirm : policy::Command::revert);
        h.topology = reading ? 0 : topology_;
        h.trial_ticks = kind == Kind::apply ? longest_trial : 0;
        send(kind, policy::request(tag_, change));
    }
    // ---- the child ---------------------------------------------------------------------------------------------------
    static constexpr int settles = 8, burst_ticks = 36, copies_usual = 5, pairs = 4, spoilt = 3;
    static constexpr double worth = .05, rests_for = 2;     // the least gain that is put on the running graph; a burst's rest, in its own lengths,
    static constexpr double matters = .01;                  // and the least part of the time a tick has: a graph with next to nothing to do is left alone
    static constexpr double held_rests_for = .1;            // and while the graph stands still
    static constexpr int lease = 12;                        // seconds a hold is asked for at a time
    bool original_ready_ = false, original_leased_ = false;
    Clock::time_point renew_original_{};
    bool report_only_ = false;
    bool detached_ = false, kit_hold_asked_ = false, need_live_settings_ = false;
    std::map<std::pair<int, int>, std::pair<int, int>> live_paths_;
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
        std::filesystem::remove(at / "copy-graph.key", e);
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
        case Step::lay: phase_ = Phase::baseline; fresh_ = 0; before_.clear(); hold_next_ = {}; return;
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
        if (stands != held_) say(std::string("{\"kind\":\"hold\",\"held\":") + (stands ? "true" : "false") + ",\"why\":" + json_quote(text) + "}");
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
            if (!whole && !child_.finished()) return;
            bursting_ = false;
            not_before_ = detached_ ? Clock::now() : in((held_ ? held_rests_for : rests_for) * took);
            std::string got;
            got.swap(said_);
            if (!whole || got == "NGSX") {
                end(whole ? "the copy reported a runtime failure" : "the copy exited while measuring");
                return;
            }
            if (detached_ && whole && (got == "NGSR" || got == "NGSM")) {
                if (phase_ == Phase::baseline) {
                    wanted_.reset();
                } else if (search_->on_reference()) {
                    Measure m;
                    m.sound = false;
                    m.why = "the copy's reference could not be measured";
                    note(m, nullptr);
                    wanted_.reset();
                    search_->repeat_reference();
                    if (got == "NGSR") end("the copy refused its reference settings");
                } else {
                    const bool refused = got == "NGSR";
                    fail(refused ? "the copy rejected these settings" : "the copy's trial could not be measured", refused);
                }
                return;
            }
            hook::TimingSnapshot a, b;
            double scheduled_tick_ms = 0;
            if (!handed_back(got, a, b, scheduled_tick_ms)) {
                if (phase_ == Phase::baseline || search_->on_reference()) {
                    wanted_.reset();
                    if (search_) search_->repeat_reference();
                } else fail("the copy did not return a usable trial measurement");
                return;
            }
            if (!detached_ && seconds_ == 0 && ++child_windows_ >= 8) shut_child();
            auto reading = graph_view::between(graph_view::read(a), graph_view::read(b));
            reading.scheduled_tick_ms = scheduled_tick_ms;
            burst_taken(std::move(reading));
            return;
        }
        if (!wanted_) {
            if (phase_ == Phase::search) {
                if (seconds_ > 0 && std::chrono::duration<double>(Clock::now() - began_).count() > seconds_) search_->finish();
                if (search_->done()) { conclude(); return; }
                wanted_ = search_->next();
            } else wanted_ = State{};
        }
        if (!up_) {
            nodus::exec::Program p;
            p.path = program_;
            p.working_dir = folder_;
            const int measured_ticks = control_.empty() ? burst_ticks : int(std::clamp(window_ * rate_, double(burst_ticks), 600.));
            p.arguments = {"--child=" + folder_ + "/copy.canvas", "--rows=" + folder_ + "/rows.list", "--settling=" + std::to_string(settles), "--ticks=" + std::to_string(measured_ticks), "--rate=" + std::to_string(rate_)};
            if (detached_) p.arguments.push_back("--reuse-copy");
            if (!control_.empty()) p.arguments.push_back("--timed-child");
            if (!page_.empty()) { p.arguments.push_back("--page=" + page_); p.arguments.push_back("--label=" + label_); }
            std::string why;
            if (!child_.start(p, why)) { end("no child: " + why); return; }
            up_ = true;
        }
        const auto bytes = wanted_->empty() ? std::vector<std::uint8_t>{} : policy::encode(as_policy(*wanted_));
        const std::uint64_t n = bytes.size();
        std::string order(reinterpret_cast<const char*>(&n), sizeof n);
        if (detached_) {
            const std::uint32_t warmup = std::uint32_t(settles);
            order.append(reinterpret_cast<const char*>(&warmup), sizeof warmup);
        }
        order.append(bytes.begin(), bytes.end());
        child_.send(std::move(order));
        bursting_ = true;
        burst_ = Clock::now();
    }
    void shut_child() { child_.stop(); up_ = false; child_windows_ = 0; }       // it starts again with the next burst
    // NGSB carries two length-prefixed readings. The other replies carry only the outcome.
    static bool whole_answer(const std::string& all) {
        std::size_t at = 4;
        if (all == "NGSX" || all == "NGSR" || all == "NGSM") return true;
        for (int k = 0; k < 2; ++k) {
            std::uint64_t n = 0;
            if (all.size() < at + sizeof n) return false;
            std::memcpy(&n, all.data() + at, sizeof n);
            at += sizeof n;
            if (n > all.size() - at) return false;
            at += std::size_t(n);
        }
        return all.size() == at + (all.compare(0, 4, "NGSC") == 0 ? sizeof(double) : 0);
    }
    static bool handed_back(const std::string& all, hook::TimingSnapshot& a, hook::TimingSnapshot& b, double& tick_ms) {
        std::size_t at = 4;
        const bool timed = all.compare(0, 4, "NGSC") == 0;
        if (!timed && all.compare(0, 4, "NGSB")) return false;
        for (auto* s : {&a, &b}) {
            std::uint64_t n = 0;
            std::memcpy(&n, all.data() + at, sizeof n);
            at += sizeof n;
            hook::Result head;
            if (!hook::decode_timing_snapshot(reinterpret_cast<const std::uint8_t*>(all.data()) + at, std::size_t(n), head, *s) ||
                s->edge_readings.size() != s->edges.size()) return false;
            at += std::size_t(n);
        }
        if (timed) {
            std::memcpy(&tick_ms, all.data() + at, sizeof tick_ms);
            if (!std::isfinite(tick_ms) || tick_ms <= 0) return false;
        }
        return true;
    }
    void apply_contract(Reading& reading) const {
        if (control_.empty()) return;
        for (auto& table : reading.tables) {
            table.supply = !table.inst && table.name != control_ && table.name != video_ &&
                           std::ranges::find(supply_, table.name) != supply_.end();
            const auto under = [&](const std::string& root) {
                return table.name == root || (table.name.starts_with(root) && table.name[root.size()] == '/');
            };
            table.suppression_allowed = !table.inst && table.name != control_ && table.name != video_ &&
                                        std::any_of(suppression_.begin(), suppression_.end(), under);
        }
        for (auto& p : reading.paths) {
            const auto& a = reading.tables[std::size_t(p.a)];
            const auto& b = reading.tables[std::size_t(p.b)];
            p.supply = !p.inst && (a.supply || b.supply);
            p.pace_optional = p.r.keep > 0 && a.name != control_ && b.name != video_ &&
                              (a.suppression_allowed || b.suppression_allowed);
        }
    }
    std::optional<double> video_rate(const Reading& r) const {
        if (r.run <= 0) return std::nullopt;
        std::uint64_t delivered = 0;
        bool metered = false;
        for (const auto& p : r.paths) if (!p.inst && p.r.metered && r.tables[std::size_t(p.b)].name == video_) {
            metered = true;
            delivered += p.r.reads;
        }
        return metered ? std::optional<double>(double(delivered) / r.run) : std::nullopt;
    }
    Measure assess(const Reading& r, const Usual& before, const State& state) const {
        auto m = judge(r, before, state);
        if (control_.empty()) return m;
        if (r.scheduled_tick_ms > 0) {
            m.scheduled_tick_ms = r.scheduled_tick_ms;
            m.cost = r.scheduled_tick_ms;
        }
        m.output_fps = video_rate(r);
        const auto reference = video_rate(before.all);
        if (reference && *reference > 0 && m.output_fps) {
            if (*m.output_fps > 0) m.cost += 1000. / *m.output_fps;
            else m.cost += 1000. * r.run;
        }
        return m;
    }
    void burst_taken(Reading r) {
        if (detached_) disregard_copy_view_packets(r);
        apply_contract(r);
        if (phase_ == Phase::baseline) {
            note(assess(r, usual(std::array{r}), {}), &r);
            wanted_.reset();
            if (r.ticks <= 0) return;
            if (const auto why = copy_shape_difference(here_, r); !why.empty()) {
                end("the copy is not faithful to the kit's graph: " + why);
                return;
            }
            before_.push_back(r);
            ++fresh_;
            usual_ = usual(before_);
            if (fresh_ < copies_usual) return;
            if (missing_feedback(here_, usual_.all)) {
                end("the copy is not like the graph: a lossless feedback loop never started");
                return;
            }
            const auto may = candidates(usual_.all);
            auto from = starts();
            for (auto& s : first_to_try(usual_.all, may)) from.push_back(std::move(s));
            search_ = std::make_unique<Search>(may, seed_, std::move(from), true, seconds_ == 0, coverage_baseline_);
            ++offer_round_;
            began_ = Clock::now();
            phase_ = Phase::search;
            return;
        }
        const bool reference = search_->on_reference();
        if (detached_ && reference && r.ticks > 0 && !r.same_graph(usual_.all) &&
            copy_shape_difference(usual_.all, r).empty()) {
            // Native unfuse can recreate a cable in a different meter slot.
            // Tables and endpoints are the same, but old per-slot readings
            // and candidates whose clocks follow a slot need a fresh baseline.
            say("{\"kind\":\"rebaseline\",\"why\":\"the copy's cable numbering changed\"}");
            before_.clear();
            before_.push_back(r);
            usual_ = usual(before_);
            fresh_ = 1;
            wanted_.reset();
            phase_ = Phase::baseline;
            return;
        }
        auto m = assess(r, usual_, *wanted_);
        if (reference && r.ticks > 0 && r.same_graph(usual_.all)) {
            if (!m.sound) {
                say("{\"kind\":\"rebaseline\",\"why\":" + json_quote(m.why) + "}");
                search_->repeat_reference();
                before_.clear();
            }
            before_.push_back(r);
            if (int(before_.size()) > copies_usual) before_.pop_front();
            usual_ = usual(before_);
            m = assess(r, usual_, *wanted_);
        }
        note(m, &r);
        wanted_.reset();
        if (reference && !m.sound) {
            search_->repeat_reference();
            return;
        }
        const int kept = search_->kept(), tried = search_->tried();
        measure_offer(m);
        if (search_->kept() != kept) { best("best", search_->best()); if (rest_) found(); }
        if (seconds_ == 0 && search_->tried() != tried && search_->tried() % 8 == 0)
            say("{\"kind\":\"coverage\",\"pass\":" + std::to_string(search_->sweep_passes()) +
                ",\"remaining\":" + std::to_string(search_->sweep_remaining()) +
                ",\"unmeasured\":" + std::to_string(search_->unmeasured_in_sweep()) +
                ",\"measured_configurations\":" + std::to_string(measured_configurations_.size()) + "}");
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
        say(b + json_quote(why) + offer_key(search_->offer()) + "}");
        if (yes && keep_) { phase_ = Phase::keep; return; }
        verdict_ = yes ? "better" : "not better on the running graph" + (why.empty() ? "" : ": " + why);
        if (leaving_ || calm_.empty()) { end(""); return; }
        leaving_ = true;                  // one more look at the graph as it was: nothing a trial left lying stays there
    }
    // A table that takes one packet a run never catches up with what a trial made wait: it would stay late for good.
    static constexpr int drains = 6;
    bool backed_up(const Reading& r) const {
        for (std::size_t i = 0; i < r.paths.size() && i < calm_.size(); ++i)
            if (!r.paths[i].supply && double(r.paths[i].r.reads) >= enough && waited(r.paths[i].r) > calm_[i] + .5) return true;
        return false;
    }
    State all_at_once() const {           // every table takes what waits for it, for one window
        State s;
        for (std::size_t t = 0; t < tables_.size(); ++t) if (tables_[t].canvas != 0 && !tables_[t].inst && !tables_[t].supply && tables_[t].kids.empty()) s[int(t)].batch = nodus::kBatchAll;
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
        say("{\"kind\":\"again\",\"why\":" + json_quote(why) + "}");
        search_.reset(); tables_.clear(); before_.clear(); way_.clear(); usual_paces_.clear();
        coverage_baseline_.clear(); measured_configurations_.clear();
        first_.reset(); wanted_.reset();
        usual_ = first_usual_ = {};
        fresh_ = same_ = odd_ = mending_ = silent_ = moved_ = 0;
        level_ = 0;
        ++seed_;
        original_ready_ = false;
        kit_hold_asked_ = need_live_settings_ = false;
        live_paths_.clear();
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
            if (lost == Kind::original || lost == Kind::release_original) return;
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
        const bool detached_search = detached_ && on_copy();
        const bool taking_kit = detached_ && phase_ == Phase::copy && step_ == Step::ask;
        if (held_ && (detached_search || (!on_copy() && !taking_kit))) { hold(0); return; }
        if (original_leased_ && (detached_search || phase_ == Phase::over || phase_ == Phase::watch) && !trial_) {
            original_leased_ = false;
            original_ready_ = false;
            send(Kind::release_original, hook::request(hook::Op::FuseGroup, tag_, -1, -1, 0, tuning::kOriginalTables, "", nullptr, 0));
            return;
        }
        if (copying_ && !report_only_ && !detached_search && phase_ != Phase::over && phase_ != Phase::watch &&
            (!original_ready_ || (original_leased_ && past(renew_original_)))) {
            send(Kind::original, hook::request(hook::Op::FuseGroup, tag_, -1, -1, tuning::kLongestLease, tuning::kOriginalTables, "", nullptr, 0));
            return;
        }
        if (on_copy()) {                            // nothing else is asked of the running graph, and its timing goes home by itself
            if (!detached_ && holding_ && past(hold_next_)) hold(lease); else burst();
            return;
        }
        if (taking_kit && holding_ && !kit_hold_asked_) { kit_hold_asked_ = true; hold(lease); return; }
        if (!findings_.empty()) { send(Kind::findings, hook::request(hook::Op::Findings, tag_, -1, -1, -1, -1, findings_, nullptr, 0)); return; }
        if (phase_ == Phase::over) return;
        if (phase_ == Phase::copy) { assemble(); return; }
        if (phase_ == Phase::turns && need_live_settings_) { order(Kind::live_settings); return; }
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
                if (seconds_ > 0 && std::chrono::duration<double>(Clock::now() - began_).count() > seconds_) search_->finish();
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
    using PathEnds = std::array<int, 6>;
    static PathEnds ends_of(const Reading& reading, const graph_view::Path& path) {
        const auto& from = reading.tables[std::size_t(path.a)];
        const auto& to = reading.tables[std::size_t(path.b)];
        return {from.canvas, from.module, path.from, to.canvas, to.module, path.to};
    }
    // The fuser can leave a dormant wrapper and renumber cables. Check the actual ends and restore the snapshot's
    // original order before comparing readings. The next policy still uses this live graph's numbering.
    bool align_live(Reading& live) {
        std::map<std::pair<int, int>, int> originals;
        for (std::size_t i = 0; i < here_.tables.size(); ++i) {
            const auto& t = here_.tables[i];
            originals[{t.canvas, t.module}] = int(i);
        }
        std::vector<graph_view::Table> ordered(here_.tables.size());
        std::vector<int> indices(live.tables.size(), -1);
        std::size_t found = 0;
        for (std::size_t i = 0; i < live.tables.size(); ++i) {
            const auto& t = live.tables[i];
            const auto at = originals.find({t.canvas, t.module});
            if (at == originals.end()) {
                if (!t.paused || !t.rows.starts_with("nodus.fused.")) return false;
                continue;
            }
            const auto& was = here_.tables[std::size_t(at->second)];
            if (t.name != was.name || t.rows != was.rows || t.kids != was.kids) return false;
            ordered[std::size_t(at->second)] = t;
            indices[i] = at->second;
            ++found;
        }
        if (found != ordered.size() || live.paths.size() != here_.paths.size()) return false;
        std::map<PathEnds, std::vector<graph_view::Path>> cables;
        for (auto p : live.paths) {
            const auto ends = ends_of(live, p);
            p.a = indices[std::size_t(p.a)]; p.b = indices[std::size_t(p.b)];
            if (p.a < 0 || p.b < 0) return false;
            cables[ends].push_back(p);
        }
        live_paths_.clear();
        for (const auto& path : usual_.all.paths) {
            if (const auto at = cables.find(ends_of(usual_.all, path)); at != cables.end() && at->second.size() == 1)
                live_paths_[{path.canvas, path.index}] = {at->second.front().canvas, at->second.front().index};
        }
        for (const auto& [table, setting] : search_->best())
            if (policy::follows_path(setting.clock) && !live_paths_.count({policy::followed_canvas(setting.clock), policy::followed_index(setting.clock)})) return false;
        std::vector<graph_view::Path> paths;
        for (const auto& was : here_.paths) {
            auto& options = cables[ends_of(here_, was)];
            const auto at = std::find_if(options.begin(), options.end(), [&](const auto& p) { return p.plugged == was.plugged; });
            if (at == options.end()) return false;
            paths.push_back(*at);
            options.erase(at);
        }
        live.tables = std::move(ordered); live.paths = std::move(paths); live.canvases = here_.canvases;
        return true;
    }
    policy::Policy as_policy(const State& to) const {
        policy::Policy p;
        for (const auto& [t, s] : to) {
            if (t < 0 || std::size_t(t) >= tables_.size()) continue;
            policy::Table r;
            r.canvas = tables_[std::size_t(t)].canvas; r.module = tables_[std::size_t(t)].module;
            r.mode = s.mode; r.skip = s.skip; r.clock = s.clock; r.batch = s.batch; r.workers = s.workers;
            if (detached_ && (phase_ == Phase::turns || phase_ == Phase::keep) && policy::follows_path(r.clock))
                if (const auto at = live_paths_.find({policy::followed_canvas(r.clock), policy::followed_index(r.clock)}); at != live_paths_.end())
                    r.clock = policy::follow_path(at->second.first, at->second.second);
            p.tables.push_back(r);
        }
        return p;
    }
    void fail(const std::string& why, bool refused = false) {
        Measure m;
        m.sound = false; m.why = why; m.refused = refused;
        if (phase_ == Phase::search) { note(m, nullptr); if (!search_->on_reference() || search_->finishing()) measure_offer(m); }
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
        if (kind == Kind::release_original) return;
        if (kind == Kind::original) {
            if (result.status != 1 || (original_leased_ && result.value == 0)) {
                const std::string why(b.begin() + sizeof(result), b.end());
                end(why.empty() ? "the graph did not offer its original tables" : why);
                return;
            }
            original_ready_ = true;
            original_leased_ = result.value > 0;
            if (original_leased_) renew_original_ = in(result.value / 3.);
            return;
        }
        if (kind == Kind::findings) { told(); return; }
        if (kind == Kind::hold) { holds(result, std::string(b.begin() + sizeof(result), b.end())); return; }
        if (kind == Kind::meter || phase_ == Phase::over) return;
        if (kind == Kind::kit || kind == Kind::pieces || kind == Kind::part || kind == Kind::taken) { assembled(kind, result, b); return; }
        if (kind == Kind::first || kind == Kind::last) {
            hook::TimingSnapshot s;
            if (!hook::decode_timing_snapshot(b.data(), b.size(), result, s) || s.edge_readings.size() != s.edges.size()) { not_before_ = in(.5); return; }
            fusing_ = !s.fusing.now.empty();   // the graph is busy compiling itself, and times what it made
            auto now = graph_view::read(s);
            if (detached_) disregard_copy_view_packets(now);
            apply_contract(now);
            if (detached_ && phase_ == Phase::turns && !align_live(now)) { end("the original graph changed during the copy search"); return; }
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
        if (kind == Kind::live_settings) {
            if (!done) { end("the original graph's current settings could not be read"); return; }
            // Do not overwrite a change somebody made while the original was free to run.
            for (const auto& change : as_policy(search_->best()).tables) {
                const auto same_table = [&](const auto& at) { return at.canvas == change.canvas && at.module == change.module; };
                const auto old = std::find_if(present_.tables.begin(), present_.tables.end(), same_table);
                const auto now = std::find_if(got.tables.begin(), got.tables.end(), same_table);
                if (old == present_.tables.end() || now == got.tables.end() ||
                    (change.mode != leave && old->mode != now->mode) || (change.clock != leave && old->clock != now->clock) ||
                    (change.skip != leave && old->skip != now->skip) || (change.batch != leave && old->batch != now->batch) ||
                    (change.workers != leave && old->workers != now->workers)) {
                    end("the original settings changed during the copy search");
                    return;
                }
            }
            topology_ = receipt.topology;
            need_live_settings_ = false;
        } else if (kind == Kind::settings) {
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
            const auto line = std::string("{\"kind\":\"kept\",\"done\":") + (done ? "true" : "false") +
                              offer_key(search_->offer()) + "}";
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
            if (r.ticks <= 0) return;
            if (!control_.empty()) {
                const auto has = [&](const std::string& name) {
                    return std::count_if(r.tables.begin(), r.tables.end(), [&](const auto& t) { return !t.inst && t.name == name; }) == 1;
                };
                if (!has(control_) || !has(video_)) { end("the contract's control or video boundary is missing or ambiguous"); return; }
                std::string report = "{\"kind\":\"contract\",\"control\":" + json_quote(control_) + ",\"video\":" + json_quote(video_) + ",\"suppression\":[";
                bool first = true;
                for (const auto& name : suppression_) {
                    if (!has(name)) { end("unknown or ambiguous suppression subgraph: " + name); return; }
                    if (!first) report += ',';
                    first = false;
                    report += json_quote(name);
                }
                report += "],\"supply\":[";
                first = true;
                for (const auto& name : supply_) {
                    if (!has(name) || name == control_ || name == video_ || std::ranges::find(suppression_, name) != suppression_.end()) {
                        end("invalid or ambiguous supply table: " + name); return;
                    }
                    if (!first) report += ',';
                    first = false;
                    report += json_quote(name);
                }
                say(report + "]}");
            }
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
                search_ = std::make_unique<Search>(candidates(usual_.all, way_), seed_, starts(), false, seconds_ == 0, coverage_baseline_);
                ++offer_round_;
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
        measure_offer(m);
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
        coverage_baseline_.clear();
        coverage_baseline_.reserve(r.tables.size());
        std::string out = "{\"kind\":\"graph\",\"tables\":[";
        for (std::size_t t = 0; t < r.tables.size(); ++t) {
            const auto& at = r.tables[t];
            const auto p = set.find({at.canvas, at.module});
            const policy::Table now = p == set.end() ? policy::Table{} : *p->second;
            coverage_baseline_.push_back({now.mode, now.skip, now.clock, now.batch, now.workers});
            out += (t ? ",[" : "[") + std::to_string(at.canvas) + "," + std::to_string(at.module) + "," + json_quote(at.name) + "," + json_quote(at.rows);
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
    std::string offer_key(int offer) const {
        return ",\"round\":" + std::to_string(offer_round_) + ",\"offer\":" + std::to_string(offer);
    }
    void measure_offer(const Measure& m) {
        search_->measured(m);
        const auto& d = search_->decision();
        if (!d) return;
        auto out = std::string("{\"kind\":\"offer\"") + offer_key(d->offer) +
                   ",\"stage\":" + json_quote(d->stage) + ",\"retained\":" + (d->retained ? "true" : "false") +
                   ",\"why\":" + json_quote(d->why) + ",\"state\":" + settings_of(d->state) +
                   ",\"reference\":" + settings_of(d->reference) + ",\"paired_gains\":[";
        for (std::size_t i = 0; i < d->differences.size(); ++i)
            out += (i ? "," : "") + std::to_string(-d->differences[i]);
        say(out + "]}");
    }
    void note(const Measure& m, const Reading* r) {
        char b[256];
        std::snprintf(b, sizeof b, "{\"kind\":\"window\",\"phase\":\"%s\",\"cost\":%.4f,\"tick\":%.4f,\"sound\":%s,",
                      phase_ == Phase::baseline ? "baseline" : phase_ == Phase::watch ? "watch" : phase_ == Phase::look ? "look" : phase_ == Phase::turns ? "turn" : search_->finishing() ? "finish" : search_->on_reference() ? "reference" : "trial",
                      m.cost, m.tick, m.sound ? "true" : "false");
        std::string out = b;
        const auto state = settings_of(wanted_ ? *wanted_ : State{});
        out += "\"why\":" + json_quote(m.why) + ",\"state\":" + state;
        if (r && !control_.empty()) {
            out += ",\"scheduled_tick_wall_ms\":" + (m.scheduled_tick_ms ? std::to_string(*m.scheduled_tick_ms) : "null");
            out += ",\"video_output_fps\":" + (m.output_fps ? std::to_string(*m.output_fps) : "null");
            out += ",\"control_to_video_ms\":null";
        }
        if (search_ && (phase_ == Phase::search || phase_ == Phase::turns)) {
            const char* role = phase_ == Phase::turns ? (draining_ ? "live_drain" :
                (wanted_ && !wanted_->empty() ? "live_trial" : "live_reference")) :
                (search_->on_reference() ? "reference" : "trial");
            const auto key = offer_key(search_->offer());
            out += key;
            auto evidence = std::string("{\"kind\":\"offer_window\"") + key + ",\"role\":" + json_quote(role) +
                            ",\"sound\":" + (m.sound ? "true" : "false") + ",\"why\":" + json_quote(m.why) +
                            ",\"state\":" + state;
            if (r) {
                std::snprintf(b, sizeof b, ",\"score\":%.6g,\"table_tick_ms\":%.6g,\"table_work_ms\":%.6g,\"freshness\":%.6g,\"ticks\":%.0f,\"seconds\":%.6g",
                              m.cost, m.tick, m.work, m.fresh, r->ticks, r->run);
                evidence += b;
                if (!control_.empty()) {
                    evidence += ",\"scheduled_tick_wall_ms\":";
                    evidence += m.scheduled_tick_ms ? std::to_string(*m.scheduled_tick_ms) : "null";
                    evidence += ",\"video_output_fps\":";
                    evidence += m.output_fps ? std::to_string(*m.output_fps) : "null";
                    evidence += ",\"control_to_video_ms\":null";
                }
                if (players_ && !waits_.empty()) {
                    std::snprintf(b, sizeof b, ",\"camera_response_ms\":%.6g,\"route_frame_ms\":%.6g,\"camera_samples\":%zu",
                                  m.response, m.frame, waits_.size());
                    evidence += b;
                }
            }
            if (r && m.failed_path && *m.failed_path < r->paths.size()) {
                const auto& path = r->paths[*m.failed_path];
                evidence += ",\"delivery\":{\"from\":" + json_quote(r->tables[std::size_t(path.a)].name) +
                            ",\"to\":" + json_quote(r->tables[std::size_t(path.b)].name) +
                            ",\"writes\":" + std::to_string(path.r.writes) + ",\"reads\":" + std::to_string(path.r.reads) +
                            ",\"refused\":" + std::to_string(path.r.refused) + ",\"overwritten\":" + std::to_string(path.r.dropped);
                if (m.minimum_reads) evidence += ",\"minimum_reads\":" + std::to_string(*m.minimum_reads);
                evidence += "}";
            }
            say(evidence + "}");
        }
        if (phase_ == Phase::search && !search_->on_reference() && wanted_ && r && r->ticks > 0 && r->same_graph(usual_.all)) {
            const State configuration = changes_from(*wanted_, coverage_baseline_);
            if (!configuration.empty() && measured_configurations_.insert(configuration).second)
                out += ",\"first_measurement_of\":" + settings_of(configuration);
        }
        if (r) {
            std::snprintf(b, sizeof b, ",\"response\":%.2f,\"frame\":%.2f,\"pace\":%.3f,\"heard\":%d,\"run\":%.3f,\"ticks\":%.0f,\"us\":[", m.response, m.frame, m.pace, int(waits_.size()), r->run, r->ticks);
            out += b;
            for (std::size_t t = 0; t < r->tables.size(); ++t) {
                std::snprintf(b, sizeof b, "%s%.3g", t ? "," : "", !r->tables[t].supply && r->ticks > 0 ? 1e6 * r->tables[t].seconds / r->ticks : 0.);
                out += b;
            }
            out += "],\"runs\":[";
            for (std::size_t t = 0; t < r->tables.size(); ++t) out += (t ? "," : "") + std::to_string(r->tables[t].supply ? 0 : r->tables[t].runs);
            out += "],\"reads\":[";
            for (std::size_t i = 0; i < r->paths.size(); ++i) out += (i ? "," : "") + std::to_string(r->paths[i].supply ? 0 : r->paths[i].r.reads);
            out += "],\"refused\":[";
            for (std::size_t i = 0; i < r->paths.size(); ++i) out += (i ? "," : "") + std::to_string(r->paths[i].supply ? 0 : r->paths[i].r.refused);
            out += "],\"waits\":[";
            for (std::size_t i = 0; i < r->paths.size(); ++i) { std::snprintf(b, sizeof b, "%s%.3g", i ? "," : "", r->paths[i].supply ? 0. : waited(r->paths[i].r)); out += b; }
            out += "]";
        }
        say(out + "}");
    }
    void best(const char* kind, const State& s, const std::string& more = {}) {
        std::string out = std::string("{\"kind\":\"") + kind + "\",\"tried\":" + std::to_string(search_->tried()) + ",\"windows\":" + std::to_string(search_->windows()) +
                          ",\"restarts\":" + std::to_string(search_->restarts()) +
                          ",\"measured_configurations\":" + std::to_string(measured_configurations_.size()) +
                          ",\"unmeasured\":" + std::to_string(search_->unmeasured_in_sweep()) +
                          ",\"coverage_passes\":" + std::to_string(search_->sweep_passes()) + more + ",\"set\":[";
        bool any = false;
        for (const auto& [t, x] : s) {
            const auto& at = tables_[std::size_t(t)];
            out += (any ? ",[" : "[") + std::to_string(at.canvas) + "," + std::to_string(at.module) + "," + std::to_string(x.mode) + "," + std::to_string(x.skip) + "," +
                   std::to_string(x.clock) + "," + (copying_ ? std::to_string(x.batch) + "," + std::to_string(x.workers) + "," : "") + json_quote(at.name) + "]";
            any = true;
        }
        const auto& decision = search_->decision();
        const int offer = std::strcmp(kind, "best") == 0 && decision ? decision->offer : search_->offer();
        say(out + "]" + offer_key(offer) + "}");
    }
    void conclude() {
        char b[128];
        std::snprintf(b, sizeof b, ",\"gain\":%.4f,\"doubt\":%.4f,\"noise\":%.4f", search_->gain(), search_->doubt(), search_->noise());
        best("result", search_->best(), b);
        if (copying_) {
            shut();
            if (!control_.empty()) {
                verdict_ = "contract offers retained; correlated control-to-video measurements are required before keeping";
                end("");
                return;
            }
            if (search_->best().empty() || search_->gain() < worth || search_->gain() < 3 * search_->doubt()) { end(""); return; }
            if (report_only_) { verdict_ = "better on the copy"; end(""); return; }
            plain_.clear(); gains_.clear(); saves_.clear();
            better_ = spoiled_ = 0;
            fresh_turns();
            wanted_.reset(); first_.reset();
            if (detached_) { original_ready_ = false; need_live_settings_ = true; }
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
        findings_ = "{\"answer\":" + json_quote(verdict_.empty() ? "nothing better was found" : verdict_);
        if (search_) {
            std::snprintf(b, sizeof b, ",\"gain\":%.4f,\"better\":%d,\"pairs\":%d,\"copy_gain\":%.4f,\"copy_doubt\":%.4f,\"tried\":%d", mean, better_, int(gains_.size()), search_->gain(), search_->doubt(), search_->tried());
            findings_ += b;
            findings_ += ",\"set\":[";
            bool any = false;
            for (const auto& [t, x] : search_->best()) {
                const auto& at = tables_[std::size_t(t)];
                std::snprintf(b, sizeof b, "%s[%d,%d,%d,%d,%d,%d,%d,", any ? "," : "", at.canvas, at.module, x.mode, x.skip, x.clock, x.batch, x.workers);
                findings_ += b + json_quote(at.name) + "]";
                any = true;
            }
            findings_ += "]";
        }
        findings_ += "}";
        closing_ = line;
    }
    void told() { findings_.clear(); if (!closing_.empty()) say(closing_); closing_.clear(); }
    void end(const std::string& why) {
        const auto line = "{\"kind\":\"end\",\"why\":" + json_quote(why) +
                          (verdict_.empty() ? "" : ",\"verdict\":" + json_quote(verdict_)) +
                          (search_ ? offer_key(search_->offer()) : "") + "}";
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
