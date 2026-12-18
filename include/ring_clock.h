#pragma once
// The clock on the IBM ring (owner, 2026-12-18). Read docs/TIME_AND_DT.md first: the clock does not run the graph and
// does not touch the tick or its dt. Nodus ticks; the stack runs; the scheduler is never changed. The clock hands out
// timing contracts: the settings a machine's timing cards may apply to their own tables through Nodus's own operators.
//
//   ring_clock   the master clock's chip: what it dispenses goes down the ring addressed to a machine, only on change.
//   ring_timing  a machine's timing mezzanine, over its IBM card: hands a contract down its ribbon to the timing cards,
//                and a canvas hook request to the machine's own canvas.
//   timing_gate  a timing card: applies the contract to its own table as Nodus settings (skip count, paused), and gates
//                its table on its own system's clock when that system keeps one (its frequency gate).
// A machine the clock never reached keeps its tables' own settings: a quiet clock.
#include <cstdint>

namespace nodus::ring_clock {

inline constexpr uint32_t kContractMagic = 0x314B4354u;   // "TCK1"
inline constexpr uint32_t kVersion = 2;

// A timing contract: the timing card's settings. skip_count and paused become the table's own Nodus settings (the
// scheduler's skip count and the table's pause); frequency_hz is the card's frequency gate on its own system's clock
// (0 = no frequency gate); synchronize = 1 restarts that gate's phase from the system's clock now.
struct Contract {
    uint32_t magic = kContractMagic;
    uint32_t version = kVersion;
    int32_t skip_count = 0;
    int32_t paused = 0;
    double frequency_hz = 0.0;
    int32_t synchronize = 0;
    int32_t reserved = 0;
};
static_assert(sizeof(Contract) == 32, "TCK1 is 32 bytes");

}  // namespace nodus::ring_clock
