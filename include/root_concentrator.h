#pragma once
// One concentrator belongs to one root-to-root bulk link. Addresses are the
// two ends of that lobe, never process-global handles or transport stream IDs.
#include "nodus_work_records.h"
#include "canvas_abi.h"
#include "stack_address.h"

#include <set>

namespace nodus::concentrator {

struct Lobe {
    uint64_t local = 0, remote = 0;
    bool send = true, receive = true;
};

inline constexpr int32_t kBulkIn = 0, kBulkOut = 1;
inline constexpr int32_t from_member(int32_t i) { return 2 + 2 * i; }
inline constexpr int32_t to_member(int32_t i) { return 3 + 2 * i; }
// The concentrator is the only row in its table. The last row may use the
// entire remaining contact range, including lobes beyond the first 64 pins.
inline constexpr size_t kMaxLobes = (65536 - GP_CANVAS_ROW_PORT_CONTACT_BASE - 2) / 2;
inline constexpr uint32_t kSettings = 0x31434C52;  // RLC1
inline constexpr uint32_t kPacket = 0x31504C52;    // RLP1

inline bool unicast(uint64_t address) { return address && address != kStackBroadcastAddress; }

inline std::vector<uint8_t> settings(const std::vector<Lobe>& lobes) {
    if (lobes.empty() || lobes.size() > kMaxLobes) return {};
    link::Writer w;
    w.u(kSettings, 4);
    w.u(lobes.size(), 4);
    std::set<uint64_t> local, remote;
    for (const auto& l : lobes) {
        if (!unicast(l.local) || !unicast(l.remote) || (!l.send && !l.receive) ||
            !local.insert(l.local).second || !remote.insert(l.remote).second) return {};
        w.u(l.local);
        w.u(l.remote);
        w.u((l.send ? 1u : 0u) | (l.receive ? 2u : 0u), 4);
    }
    return std::move(w.b);
}

}  // namespace nodus::concentrator
