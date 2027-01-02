#pragma once
#include "photo_desk.h"
#include "photo_order.h"

#include <string_view>

namespace studio::machines {
struct PhotoPatch {
    std::array<char,192> photo{}, layer{};
    std::array<char,16> side{};
    std::uint64_t sequence{}, image{};
    int key{}, x{}, y{};
};
struct PhotoVisualState { std::array<char,192> layer{}; std::int32_t key{}; };

inline std::string photo_file_name(std::string name, std::string_view side) {
    name += '.';
    name += side;
    for (char& c : name)
        if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') && c != '-' && c != '_') c = '.';
    return name;
}
inline std::string photo_layers(std::string name,std::string_view revision) {
    name += ".layers";
    if (!revision.empty()) { name += '-'; name += revision; }
    return name;
}

struct PhotoCut {
    PhotoPatch patch;
    int width{}, height{};
};
struct FacePhotoShot {
    PhotoPrint print;
    std::vector<double> request;
    PhotoPatch patch;
    // Several disjoint pointer positions may be printed from the same exposure.
    std::vector<PhotoCut> cuts;
};
struct FacePhotoSettings {
    std::vector<FacePhotoShot> shots;
    std::string album, revision;
    double every{};              // seconds after which it takes them all again, 0: once
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("HFPT"), 6) || !w(std::uint64_t(shots.size())).ok) return false;
        for (const auto& shot : shots) w(shot.print)(shot.request)(shot.patch)(shot.cuts);
        return w(album)(revision)(every).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t tag{}, version{};
        std::uint64_t count{1};
        if (!r(tag)(version).ok || tag != house::magic("HFPT") || version < 1 || version > 6 ||
            (version >= 2 && !r(count).ok) || count == 0 || count > house::Reader::kMaxCount) return false;
        shots.resize(std::size_t(count));
        for (auto& shot : shots) {
            if (!r(shot.print)(shot.request).ok || (version >= 3 && !r(shot.patch).ok) ||
                (version >= 6 && !r(shot.cuts).ok)) return false;
            const auto order = decode_photo_order(shot.request);
            if (!order) return false;
            const auto area = order->window.value_or(PhotoWindow{0,0,order->width,order->height});
            for (const auto& cut : shot.cuts)
                if (!cut.patch.sequence || cut.width < 1 || cut.height < 1 ||
                    cut.patch.x < area.x || cut.patch.y < area.y ||
                    cut.patch.x > area.x + area.width - cut.width ||
                    cut.patch.y > area.y + area.height - cut.height) return false;
        }
        return (version < 4 || r(album)(revision).ok) && (version < 5 || r(every).ok) && every >= 0;
    }
};
}
