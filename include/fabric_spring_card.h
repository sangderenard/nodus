#pragma once
// The fabric spring card: the batched spring sheets and ropes (turing spring.network.batched) as one stateful table.
// The row source is module_library/source/tools/fabric_spring_state.cpp. Nothing here reaches a library, a registry or a
// pipeline: the card's state lives in its table's object (include/table_object.h), the spring law is the table's
// cpu_fabric_dispatch row in object mode (include/cpu_fabric_dispatch_tool.h), and commands and answers are tensors on
// the row's two ports.
//
// The card's table, as the house lays it (tools/house_build/build_walk.cpp):
//   power board | flow_loop | fabric_spring_state | flow_break (spring_done) | flow_if (spring_ask) | spring law | flow_end | flow_end
// A pass takes at most one command from port 0 "command" and carries it to its answer on port 1 "answer", the loop going
// round the law once per substep:
//   begin    committed position and velocity -> working (position, velocity)
//   prepare  the substep dt column, the contact columns from the working position, the neighbour gather
//   (law)    the table's cpu_fabric_dispatch row: buffers 0..23 in, next_position and next_velocity out
//   feedback finite check of the law's outputs, then next -> working;  a failed check keeps the committed state
//   commit   working -> committed position and velocity
// Commands (F64 tensors, as the row has always taken them): [8,256,38] the configuration (answer: the committed
// positions); rank 0 {dt} a tick; [6,6144] a tick with its rails (row 0 holds dt, rows 1..5 the anchor and the four rest
// offsets, NaN where a column keeps its value); [2] {1, 0|1} freeze, {3, n} substeps, {4, ms} accepted and ignored (the
// CPU law has no adaptive target), {5, y} floor; [6] {2, y, min x, max x, min z, max z} the tabletop.
// Every answer is the committed positions, F64 [8,256,3]. A refused command has no answer.
#include "tool_api.h"

#include <array>
#include <cstdint>
#include <string>

namespace nodus::gpu {

constexpr int kFabricNetworks = 8, kFabricNodes = 256, kFabricAxes = 3, kFabricFields = 38;
constexpr int kFabricNodeSlots = kFabricNetworks * kFabricNodes, kFabricBatch = kFabricNodeSlots * kFabricAxes;

// The row's settings as it saves them (magic "FSR1", version 2): the one definition of the format, used by the row
// (module_library/source/tools/fabric_spring_state.cpp) and by whoever lays the row (the house build) without making it.
struct FabricSpringRowSettings {
    std::string id;
    bool serialize(OutputArchive& out) const {
        auto u32 = [&](std::uint32_t v) { return out.write(&v, sizeof(v)); };
        return u32(0x31525346) && u32(2) && u32(static_cast<std::uint32_t>(id.size())) && (id.empty() || out.write(id.data(), id.size()));
    }
};

// The law's 26 buffers, in its order (inputs 0..23, outputs 24 and 25): each the name of a float64[kFabricBatch] field
// of the card's class. The same list the law row's `columns` setting takes.
inline constexpr std::array<const char*, 26> kFabricLawColumns{
    "anchor", "contact_enabled", "contact_height", "drag", "dt", "edge_mask_0", "edge_mask_1", "edge_mask_2", "edge_mask_3",
    "acceleration", "inverse_mass", "neighbor_0", "neighbor_1", "neighbor_2", "neighbor_3", "occupied", "pinned", "position",
    "rest_0", "rest_1", "rest_2", "rest_3", "stiffness", "velocity", "next_position", "next_velocity"};

// The card's table class: the fields of its rows, after the class line and the power board's fields. The row's state.
inline std::string fabric_spring_class_fields() {
    const std::string lanes = std::to_string(kFabricBatch);
    std::string text;
    for (const auto* name : kFabricLawColumns) text += std::string("field ") + name + " float64 " + lanes + "\n";
    text += "field committed_position float64 " + lanes + "\n";
    text += "field committed_velocity float64 " + lanes + "\n";
    text += "field neighbor_table uint32 " + std::to_string(kFabricNodeSlots * 4) + "\n";
    text += "field contact float64 8\n";             // floor on, floor y, table on, table y, min x, max x, min z, max z
    text += "field fabric_ids uint64 " + std::to_string(kFabricNetworks) + "\n";
    text += "field slice_dt float64 1\nfield tick_dt float64 1\nfield max_dt float64 1\n";
    text += "field substeps int64 1\nfield steps_left int64 1\nfield ready int64 1\nfield frozen int64 1\nfield phase int64 1\n";
    text += "field frame uint64 1\nfield publish int64 1\n";
    text += "field spring_done float64 1\nfield spring_ask float64 1\n";   // the table's flow rows read these two
    return text;
}

}  // namespace nodus::gpu
