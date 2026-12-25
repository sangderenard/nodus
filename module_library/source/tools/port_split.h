#pragma once
// port_split: what comes in on one row port, out on several. A row port has one cable; a second one laid on it carries
// nothing. This row is laid between the port and its readers instead: every packet goes to every output that is cabled,
// each output at its own reader's pace. Packets of tensors are copied, so each reader owns the one it is handed.
//   everything   each output has every packet, in order, held here while its reader is behind
//   newest       an output whose reader is behind has only the newest one held for it: for pictures and states
#include "tool_api.h"

#include <cstdint>

struct PortSplitSettings {
    static constexpr std::uint32_t kMagic = 0x31535050;   // "PPS1"
    static constexpr std::uint32_t kMostOutputs = 16, kMostBytes = 1u << 20;
    std::uint32_t bytes = 8, outputs = 2, tensors = 0, newest = 0;
    bool serialize(OutputArchive& out) const {
        const std::uint32_t v[6] = {kMagic, 1, bytes, outputs, tensors, newest};
        return out.write(v, sizeof(v));
    }
    bool deserialize(InputArchive& in) {
        std::uint32_t v[6] = {};
        if (!in.read(v, sizeof(v)) || v[0] != kMagic || v[1] != 1 || !v[2] || v[2] > kMostBytes || !v[3] || v[3] > kMostOutputs ||
            v[4] > 1 || v[5] > 1 || (v[4] && v[2] != 8)) return false;
        bytes = v[2]; outputs = v[3]; tensors = v[4]; newest = v[5];
        return true;
    }
};
