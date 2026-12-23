#pragma once
// Interactive graph reporting. The graph's own clock offers copied snapshots at its boundaries.
// A diagnostic-only thread formats and writes those bytes. It never sees or advances a graph.
#include "nodus_graph_dump.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

namespace nodus::diagnostics {

class GraphRunReport {
public:
    using Clock = std::chrono::steady_clock;
    using Snapshot = canvas_hook::TimingSnapshot;

    GraphRunReport(std::string path, std::string id, std::string label)
        : path_(std::move(path)), id_(std::move(id)), label_(std::move(label)) {
        // Record an unfinished session even if loading the graph later fails or is interrupted.
        latest_.store(std::make_shared<const Sample>(), std::memory_order_release);
        writer_ = std::thread([this] { write_loop(); });
    }
    ~GraphRunReport() { finish(false); }
    GraphRunReport(const GraphRunReport&) = delete;
    GraphRunReport& operator=(const GraphRunReport&) = delete;

    // Called by the graph scheduler before its first observed tick, for
    // either native stepped execution or its autonomous clock.
    bool start_clock(Clock::time_point now, uint64_t ticks = 0) {
        if (started_) return false;
        started_ = true;
        start_ = now;
        next_ = now;
        boundary_ = now;
        start_ticks_ = ticks;
        return true;
    }
    bool started() const { return started_; }
    Clock::time_point boundary() const { return boundary_; }
    bool due(Clock::time_point now, bool force = false) {
        boundary_ = now;
        if (!force && now < next_) return false;
        next_ = now + every_;
        return true;
    }
    // A named window over part of the run (the edge meter's): its own entry on the page, its table times and ticks
    // counted from its first sample. The same name in one run replaces its entry. While one is open the run's own
    // entry waits, so there is still one page write per sample.
    void begin_window(std::string name) { window_ = std::make_shared<Window>(); window_->name = std::move(name); }
    void end_window() { window_.reset(); every_ = usual; }
    // How often a sample is taken while the window is open; a shorter wait begins at once.
    void window_every(Clock::duration every) {
        if (window_ && every < every_) next_ = std::min(next_, boundary_ + every);
        if (window_) every_ = every;
    }
    void offer(Snapshot snapshot, Clock::time_point now, uint64_t ticks) {
        const double seconds = std::chrono::duration<double>(now - start_).count();
        const uint64_t run_ticks = ticks - start_ticks_;
        if (window_ && !window_->opened) {
            window_->opened = true;
            window_->seconds = seconds; window_->ticks = run_ticks;
            for (const auto& t : snapshot.tables)
                window_->tables.emplace(std::make_pair(t.head.canvas, t.head.module), std::make_pair(t.head.runs, t.head.wall_seconds));
            return;
        }
        if (window_) {
            for (auto& t : snapshot.tables)
                if (const auto was = window_->tables.find({t.head.canvas, t.head.module}); was != window_->tables.end()) {
                    t.head.runs -= std::min(t.head.runs, was->second.first);
                    t.head.wall_seconds = std::max(0., t.head.wall_seconds - was->second.second);
                }
        }
        auto sample = std::make_shared<const Sample>(Sample{std::move(snapshot),
            seconds - (window_ ? window_->seconds : 0.), run_ticks - (window_ ? window_->ticks : 0), window_ ? window_->name : ""});
        // There is at most one waiting sample. A slow disk never queues up work on the clock
        // or causes it to wait. The writer retains the frame it has taken until its write completes.
        latest_.store(std::move(sample), std::memory_order_release);
        wake_.notify_one();
    }

    // Only after the normal clock stop. This joins a diagnostic writer, never a graph scheduler.
    // If the process dies before finish, the last successfully replaced page says partial.
    void finish(bool complete) {
        if (!writer_.joinable()) return;
        finished_.store(complete ? 2 : 1, std::memory_order_release);
        wake_.notify_one();
        writer_.join();
    }

private:
    struct Sample { Snapshot snapshot; double seconds{}; uint64_t ticks{}; std::string window; };
    struct Window {
        std::string name;
        bool opened = false;
        double seconds{};
        uint64_t ticks{};
        std::map<std::pair<int32_t, int32_t>, std::pair<uint64_t, double>> tables;   // runs and seconds at its start
    };
    std::shared_ptr<Window> window_;
    const std::string path_, id_, label_;
    Clock::time_point start_{}, next_{}, boundary_{};
    static constexpr Clock::duration usual = std::chrono::seconds(2);
    Clock::duration every_ = usual;
    uint64_t start_ticks_{};
    bool started_{};
    std::atomic<std::shared_ptr<const Sample>> latest_{};
    std::atomic<int> finished_{0};
    std::mutex wait_;
    std::condition_variable wake_;
    std::thread writer_;

    void write_loop() noexcept {
        std::shared_ptr<const Sample> last;
        bool warned = false, retry = false;
        for (;;) {
            const int finished = finished_.load(std::memory_order_acquire);
            auto next = latest_.exchange({}, std::memory_order_acq_rel);
            const bool changed = bool(next);
            if (changed) last = std::move(next);
            if ((changed || finished || retry) && last) {
                bool written = false;
                try {
                    written = house_load::GraphDump::write_snapshot(path_.c_str(),
                        last->window.empty() ? id_ : id_ + "/" + last->window,
                        last->window.empty() ? label_ : last->window, finished == 2 || !last->window.empty(),
                                                                     last->seconds, last->ticks, last->snapshot);
                } catch (...) { /* Reporting cannot bring the graph down. */ }
                if (!written && !warned) {
                    std::fprintf(stderr, "Nodus graph report: cannot update %s; preserving previous checkpoint\n", path_.c_str());
                    warned = true;
                }
                if (written) warned = false;
                retry = !written;
            }
            if (finished) return;
            std::unique_lock<std::mutex> lock(wait_);
            // The notification does not take the clock's lock. A bounded polling wait also
            // covers a wakeup arriving between exchange and wait.
            wake_.wait_for(lock, retry ? std::chrono::milliseconds(250) : std::chrono::milliseconds(50), [this] {
                return latest_.load(std::memory_order_acquire) || finished_.load(std::memory_order_acquire);
            });
        }
    }
};

} // namespace nodus::diagnostics
