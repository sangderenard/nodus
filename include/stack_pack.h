#pragma once
// A whole table stack as one value, for where a stack leaves its table (owner, 2026-12-18).
//
// A table's Output row sends one stack item per port and its Input row receives one per port (thread_manager.cpp), so
// a stack crossing between tables -- a rack's FIFO OUT to another rack's FIFO IN -- is packed first and unpacked after.
// Once a stack leaves the table whose stack it was, that table's memory is no safe, durable home for it: the packer
// copies it, once, into a tensor of the default tensor provider (nodus_tensor_create), whose handle any tensor FIFO
// carries and whose garbage route every canvas already has. The unpacker puts it back and destroys the tensor.
//
// The packed tensor: U8[n], little-endian
//   u32 magic "NSK1" | u32 item count | items bottom first: u32 value type id | u32 bytes | the item's bytes
// An item is a run of the frame's bytes of one value type, its registered size long (a stack's mask gives a type per
// byte). Type ids are this process's registry ids: a packed stack crosses tables and canvases, not processes.
// AbstractTensor handles on the stack travel as items: the handle moves with its stack, the tensor is not copied.
#include "value_types.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace nodus::stack_pack {

inline constexpr uint32_t kMagic = 0x314B534E;   // "NSK1"
inline constexpr size_t kHeaderBytes = 8, kItemHeaderBytes = 8;

// The frame's occupied bytes, host side (a copy: the frame's backend may be a device).
inline bool frame_bytes(const RawStackFrame& frame, std::vector<uint8_t>& out) {
    out.assign(frame.byte_count, 0);
    if (!frame.byte_count) return true;
    if (!frame.backend || !frame.types_per_byte) return false;
    const gp_mem_backend_vtable_t* vt = gp_mem_backend_get_vtable(frame.backend);
    if (vt && vt->copy_from_backend) return vt->copy_from_backend(frame.backend, 0, out.data(), frame.byte_count) != 0;
    void* m = gp_mem_backend_map_or_null(frame.backend);
    if (!m) return false;
    std::memcpy(out.data(), m, frame.byte_count);
    gp_mem_backend_unmap(frame.backend);
    return true;
}

// Pack the whole of `frame` into one new tensor, its handle in `out`, and leave the frame empty. An empty stack packs
// nothing (false, `why` empty): nothing leaves. A stack whose mask does not divide into whole registered items is not
// taken (false, the reason in `why`), and the frame is left as it was.
inline bool pack(RawStackFrame& frame, uint64_t& out, std::string& why) {
    out = 0;
    why.clear();
    if (!frame.byte_count) return false;
    std::vector<uint8_t> bytes;
    if (!frame_bytes(frame, bytes)) { why = "the stack's bytes cannot be read"; return false; }
    std::vector<uint8_t> packed(kHeaderBytes);
    uint32_t count = 0;
    for (size_t at = 0; at < bytes.size();) {
        const ValueTypeId type = frame.types_per_byte[at];
        const ValueType* vt = ValueTypeRegistry::global().get(type);
        if (!vt || !vt->size || at + vt->size > bytes.size()) { why = "the stack holds a byte run of no whole registered type"; return false; }
        for (size_t i = at; i < at + vt->size; ++i)
            if (frame.types_per_byte[i] != type) { why = "the stack holds an item of mixed byte types"; return false; }
        const uint32_t head[2] = {static_cast<uint32_t>(type), vt->size};
        const size_t start = packed.size();
        packed.resize(start + kItemHeaderBytes + vt->size);
        std::memcpy(packed.data() + start, head, kItemHeaderBytes);
        std::memcpy(packed.data() + start + kItemHeaderBytes, bytes.data() + at, vt->size);
        at += vt->size;
        ++count;
    }
    const uint32_t header[2] = {kMagic, count};
    std::memcpy(packed.data(), header, kHeaderBytes);
    const uint64_t shape[1] = {packed.size()};
    const uint64_t tensor = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
    if (!tensor) { why = "the tensor provider made no tensor"; return false; }
    if (nodus_tensor_write(tensor, 0, packed.data(), packed.size()) != static_cast<int64_t>(packed.size())) {
        nodus_tensor_destroy(tensor);
        why = "the packed stack cannot be written";
        return false;
    }
    raw_stack_reset(frame);
    out = tensor;
    return true;
}

// Whether `tensor` is a packed stack (U8, rank 1, the magic in its header).
inline bool is_packed(uint64_t tensor) {
    NodusTensorDesc d{};
    if (!tensor || nodus_tensor_describe(tensor, &d) != NODUS_OK || d.dtype != NODUS_DTYPE_U8 || d.rank != 1 ||
        d.shape[0] < kHeaderBytes) return false;
    uint32_t magic = 0;
    return nodus_tensor_read(tensor, 0, &magic, sizeof(magic)) == static_cast<int64_t>(sizeof(magic)) && magic == kMagic;
}

// Put the packed stack `tensor` back onto `frame`, on top of what it holds, bottom item first, so its top is the top
// again. All or nothing: a packed stack that does not read whole, names a type this process does not register at its
// size, or does not fit leaves the frame as it was (false, the reason in `why`). The tensor is the caller's either way.
inline bool unpack(RawStackFrame& frame, uint64_t tensor, std::string& why) {
    why.clear();
    NodusTensorDesc d{};
    if (!is_packed(tensor) || nodus_tensor_describe(tensor, &d) != NODUS_OK) { why = "not a packed stack"; return false; }
    std::vector<uint8_t> packed(static_cast<size_t>(d.shape[0]));
    if (nodus_tensor_read(tensor, 0, packed.data(), packed.size()) != static_cast<int64_t>(packed.size())) {
        why = "the packed stack cannot be read";
        return false;
    }
    uint32_t header[2] = {};
    std::memcpy(header, packed.data(), kHeaderBytes);
    struct Item { ValueTypeId type; size_t at, bytes; };
    std::vector<Item> items;
    items.reserve(header[1]);
    size_t at = kHeaderBytes, total = 0;
    for (uint32_t k = 0; k < header[1]; ++k) {
        uint32_t head[2] = {};
        if (at + kItemHeaderBytes > packed.size()) { why = "the packed stack ends inside an item"; return false; }
        std::memcpy(head, packed.data() + at, kItemHeaderBytes);
        const ValueType* vt = ValueTypeRegistry::global().get(static_cast<ValueTypeId>(head[0]));
        if (!vt || vt->size != head[1]) { why = "the packed stack names a type not registered at its size"; return false; }
        at += kItemHeaderBytes;
        if (at + head[1] > packed.size()) { why = "the packed stack ends inside an item"; return false; }
        items.push_back({static_cast<ValueTypeId>(head[0]), at, head[1]});
        at += head[1];
        total += head[1];
    }
    if (at != packed.size()) { why = "the packed stack has bytes past its items"; return false; }
    if (frame.byte_count > frame.byte_capacity || total > frame.byte_capacity - frame.byte_count) {
        why = "the stack has no room for the packed stack";
        return false;
    }
    const size_t before = frame.byte_count;
    for (const auto& item : items)
        if (!raw_stack_push_known_type(frame, packed.data() + item.at, item.type, item.bytes)) {
            frame.byte_count = before;   // all or nothing
            why = "the stack refused an item";
            return false;
        }
    return true;
}

}  // namespace nodus::stack_pack
