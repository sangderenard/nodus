#pragma once
// The places of the walkable map whose base-shader spheres the house takes for itself.
//
// The list is a text file, one place a line, in the order they are taken:
//   place <ticket> <room> <x> <y> <z>
// The point is the eye, in world metres, and the ticket names the picture's folder, places/place-<ticket>, in the
// recorder's directory. Blank lines and lines starting with # are passed over. With no list there is nothing to take.
//
// A set may also come on a pin (map_places.h): the map's own choice. It replaces the set before it, and the pictures of
// places an earlier map chose for itself, which nothing names any more, go: there is one set of those, never two.
#include "vcr_capture.h"
#include "row_settings.h"

namespace studio::machines {
struct PanoramaPlacesSettings {
    std::string list;                 // UTF-8 path, read once as the row loads
    std::string directory;            // the recorder's directory (VcrSettings::directory)
    std::uint32_t width{2048};        // twice the height
    bool timed{};
    std::int32_t longitude_minutes{};  // local solar time relative to UTC
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HPPL"),timed?2:1) && w(list)(directory)(width).ok &&
            (!timed || w(longitude_minutes).ok);
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t tag{},version{};
        if (!r(tag)(version).ok || tag!=house::magic("HPPL") || version<1 || version>2) return false;
        timed=version==2;
        return r(list)(directory)(width).ok && (!timed || r(longitude_minutes).ok) &&
            longitude_minutes>=-720 && longitude_minutes<=720 &&
            !list.empty() && !directory.empty() && width>=4 && width<=8192 && width%4==0;
    }
};
// Pin 0 asks for one place at a time (PanoramaRequest); pin 1 takes its receipt (PanoramaReceipt); pin 2 takes a set.
ITool* make_panorama_places();
}
