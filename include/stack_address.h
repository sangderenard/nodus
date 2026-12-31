#pragma once
// Row addresses on a table's stack (owner, 2026-12-18): an addressed table's rows each answer to an address, like a
// MAC address, and an item of the value type row_address (VT_ROW_ADDRESS, 8 bytes) on top of the stack addresses the
// item under it. With addressing off (the default) nothing here runs: a table's rows run as they always have. With it
// on, before each plugin row the host compares the top of the stack, once:
//   - not an address: the row runs as usual;
//   - this row's address: the address is taken off and the row runs on what is under it (delivered);
//   - the broadcast address: it is lifted for the row's run and put back after, so every row sees the payload;
//   - another row's address: the row does not run, and the stack goes on down the table as it is (skipped), unless this
//     row answers to every stack (kStackEveryAddress): then it runs on the stack with its address still on it.
// An address still on top when an Output row takes the stack goes on with it, through the Output row (and a stack
// pack, which answers to every stack on a rack) to whatever is downstream: an address nobody on this table answers to is counted unclaimed there.
// Addresses travel as stack items, so a packed stack carries them whole.
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace nodus {

inline constexpr uint64_t kStackBroadcastAddress = ~0ull;
// Set as a row's own address, never sent: the row that carries the whole stack on, a rack's stack pack.
inline constexpr uint64_t kStackEveryAddress = ~0ull - 1;

// A table's addressing, shared by the canvas and the ticks that run it. Present only while addressing is on.
struct StackAddressing {
    std::vector<uint64_t> row_address;   // per row; 0 = the row answers to no address
    std::atomic<uint64_t> delivered{0}, skipped{0}, broadcast{0}, unclaimed{0};
};

// The address a row answers to by default: from its table's place and its row, FNV-1a 64; never 0, broadcast or every.
inline uint64_t stack_row_address(const std::string& place, int row) {
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](unsigned char c) { h ^= c; h *= 1099511628211ull; };
    for (unsigned char c : place) mix(c);
    mix('/');
    for (char c : std::to_string(row)) mix(static_cast<unsigned char>(c));
    if (h == 0 || h >= kStackEveryAddress) h = 0x9E3779B97F4A7C15ull;
    return h;
}

}  // namespace nodus
