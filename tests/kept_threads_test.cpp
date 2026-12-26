// Kept threads (kept_threads.h): a thread's system thread stays when its work ends, and the same key gets it back.
#include "kept_threads.h"
#include <atomic>
#include <cstdio>
#include <set>

namespace {
int failures = 0;
void check(bool ok, const char* what) { if (!ok) { std::printf("FAIL %s\n", what); ++failures; } }
std::atomic<int> ended{0};
struct Counted { ~Counted() { ++ended; } };
}  // namespace

int main() {
    thread_local static Counted never;   // one of these for a thread that ends
    int keys[64]{};
    std::thread::id first[64], second[64];
    const auto round = [&](std::thread::id* ids) {
        std::vector<nodus::KeptThread> threads;
        for (int k = 0; k < 64; ++k)
            threads.emplace_back(keys, &keys[k], [&ended = never, ids, k] { (void)&ended; ids[k] = std::this_thread::get_id(); });
        for (auto& t : threads) t.join();
    };
    round(first);
    round(second);
    bool same = true;
    for (int k = 0; k < 64; ++k) same &= first[k] == second[k];
    check(same, "a key has the thread it had before");
    std::set<std::thread::id> all(std::begin(first), std::end(first));
    for (int turn = 0; turn < 2000; ++turn) {   // starts and stops as fast as they go
        int seen = 0;
        std::vector<nodus::KeptThread> threads;
        std::atomic<int> ran{0};
        for (int k = 0; k < 8; ++k) threads.emplace_back(keys, &keys[(turn + k) % 64], [&] { ++ran; });
        for (auto& t : threads) t.join();
        seen = ran;
        if (seen != 8) { check(false, "all work ran before join returned"); break; }
    }
    auto held = std::make_shared<int>(1);
    nodus::KeptThread one(keys, &keys[0], [held] { (void)*held; });
    check(one.joinable(), "joinable while not joined");
    one.join();
    check(!one.joinable(), "joined once");
    check(held.use_count() == 1, "what the work captured is gone when join returns");
    std::thread::id other;
    int stranger = 0;
    const auto visit = [&] { nodus::KeptThread(&stranger, &stranger, [&] { other = std::this_thread::get_id(); }).join(); };
    visit();
    check(all.count(other) == 0, "a thread held for its key is not taken");
    nodus::KeptThread::settle(&stranger);
    nodus::KeptThread::settle(keys);
    int another = 0;
    nodus::KeptThread(&another, &another, [&] { other = std::this_thread::get_id(); }).join();
    check(all.count(other) == 1, "a settled owner's thread is taken by new work");
    check(ended == 0, "no thread ended");
    std::printf("kept_threads_test: %d failures\n", failures);
    return failures ? 1 : 0;
}
