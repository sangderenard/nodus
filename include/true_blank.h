#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace nodus::true_blank {

enum class Board : std::uint32_t { terminal = 1, narrator, safe, cabinet };

inline constexpr std::uint32_t starting_cents = 20'000;
// First listing from engine_toy/house_stock.py FORMS. This starter has one listing.
inline constexpr std::string_view stock_key = "pine-stud-2x4x8";
inline constexpr std::uint32_t stock_cents = 420;

enum class CoverLocation : std::uint8_t { cabinet, hand, inventory };
struct CoverPose {
    std::string_view name;
    CoverLocation location;
    float lift_fraction;
};
inline constexpr std::array cover_poses{
    CoverPose{"bolted", CoverLocation::cabinet, 0.f},
    CoverPose{"sliding up", CoverLocation::cabinet, .5f},
    CoverPose{"lifted clear", CoverLocation::hand, 1.f},
    CoverPose{"stowed", CoverLocation::inventory, 1.f},
};

}
