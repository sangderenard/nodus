#pragma once
// The first and the last word of a merged row's saved state (fused_rows.h), for whoever keeps one without running it.
#include <cstdint>
namespace nodus::fused {
constexpr uint64_t kStateMagic = 0x3144455355460001ull;
// Last: how much inside it is not in its state, tensors waiting in its cables and stacks its tables keep. Nothing here
// may end its process and start it again from that state while there is any (row_capsule.h).
constexpr uint64_t kUnsavedMagic = 0x3156415355455355ull;
}  // namespace nodus::fused
