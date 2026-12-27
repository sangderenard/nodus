#pragma once
// The Bright Studio's lamp levels ("studio_lights"): each photographic lamp's dial, in stops, and what its house circuit
// delivers, as the light each gives. A press of a dial goes to the next stop, and from full round to off.
// Pins: 0 dial orders in (StudioLampOrder), 1 circuit levels in (house power's "light levels": U8 text, a line each,
// "<group>" <level>), 2 lamp levels out (the light board's "emitter light levels": U8 text, a line each,
// "<group>" "<profile>" <gain>), 3 rack levels in (the photo rack's switches and sync, as pin 1). Nothing arrives, nothing is sent: each lamp's level leaves once at the start, then only
// when one changes.
// Pin 4 publishes the graph tick, its duration, and each Fresnel's supply RMS, fader level and rated light gain
// to the photo rack's dimmer and filament chips. It uses the switched circuit feed and excludes flash heads.
#include "row_settings.h"

#include <cstdint>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {

struct StudioLampOrder {
    std::int32_t lamp{}, step{};      // step 0: a press; else so many stops up or down
};
struct StudioLamp {
    std::string group, profile;       // the light it is (emissive_light)
    double full{}, level{};           // its light at the top of the dial, and the level it starts at (0..1)
};
struct StudioLightsSettings {
    std::vector<StudioLamp> lamps;
    static constexpr std::uint32_t kMagic = house::magic("HSTL");
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, kMagic, 1) || !w(std::uint64_t(lamps.size())).ok) return false;
        for (const auto& l : lamps) w(l.group)(l.profile)(l.full)(l.level);
        return w.ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint64_t count{};
        if (!house::open_settings(r, kMagic, 1) || !r(count).ok || count > 4096) return false;
        std::vector<StudioLamp> read(std::size_t(count), StudioLamp{});
        for (auto& l : read) r(l.group)(l.profile)(l.full)(l.level);
        if (!r.ok) return false;
        lamps = std::move(read);
        return true;
    }
};
ITool* make_studio_lights();   // the row "studio_lights": settings = StudioLightsSettings
}  // namespace studio::machines
