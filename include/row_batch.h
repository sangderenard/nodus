#pragma once
// How much of what waits a table may take in one run: 0 as its rows are built, else up to `most`.
//
// A row built for it asks for the limit (ToolRowPortAccess::batch, row_batch below) and does that many in its one run. A
// table with no such row is run again within its tick, while something still waits for it, its last run took something
// and its outputs have room; no time passes in those runs (dt 0). A Free table already runs again as long as it can, so
// there only the rows that ask are affected.
//
// It is a thing to try, not a rule: more in one run saves waiting for the next tick, and holds up the tables after it.
#include "tool_api.h"

#include <algorithm>
#include <atomic>
#include <cstdint>

namespace nodus {

inline constexpr int32_t kBatchAll = 1 << 20;

struct RowBatch {
    explicit RowBatch(int32_t most) : most(most) {}
    const int32_t most;
    mutable std::atomic<int32_t> held{0};      // what its rows said they still hold from outside, in the last run
    mutable std::atomic<bool> by_row{false};   // one of its rows asked in this tick's run, so the table is not run again
};

// What this run may take: the table's setting, or `usual` when it has none.
inline int32_t row_batch(const ToolRowPortAccess& ports, int32_t usual) {
    return ports.batch ? std::max(1, ports.batch(ports.host, usual)) : usual;
}

}  // namespace nodus
