#pragma once
// A record to a reader on its own wire, as a U8 tensor the reader takes and frees.
#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <cstddef>
#include <cstdint>

namespace studio::machines {
inline bool publish_record(const ToolRowPortAccess& ports, int pin, const void* data, std::size_t bytes) {
    const std::uint64_t shape[]{bytes};
    const auto handle = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
    if (!handle) return false;
    if (nodus_tensor_write(handle, 0, data, bytes) == std::int64_t(bytes) &&
        ports.publish(ports.host, pin, &handle, sizeof(handle))) return true;
    nodus_tensor_destroy(handle);
    return false;
}
} // namespace studio::machines
