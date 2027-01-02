#pragma once
// A photograph ordered from the Phong raster: which machine stands in the studio, from where it is seen, and what must
// already stand in its place before the shutter opens. Crosses as one F64 tensor (encode/decode); the picture returns as
// a PhotoTaken with the order's ticket.
//
// The machine is a second drawing of the placements in `parts`, each where its own pose has it now and then carried by
// `subject`; the machine itself stays in its rack. It is drawn, and casts, until another order names other parts or none.
// The stands are the house's own moving parts: the picture is drawn with each where `stands` puts it, so it is never of a
// set still on its way.
#include "render_mixer.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace studio::machines {

struct PhotoWindow {
    int x{}, y{}, width{}, height{}; // top-left coordinates in the full sensor
    bool operator==(const PhotoWindow&) const = default;
};

struct PhotoOrder {
    std::uint64_t ticket{};
    int width{}, height{};                                        // both 0: set the machine up, take no picture
    std::array<double, 3> eye{}, direction{0., 0., -1.}, up{0., 1., 0.};
    double vertical_fov{};                                        // degrees
    double ev{};
    // The closed studio: only the lamps inside this box (its least corner, its greatest) light the picture, as with the
    // curtain drawn. All zeros: every lamp of the house, the sun and the sky.
    std::array<double, 6> studio{};
    std::array<double, 16> subject{};                             // column order, like WalkEdit's
    std::vector<std::pair<std::uint32_t, std::uint32_t>> parts;   // runs of the property's instance records: first, count
    std::vector<std::pair<int, std::array<double, 16>>> stands;   // pose number, matrix
    bool underlight_off{};                                      // optional end word, on the requested floor shot
    bool player_view{};
    int player_quality{};                                      // 0 uses the commissioned test settings
    std::optional<PhotoWindow> window;
    bool studio_phong{}; // latched at the desk, before an order can wait in the camera's spool
    RenderJob job{RenderJob::studio_photograph};               // whose it is, for the renderer's mixer (render_mixer.h)
};

struct PlayerPhotoPose {
    std::array<double, 3> eye{}, direction{};
    double vertical_fov{}, aspect{};
    bool operator==(const PlayerPhotoPose&) const = default;
};

struct PlayerCameraMenu {
    std::uint8_t open{}, quality{1}, busy{}, studio_phong{};
    bool operator==(const PlayerCameraMenu&) const = default;
};
static_assert(sizeof(PlayerCameraMenu) == 4);

// The picture: U8 [height, width, 3], top row first, sRGB; no tensor when it could not be taken.
struct PhotoTaken { std::uint64_t ticket{}, image{}; };
static_assert(sizeof(PhotoTaken) == 16);

inline constexpr double photo_order_mark = 1346914640.;           // "PHOO" + 1, version 2
inline constexpr int photo_largest = 8192;
// An order of this one number is no order: the shutter is still held. The renderer takes a photograph in parts, and where no live
// picture is asked for, only what comes in lets it go on.
inline constexpr double photo_held = 0.;
inline constexpr int raster_photo_order_pin = 49;  // the Phong raster's ports: the orders in, PhotoTaken out
inline constexpr int raster_photo_pin = 50;
// Then the monitors: port raster_panel_pin + k takes the picture of the package's k-th panel_screen line (a pixel frame,
// U8 [h, w, 4], top row first). The line ends with whose picture it is, for the house builder's cables.
inline constexpr int raster_panel_pin = 51, raster_panel_count = 8;
inline constexpr int raster_cable_meter_pin = raster_panel_pin + raster_panel_count;
// The machines' claims on their own spaces (confine_claim.h).
inline constexpr int raster_claim_pin = raster_cable_meter_pin + 1;
inline constexpr int raster_studio_order_pin = raster_claim_pin + 1;
inline constexpr int raster_studio_image_pin = raster_studio_order_pin + 1;
inline constexpr std::size_t photo_head = 39;

inline std::vector<double> encode_photo_order(const PhotoOrder& o) {
    std::vector<double> out{photo_order_mark, double(o.ticket), double(o.width), double(o.height)};
    for (const auto* v : {&o.eye, &o.direction, &o.up}) out.insert(out.end(), v->begin(), v->end());
    out.insert(out.end(), {o.vertical_fov, o.ev});
    out.insert(out.end(), o.studio.begin(), o.studio.end());
    out.insert(out.end(), o.subject.begin(), o.subject.end());
    out.insert(out.end(), {double(o.parts.size()), double(o.stands.size())});
    for (const auto& [first, count] : o.parts) out.insert(out.end(), {double(first), double(count)});
    for (const auto& [pose, matrix] : o.stands) {
        out.push_back(double(pose));
        out.insert(out.end(), matrix.begin(), matrix.end());
    }
    if (o.player_view) out.push_back(2. + o.player_quality);
    else if (o.underlight_off) out.push_back(1.);
    if (o.window) {
        const auto& w = *o.window;
        out.insert(out.end(), {5., double(w.x), double(w.y), double(w.width), double(w.height)});
    }
    if (o.job != RenderJob::studio_photograph) out.push_back(10. + double(o.job));
    if (o.studio_phong) out.push_back(-1.); // negative, outside all previous suffixes
    return out;
}

inline std::optional<PhotoOrder> decode_photo_order(std::span<const double> in) {
    if (in.size() < photo_head || in[0] != photo_order_mark) return {};
    for (const double v : in) if (!std::isfinite(v)) return {};
    const auto whole = [](double v, double most) { return v >= 0. && v <= most && v == std::floor(v); };
    PhotoOrder o;
    if (!whole(in[1], 9e15) || !whole(in[2], photo_largest) || !whole(in[3], photo_largest) || (in[2] == 0.) != (in[3] == 0.)) return {};
    o.ticket = std::uint64_t(in[1]); o.width = int(in[2]); o.height = int(in[3]);
    std::size_t at = 4;
    for (auto* v : {&o.eye, &o.direction, &o.up}) for (double& x : *v) x = in[at++];
    o.vertical_fov = in[at++]; o.ev = in[at++];
    for (double& x : o.studio) x = in[at++];
    for (double& x : o.subject) x = in[at++];
    if (o.width && !(o.vertical_fov > 0. && o.vertical_fov < 175.)) return {};
    if (!whole(in[at], 1e6) || !whole(in[at + 1], 1e4)) return {};
    const auto parts = std::size_t(in[at]), stands = std::size_t(in[at + 1]);
    at += 2;
    const auto end = at + 2 * parts + 17 * stands;
    if (end > in.size()) return {};
    auto extra = in.subspan(end);
    if (!extra.empty() && extra.back() == -1.) {
        o.studio_phong = true;
        extra = extra.first(extra.size() - 1);
    }
    if (!extra.empty() && whole(extra.front(), 4.) && extra.front() >= 1.) {
        o.underlight_off = extra.front() == 1.;
        o.player_view = extra.front() >= 2.;
        if (o.player_view) o.player_quality = int(extra.front()) - 2;
        extra = extra.subspan(1);
    }
    if (!extra.empty() && whole(extra.back(), 9. + double(render_jobs.size())) && extra.back() >= 10. && (extra.size() == 1 || extra.size() == 6)) {
        o.job = RenderJob(int(extra.back()) - 10);
        extra = extra.first(extra.size() - 1);
    }
    if (!extra.empty()) {
        if (extra.size() != 5 || extra[0] != 5. || o.player_view ||
            !whole(extra[1], o.width) || !whole(extra[2], o.height) ||
            !whole(extra[3], o.width - extra[1]) || !whole(extra[4], o.height - extra[2]) ||
            extra[3] == 0. || extra[4] == 0.) return {};
        o.window = PhotoWindow{int(extra[1]), int(extra[2]), int(extra[3]), int(extra[4])};
    }
    for (std::size_t i = 0; i < parts; ++i, at += 2) {
        if (!whole(in[at], 4e9) || !whole(in[at + 1], 4e9) || in[at + 1] == 0.) return {};
        o.parts.emplace_back(std::uint32_t(in[at]), std::uint32_t(in[at + 1]));
    }
    for (std::size_t i = 0; i < stands; ++i) {
        if (!whole(in[at], 1e9)) return {};
        auto& stand = o.stands.emplace_back(int(in[at++]), std::array<double, 16>{});
        for (double& x : stand.second) x = in[at++];
    }
    return o;
}

}  // namespace studio::machines
