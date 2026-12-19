#pragma once
// The garden's irrigation: the sprinkler programmer, its water meter and the beds' soil water. Built in the machine
// target: it reads only its pins and writes only its wires.
//
// The simulation is the one the shell used to step, unchanged; only where its inputs come from and where its
// results go changed:
//   - its time is its room's clock, on a wire from the house clock, stepped a quarter second at a time;
//   - the rain is the heavens' clouds' weather, on a wire;
//   - the soil cards in the wheelbarrow are asked on cables (the bed's soil selector out, the card's capacity,
//     infiltration and drain back), as a quarter-second's question each;
//   - the game's hands (the meter's valve, sprinkler cards, soil assignments) and the beds' rims (how much water a
//     bed's walls hold above its soil, which the shovel changes) arrive as orders on a wire;
//   - everything it knows goes out as one state on a wire, which the shell takes off its port to show and to save.
#include "row_settings.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {

struct IrrigationModel {
    struct Slot { int pose{}, region{}; };
    struct Profile { double capacity{}, infiltration{}, drain{}; };
    struct SoilCard {
        int region{};
        std::string profile{"loam"}, board;
        std::optional<Profile> programmed;
    };
    struct Region {
        double nozzle{}, area{}, phase{}, soil{}, surface{}, applied{}, runoff{}, flow{}, pressure{};
        bool waiting{};
    };
    std::vector<Slot> slots;
    std::vector<SoilCard> soil_cards;
    std::map<std::string,Profile> profiles;
    std::map<int,Region> regions;
    std::map<int,double> rim;                 // litres a bed holds above its soil before it overflows
    double regulated{}, minimum{}, rating{}, coefficient{};
    double clock{}, remainder{}, flow{}, pressure{}, total{}, rain_mm_h{};
    int waiting{};
    bool open{true};
    bool save_due{};                          // the shell writes the save file when it sees this
    std::uint64_t answered{};                 // the newest order applied
    const Profile& profile(int region) const;
    // The row's settings as it saves them (magic 'HGIR'): the one definition, used by the row and by the house build.
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("HGIR"), 1)) return false;
        w(slots)(regulated)(minimum)(rating)(coefficient)(clock)(remainder)(flow)(pressure)(total)(rain_mm_h)(waiting)(open);
        w(std::uint64_t(soil_cards.size()));
        for (const auto& card : soil_cards)
            w(card.region)(card.profile)(card.board)(card.programmed.has_value())(card.programmed.value_or(Profile{}));
        w(std::uint64_t(profiles.size()));
        for (const auto& [name, p] : profiles) w(name)(p);
        w(std::uint64_t(regions.size()));
        for (const auto& [number, r] : regions) w(number)(r);
        w(std::uint64_t(rim.size()));
        for (const auto& [number, litres] : rim) w(number)(litres);
        return w.ok;
    }
};

struct IrrigationOrder {
    enum Kind : int { open, exchange, run, soil, rim };
    int kind{}, slot{}, region{};
    double value{};
    char profile[24]{};
    std::uint64_t ticket{};
};

// Its pins: 0 room clock, 1 orders, 2 weather (SkyWeather), 3 state (IrrigationModel*, the shell owns it), then four
// for each soil card that has a board, in the cards' order: its soil selector out, then capacity, infiltration and
// drain in (one-value f64 tensors).
// The row "garden_irrigation", made with no arguments: its IrrigationModel (slots, soil cards, profiles, regions, rims,
// supply figures) is its saved setting.
ITool* make_garden_irrigation();

}
