// Threads that are kept when their work ends. A thread that ran a row may own what the row made on it (a window, a graphics
// context, a driver's helper thread), and ending it is where that goes wrong: on 2026-12-25 the NVIDIA OpenGL driver
// deadlocked inside a worker's exit, under the Windows loader lock, and the whole process stood still.
//
// KeptThread is used as std::thread is: made with work, joined once. join() returns when the work has ended and what it
// captured is gone; the system's thread then waits for more. An owner's work under a key gets the thread that ran it last,
// so what a table's rows left on their thread is there again. A waiting thread is held for its key until the owner says it
// has started all it has (settle); after that any other work may take it. Kept threads end with the process.
#pragma once
#include <condition_variable>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace nodus {

class KeptThread {
public:
    KeptThread() = default;
    KeptThread(const void* owner, const void* key, std::function<void()> work) : done_(std::make_shared<Done>()) {
        Lane* lane = nullptr;
        {
            auto& p = pool();
            std::lock_guard<std::mutex> lk(p.mu);
            auto at = p.idle.end();
            for (auto i = p.idle.begin(); i != p.idle.end(); ++i) {
                if ((*i)->owner == owner && (*i)->key == key) { at = i; break; }
                if ((*i)->spare && at == p.idle.end()) at = i;   // the spare one that has waited longest
            }
            if (at != p.idle.end()) { lane = *at; p.idle.erase(at); }
        }
        const bool fresh = !lane;
        if (fresh) lane = new Lane;   // owned by its thread, which ends with the process
        {
            std::lock_guard<std::mutex> lk(lane->mu);
            lane->owner = owner;
            lane->key = key;
            lane->spare = false;
            lane->work = std::move(work);
            lane->done = done_;
        }
        if (fresh) std::thread(run, lane).detach();
        else lane->cv.notify_one();
    }
    KeptThread(KeptThread&& other) noexcept : done_(std::move(other.done_)) {}
    KeptThread& operator=(KeptThread&& other) noexcept {
        if (joinable()) std::terminate();
        done_ = std::move(other.done_);
        return *this;
    }
    ~KeptThread() { if (joinable()) std::terminate(); }

    // The owner has started all it has: its threads that still wait are free for any work.
    static void settle(const void* owner) {
        std::lock_guard<std::mutex> lk(pool().mu);
        for (Lane* lane : pool().idle) if (lane->owner == owner) lane->spare = true;
    }

    bool joinable() const noexcept { return done_ != nullptr; }
    void join() {
        std::unique_lock<std::mutex> lk(done_->mu);
        done_->cv.wait(lk, [this] { return done_->ended; });
        lk.unlock();
        done_.reset();
    }

private:
    struct Done { std::mutex mu; std::condition_variable cv; bool ended = false; };
    struct Lane {
        std::mutex mu;
        std::condition_variable cv;
        const void* owner = nullptr;   // these three: written by the starter while the lane is not idle, or under the pool's mutex
        const void* key = nullptr;
        bool spare = false;
        std::function<void()> work;
        std::shared_ptr<Done> done;
    };
    struct Pool { std::mutex mu; std::vector<Lane*> idle; };
    static Pool& pool() { static Pool* p = new Pool; return *p; }   // outlives static destruction: its threads still wait on it

    static void run(Lane* lane) noexcept {
        for (;;) {
            std::function<void()> work;
            std::shared_ptr<Done> done;
            {
                std::unique_lock<std::mutex> lk(lane->mu);
                lane->cv.wait(lk, [lane] { return lane->done != nullptr; });
                work = std::move(lane->work);
                lane->work = nullptr;
                done = std::move(lane->done);
            }
            work();
            work = nullptr;
            {   // Free before it is told, so whoever joined finds this thread again.
                std::lock_guard<std::mutex> lk(pool().mu);
                pool().idle.push_back(lane);
            }
            {
                std::lock_guard<std::mutex> lk(done->mu);
                done->ended = true;
            }
            done->cv.notify_all();
        }
    }

    std::shared_ptr<Done> done_;
};

}  // namespace nodus
