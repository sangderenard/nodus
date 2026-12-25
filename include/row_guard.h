#pragma once
// An optional guard round a table's rows: a row that throws, or that touches memory it may not, stops its table and
// leaves the rest of the graph running. A table without one pays one null check a row.
//
// The table is paused at the next tick boundary, its inputs waiting; running it again clears the fault. What the failed
// row had half done stays as it was, so this keeps a graph up while a row is repaired and does not make the row right.
// It cannot stop a row that never returns, that spoils memory it can reach, or that fails on a thread of its own.
#include <atomic>
#include <cstdint>
#include <string>
#include <type_traits>

namespace nodus {

inline constexpr int32_t kGuardAll = 1, kGuardRow = 2;   // every row, or kGuardRow + a row's index; 0 none

struct RowGuard {
    explicit RowGuard(int32_t which) : which(which) {}
    int32_t which;                     // changed only while the canvas's workers are held
    std::atomic<int32_t> row{-1};      // the row that failed; the table does not run while there is one
    bool on(int32_t r) const { return which == kGuardAll || which == kGuardRow + r; }
};
extern std::atomic<uint32_t> row_guard_faults;   // failed tables not yet paused, in the whole process

// Runs `call`; false when it touched memory it may not or the like, with `why`. C++ exceptions pass through.
bool guarded_call(void (*call)(void*), void* self, std::string& why);
template <class F> bool guarded(F&& f, std::string& why) {
    using T = std::remove_reference_t<F>;
    return guarded_call([](void* p) { (*static_cast<T*>(p))(); }, const_cast<void*>(static_cast<const void*>(&f)), why);
}

}  // namespace nodus
