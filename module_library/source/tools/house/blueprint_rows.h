#pragma once
// The Blueprint's LC fiber and DVI-D cable: the transmitter on the Blueprint's board, the receiver on Walk / Collide,
// and the DVI-D output and the ceiling projector's input.
#include "row_settings.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

struct ITool;

namespace studio::machines {
inline constexpr std::size_t blueprint_block_bytes = 4 * 1024 * 1024;
// The transmitter's front panel for the shell's view.
struct BlueprintStatus {
    std::int64_t channel{}, reference{}, wall{}, revision{};
    bool operator==(const BlueprintStatus&) const = default;
};
// Transmitter pins: 0 fiber out (u8 tensors: 'M' manifest, 'G' mesh block, 'S' slide block), 1 presses in (int64:
// 1, 2 channel; 3, 4 previous or next card; 5 publish a new revision; 6 wall), 2 status out (BlueprintStatus),
// 3, 4, 5 the map's manifest text, mesh and projection slide in (u8 tensors, from file rows; the newest of each), 6 status out again
// (BlueprintStatus, for the Blueprint's display row: house/blueprint_display.h).
// The row "blueprint_publish", made with no arguments; its setting is its card count (a BlueprintPublishSettings).
ITool* make_blueprint_publisher();
// The transmitter's settings in its own format (magic 'HBPB', version 1): the number of reference cards.
struct BlueprintPublishSettings {
    std::int64_t cards{};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HBPB"), 1) && w(cards).ok;
    }
};
// The row "blueprint_receive". Receiver pins: 0 fiber in, 1 every packet out to Walk / Collide's view, checked for kind and size; a bad packet
// goes out as an 'E' packet holding its reason, and the receiver stops.
ITool* make_blueprint_receiver();
// The rows "blueprint_video_tx" (output) and "blueprint_video_rx" (projector input). DVI-D output pins: 0 frame out, 1 frame in (u8 tensor; the newest waits). Projector input pins: 0 in, 1 frame out.
ITool* make_blueprint_video_out();
ITool* make_blueprint_video_in();
} // namespace studio::machines
