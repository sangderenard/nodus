#pragma once
// A graph's run modes and its edge and port contracts as numbers, applied to the running graph as one change.
//
// The root canvas's hook port takes a SetGraphPolicy request (canvas_hook.h) whose data is this record, at the quiescent
// boundary after a tick. Tables and paths carry the indices a TimingSnapshot reports, so a consumer that reads timings
// and settings and writes settings uses one numbering for both. Every field is a fixed-width integer in a declared
// range, and `current` answers with the whole graph in one canonical order: the observation and the action have the same
// shape.
//
//   current   answer every table's and path's settings; nothing changes
//   apply     check every record, then change what differs. A record that cannot be applied leaves the graph as it was.
//             trial_ticks > 0 puts the change on trial: without a `confirm` within that many ticks of the graph, or the
//             time they take at 60 a second (at least 1 s) if that is sooner, it is undone, so a
//             change that cuts off or starves its own author does not last
//   confirm   keep the change on trial
//   revert    undo the change on trial now
//   built     answer as `current` does, with every setting as the graph was built: a changed one is remembered with the
//             graph, in its file too, until it is back. Loading defaults is applying what differs between the two
//
// `topology` is the fingerprint of the numbering. A request made against another graph, or against this one before a
// table or edge was added, is refused as stale and the answer carries the present fingerprint. 0 skips that check only
// for `current` and `built`.
#include "canvas_hook.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace nodus::graph_policy {

inline constexpr uint32_t kMagic = 0x3150474Eu;          // "NGP1"
inline constexpr uint32_t kReceiptMagic = 0x3152474Eu;   // "NGR1"
inline constexpr uint32_t kVersion = 6;
inline constexpr int32_t kLeave = -2;                    // this setting stays as it is

enum class Command : uint32_t { current = 0, apply = 1, confirm = 2, revert = 3, built = 4 };

// RunProfile: list returns quoted names and topologies; capture stores the current policy under text;
// read returns its encoded policy; activate tries the named profile on the matching topology (b = trial
// ticks); discriminate returns compatible names for the current topology without selecting one;
// store retains an existing encoded policy without applying it.
enum class ProfileAction : int32_t { list, capture, read, activate, discriminate, store };
inline constexpr int32_t kProfileAutomatic = 0;

inline bool valid_profile_name(std::string_view name) {
    if (name.empty()) return false;
    for (const unsigned char c : name)
        if (c < 32 || c == 127) return false;
    return true;
}

struct Head {
    uint32_t magic = kMagic, version = kVersion, command = 0, trial_ticks = 0;
    uint64_t topology = 0;
    uint32_t tables = 0, paths = 0;
};
static_assert(sizeof(Head) == 32);

struct Table {
    int32_t canvas = -1, module = -1;
    int32_t mode = kLeave;        // -1 inherited, 0 sequential, 1 pooled, 2 slip, 3 free
    int32_t skip = kLeave;        // ticks skipped between runs, 0 every tick
    int32_t paused = kLeave;      // 0 or 1
    int32_t clock = kLeave;       // when a Free table runs: 0 as its ports allow, 1 each frame, its period in us, or what it follows (below)
    int32_t guard = kLeave;       // a failing row pauses the table: 0 none, 1 every row, 2 + r row r alone (row_guard.h)
    int32_t batch = kLeave;       // the most of what waits it takes in one run, 0 as its rows are built (row_batch.h)
    int32_t level = kLeave;       // how far the jobs it hands out are stripped for speed, 0 whole (ToolRowPortAccess::stress)
    int32_t budget = kLeave;      // the time one should be back in, in us, 0 none: one that takes longer is stripped further
    int32_t workers = kLeave;     // of a table that holds a canvas: how many threads share a tick of that canvas, 0 as many as there are processors
};
static_assert(sizeof(Table) == 44);

struct Path {
    int32_t canvas = -1;          // the canvas an edge is on; -1 a tree wire
    int32_t index = -1;           // the edge's index on its canvas, or the wire's
    int32_t keep = kLeave;        // 0 lossless with backpressure, k > 0 the newest k
    int32_t on_change = kLeave;   // 1: the path advances only on a packet that differs from the last
    int32_t empty = kLeave;       // its reading port when it holds nothing (port_empty.h, 0..5)
    int32_t plugged = kLeave;     // a direct wire: 1 seated, 0 pulled
    int32_t length = kLeave;      // the packets its queue holds before a write is refused; at least `keep`
};
static_assert(sizeof(Path) == 28);
inline constexpr int32_t kLongest = 65536;               // the most a queue is lengthened to, and the bytes its ring may take
inline constexpr int64_t kLargestRing = int64_t(256) << 20;
inline constexpr int32_t kDeepest = 64, kLongestBudget = 2000000000, kMostWorkers = 1024;

struct Policy {
    Head head;
    std::vector<Table> tables;
    std::vector<Path> paths;
};

enum class Status : int32_t {
    done = 1, malformed = 0, stale = -1, out_of_range = -2, conflict = -3, trial_open = -4, no_trial = -5, failed = -6
};

struct Receipt {
    uint32_t magic = kReceiptMagic, version = kVersion;
    int32_t status = 0;
    int32_t record = -1;          // the refused record: a table, or tables + a path
    uint64_t topology = 0;
    uint64_t generation = 0;      // changes made to this graph since it was loaded, undone ones included
    uint32_t tables_changed = 0, paths_changed = 0;
    uint32_t canvases_suspended = 0, trial_ticks_left = 0;
    uint64_t apply_ns = 0;        // time held at the boundary
    uint64_t trials_expired = 0;
};
static_assert(sizeof(Receipt) == 64);

// A clock can follow the ticks of any canvas, or the packets of any path: a negative number, over the canvases and paths as
// this policy's topology numbers them. Its `skip` makes it every few of them. Path canvas -1: a wire between canvases.
inline constexpr int32_t kFollowTick = -16, kFollowPath = -(1 << 24);
inline constexpr int32_t follow_tick(int32_t canvas) { return kFollowTick - canvas; }
inline constexpr int32_t follow_path(int32_t canvas, int32_t index) { return kFollowPath - (canvas + 1) * (1 << 15) - index; }
inline constexpr bool follows_tick(int32_t clock) { return clock <= kFollowTick && clock > kFollowPath; }
inline constexpr bool follows_path(int32_t clock) { return clock <= kFollowPath; }
inline constexpr int32_t followed_canvas(int32_t clock) { return follows_path(clock) ? ((kFollowPath - clock) >> 15) - 1 : kFollowTick - clock; }
inline constexpr int32_t followed_index(int32_t clock) { return (kFollowPath - clock) & ((1 << 15) - 1); }

inline constexpr bool in(int32_t v, int32_t lo, int32_t hi) { return v == kLeave || (v >= lo && v <= hi); }
inline bool valid(const Table& t) {
    return in(t.mode, -1, 3) && in(t.skip, 0, 1000000) && in(t.paused, 0, 1) &&
           in(t.guard, 0, 1 << 20) && in(t.batch, 0, 1 << 20) && in(t.level, 0, kDeepest) && in(t.budget, 0, kLongestBudget) && in(t.workers, 0, kMostWorkers) && (in(t.clock, 0, 1) || (t.clock >= 100 && t.clock <= 10000000) || t.clock <= kFollowTick);
}
inline bool valid(const Path& p) {
    return in(p.keep, 0, INT32_MAX) && in(p.on_change, 0, 1) && in(p.empty, 0, 5) && in(p.plugged, 0, 1) &&
           in(p.length, 1, INT32_MAX);
}

// Each record of `to` whose settings differ from the same record of `from`, with only those settings: applying it takes
// a graph from the one to the other. Both are answers of one graph, so their records are in one order.
inline Policy differing(const Policy& from, const Policy& to) {
    Policy out;
    const auto pick = [](const auto& a, const auto& b, auto& records, auto at, auto... fields) {
        for (size_t i = 0; i < a.size() && i < b.size(); ++i) {
            auto r = b[i];
            bool any = false;
            ((r.*fields = a[i].*fields == b[i].*fields ? kLeave : (any = true, b[i].*fields)), ...);
            if (any && a[i].canvas == b[i].canvas && a[i].*at == b[i].*at) records.push_back(r);
        }
    };
    pick(from.tables, to.tables, out.tables, &Table::module, &Table::mode, &Table::skip, &Table::paused, &Table::clock, &Table::guard, &Table::batch, &Table::level, &Table::budget, &Table::workers);
    pick(from.paths, to.paths, out.paths, &Path::index, &Path::keep, &Path::on_change, &Path::empty, &Path::plugged, &Path::length);
    return out;
}

inline std::vector<uint8_t> encode(Policy p) {
    p.head.tables = uint32_t(p.tables.size());
    p.head.paths = uint32_t(p.paths.size());
    const size_t t = p.tables.size() * sizeof(Table), e = p.paths.size() * sizeof(Path);
    std::vector<uint8_t> out(sizeof(Head) + t + e);
    std::memcpy(out.data(), &p.head, sizeof(Head));
    if (t) std::memcpy(out.data() + sizeof(Head), p.tables.data(), t);
    if (e) std::memcpy(out.data() + sizeof(Head) + t, p.paths.data(), e);
    return out;
}
inline bool decode(const uint8_t* bytes, size_t length, Policy& out) {
    Policy p;
    if (!bytes || length < sizeof(Head)) return false;
    std::memcpy(&p.head, bytes, sizeof(Head));
    const uint64_t t = uint64_t(p.head.tables) * sizeof(Table), e = uint64_t(p.head.paths) * sizeof(Path);
    if (p.head.magic != kMagic || p.head.version != kVersion || p.head.command > uint32_t(Command::built) ||
        length != sizeof(Head) + t + e) return false;
    p.tables.resize(p.head.tables);
    p.paths.resize(p.head.paths);
    if (t) std::memcpy(p.tables.data(), bytes + sizeof(Head), size_t(t));
    if (e) std::memcpy(p.paths.data(), bytes + sizeof(Head) + t, size_t(e));
    out = std::move(p);
    return true;
}
inline std::vector<uint8_t> request(uint64_t tag, const Policy& policy) {
    const auto data = encode(policy);
    return canvas_hook::request(canvas_hook::Op::SetGraphPolicy, tag, -1, -1, -1, -1, "", data.data(), data.size());
}
// An answer: the hook's Result, the Receipt, and for `current` and `built` the policy record after it.
inline bool decode_answer(const uint8_t* bytes, size_t length, canvas_hook::Result& result, Receipt& receipt, Policy* policy) {
    constexpr size_t head = sizeof(canvas_hook::Result) + sizeof(Receipt);
    if (!bytes || length < head) return false;
    std::memcpy(&result, bytes, sizeof(result));
    std::memcpy(&receipt, bytes + sizeof(result), sizeof(receipt));
    if (result.magic != canvas_hook::kResultMagic || result.op != uint32_t(canvas_hook::Op::SetGraphPolicy) ||
        receipt.magic != kReceiptMagic || receipt.version != kVersion) return false;
    return length == head || (policy && decode(bytes + head, length - head, *policy));
}

} // namespace nodus::graph_policy
