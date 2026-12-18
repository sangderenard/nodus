#pragma once
// The clock on the IBM ring (owner, 2026-12-18). The master clock is a machine on the ring; its ring_clock chip puts
// what it dispenses on the ring, addressed to a machine, only when it changed: a tick contract (below), or a canvas
// hook request (canvas_hook.h) for a setting deep inside that machine. The machine's timing mezzanine (ring_timing),
// the first chip of its ring board, takes it. The tick is the one the machine was granted: the mezzanine keeps the
// machine's clock from the ticks it is given, at the contract's rate, and sends it down its ribbon to the machine's
// timing cards every tick. A machine the clock never reached (no mezzanine, or no contract yet) has a quiet clock.
#include <cstdint>

namespace nodus::ring_clock {

inline constexpr uint32_t kContractMagic = 0x314B4354u;   // "TCK1"
inline constexpr uint32_t kVersion = 1;

// A tick contract: what a machine's timing cards may be given. rate = clock seconds per second of granted tick;
// frequency_hz, gate_divisor, enabled are the timing card's own settings; synchronize = 1 sets the clock to `seconds`.
struct Contract {
    uint32_t magic = kContractMagic;
    uint32_t version = kVersion;
    double rate = 1.0;
    double frequency_hz = 60.0;
    double gate_divisor = 1.0;
    double enabled = 1.0;
    double synchronize = 0.0;
    double seconds = 0.0;
};
static_assert(sizeof(Contract) == 56, "TCK1 is 56 bytes");

// What the ribbon carries to the timing cards, once a tick: the machine's clock and the contract's settings.
// synchronize is 1 on the first sample after a contract that set the clock, else 0.
struct Sample {
    double seconds = 0.0;
    double rate = 1.0;
    double frequency_hz = 60.0;
    double gate_divisor = 1.0;
    double enabled = 1.0;
    double synchronize = 0.0;
};
static_assert(sizeof(Sample) == 48, "a ribbon sample is 48 bytes");

}  // namespace nodus::ring_clock
