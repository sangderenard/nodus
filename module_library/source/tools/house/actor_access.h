#pragma once
#include <concepts>
#include <cstdint>

namespace studio::machines {
// These packets used one 64-bit actor number. The map admits at most 2^20
// slots. Keep their existing low word and carry authority in the high word
// all the way to the board that resolves the physical target. Never take
// this word from a browser control or an inventory item.
struct ActorAccess {
    std::uint32_t slot{}, guest{};
    constexpr ActorAccess() = default;
    constexpr ActorAccess(std::integral auto actor, bool restricted = false)
        : slot(std::uint64_t(actor) < UINT32_MAX ? std::uint32_t(actor) : UINT32_MAX), guest(restricted) {}
    constexpr bool valid() const { return slot != UINT32_MAX && guest <= 1; }
    // Old consumers only understand a plain actor number. Never turn a
    // guest into an unrestricted seat on that route. A permission-aware
    // sink reads .slot explicitly after authorizing its own operation.
    constexpr operator std::uint64_t() const { return valid() && !guest ? slot : UINT64_MAX; }
};
static_assert(sizeof(ActorAccess) == 8);
static_assert(std::uint64_t(ActorAccess{3,true}) == UINT64_MAX);
static_assert(!ActorAccess{std::uint64_t(ActorAccess{3,true})}.valid());
static_assert(!ActorAccess{(std::uint64_t{1}<<32)|3}.valid());
}
