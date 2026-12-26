#pragma once
// The hotbar: an actor's ten slots, drawn along the bottom of each picture that passes. It asks the inventory for that
// actor's slots when its link comes up and draws its strip only when they change, or the picture's size does; a passing
// picture is written over in place. The items' names and pictures are its settings: it reads no file.
//  pin 0 picture in, 1 slots in (HotbarSlots), 2 link up (int32), 3 picture out, 4 slots watched out (int64, the actor from 1).
#include "inventory.h"
#include "row_settings.h"

#include <cstdint>
#include <string>
#include <vector>

namespace studio::machines {
struct HotbarSettings {
    std::int64_t actor{1};                            // whose slots, from 1
    std::uint32_t width{}, height{};                  // each picture's
    std::vector<std::string> names;                   // one an item
    std::vector<std::int32_t> picture;                // one an item: which picture; -1 none
    std::vector<std::uint8_t> rgba;                   // the pictures, one after the other, top row first
    static constexpr std::uint32_t kMagic = house::magic("HHBR");
    std::size_t picture_bytes() const { return std::size_t(width) * height * 4; }
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, kMagic, 1)) return false;
        w(actor)(width)(height)(picture)(rgba)(std::uint64_t(names.size()));
        for (const auto& n : names) w(n);
        return w.ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint64_t count{};
        if (!house::open_settings(r, kMagic, 1) || !r(actor)(width)(height)(picture)(rgba)(count).ok || actor < 1 ||
            width > 1024 || height > 1024 || count != picture.size()) return false;
        names.assign(std::size_t(count), {});
        for (auto& n : names) r(n);
        const auto pictures = picture_bytes() ? rgba.size() / picture_bytes() : 0;
        for (const auto p : picture) if (p < -1 || (p >= 0 && std::size_t(p) >= pictures)) return false;
        return r.ok;
    }
};
ITool* make_hotbar();
}  // namespace studio::machines
