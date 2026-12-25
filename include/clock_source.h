#pragma once
// What the clock of a Free table can follow: the ticks of any canvas, or the packets arriving in any FIFO.
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

typedef struct GP_TableContext GP_TableContext;

namespace nodus {

// A scheduler's ticks as others see them: how many, and the sum of their dt. A follower sleeps on its own wake counter.
class TickPulse {
public:
    using Wake = std::shared_ptr<std::atomic<uint64_t>>;
    std::atomic<uint64_t> count{0};
    std::atomic<double> time{0.0};
    void add(double dt) {                                                // the scheduler's thread only
        time.store(time.load(std::memory_order_relaxed) + dt, std::memory_order_release);
        count.fetch_add(1, std::memory_order_release);
        if (!followed_.load(std::memory_order_acquire)) return;
        std::lock_guard lock(mutex_);
        std::erase_if(wakes_, [](const auto& w) {
            const auto wake = w.lock();
            if (wake) { wake->fetch_add(1, std::memory_order_release); wake->notify_one(); }
            return !wake;
        });
        followed_.store(!wakes_.empty(), std::memory_order_release);
    }
    void follow(const Wake& wake) {
        std::lock_guard lock(mutex_);
        wakes_.push_back(wake);
        followed_.store(true, std::memory_order_release);
    }

private:
    std::mutex mutex_;
    std::vector<std::weak_ptr<std::atomic<uint64_t>>> wakes_;
    std::atomic<bool> followed_{false};
};

// One of the two: a canvas's ticks, or a FIFO's packets.
struct ClockSource {
    std::shared_ptr<TickPulse> ticks;
    GP_TableContext* table = nullptr;
    int32_t edge = -1;
    bool operator==(const ClockSource&) const = default;
};

}  // namespace nodus
