#pragma once
// The Living Map inventory: who holds each item, what is fitted in each seat, each player's hotbar and the workbench.
// It owns that table. Orders in, receipts out; the shell's own changes (a restored game, a new workpiece, a fitted
// card) arrive as edits; the whole table leaves on its state wire whenever it changes.
//  pin 0 orders in (InventoryOrder), 1 receipts out (InventoryReceipt), 2 edits in (InventoryEdit),
//  3 load in (int64 tensor, the state layout below), 4 state out (int64 tensor), 5 the same state out for the part poses
//  (a second copy with pickup visibility appended; the inventory_poses row's pin 0), 6 aimed pickup in,
//  7 unclaimed use out (the same ray returned for doors and curtains), 8 lift key held by pickup actor (uint8),
//  15 hands out (ActorHand: each actor's at the start, and one when it changes), 16 unclaimed fire out
//  (AdmittedFire: a pull that fired nothing, for the tool in that actor's hand),
//  17 whose slots are watched in (int64: the actor from 1; 0 nobody), 18 those slots out (HotbarSlots: when asked for, and
//  each time they change; nothing while nobody watches),
//  19 belongings out (int64 tensor, every actor's slots and what they carry, at the start and when it changes; layout at
//  inventory_belongings), 20 ticketed fixed service in (InventoryServiceOrder, using the admitted walker ray).
// State layout: items, actors, width, then held_by, installed, output_released, tool, requires_tool, tool_wear
// (one per item each), selected (one per actor), slots (actors × width), workbench (one).
#include "row_settings.h"
#include "actor_access.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {
struct InventoryOrder { std::int64_t ticket{}; ActorAccess actor{}; std::int64_t action{}, target{}; };
static_assert(sizeof(InventoryOrder)==32);
struct InventoryReceipt { std::int64_t ticket{}, result{}; };
// The orders that others than the table's own shell send: a slot chosen (target: the slot, from 0), and everything the
// actor carries put back where it is kept (a visitor who leaves).
// A carried item taken into the hand (target: the item, from 0) comes into a slot if it has none.
inline constexpr std::int64_t inventory_use = 1, inventory_choose = 2, inventory_hold = 5, inventory_put_back = 10,
                              inventory_tell = 11;   // the belongings record told again, to a reader that has just come
inline constexpr std::int64_t inventory_spawn = 12, inventory_drop = 13, inventory_save = 14, inventory_catalogue = 15;
inline constexpr std::int64_t inventory_catalogue_packet = -1;
// The belongings record: actors, width, carried; the chosen slot of each actor, from 1; the item in each slot (actors x
// width), from 1; then for each carried item its actor, its number and the authored item it looks like, all from 1.
inline constexpr std::size_t inventory_belongings = 3;
// What one actor has in the hand: the item, from 1; 0 nothing. `here` is 1 for the player at this house's own window, whose
// uses arrive without an actor (InventoryPickupRay); every other actor's name theirs (ActorUseRay).
struct ActorHand { std::uint64_t actor{}; std::int64_t item{}; std::uint64_t here{}; };
// One actor's slots, for a picture of them: the actor and the chosen slot from 1, and in each slot the authored item it
// looks like, from 1 (a manufactured unit looks like the item it was made as); 0 nothing.
struct HotbarSlots {
    std::int64_t actor{}, selected{};
    std::array<std::int64_t,10> shown{};
    bool operator==(const HotbarSlots&) const = default;
};
// Carry stock counts without changing the native hotbar packet's width.
// Ordinary items still send their original positive profile number.
inline constexpr std::int64_t hotbar_stock_flag = std::int64_t{1} << 62;
inline std::int64_t hotbar_stock(std::int64_t profile, std::uint32_t count) {
    return hotbar_stock_flag | (std::int64_t(count) << 30) | profile;
}
inline std::int64_t hotbar_profile(std::int64_t entry) {
    return entry & hotbar_stock_flag ? entry & ((std::int64_t{1} << 30) - 1) : entry;
}
inline std::string hotbar_stock_label(std::int64_t entry) {
    return entry & hotbar_stock_flag ? std::to_string(std::uint32_t((entry ^ hotbar_stock_flag) >> 30)) : std::string{};
}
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
        release,         // a manufactured unit for authored output profile `index`; same revision/unit text as append
        stock_used,      // the percentage used from the placed pile at item `index`, 0 through 100
        stock_quantity,  // number of interchangeable units in the carried item at index
    };
    Kind kind{set};
    InventoryField field{};
    std::int64_t index{}, value{};
    std::array<char,256> text{};
};
// The walker's eye and aimed ray at the moment the player asks to collect an output. The walker's colliders
// and cabinet doors bound the ray's reach. The inventory chooses an available unit at an authored pickup profile.
struct InventoryPickupRay {
    static constexpr double max_reach = 1.65;
    std::array<double,3> eye{}, direction{};
    double reach{};
    std::int32_t blocked_pose{-1};
};
struct InventoryServiceOrder { InventoryOrder order; InventoryPickupRay ray; };
static_assert(sizeof(InventoryServiceOrder)==96);
// The actor-aware native use wire preserves the old ray layout and explicitly carries the map's
// admitted custody slot. The previous fixed-width local wires remain valid when loading older houses.
struct ActorUseRay {
    InventoryPickupRay ray{};
    ActorAccess actor{};
};
static_assert(sizeof(ActorUseRay)==72);
// A control selected in the rack photograph. The Automator resolves the
// fitted part identity and checks reach using the player's live aim feed.
struct PhotoControlUse {
    std::array<char, 192> identity{};
    std::int32_t steps{};
};
// Every actor's hand, as a machine that works by the tool held has heard of it.
class ActorHands {
public:
    void hear(const ActorHand& hand) {
        if (hand.here) here_ = hand.actor;
        items_[hand.actor] = hand.item;
    }
    std::int64_t of(std::uint64_t actor) const {
        const auto found = items_.find(actor);
        return found == items_.end() ? 0 : found->second;
    }
    std::optional<std::uint64_t> here() const { return here_; }
    std::int64_t mine() const { return here_ ? of(*here_) : 0; }
private:
    std::map<std::uint64_t,std::int64_t> items_;
    std::optional<std::uint64_t> here_;
};
struct InventoryPickupTarget {
    std::int32_t pose{-1};
    std::array<double,3> center{}, normal{};
    double radius{};
};
struct InventoryPlacement {
    std::uint32_t catalogue{};
    std::array<double,3> half{}, origin{};
};
struct InventoryStockPile {
    std::int32_t first_pose{};
    std::uint8_t layers{}, used{};
};
struct InventoryPlacementBounds {
    double min_x{}, max_x{}, min_z{}, max_z{};
};
struct InventoryDefinition {
    std::string id, revision, title;
};
struct InventoryKnob { std::size_t board{}; int plate{-1}; bool requires_revised_plate{}; std::string revision; };
struct InventoryMount { std::vector<std::size_t> boards; std::optional<std::size_t> plate; std::size_t variant_plate{}; };
// Authored fictional game pickups. The inventory owns the loaded state of
// each individual pistol, independently of its current custodian.
struct InventoryGameItem {
    std::string kind, mode;
    std::uint8_t loaded{};
};
inline bool valid_game_item(const InventoryGameItem& item) {
    const bool specific = item.kind == "pistol" || item.kind == "case" || item.kind == "slug";
    return (specific || item.kind == "primer" || item.kind == "filler") &&
        specific == !item.mode.empty() && item.mode.size() < 32 &&
        item.mode.find('\0') == std::string::npos && item.loaded <= 1 &&
        (!item.loaded || item.kind == "pistol");
}
struct InventoryConfig {
    std::size_t width{}, actors{};
    std::map<std::size_t,std::vector<std::size_t>> release, rack_mounts, harness_plates;
    std::map<std::size_t,std::size_t> bench_parent, cover_of_fastener, panel_cover;
    std::vector<std::string> revisions;
    std::vector<bool> output_items, workpieces, fixed_bins, portable;
    std::map<std::size_t,InventoryPickupTarget> pickup_targets;
    // Grants belong to authored profiles. A fabricated unit inherits only
    // the grants on its recorded profile. An unknown profile has no grants.
    enum GuestAction : std::size_t { pickup=1, hold=2, fire=4 };
    std::vector<std::size_t> guest_actions;
    std::size_t pickup_actor{};
    std::optional<std::size_t> lift_key;
    std::map<std::size_t,InventoryGameItem> game_items;
    std::uint64_t next_game_shot{1};
    bool attributed_shots{true}; // old saved shot wires keep their original packet width
    // The unit code and the authored pickup profile (index + 1, zero when none) for each manufactured item.
    std::vector<std::string> unit_codes;
    std::vector<std::size_t> pickup_profiles;
    std::map<std::size_t,InventoryMount> mounts;
    std::map<std::size_t,std::string> mount_revisions;
    std::map<std::size_t,InventoryKnob> knobs;
    std::map<std::size_t,std::optional<std::size_t>> covers;
    // Fixed cover seat -> exact delivered wrench revision. Fasteners use the cover's existing release list.
    std::map<std::size_t,std::string> fixed_service;
    std::map<std::size_t,std::string> override_sockets, override_cards;
    std::map<std::size_t,InventoryPlacement> developer;
    std::map<std::size_t,InventoryStockPile> stock_piles;
    std::vector<InventoryDefinition> catalogue;
    bool shared_catalogue{};
    InventoryPlacementBounds placement_floor;
    std::vector<InventoryPlacementBounds> placement_obstacles;
    // What each field holds when the row starts, in InventoryField order (each the field's size): the tool kinds, what
    // is fitted at the start. Empty: every field starts at zero.
    std::vector<std::vector<std::int64_t>> initial;
};

inline bool inventory_service_revision(const std::string& revision) {
    return !revision.empty() && revision.size() < InventoryEdit{}.text.size()-2 &&
        revision.find_first_of("\0\t\r\n", 0, 4) == std::string::npos;
}

// The config's saved form (magic 'INVT', version 8 or 10 with authored placement and stock): counts, then plain values, then the starting fields. The row's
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
inline void put(house::Writer& w, const InventoryPickupTarget& t) {
    w(t.pose)(t.center)(t.normal)(t.radius);
}
inline void put(house::Writer& w, const InventoryGameItem& item) {
    w(item.kind)(item.mode)(item.loaded);
}
inline void put(house::Writer& w, const InventoryPlacement& item) {
    w(item.catalogue)(item.half)(item.origin);
}
inline void put(house::Writer& w, const InventoryStockPile& pile) {
    w(pile.first_pose)(pile.layers)(pile.used);
}
inline void put(house::Writer& w, const InventoryPlacementBounds& b) {
    w(b.min_x)(b.max_x)(b.min_z)(b.max_z);
}
template <class V> void put(house::Writer& w, const std::map<std::size_t,V>& m) {
    w(U64(m.size()));
    for (const auto& [k,v] : m) { put(w,k); put(w,v); }
}
inline bool save(const InventoryConfig& c, OutputArchive& out) {
    house::Writer w{out};
    const bool extended = !c.developer.empty() || !c.catalogue.empty() || !c.stock_piles.empty();
    if (!house::open_settings(w, house::magic("INVT"), extended ? 10 : c.fixed_service.empty() ? 7 : 8)) return false;
    put(w,c.width); put(w,c.actors);
    put(w,c.release); put(w,c.rack_mounts); put(w,c.harness_plates);
    put(w,c.bench_parent); put(w,c.cover_of_fastener); put(w,c.panel_cover);
    put(w,c.revisions);
    put(w,c.output_items); put(w,c.workpieces); put(w,c.fixed_bins); put(w,c.portable);
    put(w,c.mounts); put(w,c.mount_revisions); put(w,c.knobs); put(w,c.covers);
    put(w,c.override_sockets); put(w,c.override_cards);
    w(U64(c.initial.size()));
    for (const auto& field : c.initial) w(field);
    put(w,c.pickup_targets);
    put(w,c.pickup_actor);
    put(w,c.unit_codes);
    put(w,c.pickup_profiles);
    put(w,c.lift_key);
    put(w,c.game_items);
    w(c.next_game_shot);
    w(std::uint8_t(c.attributed_shots));
    put(w,c.guest_actions);
    if (extended || !c.fixed_service.empty()) put(w,c.fixed_service);
    if (extended) {
        put(w,c.developer);
        put(w,c.placement_floor);
        w(U64(c.placement_obstacles.size()));
        for (const auto& b : c.placement_obstacles) put(w,b);
        w(std::uint8_t(c.shared_catalogue))(U64(c.catalogue.size()));
        for (const auto& item : c.catalogue) w(item.id)(item.revision)(item.title);
        put(w,c.stock_piles);
    }
    return w.ok;
}
} // namespace inventory_format

// The row "inventory", made with no arguments: its InventoryConfig is its saved settings (row_settings.h).
ITool* make_inventory();
} // namespace studio::machines
