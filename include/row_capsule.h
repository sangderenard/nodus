#pragma once
// An encapsidated table: its one row runs as a console program of its own (row_process.h, nodus_row_host), and only while
// there is something for it to do. The table keeps its place, its cables and the row's saved state; the program slows
// down as traffic drops, ends when nothing has come or gone for long, and is started again by the first packet at its
// boundary. (Owner, 2026-12-29: "merge a real network into one console program, slow its ticks as traffic drops, stop it
// when idle, wake it on input". A network is merged by fusing: nodus_headless_fuse.inl.)
//
// Asleep there is no program at all. Packets wait on their cables until it is up again, and nothing here waits for it: it
// is started and ended on another thread. The time that passed while it slept is not made up, beyond one slow period.
// It does not sleep while its row holds something its state cannot carry (fused_rows.h kUnsavedMagic).
#include "instance_policy.h"
#include "row_process.h"

#include <cstdint>
#include <string>
#include <vector>

namespace nodus {

inline constexpr instance_policy::CapsulePolicy kCapsuleAsMade{instance_policy::CapsulePolicy::kMagic, 1, 0, 1, 200, 5000};

// A row's state, whole: a merged row's with the tensors that wait inside it (fused_state.h). False when it saves none.
bool whole_row_state(ITool& row, std::vector<uint8_t>& state);
// Why a row's saved state is not all of it, so that it cannot change hands or sleep with it now; empty when it is.
std::string row_state_unsaved(const std::vector<uint8_t>& state);
// The stand-in for `row`, asleep, with the state the row has now (`saved` false: it saves none and starts afresh). With
// policy.now == again its program starts at once, and it sleeps when it is found idle: a row that makes something by
// itself would else never be asked.
RowInstance row_capsule(ITool& row, std::string library, std::vector<uint8_t> state, bool saved, uint64_t user, const instance_policy::CapsulePolicy& policy);
bool is_row_capsule(const ITool* row);
// How it is set and how it stands; false when the row is no such stand-in. Set only while its canvas's workers are held.
bool row_capsule_policy(const ITool* row, instance_policy::CapsulePolicy& out);
bool set_row_capsule_policy(ITool* row, const instance_policy::CapsulePolicy& policy);
// Why it failed, why it stays awake though nothing comes, or that it starts afresh each time; empty when none of these.
std::string row_capsule_says(const ITool* row);

// For a Free table with no clock, which otherwise looks only when a packet comes: in how many ms it has to be looked at
// again though none does, or -1 when only a packet can change anything. `ran` false: this look found it nothing to run on.
int32_t row_capsule_look(ITool* row, bool ran);

// How its table ran before it was encapsidated (exec mode, Free clock), for whoever undoes it: a program of its own is not
// waited for by the graph's ticks, so its table is a Free one with no clock meanwhile.
struct CapsuleBefore { int32_t mode = 0, clock = 0; };
CapsuleBefore* row_capsule_before(ITool* row);

// What waits at a row's ports for it, and all it ever wrote there, summed; `host` is the scheduler's own port access
// (thread_manager.cpp).
struct RowPortTraffic { int64_t waiting = 0; uint64_t written = 0; };
RowPortTraffic row_port_traffic(const ToolRowPortAccess& ports, int32_t count);

}  // namespace nodus
