// fuse_keeper: the canvas compiles itself. This row asks its canvas (canvas_hook.h FuseGroup) which tables can be one row,
// builds that row, has it laid while the graph runs, and times the graph before and after. It stays if the graph is the
// cheaper for it and no slower; else the tables go back as they were, and that group is not tried again. Then the next
// group, until none is left. (Owner, 2026-12-24: "make the system auto fuse everything it can when it runs or use a fused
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
#include <cstring>
#include <filesystem>
#include <memory>
#include <set>
#include <sstream>
#include <thread>

namespace nodus::work {

// Saved as text, a line each: "nodus fuse keeper 1", then "<name> <value>".
struct FuseKeeperSettings {
    std::string repo, builder;                       // the checkout, and nodus_row_build
    int32_t quiet = 60, look = 15;                   // seconds unchanged before it plans; seconds each timing takes
    int32_t gain = 2, slack = 2;                     // percent of processor time a tick it must save; of pace it may lose
    int32_t least = 3;                               // the fewest tables worth one row
    std::set<std::string> tried;                     // groups that were no gain, or that do not build, by their source's name

    std::string text() const {
        std::ostringstream o;
        o << "nodus fuse keeper 1\nrepo " << repo << "\nbuilder " << builder << "\nquiet " << quiet << "\nlook " << look << "\ngain " << gain
          << "\nslack " << slack << "\nleast " << least << "\n";
        for (const auto& t : tried) o << "tried " << t << "\n";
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
            else if (name == "gain") n.gain = number(0, 100);
            else if (name == "slack") n.slack = number(0, 100);
            else if (name == "least") n.least = number(2, 4096);
            else if (name == "tried") n.tried.insert(value);
        }
        *this = std::move(n);
        return true;
    }
};

class FuseKeeperTool final : public ITool {
    using Clock = std::chrono::steady_clock;
    enum class Step { rest, sources, checking, plan, building, before, lay, after, undo };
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
        if (now != now_ && s != Step::rest) std::fprintf(stderr, "[fuses itself] %s\n", now.c_str());
        step_ = s; now_ = now.substr(0, now.find('\n')); since_ = Clock::now(); first_.reset();
    }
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
        switch (step_) {
        case Step::rest: case Step::before: case Step::after:
            if (step_ == Step::rest && first_ && Clock::now() - looked_ < std::chrono::seconds(10)) return;
            looked_ = Clock::now();
            ask(4); return;
        case Step::sources: ask(6, settings_.repo); return;
        case Step::plan: ask(0, settings_.repo, kFit); return;
        case Step::lay: ask(1, settings_.repo + "\n" + library_, kFit); return;
        case Step::undo: ask(2, {}, 0, table_); return;
        case Step::checking:
            if (side_ && side_->done) go(Step::sources, "looks which tables can be one row");
            return;
        case Step::building:
            if (!side_ || !side_->done) return;
            if (side_->again) go(Step::plan, "plans again: " + side_->said);
            else if (side_->good) { library_ = side_->said; go(Step::before, "times the graph before " + what_); }
            else { finished_ = epoch_; go(Step::rest, what_ + " do not compile: " + side_->said); }      // a change to the graph, or a start, tries again
            return;
        }
    }
    std::string source_name() const { return std::filesystem::path(source_).stem().string(); }

    void heard(int32_t value, const std::string& said) {
        switch (step_) {
        case Step::rest: {
            // Quiet: the same graph for a while, and not the one that was found finished.
            const auto r = reading(said);
            if (!first_ || first_->epoch != r.epoch) { const auto was = now_; go(Step::rest, first_ ? "waits for the graph to be quiet" : was); first_ = std::make_unique<Reading>(r); return; }
            if (r.epoch != finished_ && seconds() >= settings_.quiet) { epoch_ = r.epoch; changed_ = false; go(Step::sources, "looks which tables can be one row"); }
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
            if (value < settings_.least || settings_.tried.count(source_name())) {
                finished_ = epoch_;
                return go(Step::rest, value < 0 ? "is done: " + said.substr(0, said.find('\n')) : "is done: " + std::to_string(value) + " tables more could be one row, " + (value < settings_.least ? "too few" : "and it was no gain"));
            }
            what_ = std::to_string(value) + " tables";
            go(Step::building, "compiles " + what_);
            aside([source = source_, command = quoted(settings_.builder) + " " + quoted(source_) + " " + quoted("--repo=" + settings_.repo) + " --fits --quiet \"--note=" + what_ + " as one row, by the canvas itself\""](Side& s) {
                std::string out;
                const bool ok = plugin_versions::run(command, &out);
                std::istringstream in(out);
                std::string last, error;
                for (std::string l; std::getline(in, l);) {
                    while (!l.empty() && l.back() == '\r') l.pop_back();
                    if (l.rfind("library ", 0) == 0) { s.said = l.substr(8); s.good = ok; }
                    else if (l.rfind("as built ", 0) == 0) { s.again = true; s.said = l; }
                    if (error.empty() && l.find("error") != std::string::npos) error = l;
                    if (l.find_first_not_of(" \t") != std::string::npos) last = l;
                }
                if (s.good || s.again) return;
                s.said = (error.empty() ? last : error).substr(0, 300);
                std::ofstream(source + ".txt", std::ios::binary) << out;                // all the compiler said
            });
            return;
        }
        case Step::before: case Step::after: {
            const auto r = reading(said);
            if (r.epoch != epoch_) {                                         // what it was timed against is gone
                changed_ = true;
                return go(step_ == Step::after ? Step::undo : Step::rest, "the graph was changed; waits for it to be quiet");
            }
            if (step_ == Step::after && seconds() < 3) return;                // the first moments are the change's own
            if (!first_) { first_ = std::make_unique<Reading>(r); return; }
            const double wall = double(r.wall - first_->wall) / 1e9, ticks = double(r.ticks - first_->ticks);
            if (wall < settings_.look || ticks < 1) return;
            const double pace = ticks / wall, cost = double(r.cpu - first_->cpu) / 1e6 / ticks;
            char line[256];
            if (step_ == Step::before) { pace_ = pace; cost_ = cost; return go(Step::lay, "lays " + what_); }
            const bool keep = cost <= cost_ * (100 - settings_.gain) / 100 && pace >= pace_ * (100 - settings_.slack) / 100;
            std::snprintf(line, sizeof(line), "%s as one row: %.2f ms of processor a tick, was %.2f; %.1f ticks a second, was %.1f: %s", what_.c_str(), cost, cost_, pace, pace_, keep ? "kept" : "taken apart again");
            if (keep) return go(Step::sources, line);
            settings_.tried.insert(source_name());
            return go(Step::undo, line);
        }
        case Step::lay:
            if (value < 0) { settings_.tried.insert(source_name()); return go(Step::plan, what_ + " could not be laid: " + said); }
            table_ = {int32_t(std::strtol(said.c_str(), nullptr, 10)), value};
            return go(Step::after, "times the graph with " + what_ + " as one row");
        case Step::undo:
            if (value < 0 || changed_) return go(Step::rest, changed_ ? "the graph was changed; waits for it to be quiet" : "could not take " + what_ + " apart: " + said);
            return go(Step::plan, "took " + what_ + " apart");
        default: return;
        }
    }
    static Reading reading(const std::string& said) {
        Reading r;
        std::istringstream(said) >> r.ticks >> r.wall >> r.cpu >> r.epoch;
        return r;
    }
    static std::string quoted(const std::string& s) { return "\"" + s + "\""; }

    FuseKeeperSettings settings_;
    Step step_ = Step::rest;
    std::string now_ = "waits for the graph to be quiet", source_, what_, library_;
    std::vector<int32_t> table_;
    std::unique_ptr<Reading> first_;
    std::shared_ptr<Side> side_;
    Clock::time_point since_ = Clock::now(), looked_{};
    double pace_ = 0, cost_ = 0;
    uint64_t held_ = 0, tag_ = 0, epoch_ = 0, finished_ = ~0ull;
    bool asked_ = false, changed_ = false;
};

}  // namespace nodus::work

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new nodus::work::FuseKeeperTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
