#pragma once
// Where everybody in the house stands, read from the House Map's state (house_map.h, map_state): the feet of each occupant
// who is shown, as the Avatar Projector shows them. For a machine that must not move anything onto a player.
#include "house_map.h"
#include "walk_world.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

namespace studio::machines {
// Empty when the tensor is not a map's state. The tensor stays the caller's.
inline std::optional<std::vector<std::array<double,3>>> occupant_places(std::uint64_t tensor) {
    namespace s = map_state;
    NodusTensorDesc d{};
    if (!tensor || nodus_tensor_describe(tensor, &d) != NODUS_OK || d.dtype != NODUS_DTYPE_F64 || d.rank != 1 ||
        d.element_count < s::header) return {};
    std::vector<double> v(std::size_t(d.element_count));
    const auto bytes = std::int64_t(v.size() * sizeof(double));
    if (nodus_tensor_read(tensor, 0, v.data(), bytes) != bytes) return {};
    const auto whole = [](double x) { return std::isfinite(x) && x >= 0. && x <= 1e6 && x == std::floor(x); };
    if (!whole(v[s::count]) || !whole(v[s::capacity]) || !whole(v[s::identity_bytes])) return {};
    const auto capacity = std::size_t(v[s::capacity]), stride = s::slot_values + std::size_t(v[s::identity_bytes]);
    if (v.size() < s::header + capacity * stride) return {};
    std::vector<std::array<double,3>> out;
    for (std::size_t i = 0; i < std::min(capacity, std::size_t(v[s::count])); ++i) {
        const double* slot = v.data() + s::header + i * stride;
        if (!std::all_of(slot, slot + s::slot_values, [](double x) { return std::isfinite(x); }) || slot[1] < 0. ||
            (std::int64_t(slot[0]) & map_console::banned)) continue;
        out.push_back({slot[2], slot[3], slot[4]});
    }
    return out;
}
} // namespace studio::machines
