#pragma once
// What a table's Input row port does when its FIFO holds nothing this tick (owner, 2026-12-18: "there is a what to do
// when the fifo is empty option"). It is the reading port's, set from the cable's contract ("empty <setting>").
//   table  the table's own empty-input setting decides (zero, or the table waits)
//   zero   the port pushes zero (a typed port pushes nothing, as before)
//   wait   the table does not run this tick until this port's FIFO holds a packet; a port fed by an Output row of the
//          same table never holds it back (the row before it fills it within the tick)
//          on a Free tool return, explicit wait requires room in its connected FIFO before the table runs
//   hold   the port pushes again the last packet it took (never a tensor handle: a handle has one owner)
//   skip   the port pushes nothing: the row is inert this tick
//   any    as skip when empty, and the table waits until at least one of its any ports holds a packet (with every wait
//          port): a table of independent inputs runs when any one of them has something (owner, 2026-12-20)
//          It also runs when an output that had no room for its work in the last run has room again: what it still
//          holds, in a row or on a loopback stack, would otherwise wait for an input that may never come
#include <atomic>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nodus {

enum PortEmpty : int8_t { kPortEmptyTable = 0, kPortEmptyZero = 1, kPortEmptyWait = 2, kPortEmptyHold = 3,
                          kPortEmptySkip = 4, kPortEmptyAny = 5 };

struct PortEmptyHeld {
    int32_t type = -1;            // the value type of the last packet (-1 none; a scalar port's is its float)
    std::vector<uint8_t> bytes;
};

struct PortEmptyState {
    std::unordered_map<int32_t, int8_t> by_contact;       // a contact with no entry: kPortEmptyTable
    std::unordered_map<int32_t, PortEmptyHeld> held;      // hold ports' last packets, kept by the table's own runs
    std::atomic<uint64_t> holds{0}, skips{0}, waits{0};   // ticks a port pushed its held packet, pushed nothing, waited
    std::vector<std::pair<int32_t, int32_t>> refused;     // outputs (contact, tokens) without room in the last run
    void refuse(int32_t contact, int32_t count) {          // from the table's own run
        for (const auto& r : refused) if (r.first == contact) return;
        refused.emplace_back(contact, count > 0 ? count : 1);
    }
    bool has_any() const {
        for (const auto& c : by_contact) if (c.second == kPortEmptyAny) return true;
        return false;
    }
    int8_t of(int32_t contact) const {
        const auto found = by_contact.find(contact);
        return found == by_contact.end() ? kPortEmptyTable : found->second;
    }
};

}  // namespace nodus
