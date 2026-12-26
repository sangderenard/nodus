#pragma once
// The hotbar's pictures (house/hotbar.h), drawn once at the lay. The package gives an item's picture as the pieces of the
// house's mesh it is made of (inventory/<n>.pir: PIR1, count, bounds, then first vertex, vertices, material, transform a
// piece). They are seen here as Phong's item image sees them (phong_raster.cpp, draw_image): the same corner, distance
// and angle; each material shows its base colour (pbr.f32), lit from over the eye, on a clear ground.
#include "house/hotbar.h"
#include "house_build.h"

#include <algorithm>
#include <iomanip>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <stdexcept>

namespace house_build {
namespace item_pictures {
using V = std::array<float, 3>;
inline float dot(const V& a, const V& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
inline V cross(const V& a, const V& b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
inline V minus(const V& a, const V& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
inline V unit(const V& a) { const float l = std::max(1e-12f, std::sqrt(dot(a, a))); return {a[0] / l, a[1] / l, a[2] / l}; }

template <class T> std::vector<T> file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) throw std::runtime_error("Cannot read " + path.string());
    std::vector<T> v(std::size_t(in.tellg()) / sizeof(T));
    in.seekg(0);
    if (!in.read(reinterpret_cast<char*>(v.data()), std::streamsize(v.size() * sizeof(T)))) throw std::runtime_error("Cannot read " + path.string());
    return v;
}

// One item, `width` by `height`, RGBA; drawn at twice that and averaged.
inline std::vector<std::uint8_t> draw(const std::vector<std::uint8_t>& pieces, const std::vector<float>& mesh, const std::vector<float>& materials, int width, int height) {
    constexpr std::size_t head = 32, piece = 76, stride = 16;
    std::uint32_t count{};
    if (pieces.size() < head || std::memcmp(pieces.data(), "PIR1", 4)) throw std::runtime_error("Invalid item picture");
    std::memcpy(&count, &pieces[4], 4);
    if (pieces.size() != head + piece * count) throw std::runtime_error("Incomplete item picture");
    float bounds[6];
    std::memcpy(bounds, &pieces[8], sizeof(bounds));
    const V low{bounds[0], bounds[1], bounds[2]}, high{bounds[3], bounds[4], bounds[5]}, span = minus(high, low);
    const V ahead = unit({-.7f, -.55f, -1.f}), right = unit(cross(ahead, {0, 1, 0})), up = cross(right, ahead), light = unit({.35f - ahead[0], 1.f - ahead[1], -ahead[2]});
    const float radius = std::max(.001f, std::sqrt(dot(span, span)) / 2);
    V eye{};
    for (int k = 0; k < 3; ++k) eye[k] = (low[k] + high[k]) / 2 - ahead[k] * 3 * radius;
    const int w = width * 2, h = height * 2;
    const float focal = float(h) / 2 / std::tan(21.f * 3.14159265f / 180.f);
    std::vector<float> nearest(std::size_t(w) * std::size_t(h), 0.f);   // one over the depth
    std::vector<V> colour(nearest.size());
    for (std::uint32_t p = 0; p < count; ++p) {
        std::uint32_t range[3];
        float m[16];
        std::memcpy(range, &pieces[head + piece * p], sizeof(range));
        std::memcpy(m, &pieces[head + piece * p + 12], sizeof(m));
        if (range[1] % 3 || (std::uint64_t(range[0]) + range[1]) * 6 > mesh.size()) throw std::runtime_error("Invalid piece of an item picture");
        V base{.5f, .5f, .5f};
        if ((std::size_t(range[2]) + 1) * stride <= materials.size()) std::copy_n(&materials[range[2] * stride], 3, base.begin());
        for (std::uint32_t t = 0; t < range[1]; t += 3) {
            V at[3], seen[3];
            for (int v = 0; v < 3; ++v) {
                const float* q = &mesh[(std::size_t(range[0]) + t + std::size_t(v)) * 6];
                for (int k = 0; k < 3; ++k) at[v][k] = m[k] * q[0] + m[4 + k] * q[1] + m[8 + k] * q[2] + m[12 + k];
                const V to = minus(at[v], eye);
                const float depth = std::max(1e-6f, dot(to, ahead));
                seen[v] = {float(w) / 2 + focal * dot(to, right) / depth, float(h) / 2 - focal * dot(to, up) / depth, 1 / depth};
            }
            V normal = unit(cross(minus(at[1], at[0]), minus(at[2], at[0])));
            if (dot(normal, minus(at[0], eye)) > 0) normal = {-normal[0], -normal[1], -normal[2]};
            const float lit = .3f + .9f * std::max(0.f, dot(normal, light));
            const float area = (seen[1][0] - seen[0][0]) * (seen[2][1] - seen[0][1]) - (seen[2][0] - seen[0][0]) * (seen[1][1] - seen[0][1]);
            if (!(std::abs(area) > 1e-9f)) continue;
            const auto edge = [&](int axis, bool most) {
                const auto [lo, hi] = std::minmax({seen[0][axis], seen[1][axis], seen[2][axis]});
                return int(std::clamp(most ? std::ceil(hi) : std::floor(lo), 0.f, float(axis ? h : w)));
            };
            for (int y = edge(1, false); y < edge(1, true); ++y)
                for (int x = edge(0, false); x < edge(0, true); ++x) {
                    const float px = float(x) + .5f, py = float(y) + .5f;
                    const auto share = [&](int a, int b) { return ((seen[b][0] - seen[a][0]) * (py - seen[a][1]) - (px - seen[a][0]) * (seen[b][1] - seen[a][1])) / area; };
                    const float s0 = share(1, 2), s1 = share(2, 0), s2 = share(0, 1);
                    if (s0 < 0 || s1 < 0 || s2 < 0) continue;
                    const float z = s0 * seen[0][2] + s1 * seen[1][2] + s2 * seen[2][2];
                    const auto i = std::size_t(y) * std::size_t(w) + std::size_t(x);
                    if (z > nearest[i]) { nearest[i] = z; colour[i] = {base[0] * lit, base[1] * lit, base[2] * lit}; }
                }
        }
    }
    std::vector<std::uint8_t> out(std::size_t(width) * std::size_t(height) * 4, 0);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            V sum{};
            int covered = 0;
            for (int s = 0; s < 4; ++s) {
                const auto i = std::size_t(y * 2 + s / 2) * std::size_t(w) + std::size_t(x * 2 + s % 2);
                if (nearest[i] > 0) { ++covered; for (int k = 0; k < 3; ++k) sum[k] += colour[i][k]; }
            }
            auto* q = &out[(std::size_t(y) * std::size_t(width) + std::size_t(x)) * 4];
            if (!covered) continue;
            for (int k = 0; k < 3; ++k) q[k] = std::uint8_t(std::lround(255 * std::pow(std::clamp(sum[k] / float(covered), 0.f, 1.f), 1 / 2.2f)));
            q[3] = std::uint8_t(covered * 255 / 4);
        }
    return out;
}
}  // namespace item_pictures

// The hotbar's settings for this house: the actor whose window it is on, every item's name, and its picture. Items that
// look the same share one. Drawn once a house: the head and the browser's page show the same.
inline const studio::machines::HotbarSettings& hotbar_settings(HouseBuild& h) {
    static std::map<std::filesystem::path, studio::machines::HotbarSettings> made;
    const auto [found, first] = made.try_emplace(h.package);
    auto& s = found->second;
    if (!first) return s;
    s.width = 96; s.height = 72;
    std::int64_t occupant = 0;
    for (auto& line : h.lines_of("map_occupant")) {
        std::string identity, room;
        bool local{};
        ++occupant;
        if (line >> std::quoted(identity) >> std::quoted(room) >> local && local) s.actor = occupant;
    }
    for (auto& line : h.lines_of("inventory_part")) {
        std::string identity, name;
        if (!(line >> std::quoted(identity) >> std::quoted(name))) throw std::runtime_error("Invalid inventory part");
        s.names.push_back(name);
    }
    s.picture.assign(s.names.size(), -1);
    const auto mesh = item_pictures::file<float>(h.packaged("geometry.f32")), materials = item_pictures::file<float>(h.packaged("pbr.f32"));
    std::map<std::vector<std::uint8_t>, std::int32_t> drawn;
    for (auto& line : h.lines_of("inventory_image")) {
        std::size_t item{};
        std::string name;
        if (!(line >> item >> std::quoted(name)) || item >= s.names.size()) throw std::runtime_error("Invalid inventory image");
        if (!name.ends_with(".pir")) continue;
        auto picture = item_pictures::draw(item_pictures::file<std::uint8_t>(h.packaged(name)), mesh, materials, int(s.width), int(s.height));
        const auto [at, fresh] = drawn.emplace(std::move(picture), std::int32_t(drawn.size()));
        if (fresh) s.rgba.insert(s.rgba.end(), at->first.begin(), at->first.end());
        s.picture[item] = at->second;
    }
    return s;
}

// The same for the browser's page, beside data-ports.json: items.json (each item's name and picture) and items.rgba.
inline void write_items(HouseBuild& h) {
    const auto& s = hotbar_settings(h);
    std::ofstream(h.home / "items.rgba", std::ios::binary | std::ios::trunc)
        .write(reinterpret_cast<const char*>(s.rgba.data()), std::streamsize(s.rgba.size()));
    std::ofstream out(h.home / "items.json", std::ios::trunc);
    out << "{\"width\":" << s.width << ",\"height\":" << s.height << ",\"items\":[";
    for (std::size_t i = 0; i < s.names.size(); ++i) out << (i ? "," : "") << '[' << std::quoted(s.names[i]) << ',' << s.picture[i] << ']';
    if (!(out << "]}\n")) throw std::runtime_error("Cannot write the items' names");
}
}  // namespace house_build
