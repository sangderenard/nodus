#pragma once
// One f32 tensor as a row's setting: what tensor_constant pushes and what tensor_hold keeps.
#include "house/row_settings.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <cstdint>
#include <numeric>
#include <vector>

struct HeldTensor {
    std::vector<std::uint64_t> shape;
    std::vector<float> values;
    bool whole() const {
        return !shape.empty() && shape.size() <= 8 &&
               std::accumulate(shape.begin(), shape.end(), std::uint64_t{1}, [](auto a, auto b) { return a * b; }) == values.size();
    }
    template <class Archive> bool pass(Archive& a) { return a(shape)(values).ok && whole(); }
    // A new tensor of these values, whose reader owns it; 0 when there is none to be had.
    std::uint64_t copy() const {
        const std::uint64_t t = whole() ? nodus_tensor_create(NODUS_DTYPE_F32, std::uint32_t(shape.size()), shape.data()) : 0;
        const std::uint64_t bytes = values.size() * sizeof(float);
        if (t && nodus_tensor_write(t, 0, values.data(), bytes) != std::int64_t(bytes)) { nodus_tensor_destroy(t); return 0; }
        return t;
    }
    // Takes the values of a tensor of the same shape. The tensor stays the caller's.
    bool take(std::uint64_t t) {
        NodusTensorDesc d{};
        if (nodus_tensor_describe(t, &d) != NODUS_OK || d.dtype != NODUS_DTYPE_F32 || d.element_count != values.size()) return false;
        const std::uint64_t bytes = values.size() * sizeof(float);
        return nodus_tensor_read(t, 0, values.data(), bytes) == std::int64_t(bytes);
    }
};
