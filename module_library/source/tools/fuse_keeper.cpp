// fuse_keeper: the canvas compiles itself. This row asks its canvas (canvas_hook.h FuseGroup) which tables can be one row,
// builds that row, has it laid while the graph runs, and times the graph before and after. It stays unless the graph
// is the worse for it by more than the slack; else the tables go back as they were, and that group waits. (Owner,
// 2026-12-25: "systems should try to achieve and rest in a fused state".)
// What stays is then tried off the tick, on its own thread once for each tick, and stays there if the ticks come faster for
// it, by at least what more of the processor it takes. (Owner, 2026-12-25: "we don't have to put compiled work on system tick either".)
// Then the next group, until none is left. Every figure is an average over a moving stretch, not a last sample: a timing
// goes on until its average has settled. At rest it keeps such an average too, and when that has moved from what the
// groups were judged at, whatever was turned down is tried again: no group is out for good, the largest least of all. A group too small to be worth the gain it must show is not compiled.
// In the first pass after a start the tables named by `hold` stand still while it times, so what comes in from outside in those seconds is not counted
// against the group; they go on with what waits for them after. (Owner, 2026-12-24: "make the system auto fuse everything it can when it runs or use a fused
// version when it starts if one was made, while of course keeping the original material".) The tables themselves stay in
// the canvas, stopped; a change to one of them takes the one row apart first (nodus_headless_fuse.inl open_units), and
// after a quiet while this row looks again. What is laid is saved with the canvas, so it starts as it was.
//
// Ports: "answers" in and "requests" out, cabled to a hook port of the top canvas. Its table is Free, with a clock of its
// own: it looks twice a second and does nothing in between. Git and the compiler are asked on a thread of this row's; no
// tick waits for them.
#include "canvas_hook.h"
#include "fuse_checks.h"
#include "nodus_work_records.h"
#include "tool_registry.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <deque>
#include <filesystem>
#include <memory>
#include <set>
#include <sstream>
#include <thread>
#include <utility>

namespace nodus::work {

// Saved as text, a line each: "nodus fuse keeper 1", then "<name> <value>".
struct FuseKeeperSettings {
    std::string repo, builder;                       // the checkout, and nodus_row_build
    int32_t quiet = 60, look = 15;                   // seconds unchanged before it plans; seconds each timing takes at the least
    int32_t patience = 90, rest = 120, shift = 15;   // seconds a timing takes at the most; the stretch averaged at rest, and the percent it has to move
    int32_t gain = 2, slack = 5;                     // percent of processor time a tick a group must promise to be compiled; of time and of pace one that is laid may cost
    int32_t least = 3;                               // the fewest tables worth one row
    int32_t own = 1;                                 // whether one row is tried off the tick; and the percent faster the ticks must come for that
    int32_t faster = 1;
    std::vector<std::string> hold;                   // tables that stand still while it times: how their names begin
    std::set<std::string> tried;                     // since the balance last moved: groups that were no gain, or that do not build, by their source's name

    std::string text() const {
        std::ostringstream o;
        o << "nodus fuse keeper 1\nrepo " << repo << "\nbuilder " << builder << "\nquiet " << quiet << "\nlook " << look << "\npatience " << patience << "\nrest " << rest << "\nshift " << shift << "\ngain " << gain
          << "\nslack " << slack << "\nleast " << least << "\nown " << own << "\nfaster " << faster << "\n";
        for (const auto& t : hold) o << "hold " << t << "\n";
        return o.str();
    }
    bool read(const std::string& s) {
        std::istringstream in(s);
        std::string line;
        if (!std::getline(in, line) || line != "nodus fuse keeper 1") return false;
        FuseKeeperSettings n;
        while (std::getline(in, line)) {
            const auto at = line.find(' ');
            if (at == std::string::npos) continue;
            const std::string name = line.substr(0, at), value = line.substr(at + 1);
            const auto number = [&](int32_t low, int32_t high) { return std::clamp(int32_t(std::strtol(value.c_str(), nullptr, 10)), low, high); };
            if (name == "repo") n.repo = value;
            else if (name == "builder") n.builder = value;
            else if (name == "quiet") n.quiet = number(1, 86400);
            else if (name == "look") n.look = number(1, 3600);
            else if (name == "patience") n.patience = number(1, 3600);
            else if (name == "rest") n.rest = number(10, 86400);
            else if (name == "shift") n.shift = number(1, 1000);
            else if (name == "gain") n.gain = number(0, 100);
            else if (name == "slack") n.slack = number(0, 100);
            else if (name == "least") n.least = number(2, 4096);
            else if (name == "own") n.own = number(0, 1);
            else if (name == "faster") n.faster = number(0, 100);
            else if (name == "hold") n.hold.push_back(value);
        }
        *this = std::move(n);
        return true;
    }
};

class FuseKeeperTool final : public ITool {
    using Clock = std::chrono::steady_clock;
    enum class Step { rest, sources, checking, plan, building, before, lay, after, undo, off, off_after, on };
    struct Reading { uint64_t ticks = 0, wall = 0, cpu = 0, epoch = 0; };
    // What the thread is doing. It outlives a row that goes away while it works: nothing waits for a compiler.
    struct Side { std::atomic<bool> done{false}; std::string said; bool good = false, again = false; };

public:
    const char* id_cstr() const noexcept override { return "nodus.fuse.keeper"; }
    const char* name_cstr() const noexcept override { return "Fuses its canvas"; }
    ToolCaps caps() const override { return ToolCaps::None; }
    void initialize(const ToolInitContext&) override { since_ = Clock::now(); }
    void shutdown() override { if (held_) nodus_tensor_destroy(held_); held_ = 0; side_.reset(); }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // The settings, then how it stands: the second part is only for whoever reads it (FuseGroup b = 5).
    bool serialize(OutputArchive& out) const override {
        const std::string all = settings_.text() + "now " + now_ + "\n";
        const uint64_t n = all.size();
        return out.write(&n, sizeof(n)) && out.write(all.data(), all.size());
    }
    bool deserialize(InputArchive& in) override {
        uint64_t n = 0;
        if (!in.read(&n, sizeof(n)) || n > (1u << 20)) return false;
        std::string all(size_t(n), '\0');
        if (!in.read(all.data(), all.size()) || !settings_.read(all)) return false;
        finished_ = ~0ull; past_ = 0;                // told again: what it had given up on is looked at again
        go(Step::rest, "waits for the graph to be quiet");
        return true;
    }
    int32_t port_count() const override { return 0; }
    ToolPortSpec port_spec(int32_t) const override { return {}; }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t i) const override {
        if (i == 0) return {ToolPortKind::Argument, 0.f, .5f, "answers", 8};
        if (i == 1) return {ToolPortKind::Return, 1.f, .5f, "requests", 8};
        return {};
    }

    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        const auto* ports = ctx.row_ports;
        if (!ports || !ports->consume || !ports->publish || settings_.repo.empty()) return;
        if (held_) {
            if (!ports->publish(ports->host, 1, &held_, sizeof(held_))) return;
            held_ = 0;
        }
        uint64_t h = 0;
        for (size_t n = 0; ports->consume(ports->host, 0, &h, sizeof(h), &n) && n == sizeof(h) && h;) {
            const auto given = link::tensor_of(h);
            nodus_tensor_destroy(h);
            canvas_hook::Result r;
            if (given.dtype != NODUS_DTYPE_U8 || given.bytes.size() < sizeof(r)) continue;
            std::memcpy(&r, given.bytes.data(), sizeof(r));
            if (r.tag != tag_ || !asked_) continue;
            asked_ = false;
            heard(r.value, std::string(given.bytes.begin() + sizeof(r), given.bytes.end()));
        }
        if (!asked_) turn();
        // A request that was never answered is asked again: the canvas may have been changed under it.
        else if (seconds() > 120) { asked_ = false; go(Step::rest, "was not answered; waits"); }
        if (held_ && ports->publish(ports->host, 1, &held_, sizeof(held_))) held_ = 0;
    }

private:
    double seconds() const { return std::chrono::duration<double>(Clock::now() - since_).count(); }
    void go(Step s, const std::string& now) {
        if (now != now_) std::fprintf(stderr, "[fuses itself] %s\n", now.c_str());
        step_ = s; now_ = now.substr(0, now.find('\n')); since_ = Clock::now(); first_.reset(); stretch_.clear(); balance_ = 0;
    }
    // A table's own cost to the graph beside its work, in ms a tick: what a group saves for each table in it. Measured:
    // 786 tables as one row took 51.4 ms of processor a tick to 38.4 (2026-12-25).
    static constexpr double kTableCost = .0165;
    void ask(int32_t b, const std::string& text = {}, int32_t a = 0, const std::vector<int32_t>& tables = {}) {
        const auto bytes = canvas_hook::request(canvas_hook::Op::FuseGroup, ++tag_, -1, -1, a, b, text, reinterpret_cast<const uint8_t*>(tables.data()), tables.size() * 4);
        held_ = link::handle_of(bytes_tensor(bytes));
        asked_ = held_ != 0;
    }
    template <class F> void aside(F&& f) {
        side_ = std::make_shared<Side>();
        std::thread([side = side_, f = std::forward<F>(f)]() mutable { f(*side); side->done = true; }).detach();
    }
    static constexpr int32_t kFit = 2;               // nodus_headless_fuse_group's flags: what cannot be in it is left out

    // Nothing is asked for: what comes next.
    void turn() {
        if (const bool quiet = opening_ && (step_ == Step::before || step_ == Step::after || step_ == Step::off_after); !settings_.hold.empty() && quiet != holding_) {
            std::string names;
            for (const auto& t : settings_.hold) names += t + "\n";
            holding_ = quiet; told_hold_ = true;
            return ask(7, names, quiet);
        }
        switch (step_) {
        case Step::rest: case Step::before: case Step::after: case Step::off_after:
            if (step_ == Step::rest && first_ && Clock::now() - looked_ < std::chrono::seconds(10)) return;
            looked_ = Clock::now();
            // What it is at goes with the question, for whoever looks at the graph.
            if (step_ == Step::rest) ask(4, failed_ ? now_ : std::string()); else ask(4, now_, 1);
            return;
        case Step::sources: ask(6, settings_.repo); return;
        case Step::plan: ask(0, settings_.repo, kFit | past_ << 8); return;
        case Step::lay: ask(1, settings_.repo + "\n" + library_, kFit | past_ << 8); return;
        case Step::undo: ask(2, {}, 0, table_); return;
        case Step::off: ask(8, {}, 0, table_); return;
        case Step::on: ask(8, had_, 0, table_); return;
        case Step::checking:
            if (side_ && side_->done) go(Step::sources, "looks which tables can be one row");
            return;
        case Step::building:
            if (!side_ || !side_->done) return;
            if (side_->again) go(Step::plan, "plans again: " + side_->said);
            else if (side_->good) { library_ = side_->said; go(Step::before, "times the graph before " + what_); }
            else { finished_ = epoch_; failed_ = true; go(Step::rest, what_ + " do not compile: " + side_->said); }      // a change to the graph, or a start, tries again
            return;
        }
    }
    std::string source_name() const { return std::filesystem::path(source_).stem().string(); }

    void heard(int32_t value, const std::string& said) {
        if (std::exchange(told_hold_, false)) { stretch_.clear(); since_ = Clock::now(); return; }
        switch (step_) {
        case Step::rest: {
            // Quiet: the same graph for a while, and not the one that was found finished.
            const auto r = reading(said);
            if (!first_ || first_->epoch != r.epoch) { const auto was = now_; go(Step::rest, first_ ? "waits for the graph to be quiet" : was); first_ = std::make_unique<Reading>(r); return; }
            if (r.epoch == finished_) return at_rest(r);
            if (seconds() >= (begun_ ? settings_.quiet : 3)) { epoch_ = r.epoch; changed_ = false; opening_ = !begun_; begun_ = true; failed_ = false; past_ = 0;
                if (r.ticks > first_->ticks) cost_ = double(r.cpu - first_->cpu) / 1e6 / double(r.ticks - first_->ticks);
                go(Step::sources, "looks which tables can be one row"); }
            return;
        }
        case Step::sources: {
            if (value < 0) return go(Step::rest, "cannot look: " + said);
            if (value == 0) return go(Step::plan, "plans");
            std::vector<std::pair<std::string, std::string>> rows;
            std::istringstream in(said);
            for (std::string l; std::getline(in, l);) if (const auto at = l.find('|'); at != std::string::npos) rows.emplace_back(l.substr(0, at), l.substr(at + 1));
            go(Step::checking, "compares " + std::to_string(rows.size()) + " rows with their history");
            aside([rows, repo = settings_.repo](Side&) { for (const auto& [library, source] : rows) fused::source_differs(repo, library, source); });
            return;
        }
        case Step::plan: {
            std::istringstream in(said);
            std::getline(in, source_); std::getline(in, what_);
            // This group is no gain, or too few: the tables that run by the next setting may be one. None left: it rests.
            if (value < 0 || past_ >= 255) { finished_ = epoch_; past_ = 0; return go(Step::rest, "is done: " + said.substr(0, said.find('\n'))); }
            if (value < settings_.least || value * kTableCost < cost_ * settings_.gain / 100 || settings_.tried.count(source_name())) {
                ++past_;
                return go(Step::plan, now_);
            }
            what_ = std::to_string(value) + " tables";
            go(Step::building, "compiles " + what_);
            aside([source = source_, builder = settings_.builder, repo = settings_.repo, what = what_](Side& s) {
                const auto built = fused::build_row(builder, source, repo, what);
                s.good = built.good; s.again = built.again; s.said = built.said;
            });
            return;
        }
        case Step::before: case Step::after: case Step::off_after: {
            const auto r = reading(said);
            if (r.epoch != epoch_) {                                         // what it was timed against is gone
                changed_ = true;
                return go(step_ == Step::after ? Step::undo : step_ == Step::off_after ? Step::on : Step::rest, "the graph was changed; waits for it to be quiet");
            }
            if (seconds() < 3) return;                                       // the first moments are the change's own
            stretch_.push_back(r);
            const double wall = double(r.wall - stretch_.front().wall) / 1e9;
            if (wall < settings_.look) return;
            // Settled: its later half says what the whole of it says. Until then it goes on, to the end of its patience.
            const auto [cost, pace] = average(stretch_.front(), r);
            const auto [late, late_pace] = average(stretch_[stretch_.size() / 2], r);
            if (!cost) return;
            if (wall < settings_.patience && (std::abs(late - cost) > cost * kSettled || std::abs(late_pace - pace) > pace * kSettled)) return;
            char line[256];
            if (step_ == Step::off_after) {
                // Off the tick it is there to make the ticks come faster: it may cost a tick as much more as they do.
                const bool stays = pace >= pace_ * (100 + settings_.faster) / 100 && cost <= cost_ * std::max(1., pace / pace_) * (100 + settings_.slack) / 100;
                std::snprintf(line, sizeof(line), "%s off the tick: %.1f ticks a second, was %.1f; %.2f ms of processor a tick, was %.2f: %s", what_.c_str(), pace, pace_, cost, cost_, stays ? "kept there" : "back on the tick");
                past_ = 0;
                return go(stays ? Step::sources : Step::on, line);
            }
            if (step_ == Step::before) { pace_ = pace; cost_ = cost; return go(Step::lay, "lays " + what_); }
            const bool keep = cost <= cost_ * (100 + settings_.slack) / 100 && pace >= pace_ * (100 - settings_.slack) / 100;
            std::snprintf(line, sizeof(line), "%s as one row: %.2f ms of processor a tick, was %.2f; %.1f ticks a second, was %.1f: %s", what_.c_str(), cost, cost_, pace, pace_, keep ? "kept" : "taken apart again");
            if (keep) { past_ = 0; pace_ = pace; cost_ = cost; return go(settings_.own ? Step::off : Step::sources, line); }
            settings_.tried.insert(source_name());
            return go(Step::undo, line);
        }
        case Step::lay:
            if (value < 0) { settings_.tried.insert(source_name()); return go(Step::plan, what_ + " could not be laid: " + said); }
            table_ = {int32_t(std::strtol(said.c_str(), nullptr, 10)), value};
            return go(Step::after, "times the graph with " + what_ + " as one row");
        case Step::off:
            if (value < 0) return go(Step::sources, what_ + " could not go off the tick: " + said);
            had_ = said;
            return go(Step::off_after, "times the graph with " + what_ + " off the tick");
        case Step::on:
            return go(changed_ ? Step::rest : Step::sources, value < 0 ? "could not put " + what_ + " back on the tick: " + said : now_);
        case Step::undo:
            if (value < 0 || changed_) return go(Step::rest, changed_ ? "the graph was changed; waits for it to be quiet" : "could not take " + what_ + " apart: " + said);
            return go(Step::plan, "took " + what_ + " apart");
        default: return;
        }
    }
    // Processor ms a tick and ticks a second between two readings, 0 and 0 where no tick passed.
    static std::pair<double, double> average(const Reading& a, const Reading& b) {
        if (b.ticks <= a.ticks || b.wall <= a.wall) return {0, 0};
        return {double(b.cpu - a.cpu) / 1e6 / double(b.ticks - a.ticks), double(b.ticks - a.ticks) * 1e9 / double(b.wall - a.wall)};
    }
    // Finished, for now: the average of the last while against what it was when it finished.
    void at_rest(const Reading& r) {
        const auto stretch = uint64_t(settings_.rest) * 1000000000ull;
        stretch_.push_back(r);
        while (stretch_.size() > 2 && r.wall - stretch_[1].wall >= stretch) stretch_.pop_front();
        if (r.wall - stretch_.front().wall < stretch * 9 / 10) return;
        const double cost = average(stretch_.front(), r).first;
        if (!balance_) { balance_ = cost; return; }
        if (settings_.tried.empty() || std::abs(cost - balance_) <= balance_ * settings_.shift / 100) return;
        char line[160];
        std::snprintf(line, sizeof(line), "tries again: a tick takes %.1f ms of processor now, %.1f when it finished", cost, balance_);
        settings_.tried.clear(); finished_ = ~0ull; past_ = 0; cost_ = cost; epoch_ = r.epoch; opening_ = changed_ = false;
        go(Step::sources, line);
    }
    static Reading reading(const std::string& said) {
        Reading r;
        std::istringstream(said) >> r.ticks >> r.wall >> r.cpu >> r.epoch;
        return r;
    }

    FuseKeeperSettings settings_;
    Step step_ = Step::rest;
    int32_t past_ = 0;                               // run settings passed over: nodus_headless_fuse_group's flags >> 8
    std::string now_ = "waits for the graph to be quiet", source_, what_, library_, had_;   // had_: the mode and clock of the table on trial off the tick
    std::vector<int32_t> table_;
    std::unique_ptr<Reading> first_;
    std::deque<Reading> stretch_;                    // the readings its average is over
    double balance_ = 0;                             // the average at rest since it finished, 0 until there is one
    static constexpr double kSettled = .03;
    std::shared_ptr<Side> side_;
    Clock::time_point since_ = Clock::now(), looked_{};
    double pace_ = 0, cost_ = 0;
    uint64_t held_ = 0, tag_ = 0, epoch_ = 0, finished_ = ~0ull;
    bool asked_ = false, changed_ = false;
    bool opening_ = false;                           // the first pass since the start
    bool holding_ = false, told_hold_ = false;       // the `hold` tables stand still; the question out is that one
    bool failed_ = false;                            // it rests because a group did not compile, and says so
    bool begun_ = false;                             // since the start: the first look waits for nobody
};

}  // namespace nodus::work

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new nodus::work::FuseKeeperTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
