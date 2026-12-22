#pragma once
// Native game controls around the existing certified avatar-survival NN carrier.
#include "row_settings.h"
#include "walk_world.h"
#include "house_map.h"

namespace studio::machines {
inline constexpr std::size_t avatar_candidates=8, avatar_features=16;
struct AvatarPolicySettings {
    std::string identity;
    double decision_seconds{.1},minimum_fire_distance{2.},maximum_fire_distance{12.};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HAVL"),1)&&w(identity)(decision_seconds)(minimum_fire_distance)(maximum_fire_distance).ok;
    }
};
struct AvatarCandidate {
    WalkCommand command{};
    std::array<double,avatar_features> observation{};
    bool eligible{};
};
std::array<AvatarCandidate,avatar_candidates> avatar_actions(const AvatarPolicySettings&,const ActorWalkObservation&,
    const std::vector<double>& map_state,double seconds_alive,double received_hits);
ITool* make_avatar_policy();
}
