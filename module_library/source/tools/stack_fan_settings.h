#pragma once
// The settings of the two rows that send one value to several cables: tensor_clone (how many copies it pushes) and
// stack_out (how many row ports it sends the stack out on). One definition: the rows save and read through these, and
// a builder lays the rows with them.
#include "tool_api.h"

#include <cstdint>

// tensor_clone's settings: magic "TCL1", version 1, the copies it pushes (1..15).
struct TensorCloneSettings {
    static constexpr std::uint32_t kMagic = 0x314C4354;   // "TCL1"
    std::uint32_t copies = 1;
    bool serialize(OutputArchive& out) const {
        const std::uint32_t v[3] = {kMagic, 1, copies};
        return out.write(v, sizeof(v));
    }
    bool deserialize(InputArchive& in) {
        std::uint32_t v[3] = {};
        if (!in.read(v, sizeof(v)) || v[0] != kMagic || v[1] != 1 || v[2] < 1 || v[2] > 15) return false;
        copies = v[2];
        return true;
    }
};

// stack_out's settings: magic "SOP1", version 1, its output row ports (1..16).
struct StackOutSettings {
    static constexpr std::uint32_t kMagic = 0x31504F53;   // "SOP1"
    static constexpr std::uint32_t kMaxPorts = 16;
    std::uint32_t ports = 2;
    bool serialize(OutputArchive& out) const {
        const std::uint32_t v[3] = {kMagic, 1, ports};
        return out.write(v, sizeof(v));
    }
    bool deserialize(InputArchive& in) {
        std::uint32_t v[3] = {};
        if (!in.read(v, sizeof(v)) || v[0] != kMagic || v[1] != 1 || v[2] < 1 || v[2] > kMaxPorts) return false;
        ports = v[2];
        return true;
    }
};
