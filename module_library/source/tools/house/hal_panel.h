#pragma once
// The HAL source panel's frame multiplexer and the Resident's NN input board on the other end of its DB-25.
#include "row_settings.h"

#include <array>
#include <cstdint>

struct ITool;

namespace studio::machines {
struct HalSource {
    std::uint64_t sequence{}, resource{};
    std::array<double,6> values{};
    std::uint32_t width{}, height{};
    int channel{};
};
struct HalLampPins { int key{}; std::array<double,3> values{}; };
struct HalPacket { std::uint64_t revision{}; int count{}; std::array<HalSource,5> frames{}; };
// The panel's supply: its rack and the Resident's are powered, the DB-25 is seated, the NN card is in its socket.
struct HalSupply {
    std::uint8_t powered{}, connected{}, socket{}, reserved{};
    bool operator==(const HalSupply&) const = default;
};
// The panel's state for the shell's view: its revision, the NN mode, the selected sources in order, which sources
// hold a frame, and its seven lamps.
struct HalStatus {
    std::uint64_t revision{};
    std::int32_t enabled{}, count{};
    std::array<std::int32_t,5> order{};
    std::array<std::uint64_t,5> sequence{};
    std::array<std::array<double,3>,7> pins{};
    bool operator==(const HalStatus&) const = default;
};
// Lamp encodings by key: -1 no lamp, 0 RGB, 1 HSL.
using HalLampModes = std::array<std::int8_t,7>;
// Multiplexer pins: 0 keys (int64: 0-6 the panel's keys, 7-10 a still of mixer feed 0-3), 1 video (a pixel frame: the
// Resident's camera), 2-5 sources (HalSource), 6 DB-25 out (HalPacket), 7 lamp pins (HalLampPins),
// 8 supply in (HalSupply), 9 status out (HalStatus), 10 key lamps out (a U8 tensor of "key" active r g b lines, for the Phong
// raster row: each key's lamp, active only when the panel is powered and the key is selected), 11 still order out
// (StillOrder, over HAL's RJ45 to the Phong renderer's still spool), 12 still result in (StillResult), 13 still in (the
// still's BMP bytes), 14 the same ordered supply stream to the HAL model service (HalSupply; enabled by settings).
// NN input pins: 0 DB-25 in (HalPacket), 1 supply in (HalSupply), 2 the packet out to the Resident's learning card.
// The row "hal_mux"; settings: each lamp's encoding (HalLampModes) and the seven lamps' initial pins.
ITool* make_hal_mux();
// The multiplexer's settings in its own format (magic 'HHMX', version 1): each lamp's encoding and its initial pins.
struct HalMuxSettings {
    HalLampModes lamps{-1,-1,-1,-1,-1,-1,-1};
    std::array<std::array<double,3>,7> pins{};
    bool model_supply{};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HHMX"),model_supply?2:1) && w(lamps)(pins).ok &&
               (!model_supply || w(std::uint8_t(1)).ok);
    }
};
// The row "hal_receiver", no settings.
ITool* make_hal_receiver();
} // namespace studio::machines
