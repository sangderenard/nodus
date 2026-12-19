#pragma once
// The house network's rows: the Ethernet route-order card, the RestRoute dispatcher and the SpeakToMe Bridge's I/O.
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
// The row "rest_dispatch"; settings: its card count and route count. Pins: request_i in, reply_i out, for each card i.
// Reads its own table's route columns (the answer is the table's local_port and action_count at the matching route).
ITool* make_rest_dispatch();
// The row "speaktome_bridge_io"; settings: the game's address and route port. Pins: 0 request (u8 tensor), 1 response (u8 tensor), 2 route request, 3 route reply. Flow: If.
ITool* make_speaktome_bridge_io();
} // namespace studio::machines
