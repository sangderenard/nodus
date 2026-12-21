#pragma once
#include "row_settings.h"
#include "house_clock.h"

namespace studio::machines {
inline constexpr int platformer_players=12;
enum class TurnAction : std::uint32_t { spend=1, undo=2, accept=3 };
enum class TurnMemoryAction : std::uint32_t { checkpoint=1, restore=2, commit=3, begin_span=4 };
struct TurnSpan {
    std::uint64_t ticket{}, seed{};
    std::uint32_t participants{}, turn_based{}; // connected socket bitmask
    double energy_seconds{};
};
struct TurnOrder {
    std::uint64_t ticket{};
    TurnAction action{};
    std::uint32_t reserved{};
    double energy_seconds{};
};
struct TurnMemoryOrder {
    std::uint64_t ticket{}, checkpoint{}, span{};
    std::uint32_t actor{};
    TurnMemoryAction action{};
    std::int32_t next_actor{-1}; // commit: replay at span start for this actor; -1 finalizes span
    std::uint32_t reserved{};
    double span_seconds{};
};
struct TurnMemoryReceipt {
    std::uint64_t ticket{};
    std::uint32_t accepted{}, reserved{};
};
struct TurnPermit {
    std::uint64_t ticket{};
    std::int32_t actor{-1};
    std::uint32_t allowed{};
    double energy_seconds{};
};
struct TurnStatus {
    std::uint64_t span{};
    std::int32_t actor{-1};
    std::uint32_t turn_based{};
    double remaining{}, provisional{}, elapsed{};
};
inline constexpr int platformer_memory_receipt_pin=1+platformer_players;
inline constexpr int platformer_permit_pin=platformer_memory_receipt_pin+1;
inline constexpr int platformer_memory_order_pin=platformer_permit_pin+1;
inline constexpr int platformer_clock_pin=platformer_memory_order_pin+1;
inline constexpr int platformer_status_pin=platformer_clock_pin+1;
}
