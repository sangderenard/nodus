#pragma once
// The house network's rows: the Ethernet route-order card, the RestRoute dispatcher and the SpeakToMe Bridge's I/O.
#include "row_settings.h"

#include <array>
#include <cstddef>
#include <cstdint>

struct ITool;

namespace studio::machines {
// A route order: serial, address, port. Its reply: serial, local port, action count.
using RestOrder = std::array<std::int64_t,3>;
inline constexpr std::size_t bridge_request_bytes = 8192, bridge_reply_bytes = 196608;
// The row "ethernet_orders", no settings. Pins: 0 orders in, 1 request out, 2 reply in, 3 results out.
ITool* make_ethernet_orders();
// The settings of the row "rest_dispatch", in its own format (magic 'HRDS', version 1): its card count and route count.
struct RestDispatchSettings {
    std::uint64_t cards{1}, routes{1};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HRDS"),1) && w(cards)(routes).ok;
    }
};
// The row "rest_dispatch"; settings: its card count and route count (a RestDispatchSettings). Pins: request_i in, reply_i out, for each card i.
// Reads its own table's route columns (the answer is the table's local_port and action_count at the matching route).
ITool* make_rest_dispatch();
// The settings of the row "speaktome_bridge_io" (magic 'HSBI', version 1): the game's address (as an integer) and its
// route port. One definition: the row saves and reads through `write`; the house build lays the row with `serialize`.
struct SpeakToMeBridgeSettings {
    std::int64_t ip{};
    int port{};
    house::Writer& write(house::Writer& w) const { return w(ip)(port); }
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HSBI"),1) && write(w).ok;
    }
};
// The row "speaktome_bridge_io"; settings: the game's address and route port. Pins: 0 request (u8 tensor), 1 response (u8 tensor), 2 route request, 3 route reply. Flow: If.
ITool* make_speaktome_bridge_io();
} // namespace studio::machines
