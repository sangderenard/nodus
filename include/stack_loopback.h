#pragma once
// A table's stack loopback options (owner, 2026-12-18). A table in stack loopback keeps its stack from one tick to the
// next; what it keeps is its carried stack. Its policy says how a tick takes the carried stack with what comes in:
//   order   carried under new (the default): the Input rows push onto the carried stack, so new items are on top;
//           new under carried: the carried stack is lifted, the Input rows push, and it is put back on top of what
//           they pushed before the first row that is not an Input row;
//   wait    no input until empty: while anything is carried, the table's Input rows take nothing (their packets wait
//           on their edges, as each edge's own policy holds them) and the tick runs on the carried stack alone;
//   expire  by count: an item carried more than this many ticks is dropped at the start of a tick (0 = never);
//           by time: an item carried longer than this many seconds of its ticks' dt is dropped (0 = never).
// An item's age is how long its place on the stack has stood: an item a row takes off and another put back in the same
// place between two rows (a row that pops one and pushes one) keeps the place's age; everything a tick puts above the
// lowest the carried stack reached between its rows is new, age 0. Ages are kept only while an expiry is set.
// The default policy is the plain loopback the table had before, and costs nothing.
#include "value_types.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <vector>

namespace nodus {

enum StackLoopbackOrder : uint8_t { kCarriedUnderNew = 0, kNewUnderCarried = 1 };

struct StackLoopbackPolicy {
    uint8_t order = kCarriedUnderNew;
    uint8_t wait = 0;               // 1 = no input until the carried stack is empty
    uint32_t expire_ticks = 0;      // 0 = never
    double expire_seconds = 0.0;    // 0 = never
    bool plain() const { return order == kCarriedUnderNew && !wait && !expire_ticks && expire_seconds <= 0.0; }
    bool expires() const { return expire_ticks || expire_seconds > 0.0; }
};

struct StackItem { size_t at = 0, bytes = 0; ValueTypeId type = kInvalidValueTypeId; };
struct StackItemAge { size_t at = 0, bytes = 0; uint32_t ticks = 0; double seconds = 0.0; };   // at: from the carried base

// A table's loopback state, shared by the canvas and its ticks; present only when its policy is not the plain one.
struct StackLoopbackState {
    StackLoopbackPolicy policy;
    std::vector<StackItemAge> ages;              // the carried items' ages at the end of the last tick, bottom first
    std::atomic<uint64_t> expired{0}, held{0};   // items dropped by expiry; ticks whose Input rows waited
};

// The stack's items, bottom first: runs of one type id, each its registered size. False if the mask does not divide.
inline bool stack_items(const RawStackFrame& f, std::vector<StackItem>& out) {
    out.clear();
    if (!f.byte_count) return true;
    if (!f.types_per_byte || f.byte_count > f.byte_capacity) return false;
    for (size_t at = 0; at < f.byte_count;) {
        const ValueTypeId t = f.types_per_byte[at];
        const ValueType* vt = ValueTypeRegistry::global().get(t);
        if (!vt || !vt->size || at + vt->size > f.byte_count) return false;
        out.push_back({at, vt->size, t});
        at += vt->size;
    }
    return true;
}

// Copies the whole stack out (bytes and items) and leaves it empty.
inline bool stack_take_all(RawStackFrame& f, std::vector<uint8_t>& bytes, std::vector<StackItem>& items) {
    if (!stack_items(f, items)) return false;
    bytes.assign(f.byte_count, 0);
    if (f.byte_count) {
        const gp_mem_backend_vtable_t* vt = f.backend ? gp_mem_backend_get_vtable(f.backend) : nullptr;
        if (vt && vt->copy_from_backend) {
            if (!vt->copy_from_backend(f.backend, 0, bytes.data(), f.byte_count)) return false;
        } else {
            void* m = f.backend ? gp_mem_backend_map_or_null(f.backend) : nullptr;
            if (!m) return false;
            std::memcpy(bytes.data(), m, f.byte_count);
            gp_mem_backend_unmap(f.backend);
        }
    }
    raw_stack_reset(f);
    return true;
}

// Pushes `items` of `bytes` (as stack_take_all gave them) onto the stack, bottom first; `keep` (if given) picks them.
inline bool stack_put(RawStackFrame& f, const std::vector<uint8_t>& bytes, const std::vector<StackItem>& items,
                      const std::vector<char>* keep = nullptr) {
    for (size_t i = 0; i < items.size(); ++i) {
        if (keep && !(*keep)[i]) continue;
        if (!raw_stack_push_known_type(f, bytes.data() + items[i].at, items[i].type, items[i].bytes)) return false;
    }
    return true;
}

}  // namespace nodus
