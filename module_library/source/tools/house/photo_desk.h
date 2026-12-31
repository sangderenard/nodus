#pragma once
// The Bright Studio's photo desk ("photo_desk"): the server on its small desk. Someone picks a machine of the house there
// and it sets the studio for a square-on photograph of it (studio_set.h): the machine's second drawing on the table or the
// floor, the camera before it, a key light on each side, the table out of the way of a machine too large for it. Then it
// orders the picture from the Phong raster (photo_order.h), which waits until the stands are where they were sent.
//
// Everything it does is asked for in words on its command pin; the desk's buttons send the same words:
//   next | prev | rack (the next rack) | side (another side of the same machine) | find <words of its name or title>
//   place (set it up) | shoot (set it up and take the picture) | shoot-fill (move the fill in front of the camera)
//   shoot-fill-floor (forward fill with the stage moved aside) | all (shoot every machine from here on) | clear
//   shoot-here (take a Spectral picture from the current player camera pose)
//   every (a wide picture from each placed camera, from where it now stands)
// `find`, `place`, `shoot` and `shoot-fill` may name the machine: "shoot compute_rack rear".
// Pins: 0 commands in (PhotoCommand), 1 stands out (WalkEdit poses: the walker's "edits" and the control desk's "moved
// parts"), 2 camera head out (F64 [7]: eye, direction, head; the camera rack's head pose), 3 photo order out, 4 photo in
// (PhotoTaken), 5 screen out (a pixel frame, 960 x 600), 6 print out (PhotoPrint: the finished picture, to the album).
// Pin 7 takes the latest player camera pose from the view rack.
// Pins 11 + 2k and 12 + 2k are camera k's (PhotoDeskSettings::cameras): its orders out to the spool on its Wi-Fi card
// (camera_spool.h) and its pictures back. The spool holds the orders, so one may be given while the camera is exposing.
#include "photo_order.h"
#include "row_settings.h"
#include "studio_set.h"

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

struct ITool;

namespace studio::machines {

struct PhotoCommand { std::array<char, 128> text{}; };

// A finished picture and what it is of. Its middle is the middle of the machine's side, and every pixel is `scale` metres
// of that side, seen from `distance` in front of it, so any control of the machine is at a known place in it. The image is the receiver's to destroy.
struct PhotoPrint {
    std::array<char, 192> name{}, title{};
    std::array<char, 16> side{};
    std::array<double, 3> middle{};
    double yaw{}, scale{}, distance{};
    std::uint64_t image{};                            // U8 [h, w, 3], top row first
};

struct WorkControl {
    std::string machine, label;
    std::array<double, 3> center{}, normal{};
    std::array<double, 2> half{};
    bool drag{};
    std::string identity;
};

// One side of a machine, or of a rack (the package's photo_subject lines).
struct PhotoSubject {
    std::string name, title, side;
    double yaw{};
    std::array<double, 3> middle{};
    std::array<double, 2> half{};
    std::array<double, 3> low{}, high{};
    std::vector<std::pair<std::uint32_t, std::uint32_t>> parts;
};
// A movable unit of the studio (studio_set lines): its pose number and where it was built.
struct PhotoUnit {
    std::string name;
    std::int32_t pose{};
    std::array<double, 3> at{};
    double yaw{};
};
// The floor cord of one of those units (studio_cord lines): the pose numbers of its two runs, and how it was laid.
struct PhotoCord {
    std::string unit;
    std::array<std::int32_t, 2> poses{};
    std::array<double, 3> anchor{}, foot{}, elbow{};
};
// A camera with a spool of its own: its place among the camera rack's heads and where it was built, or the carried one
// (`carried`), whose pictures are taken from the player's pose.
struct PhotoCamera {
    std::string name;
    std::int32_t head{};
    std::array<double, 3> eye{}, direction{0., 0., -1.};
    std::uint8_t carried{};
};
struct PhotoDeskSettings {
    std::vector<PhotoSubject> subjects;
    std::vector<PhotoUnit> units;
    std::vector<PhotoCord> cords;
    std::array<double, 13> room{};                    // photo_room: floor, ceiling, left, right, back, front, stage x z, table height width depth, aside x z
    std::array<double, 5> lens{};                     // photo_lens: shortest, longest, gate width, gate height, nearest
    std::int32_t head{};                              // the studio camera among the camera rack's heads
    std::array<double, 3> eye{}, direction{0., 0., -1.};   // and where that camera was built
    std::int64_t handheld{};                         // carried camera item, from 1
    std::vector<PhotoCamera> cameras;                // up to 8

    static constexpr std::uint32_t kMagic = house::magic("HPHD");
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, kMagic, !cameras.empty() ? 4 : handheld ? 3 : 2) || !w(std::uint64_t(subjects.size())).ok) return false;
        for (const auto& s : subjects) {
            w(s.name)(s.title)(s.side)(s.yaw)(s.middle)(s.half)(s.low)(s.high)(std::uint64_t(s.parts.size()));
            for (const auto& [first, count] : s.parts) w(first)(count);
        }
        w(std::uint64_t(units.size()));
        for (const auto& u : units) w(u.name)(u.pose)(u.at)(u.yaw);
        w(std::uint64_t(cords.size()));
        for (const auto& c : cords) w(c.unit)(c.poses)(c.anchor)(c.foot)(c.elbow);
        w(room)(lens)(head)(eye)(direction);
        if (handheld || !cameras.empty()) w(handheld);
        if (!cameras.empty()) {
            w(std::uint64_t(cameras.size()));
            for (const auto& c : cameras) w(c.name)(c.head)(c.eye)(c.direction)(c.carried);
        }
        return w.ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        PhotoDeskSettings s;
        std::uint64_t count{};
        std::uint32_t magic{}, version{};
        if (!r(magic)(version).ok || magic != kMagic || version < 2 || version > 4 ||
            !r(count).ok || count > house::Reader::kMaxCount) return false;
        s.subjects.resize(std::size_t(count));
        for (auto& x : s.subjects) {
            std::uint64_t runs{};
            if (!r(x.name)(x.title)(x.side)(x.yaw)(x.middle)(x.half)(x.low)(x.high)(runs).ok || runs > house::Reader::kMaxCount) return false;
            x.parts.resize(std::size_t(runs));
            for (auto& [first, n] : x.parts) r(first)(n);
        }
        if (!r(count).ok || count > house::Reader::kMaxCount) return false;
        s.units.resize(std::size_t(count));
        for (auto& u : s.units) r(u.name)(u.pose)(u.at)(u.yaw);
        if (!r(count).ok || count > house::Reader::kMaxCount) return false;
        s.cords.resize(std::size_t(count));
        for (auto& c : s.cords) r(c.unit)(c.poses)(c.anchor)(c.foot)(c.elbow);
        if (!r(s.room)(s.lens)(s.head)(s.eye)(s.direction).ok) return false;
        if (version == 3 && (!r(s.handheld).ok || s.handheld <= 0)) return false;
        if (version == 4) {
            if (!r(s.handheld)(count).ok || s.handheld < 0 || !count || count > 8) return false;
            s.cameras.resize(std::size_t(count));
            for (auto& c : s.cameras) r(c.name)(c.head)(c.eye)(c.direction)(c.carried);
            if (!r.ok) return false;
        }
        *this = std::move(s);
        return true;
    }
};
ITool* make_photo_desk();   // the row "photo_desk": settings = PhotoDeskSettings

// The album ("photo_album"): each print becomes a PNG file in the settings' folder,
// named after its machine and side, with what PhotoPrint says as the file's own text. A machine photographed again
// replaces its picture. Pin 0: prints in. Its table runs on its own (Free): the disk keeps nobody waiting.
struct PhotoAlbumSettings {
    std::string folder;
    std::vector<WorkControl> controls;
    std::string pose_revision;
    static constexpr std::uint32_t kMagic = house::magic("HPHA");
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        const unsigned version=pose_revision.empty()?(controls.empty()?1:2):3;
        if (!house::open_settings(w, kMagic, version) || !w(folder).ok) return false;
        if (version>=2) {
            w(std::uint64_t(controls.size()));
            for (const auto& c : controls) w(c.machine)(c.center)(c.normal)(c.half)(c.identity);
        }
        return version<3?w.ok:w(pose_revision).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t tag{}, version{};
        if (!r(tag)(version)(folder).ok || tag != kMagic || version < 1 || version > 3) return false;
        controls.clear();
        pose_revision.clear();
        if (version >= 2) {
            std::uint64_t count{};
            if (!r(count).ok || count > house::Reader::kMaxCount) return false;
            controls.resize(std::size_t(count));
            for (auto& c : controls) r(c.machine)(c.center)(c.normal)(c.half)(c.identity);
        }
        return version<3?r.ok:r(pose_revision).ok;
    }
};
ITool* make_photo_album();
}  // namespace studio::machines
