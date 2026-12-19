#pragma once
// The Living Map inventory: who holds each item, what is fitted in each seat, each player's hotbar and the workbench.
// It owns that table. Orders in, receipts out; the shell's own changes (a restored game, a new workpiece, a fitted
// card) arrive as edits; the whole table leaves on its state wire whenever it changes.
//  pin 0 orders in (InventoryOrder), 1 receipts out (InventoryReceipt), 2 edits in (InventoryEdit),
//  3 load in (int64 tensor, the state layout below), 4 state out (int64 tensor).
// State layout: items, actors, width, then held_by, installed, output_released, tool, requires_tool, tool_wear
// (one per item each), selected (one per actor), slots (actors × width), workbench (one).
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {
struct InventoryOrder { std::int64_t ticket{}, actor{}, action{}, target{}; };
struct InventoryReceipt { std::int64_t ticket{}, result{}; };
enum class InventoryField : std::uint32_t {
    held_by, installed, output_released, tool, requires_tool, tool_wear, selected, slots, workbench, count
};
inline constexpr const char* inventory_field_names[]{
    "held_by","installed","output_released","tool","requires_tool","tool_wear","selected","slots","workbench"};
struct InventoryEdit {
    enum Kind : std::uint32_t {
        set,             // field[index] = value
        append,          // a new item with revision `text`, released for pickup
        revision,        // item `index` now carries revision `text`
        mount_revision,  // seat `index` now takes revision `text`
    };
    Kind kind{set};
    InventoryField field{};
    std::int64_t index{}, value{};
    std::array<char,128> text{};
};
struct InventoryKnob { std::size_t board{}; int plate{-1}; bool requires_revised_plate{}; std::string revision; };
struct InventoryMount { std::vector<std::size_t> boards; std::optional<std::size_t> plate; std::size_t variant_plate{}; };
struct InventoryConfig {
    std::size_t width{}, actors{};
    std::map<std::size_t,std::vector<std::size_t>> release, rack_mounts, harness_plates;
    std::map<std::size_t,std::size_t> bench_parent, cover_of_fastener, panel_cover;
    std::vector<std::string> revisions;
    std::vector<bool> output_items, workpieces, fixed_bins, portable;
    std::map<std::size_t,InventoryMount> mounts;
    std::map<std::size_t,std::string> mount_revisions;
    std::map<std::size_t,InventoryKnob> knobs;
    std::map<std::size_t,std::optional<std::size_t>> covers;
    std::map<std::size_t,std::string> override_sockets, override_cards;
};
// The row "inventory", made with no arguments: its InventoryConfig is its saved settings (row_settings.h).
ITool* make_inventory();
} // namespace studio::machines
