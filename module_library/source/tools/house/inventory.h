#pragma once
// The Living Map inventory: who holds each item, what is fitted in each seat, each player's hotbar and the workbench.
// It owns that table. Orders in, receipts out; the shell's own changes (a restored game, a new workpiece, a fitted
// card) arrive as edits; the whole table leaves on its state wire whenever it changes.
//  pin 0 orders in (InventoryOrder), 1 receipts out (InventoryReceipt), 2 edits in (InventoryEdit),
//  3 load in (int64 tensor, the state layout below), 4 state out (int64 tensor), 5 the same state out for the part poses
//  (a second copy; the inventory_poses row's pin 0).
// State layout: items, actors, width, then held_by, installed, output_released, tool, requires_tool, tool_wear
// (one per item each), selected (one per actor), slots (actors × width), workbench (one).
#include "row_settings.h"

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
        append,          // a new item with revision `text`, released for pickup; `text` may be "<revision>\t<unit code>":
                         // the item then carries the unit code of the part it is (manufacture.py: make:model:...:SN<n>)
        revision,        // item `index` now carries revision `text`
        mount_revision,  // seat `index` now takes revision `text`
    };
    Kind kind{set};
    InventoryField field{};
    std::int64_t index{}, value{};
    std::array<char,256> text{};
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
    // What each field holds when the row starts, in InventoryField order (each the field's size): the tool kinds, what
    // is fitted at the start. Empty: every field starts at zero.
    std::vector<std::vector<std::int64_t>> initial;
};

// The config's saved form (magic 'INVT', version 2): counts, then plain values, then the starting fields. The row's
// own format, for whoever lays the row; the row reads it back in inventory.cpp.
namespace inventory_format {
using U64 = std::uint64_t;
inline void put(house::Writer& w, std::size_t v) { w(U64(v)); }
inline void put(house::Writer& w, const std::vector<std::size_t>& v) { w(U64(v.size())); for (const auto e : v) put(w,e); }
inline void put(house::Writer& w, const std::vector<bool>& v) { w(U64(v.size())); for (const bool e : v) w(std::uint8_t(e ? 1 : 0)); }
inline void put(house::Writer& w, const std::string& s) { w(s); }
inline void put(house::Writer& w, const std::vector<std::string>& v) { w(U64(v.size())); for (const auto& e : v) w(e); }
inline void put(house::Writer& w, const std::optional<std::size_t>& v) { w(std::uint8_t(v ? 1 : 0))(U64(v.value_or(0))); }
inline void put(house::Writer& w, const InventoryKnob& k) {
    w(U64(k.board))(std::int32_t(k.plate))(std::uint8_t(k.requires_revised_plate ? 1 : 0))(k.revision);
}
inline void put(house::Writer& w, const InventoryMount& m) {
    put(w,m.boards);
    put(w,m.plate);
    put(w,m.variant_plate);
}
template <class V> void put(house::Writer& w, const std::map<std::size_t,V>& m) {
    w(U64(m.size()));
    for (const auto& [k,v] : m) { put(w,k); put(w,v); }
}
inline bool save(const InventoryConfig& c, OutputArchive& out) {
    house::Writer w{out};
    if (!house::open_settings(w, house::magic("INVT"), 2)) return false;
    put(w,c.width); put(w,c.actors);
    put(w,c.release); put(w,c.rack_mounts); put(w,c.harness_plates);
    put(w,c.bench_parent); put(w,c.cover_of_fastener); put(w,c.panel_cover);
    put(w,c.revisions);
    put(w,c.output_items); put(w,c.workpieces); put(w,c.fixed_bins); put(w,c.portable);
    put(w,c.mounts); put(w,c.mount_revisions); put(w,c.knobs); put(w,c.covers);
    put(w,c.override_sockets); put(w,c.override_cards);
    w(U64(c.initial.size()));
    for (const auto& field : c.initial) w(field);
    return w.ok;
}
} // namespace inventory_format

// The row "inventory", made with no arguments: its InventoryConfig is its saved settings (row_settings.h).
ITool* make_inventory();
} // namespace studio::machines
