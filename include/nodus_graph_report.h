#pragma once
// Interactive graph reporting. The graph's own clock offers copied snapshots at its boundaries.
// A diagnostic-only thread formats and writes those bytes. It never sees or advances a graph.
#include "nodus_graph_dump.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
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
        next_ = now + std::chrono::seconds(2);
        return true;
    }
    void offer(Snapshot snapshot, Clock::time_point now, uint64_t ticks) {
        auto sample = std::make_shared<const Sample>(Sample{std::move(snapshot),
            std::chrono::duration<double>(now - start_).count(), ticks - start_ticks_});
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
    struct Sample { Snapshot snapshot; double seconds{}; uint64_t ticks{}; };
    const std::string path_, id_, label_;
    Clock::time_point start_{}, next_{}, boundary_{};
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
                    written = house_load::GraphDump::write_snapshot(path_.c_str(), id_, label_, finished == 2,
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
