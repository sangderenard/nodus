#pragma once
// Packing of a link's tensors, lossless: each may first be taken against the one before it of the same size (what did not
// change becomes zeros), then its numbers are split into planes of equal byte places, then deflated at the fastest level.
#include <cstddef>
#include <cstdint>
#include <vector>

namespace nodus::link {

// False when it would not come out at least a twentieth smaller; `out` is then of no use. `against` says whether `before`
// was used. `stride` is the bytes of one number, 1 for plain bytes.
bool pack_tensor(const std::vector<uint8_t>& raw, const std::vector<uint8_t>& before, uint32_t stride, std::vector<uint8_t>& out, bool& against);
// `raw` has its final size already. False when `packed` is not exactly that many bytes' worth.
bool unpack_tensor(const std::vector<uint8_t>& packed, const std::vector<uint8_t>* before, uint32_t stride, std::vector<uint8_t>& raw);

}  // namespace nodus::link
