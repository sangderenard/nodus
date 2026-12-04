#pragma once
// The canvas mint (owner, 2026-12-04): "by default every canvas will have a multisize canvas mint that tables can hook
// their table ports to the canvas ports and have fresh fifo supply and drainage of tensors".
//
// It is a table, "canvas mint", whose one row is a canvas row (canvas_row_tool.h) holding a small canvas of tensor_mint
// rows (module_library/source/tools/tensor_mint.cpp). That canvas has one table per size class, "mint class <k>"; the
// set of classes is constant. Each class table runs in stack loopback, and its row 0 is a mint with no size, the gate:
// it takes the returns that arrive on its "returned" port onto the table's stack, where the sized mints below it take
// those of their size (greedy), and hands on, on its "passed" port, what is still on the stack a tick later. The gates
// chain class 0 -> 1 -> ... -> 4. With a learner (mint_learner.cpp), the last gate hands on to it: a size no class
// holds makes the learner ask the canvas, through the nested canvas's hook port (canvas_hook.h), to push a mint row
// of that size onto its class table, then hand the tensors back to the first gate. Without one, the last gate's
// "passed" is not connected and such a size is destroyed there.
//
// A table expands down: a new size is a tensor_mint row pushed onto its class table through the Plugin-menu operator
// (nodus_headless_push_plugin_row), its size the class's default parameters. Nothing is rewired when it grows. The
// nested canvas's ports are the mint row's ports: "returned" (IN, any size), then one OUT port per blank stream lent,
// "supply<n>", appended as they are declared.
//
// Everything is read back from the canvas: the mint table by its label, a class table by its label, a size by its
// mint row's saved state, a blank port in use by the edge leaving it. A saved and reloaded canvas carries its mint.
#include <cstdint>
#include <cstring>
#include <vector>

namespace nodus::canvas_mint {

inline constexpr const char* kMintLabel = "canvas mint";
inline constexpr const char* kClassLabelPrefix = "mint class ";
inline constexpr const char* kReturnedPort = "returned";
inline constexpr const char* kSupplyPortPrefix = "supply";
inline constexpr const char* kLearnerLabel = "mint learner";
inline constexpr const char* kHookPort = "hooks";

// Size classes by a tensor's byte count, each with its defaults: the depth a mint of that size keeps (deep for small
// tensors, shallow for large) and the slots of the FIFO a blank stream of that size is lent on.
struct SizeClass {
    uint64_t ceiling_bytes;   // the largest tensor of the class
    uint64_t depth;           // tensor_mint depth: blanks kept zeroed and ready
    int32_t slots;            // FIFO slots of a supply edge
};
inline constexpr SizeClass kSizeClasses[] = {
    {64, 32, 8},                 // <= 64 B
    {4096, 16, 8},               // <= 4 KiB
    {262144, 8, 4},              // <= 256 KiB
    {16777216, 4, 2},            // <= 16 MiB
    {UINT64_MAX, 2, 1},          // larger
};
inline constexpr int kSizeClassCount = static_cast<int>(sizeof(kSizeClasses) / sizeof(kSizeClasses[0]));
inline constexpr int32_t kReturnedSlots = 16;   // the returns edges: a whole tick of a table's returns

inline int class_of(uint64_t bytes) {
    for (int k = 0; k < kSizeClassCount; ++k)
        if (bytes <= kSizeClasses[k].ceiling_bytes) return k;
    return kSizeClassCount - 1;
}

// A tensor_mint row's saved state, "MNT1" v1 (tensor_mint.cpp): u32 {magic, version}, i32 {dtype, rank},
// u64 shape[4], u64 depth.
inline constexpr uint32_t kMintStateMagic = 0x31544E4Du, kMintStateVersion = 1;
inline constexpr size_t kMintStateBytes = 8 + 8 + 32 + 8;

inline std::vector<uint8_t> mint_size_state(int32_t dtype, uint32_t rank, const uint64_t* shape, uint64_t depth) {
    std::vector<uint8_t> b(kMintStateBytes);
    const uint32_t head[2] = {kMintStateMagic, kMintStateVersion};
    const int32_t kind[2] = {dtype, static_cast<int32_t>(rank)};
    uint64_t dims[4] = {};
    for (uint32_t a = 0; a < rank && a < 4; ++a) dims[a] = shape[a];
    std::memcpy(b.data(), head, 8);
    std::memcpy(b.data() + 8, kind, 8);
    std::memcpy(b.data() + 16, dims, 32);
    std::memcpy(b.data() + 48, &depth, 8);
    return b;
}

// True when the state names exactly this size (dtype, rank, shape); the depth is not compared.
inline bool mint_state_is_size(const uint8_t* b, size_t size, int32_t dtype, uint32_t rank, const uint64_t* shape) {
    if (size != kMintStateBytes) return false;
    uint32_t head[2];
    int32_t kind[2];
    uint64_t dims[4];
    std::memcpy(head, b, 8);
    std::memcpy(kind, b + 8, 8);
    std::memcpy(dims, b + 16, 32);
    if (head[0] != kMintStateMagic || head[1] != kMintStateVersion || kind[0] != dtype ||
        kind[1] != static_cast<int32_t>(rank))
        return false;
    for (uint32_t a = 0; a < 4; ++a)
        if (dims[a] != (a < rank ? shape[a] : 0)) return false;
    return true;
}

// The learner's saved state, "MLN1" v1 (mint_learner.cpp): u32 {magic, version}, i32 the class tables, u32 the mint
// plugin id's length, the id.
inline std::vector<uint8_t> learner_state(const int32_t (&tables)[kSizeClassCount], const char* mint_id) {
    const uint32_t head[2] = {0x314E4C4Du, 1};
    const uint32_t id_bytes = static_cast<uint32_t>(std::strlen(mint_id));
    std::vector<uint8_t> b(8 + sizeof(tables) + 4 + id_bytes);
    std::memcpy(b.data(), head, 8);
    std::memcpy(b.data() + 8, tables, sizeof(tables));
    std::memcpy(b.data() + 8 + sizeof(tables), &id_bytes, 4);
    std::memcpy(b.data() + 12 + sizeof(tables), mint_id, id_bytes);
    return b;
}

}  // namespace nodus::canvas_mint
