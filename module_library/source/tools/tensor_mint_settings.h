#pragma once
// The tensor mint row's settings: the size it mints (magic "MNT1", version 1: dtype, rank, four dims, depth). One
// definition: the row saves and reads through this struct, and the house build lays the row with it.
#include "tool_api.h"

#include <array>
#include <cstdint>

struct MintSettings {
    static constexpr std::uint32_t kMagic = 0x31544E4D;   // "MNT1"
    std::int32_t dtype = 0, rank = 0;
    std::array<std::uint64_t, 4> shape{};
    std::uint64_t depth = 8;
    bool serialize(OutputArchive& out) const {
        const std::uint32_t head[2] = {kMagic, 1};
        const std::int32_t kind[2] = {dtype, rank};
        return out.write(head, sizeof(head)) && out.write(kind, sizeof(kind)) &&
               out.write(shape.data(), sizeof(std::uint64_t) * shape.size()) && out.write(&depth, sizeof(depth));
    }
    bool deserialize(InputArchive& in) {
        std::uint32_t head[2] = {};
        std::int32_t kind[2] = {};
        MintSettings read;
        if (!in.read(head, sizeof(head)) || head[0] != kMagic || head[1] != 1 || !in.read(kind, sizeof(kind)) ||
            !in.read(read.shape.data(), sizeof(std::uint64_t) * read.shape.size()) || !in.read(&read.depth, sizeof(read.depth)) ||
            kind[1] < 0 || kind[1] > 4 || read.depth == 0)
            return false;
        read.dtype = kind[0];
        read.rank = kind[1];
        *this = read;
        return true;
    }
};
