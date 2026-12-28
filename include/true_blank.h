#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace nodus::true_blank {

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
