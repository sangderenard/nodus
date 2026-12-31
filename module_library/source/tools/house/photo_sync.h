#pragma once
// The Bright Studio's photo rack ("photo_sync"): the sync and the switches of the photographic lamps.
// The photo desk's shutter goes through it. An order fires the flash heads whose outputs are on, waits until their light has
// reached the renderer, passes on, and the heads rest again when its picture is back. A flash head at rest gives its
// modelling light. TEST fires them without a picture.
// Pins: 0 photo order in, 1 photo order out (F64 tensor), 2 photo in, 3 photo out (PhotoTaken), 4 controls in
// (PhotoRackPress), 5 lamp levels out (studio_lights "rack levels": U8 text, a line each, "<group>" <level>), sent once at
// the start and then only when one changes. Pins 0 to 3 are the first camera's; camera k after it has the same four at
// 6 + 4 (k - 1). Every camera's order fires the same heads, and they rest when no camera has an order out.
#include "photo_order.h"
#include "row_settings.h"

#include <cstdint>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {

struct PhotoRackPress {
    enum : std::int32_t { lamp, output, test };
    std::int32_t kind{}, index{};
};
struct PhotoRackLamp {
    std::string group;
    std::int32_t output{};            // the sync output that fires it, from 1; 0 for a lamp that only burns
    std::uint8_t on{1};               // its switch
};
struct PhotoSyncSettings {
    std::vector<PhotoRackLamp> lamps;
    std::vector<std::uint8_t> outputs;    // each sync output's toggle
    std::int32_t settle{12};              // runs from the flash to the picture
    double rest{.5};                      // a flash head's modelling light, of its dial
    std::int32_t cameras{1};              // 1 to 8
    static constexpr std::uint32_t kMagic = house::magic("HPSY");
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, kMagic, cameras > 1 ? 2 : 1) || !w(settle)(rest)(std::uint64_t(lamps.size()))(std::uint64_t(outputs.size())).ok) return false;
        for (const auto& l : lamps) w(l.group)(l.output)(l.on);
        for (const auto o : outputs) w(o);
        if (cameras > 1) w(cameras);
        return w.ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        PhotoSyncSettings read;
        std::uint64_t lamp_count{}, output_count{};
        std::uint32_t magic{}, version{};
        if (!r(magic)(version).ok || magic != kMagic || (version != 1 && version != 2) || !r(read.settle)(read.rest)(lamp_count)(output_count).ok ||
            lamp_count > 4096 || output_count > 64 || read.settle < 0 || !(read.rest >= 0. && read.rest <= 1.)) return false;
        read.lamps.resize(std::size_t(lamp_count));
        read.outputs.resize(std::size_t(output_count));
        for (auto& l : read.lamps) r(l.group)(l.output)(l.on);
        for (auto& o : read.outputs) r(o);
        if (version == 2) r(read.cameras);
        if (!r.ok || read.cameras < 1 || read.cameras > 8) return false;
        *this = std::move(read);
        return true;
    }
};
ITool* make_photo_sync();   // the row "photo_sync": settings = PhotoSyncSettings
}  // namespace studio::machines
