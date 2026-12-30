#pragma once

#include "exec_pipe.h"

#include <chrono>
#include <future>
#include <memory>
#include <string>

namespace nodus::exec {

// A console table owns one fixed-size turn at a time. The graph keeps its
// boundary and accepts a reply on a later tick.
class Encapsidation {
public:
    enum class State { Dormant, Waking, Running, Draining, Failed };
    using Clock = std::chrono::steady_clock;

    struct Timing {
        uint32_t fast_ms, slow_ms, idle_ms;
        bool awake = false;     // started without waiting for input, and never put to sleep
    };

    State state() const { return state_; }
    const std::string& error() const { return error_; }
    bool wants_input() const { return state_ != State::Failed && request_.empty() && !inflight_ && result_.empty(); }

    void accept(std::string frame, Clock::time_point now, Timing timing) {
        if (!wants_input() || frame.empty()) return;
        if (arrived_ != Clock::time_point{}) {
            const auto gap = std::chrono::duration_cast<std::chrono::milliseconds>(now - arrived_).count();
            const auto measured = std::clamp<int64_t>(gap, timing.fast_ms, timing.slow_ms);
            period_ms_ = (period_ms_ * 3 + measured) / 4;
        } else {
            period_ms_ = timing.fast_ms;
        }
        arrived_ = now;
        request_ = std::move(frame);
    }

    // Poll a child and its pipe on this tick. Process creation runs away from
    // the tick. Only completed turns and an empty output boundary may sleep.
    void poll(const Program& program, size_t frame_bytes, Timing timing, Clock::time_point now) {
        if (state_ == State::Failed) return;
        if (starting_.valid()) {
            if (starting_.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) return;
            try {
                auto launch = starting_.get();
                child_ = std::move(launch.child);
                if (!child_) return fail(launch.error);
                state_ = State::Running;
            } catch (const std::exception& error) { return fail(error.what()); }
        }
        if (child_) {
            child_->take(result_, frame_bytes + 1 - result_.size());
            if (result_.size() > frame_bytes || (!result_.empty() && !inflight_))
                return fail("unexpected bytes from the console table");
            if (child_->finished()) {
                if (state_ != State::Draining || child_->exit_code() != 0 || inflight_)
                    return fail("the console table exited before its turn was delivered");
                child_.reset();
                state_ = State::Dormant;
            }
        }
        if (state_ == State::Draining) return;
        if ((!request_.empty() || timing.awake) && !child_) {
            state_ = State::Waking;
            try {
                starting_ = std::async(std::launch::async, [program, frame_bytes] {
                    Launch launch;
                    launch.child = std::make_unique<Child>();
                    if (!launch.child->start(program, launch.error, false, frame_bytes + 1))
                        launch.child.reset();
                    return launch;
                });
            } catch (const std::exception& error) { fail(error.what()); }
            return;
        }
        if (!child_) return;
        if (!request_.empty() && now >= next_) {
            std::vector<std::string> chunks;
            chunks.push_back(std::move(request_));
            if (!child_->try_send_many(chunks, frame_bytes)) {
                request_ = std::move(chunks.front());
                return;
            }
            request_.clear();
            inflight_ = true;
            next_ = now + std::chrono::milliseconds(period_ms_);
        } else if (!timing.awake && wants_input() && now - arrived_ >= std::chrono::milliseconds(timing.idle_ms)) {
            child_->finish_input();
            state_ = State::Draining;
        }
    }

    // As if nothing had come for long: it sleeps as soon as its turn is delivered, and wakes on the next input.
    void rest() { arrived_ = {}; }

    const std::string* reply(size_t frame_bytes) const {
        return state_ != State::Failed && inflight_ && result_.size() == frame_bytes ? &result_ : nullptr;
    }

    void delivered() {
        result_.clear();
        inflight_ = false;
    }

private:
    struct Launch {
        std::unique_ptr<Child> child;
        std::string error;
    };

    void fail(std::string error) {
        if (child_) child_->kill();
        error_ = std::move(error);
        state_ = State::Failed;
    }

    State state_ = State::Dormant;
    std::string error_, request_, result_;
    std::unique_ptr<Child> child_;
    std::future<Launch> starting_;
    Clock::time_point arrived_{}, next_{};
    int64_t period_ms_ = 0;
    bool inflight_ = false;
};

} // namespace nodus::exec
