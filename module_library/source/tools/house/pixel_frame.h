#pragma once
// A video frame on a wire is pixels: one 8-byte token, the handle of a U8 tensor [height, width, 4] (RGBA, top row first).
// Ownership follows the library's rule for tensor tokens: the row that CONSUMES a handle owns it and destroys it (or
// publishes it on, which hands it to the next consumer); a row whose publish is refused still owns the handle and
// destroys it. A handle is never published twice: a frame sent to more than one place is copied for each but one.
#include "common/tensors/abstraction/tensor_abi.h"
#include <cstdint>
#include <vector>

namespace studio::machines {
// Is the handle a pixel frame (U8 [h, w, 4])?
inline bool pixel_frame_valid(std::uint64_t handle) {
    NodusTensorDesc desc{};
    return handle && nodus_tensor_describe(handle,&desc) == NODUS_OK && desc.dtype == NODUS_DTYPE_U8 && desc.rank == 3 &&
           desc.shape[0] && desc.shape[1] && desc.shape[2] == 4;
}
// A second tensor with the same shape and pixels (0 when it cannot be made).
inline std::uint64_t pixel_frame_copy(std::uint64_t handle) {
    NodusTensorDesc desc{};
    if (!handle || nodus_tensor_describe(handle,&desc) != NODUS_OK) return 0;
    const auto copy = nodus_tensor_create(desc.dtype,desc.rank,desc.shape);
    if (!copy) return 0;
    std::vector<std::uint8_t> bytes(desc.total_bytes);
    if (nodus_tensor_read(handle,0,bytes.data(),bytes.size()) != std::int64_t(bytes.size()) ||
        nodus_tensor_write(copy,0,bytes.data(),bytes.size()) != std::int64_t(bytes.size())) {
        nodus_tensor_destroy(copy);
        return 0;
    }
    return copy;
}
} // namespace studio::machines
