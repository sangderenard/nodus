#pragma once
// The first and the last word of a merged row's saved state (fused_rows.h), for whoever keeps one without running it.
#include <cstdint>
namespace nodus::fused {
constexpr uint64_t kStateMagic = 0x3144455355460001ull;
// Alone, instead of settings: the next time its settings are asked for, the tensors waiting in its cables go with them as
// they are, copied, for a row that goes on from this state in another process or after a rest.
constexpr uint64_t kWholeMagic = 0x31454c4f48574553ull;
constexpr uint64_t kCarriedMagic = 0x3152414345535346ull;        // where they are in the state
constexpr uint64_t kMostCarried = uint64_t(6) << 20;             // bytes of them; with more, none goes (row_process.cpp kRoom)
// Last: how much inside it is not in its state, tensors waiting in its cables and stacks its tables keep. Nothing here
// may end its process and start it again from that state while there is any (row_capsule.h).
constexpr uint64_t kUnsavedMagic = 0x3156415355455355ull;
}  // namespace nodus::fused
