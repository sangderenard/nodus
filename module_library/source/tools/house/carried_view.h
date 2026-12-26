#pragma once
// The head's page of everything the player carries: I opens and closes it, a click takes a thing into the hand. Its
// settings are the hotbar's (hotbar.h): whose things, and the items' names and pictures.
//  pins 0-4 and 6-10 as lay_view_between has them, 5 belongings in (inventory.h), 11 inventory order out, 12 link up in.
#include "hotbar.h"

namespace studio::machines {
// What one actor carries, from the inventory's belongings record: things that look the same are one kind.
struct CarriedKind {
    std::int64_t look{}, item{}, slot{}, count{};     // the authored item it looks like, the one to take, its slot or 0; from 1
    bool held{};
    bool operator==(const CarriedKind&) const = default;
};
inline std::vector<CarriedKind> carried_kinds(const std::vector<std::int64_t>& v, std::int64_t actor) {
    std::vector<CarriedKind> kinds;
    if (v.size() < inventory_belongings || actor < 1 || actor > v[0] || v[1] < 0 || v[2] < 0) return kinds;
    const auto actors = std::size_t(v[0]), width = std::size_t(v[1]), first = inventory_belongings + actors * (1 + width);
    if (v.size() != first + std::size_t(v[2]) * 3) return kinds;
    const auto chosen = v[inventory_belongings + std::size_t(actor - 1)];
    const auto* slots = &v[inventory_belongings + actors] + std::size_t(actor - 1) * width;
    for (auto at = first; at < v.size(); at += 3) {
        if (v[at] != actor) continue;
        std::int64_t slot = 0;
        for (std::size_t k = 0; k < width; ++k) if (slots[k] == v[at + 1]) slot = std::int64_t(k) + 1;
        std::size_t k = 0;
        while (k < kinds.size() && kinds[k].look != v[at + 2]) ++k;
        if (k == kinds.size()) kinds.push_back({v[at + 2], v[at + 1], 0, 0, false});
        auto& kind = kinds[k];
        ++kind.count;
        if (slot && (!kind.slot || slot == chosen)) { kind.item = v[at + 1]; kind.slot = slot; kind.held = slot == chosen; }
    }
    return kinds;
}
ITool* make_carried_view();
}  // namespace studio::machines
