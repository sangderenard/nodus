#pragma once
// The wall press ("wall_press"): what the Room editor tool does with a wall of the house. With the tool in the hand, a pull
// of the trigger aimed at a wall within reach starts it outward, and a use starts it back in; either one while a wall moves
// stops it, and so does putting the tool away. Whoever holds the tool may be at this house's window or in a browser. Where the wall may go is the Room edit card's answer, asked through the card's
// asker (card_asker.h), one question at a time. The row moves the wall's parts (WalkEdit poses, to the walker) and tells the
// ground what the wall's outer face pressed (GroundOrder::press_wall), when the house has a ground.
//
// How far each wall stands from where it was built is the row's own state, saved with its settings; when a house is loaded
// the parts are sent their places again.
//
// Pins: 0 use ray in (InventoryPickupRay), 1 unclaimed use out (the same ray, when it was not for a wall), 2 trigger in
// (AdmittedFire), 3 unclaimed fire out, 4 hands in (ActorHand: what each actor has in the hand), 5 aim in
// (InventoryPickupRay: where the player here looks from, and what is in the way), 6 ask out (CardAsk), 7 answer in (CardAnswer),
// 8 walker edits out (WalkEdit), 9 ground order out (GroundOrder), 10 actor use in (ActorUseRay: a use of any other
// player's), 11 actor unclaimed use out, 12 occupants in (the House Map's state: a wall waits for whoever is in its way).
#include "row_settings.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {

// A part of the house that goes with a wall.
struct WallPressMember {
    enum Mode : std::int32_t {
        moves,      // as the wall does
        stretches,  // a slab that ends at the wall: it follows the wall there, and stays where it is at the anchor
        berm,       // the lawn's edge, put away while the raised soil shows
    };
    std::int32_t pose{}, mode{};
    double anchor{};
};
// One wall (wall_press_target, wall_press_soil and wall_press_member lines), and where it stands now.
struct WallPressWall {
    std::string key, label;
    std::int32_t axis{}, sign{1};                     // outward is `sign` along the axis, 0 x or 2 z
    double plane{};                                   // its inner face as built
    std::array<double, 3> low{}, high{};              // its box as built
    double inward{}, forward{};                       // how far it may go each way
    double speed{}, soil_start{}, cavity{}, saved_heave{}, area{};
    std::array<double, 4> lawn{};                     // left, right, back, front: where its soil rises with no ground
    std::vector<WallPressMember> members;
    // State.
    double moved{};                                   // outward from where it was built
    double heave{}, frontier{};                       // the soil it raised (m3), and up to where, by the card
    double told{};                                    // how far out the ground was told that it stands
};
struct WallPressSettings {
    std::int64_t tool{-1};                            // the Room editor among the inventory's parts
    double grade{};                                   // the level of the lawn; a wall whose foot is lower stands in soil
    std::vector<std::int32_t> tiles;                  // the 8 x 6 poses of the raised soil
    std::vector<WallPressWall> walls;

    static constexpr std::uint32_t kMagic = house::magic("HWPR");
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, kMagic, 1)) return false;
        w(tool)(grade)(tiles)(std::uint64_t(walls.size()));
        for (const auto& x : walls)
            w(x.key)(x.label)(x.axis)(x.sign)(x.plane)(x.low)(x.high)(x.inward)(x.forward)(x.speed)(x.soil_start)(x.cavity)
             (x.saved_heave)(x.area)(x.lawn)(x.members)(x.moved)(x.heave)(x.frontier)(x.told);
        return w.ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        WallPressSettings s;
        std::uint64_t count{};
        if (!house::open_settings(r, kMagic, 1) || !r(s.tool)(s.grade)(s.tiles)(count).ok || count > 4096) return false;
        s.walls.resize(std::size_t(count));
        for (auto& x : s.walls) {
            r(x.key)(x.label)(x.axis)(x.sign)(x.plane)(x.low)(x.high)(x.inward)(x.forward)(x.speed)(x.soil_start)(x.cavity)
             (x.saved_heave)(x.area)(x.lawn)(x.members)(x.moved)(x.heave)(x.frontier)(x.told);
            if (!r.ok || (x.axis != 0 && x.axis != 2) || (x.sign != 1 && x.sign != -1)) return false;
        }
        *this = std::move(s);
        return true;
    }
};
ITool* make_wall_press();   // the row "wall_press": settings = WallPressSettings

}  // namespace studio::machines
