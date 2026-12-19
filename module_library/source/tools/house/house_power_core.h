#pragma once
// The house's power: the house's own simulation below its pad-mount transformer on the estate backbone. Built in the
// machine target: it reads only its pins and writes only its wires.
//
// The simulation is the house power model the shell used to step (its compiled kernels, panels, feeders, breakers,
// room transformers and rack strips), unchanged; only where its inputs come from and where its results go changed:
//   - its time is its room's clock, on a wire from the house clock;
//   - its utility supply is the backbone's volts at the house transformer's secondary (240 V, so 120 V a leg), on a
//     wire, and it sends the backbone what it draws there as a Norton pair (its real and reactive power at those volts);
//   - the game's hands (breakers, the transfer switch, cards, the meter) arrive as orders on a wire;
//   - its compiled kernels are law rows of their own in its table, not called from here; everything it knows is fields
//     of the table's object (listed in house_power_core.cpp), which the readers take to show and to save.
#include "board_timing_card.h"
#include "estate_backbone.h"

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

struct ITool;

namespace studio::machines {

struct HousePowerModel {
    using Columns = std::map<std::string,double,std::less<>>;
    enum class Supply : int { utility=-1, off=0, battery=1 };
    struct Feeder {
        std::string id, label, panel;
        Supply source;
        // false: the panel has its own transformer on the estate backbone and
        // no blade on the house transfer switch; its source stays utility.
        bool switched{true};
        double loop_ohm{}, amps{}, drop_v{};
        std::string gauge, insulation;
        double length_m{};
    };
    struct Panel {
        std::string label;
        double rating{};
        bool closed{true}, tripped{}, service_only{};
    };
    enum class Protection { none, breaker, outlet };
    struct Reading { double watts{},amps{},volts{},vars{},ohms{-1.},residual{}; bool trip{}; };
    struct Breaker {
        std::string id, label, panel, room, card, feeder;
        bool closed{true}, tripped{}, card_installed{};
        double rating{}, meter_w{}, card_w{}, volts{}, amps{};
        Protection protection{};
        bool ground_open{};
        double leakage_a{}, card_var{}, active_a{}, reactive_a{};
        double outlet_v() const { return ground_open ? 0. : volts; }
        bool outlet_open() const { return ground_open && protection==Protection::outlet; }
    };
    struct Transformer {
        std::string id, room, branch, card;
        double rated_v{}, rated_a{}, efficiency{}, primary_v{}, primary_w{};
        double secondary_v{}, secondary_a{}, load_ohm{}, work_fraction{}, field_bytes{};
        bool card_installed{}, timing{};
    };
    // A compiled law's column schema. The law is not called from here: it is a row of its own (the CPU law row) in the
    // power machine's table, over the table object's fields named by these columns (see house_power_core.cpp).
    struct Kernel {
        std::vector<std::string> inputs, outputs;
    };
    struct Rack {
        struct Outlet {
            int index{};
            std::string owner;
            double admittance{}, volts{};
            bool connected{true};
        };
        std::string id, branch;
        Columns columns;
        std::vector<Outlet> outlets;
        double wall_w{};
    };

    std::map<std::string,Kernel,std::less<>> kernels;
    Columns state;
    std::map<std::string,Panel> panels;
    std::vector<Feeder> feeders;
    std::vector<Breaker> branches;
    std::vector<Transformer> transformers;
    std::vector<Rack> racks;
    std::map<std::string,std::string,std::less<>> light_branches;
    double crank_angle{};
    bool engine_ready{};
    double service_rating{200.};
    double grid_voltage{120.};
    double authored_pv_amps{};
    bool utility_closed{true}, transfer_closed{true};
    // A building under its own can on the estate backbone (the barn, the woodshop): its panel takes the can's
    // secondary straight through its cable. No house service: no meter, transfer switch, inverter or generator.
    bool building{};
    // the utility side's reactive draw at the last step (var), which the backbone's Norton carries
    double utility_var{};
    // where the game's meter is held (a breaker or its outlet, and the pickup's offset) and what it reads there
    struct Probe { int index{-1}; bool outlet{}; double offset{}; } probe;
    Reading probe_reading{};
    // bumped by every step and every order; `answered` is the newest order's ticket applied; `save_due` asks the
    // shell to write the save file from this state
    std::uint64_t revision{}, answered{};
    bool save_due{};

    double read(std::string_view column) const;
    Supply supply(const std::string& id) const;
    bool panel_closed(std::string_view panel) const;
    double branch_feed(const Breaker& branch) const;
    // the save file's text, and its restore
    std::string save_text() const;
    void restore(const std::string& text);
};

// An order from the game's hands, on the house power's order wire.
struct HousePowerOrder {
    enum Kind : std::int32_t {
        switch_branch, test_ground, reset_ground, set_leakage, adjust_reactive, select_supply, switch_transfer,
        switch_panel, swap_card, adjust_card, switch_utility, export_contract, cycle_generator, transformer_card,
        transformer_timing, sample_transformer, rack_connected, sunlight, generator, save, meter_probe
    };
    std::int32_t kind{}, index{}, index2{}, pad{};
    std::uint64_t ticket{};
    double value[8]{};
};

// The house's small generator card and the house power machine, on wires: the card's reading in, the run and
// demand back out to it.
struct GeneratorLinkReading { double rpm{}, crank_angle_deg{}, phase_v{}, line_v{}, frequency_hz{}, output_w{}, fuel_frac{}, running{}; };
struct GeneratorLinkRequest { double start{}, demand_w{}; };

// The power machine is a run of rows in one table, with the compiled laws as law rows (the CPU law row, object mode)
// among them and flow rows around the repeated ones; see the opening of house_power_core.cpp for the order and for
// the table object's fields. Every row's saved settings are the machine's structure (magic 'HPWR'). Rows, in order:
enum class PowerStage {
    in, detect_out, pre, supply_in, supply_out, transformer_in, transformer_out, branch_in, branch_room_in, branch_out,
    rack_in, rack_out, close, meter_out, probe_in, publish
};
// The row "house_power_<stage>" (house_power_in, house_power_detect_out, ...), made with no arguments.
ITool* make_house_power(PowerStage stage);
}
