#pragma once
// The head's work view: V, standing before a rack, opens its photographs. The player can pan and zoom the view and
// use the controls from the same face geometry that the Automator uses. Two rows on the head's canvas: photo_shelf
// (house/photo_shelf.cpp) reads the album's pictures of what is in front, work_view (house/work_view.cpp) shows them.
#include "inventory.h"
#include "face_photo.h"
#include "photo_desk.h"
#include "row_settings.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace studio::machines {
using Spot = std::array<double, 3>;
inline double dot(const Spot& a, const Spot& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
inline Spot minus(const Spot& a, const Spot& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }

// Asked of the shelf: the pictures of what stands in front of this eye. It answers with a PhotoPrint each, top first, and
// then one without an image. Requests are answered in order, so the asker counts the endings.
struct PhotoAsk { Spot eye{}, direction{}; };
struct PhotoWorkPrint {
    PhotoPrint photo;
    std::uint64_t control_map{};  // U8 PNG metadata, owned by the shelf's receiver
};

// What the album says of a picture, enough to choose by.
struct PhotoFace {
    std::string name;
    Spot middle{};
    double yaw{}, width{}, height{};                  // degrees; metres
};
inline constexpr double work_reach = 2.5;
inline Spot face_out(double yaw) { const double a = yaw * std::numbers::pi / 180; return {std::sin(a), 0, std::cos(a)}; }
inline Spot face_right(double yaw) { const double a = yaw * std::numbers::pi / 180; return {std::cos(a), 0, -std::sin(a)}; }

// The pictures to work from, by index, top first: of the sides within reach in front of the eye, those on the side it looks at
// most squarely; a rack's one elevation only when none of its machines has a picture of its own. (The page's workPhotos.)
inline std::vector<std::size_t> work_faces(const std::vector<PhotoFace>& all, const PhotoAsk& ask) {
    std::vector<std::size_t> near;
    double best = -2, yaw = 0;
    for (std::size_t i = 0; i < all.size(); ++i) {
        const auto& p = all[i];
        const auto away = minus(ask.eye, p.middle), out = face_out(p.yaw);
        const double front = dot(away, out), aside = std::abs(dot(away, face_right(p.yaw)));
        if (!(front > 0 && front < work_reach && aside < p.width / 2 + .4)) continue;
        near.push_back(i);
        if (const double square = -dot(ask.direction, out); square > best) { best = square; yaw = p.yaw; }
    }
    std::erase_if(near, [&](std::size_t i) { return all[i].yaw != yaw; });
    std::vector<std::size_t> chosen;
    for (const auto i : near)
        if (std::none_of(near.begin(), near.end(), [&](std::size_t j) { return all[j].name.starts_with(all[i].name + "/"); })) chosen.push_back(i);
    std::stable_sort(chosen.begin(), chosen.end(), [&](std::size_t a, std::size_t b) { return all[a].middle[1] > all[b].middle[1]; });
    return chosen;
}

struct WorkBox { double x{}, y{}, w{}, h{}; };        // middle and half size, as shares of the picture
// Where a control is in a picture; none when it is not on that side or not in it. (The gateway's house_photos.place.)
inline std::optional<WorkBox> work_box(const PhotoPrint& print, int width, int height, const WorkControl& c) {
    const std::string name(print.name.data());
    if (c.machine != name && !c.machine.starts_with(name + "/")) return {};
    const auto out = face_out(print.yaw);
    if (dot(out, c.normal) < .98) return {};
    const auto away = minus(c.center, print.middle);
    const double scale = print.distance / (print.distance - dot(out, away)) / print.scale;
    const WorkBox box{.5 + dot(face_right(print.yaw), away) * scale / width, .5 - away[1] * scale / height, c.half[0] * scale / width, c.half[1] * scale / height};
    if (!(box.x >= 0 && box.x <= 1 && box.y >= 0 && box.y <= 1)) return {};
    return box;
}
// How far an eye looking along `direction` must turn to look at a place: right and down, in radians. (The page's pressAt.)
inline std::array<double, 2> turn_to(const Spot& eye, const Spot& direction, const Spot& place) {
    const auto to = minus(place, eye);
    const double length = std::sqrt(dot(to, to));
    if (!(length > 1e-6)) return {};
    const double turn = std::atan2(to[0], -to[2]) - std::atan2(direction[0], -direction[2]);
    return {std::atan2(std::sin(turn), std::cos(turn)), std::asin(std::clamp(direction[1], -1., 1.)) - std::asin(to[1] / length)};
}

struct WorkViewSettings {
    double sensitivity{.0022};                        // radians the player turns for one count of the mouse
    std::vector<WorkControl> controls;
    std::optional<WorkControl> readout;
    static constexpr std::uint32_t kMagic = house::magic("HWKV");
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        const bool named = std::any_of(controls.begin(), controls.end(), [](const auto& c) { return !c.identity.empty(); });
        if (!house::open_settings(w, kMagic, named ? 4u : readout ? 3u : 2u)) return false;
        w(sensitivity)(std::uint64_t(controls.size()));
        for (const auto& c : controls) {
            w(c.machine)(c.label)(c.center)(c.normal)(c.half)(std::uint8_t(c.drag));
            if (named) w(c.identity);
        }
        if (named) w(std::uint8_t(readout.has_value()));
        if (readout) w(readout->machine)(readout->center)(readout->normal)(readout->half);
        return w.ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t tag{}, version{};
        std::uint64_t count{};
        if (!r(tag)(version).ok || tag != kMagic || version < 1 || version > 4 ||
            !r(sensitivity)(count).ok || count > house::Reader::kMaxCount || !(sensitivity > 0)) return false;
        controls.clear();
        for (; count && r.ok; --count) {
            WorkControl c;
            r(c.machine)(c.label)(c.center)(c.normal)(c.half);
            std::uint8_t drag{};
            if (version >= 2) r(drag);
            if (version >= 4) r(c.identity);
            if (drag > 1) return false;
            c.drag = drag != 0;
            controls.push_back(std::move(c));
        }
        readout.reset();
        std::uint8_t has_readout = version == 3;
        if (version >= 4) r(has_readout);
        if (has_readout > 1) return false;
        if (has_readout) {
            auto& screen = readout.emplace();
            r(screen.machine)(screen.center)(screen.normal)(screen.half);
        }
        return r.ok;
    }
};
ITool* make_photo_shelf();
ITool* make_work_view();
}  // namespace studio::machines
