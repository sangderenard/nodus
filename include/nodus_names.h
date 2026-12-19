// Names in Nodus (canvas ports, table identities) are interned: each is kept once, as written (that is what a canvas
// saves), and found by its 64-bit hash, so a lookup compares integers and a name may be as long as it needs to be.
// A hash two different names share is a collision the holder refuses, never a silent match.
#pragma once

#include <cstdint>
#include <string_view>

namespace nodus {

// FNV-1a, 64 bits: the name's interned key.
constexpr std::uint64_t name_hash(std::string_view name) noexcept {
    std::uint64_t h = 1469598103934665603ull;
    for (const char c : name) { h ^= static_cast<unsigned char>(c); h *= 1099511628211ull; }
    return h;
}

}  // namespace nodus
