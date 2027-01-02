#pragma once
#include "house_build.h"
#include "house/photo_desk.h"

namespace house_build {
inline void read_photo_set(HouseBuild& h, studio::machines::PhotoDeskSettings& desk) {
    const auto invalid = [&](const std::string& what) { return std::runtime_error("The photo desk's " + what + " is missing or invalid"); };
    for (auto& line : h.lines_of("studio_set")) {
        auto& u = desk.units.emplace_back();
        line >> std::quoted(u.name) >> u.pose;
        for (double& x : u.at) line >> x;
        if (!(line >> u.yaw) || u.pose <= 0) throw invalid("studio unit " + u.name);
    }
    const auto numbers = [&](const char* key, auto& values) {
        auto lines = h.lines_of(key);
        if (lines.size() != 1) throw invalid(key);
        for (double& x : values) lines.front() >> x;
        if (!lines.front()) throw invalid(key);
    };
    numbers("photo_room", desk.room);
    numbers("photo_lens", desk.lens);
    if (desk.units.empty()) throw invalid("studio");
    for (auto& line : h.lines_of("studio_cord")) {
        auto& c = desk.cords.emplace_back();
        line >> std::quoted(c.unit) >> c.poses[0] >> c.poses[1];
        for (auto* v : {&c.anchor, &c.foot, &c.elbow}) for (double& x : *v) line >> x;
        if (!line || c.poses[0] <= 0 || c.poses[1] <= 0) throw invalid("cord of " + c.unit);
    }
}
}  // namespace house_build
