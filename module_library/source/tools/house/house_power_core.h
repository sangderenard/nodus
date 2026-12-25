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
#include "row_settings.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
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


// What a power machine's table must hold, and what its law rows run on: named by the rows' own code, so whoever lays the
// machine (the house build) takes them from here.
namespace house_power_layout {
inline constexpr const char* stage_names[] = {
    "house_power_in", "house_power_detect_out", "house_power_pre", "house_power_supply_in", "house_power_supply_out",
    "house_power_transformer_in", "house_power_transformer_out", "house_power_branch_in", "house_power_branch_room_in",
    "house_power_branch_out", "house_power_rack_in", "house_power_rack_out", "house_power_close", "house_power_meter_out",
    "house_power_probe_in", "house_power_publish"};

inline constexpr const char* extra_columns[] = {
    "dt", "mains_v", "utility_v", "load_w", "utility_load_w", "source", "selected_source", "transfer_utility_v",
    "transfer_utility_ohm", "battery_soc", "battery_soc_next", "utility_out_t", "utility_out_t_next", "ags_latch",
    "ags_latch_next", "gen_ok_t", "gen_ok_t_next", "utility_w", "source_w", "panel_v", "load_a",
    "actual_utility_branch_w", "utility_kwh", "utility_kwh_next", "export_kwh", "export_kwh_next", "export_credit",
    "credit_next", "bank_ocv", "bank_ocv_next", "room_amps", "room_trip", "secondary_v", "secondary_a",
    "secondary_load_ohm", "primary_w", "contract_active", "contract_rate", "contract_limit_a", "pv_available_a",
    "gen_rpm", "gen_v", "gen_line_v", "gen_hz", "gen_output_w", "gen_fuel", "engine_running", "gen_mode", "gen_run",
    "gen_demand_w", "detected_w", "detected_a", "detected_v", "inductive_var", "resistive_ohm", "imbalance_a",
    "ground_trip", "bank_charge_limit_a"};

inline constexpr const char* scalar_fields[] = {
    "power_utility_closed", "power_transfer_closed", "power_utility_var", "power_crank_angle", "power_engine_ready",
    "power_grid_voltage", "power_revision", "power_answered", "power_save_serial", "power_probe_index",
    "power_probe_outlet", "power_probe_offset", "power_probe_watts", "power_probe_amps", "power_probe_volts",
    "power_probe_vars", "power_probe_ohms", "power_probe_residual", "power_probe_trip", "power_started",
    "power_step_due", "power_step_dt", "power_pending_dt", "power_last_clock", "power_have_clock", "power_changed",
    "power_detect_pending", "power_detect_kind", "power_detect_branch", "power_detect_ticket", "power_house_side",
    "power_meter_due", "power_idx_transformer", "power_idx_branch", "power_idx_rack", "power_done_transformer",
    "power_done_branch", "power_done_rack"};

inline constexpr const char* branch_fields[] = {
    "branch_closed", "branch_tripped", "branch_card_installed", "branch_card_w", "branch_card_var", "branch_ground_open",
    "branch_leakage_a", "branch_volts", "branch_amps", "branch_active_a", "branch_reactive_a", "branch_room_trip"};
inline constexpr const char* feeder_fields[] = {"feeder_source", "feeder_amps", "feeder_drop_v", "feeder_pending"};
inline constexpr const char* panel_fields[] = {"panel_closed", "panel_tripped"};
inline constexpr const char* transformer_fields[] = {
    "transformer_card_installed", "transformer_timing", "transformer_work_fraction", "transformer_field_bytes",
    "transformer_primary_v", "transformer_primary_w", "transformer_secondary_v", "transformer_secondary_a",
    "transformer_load_ohm"};

// A kernel input a stage overrides for one call: the law's column is then the field "<kernel>.<input>".
struct Override { const char* kernel; const char* input; };
inline constexpr Override overrides[] = {
    {"supply", "utility_v"}, {"supply", "utility_ohm"}, {"supply", "bank_charge_limit_a"},
    {"transformer", "primary_v"}, {"transformer", "secondary_nominal_v"}, {"transformer", "secondary_limit_a"},
    {"transformer", "efficiency"}, {"transformer", "analog_amps"}, {"transformer", "work_fraction"},
    {"transformer", "field_bytes"}, {"transformer", "winding_card"},
    {"room", "room_v"}, {"room", "room_limit_a"}, {"room", "room_card"}, {"room", "room_meter_w"},
    {"room", "room_card_w"},
    {"gaussian-current-detector", "sense_v"}, {"gaussian-current-detector", "active_a"},
    {"gaussian-current-detector", "quadrature_a"}, {"gaussian-current-detector", "offset_sigma"},
    {"gaussian-current-detector", "line_a"}, {"gaussian-current-detector", "return_a"}};

inline constexpr const char* detector = "gaussian-current-detector";

// A law row's table fields, one per buffer: the kernel's inputs then its outputs. An input the stage overrides is the
// field "<kernel>.<input>"; the rack strip's inputs and outputs are all "rack_strip.<name>"; every other column is the
// field of its own name.
inline std::vector<std::string> law_columns(const HousePowerModel::Kernel& kernel, const std::string& id) {
    std::vector<std::string> columns;
    for (const auto& name : kernel.inputs) {
        bool overridden = id == "rack_strip";
        for (const auto& item : overrides) overridden = overridden || (id == item.kernel && name == item.input);
        columns.push_back(overridden ? id + "." + name : name);
    }
    for (const auto& name : kernel.outputs) columns.push_back(id == "rack_strip" ? id + "." + name : name);
    return columns;
}

// Every float64 field a machine of this structure needs, with its element count (counts of 0 are 1): the state's
// columns, the stages' own, the per-record arrays, the overrides and the rack strip's. The machine's table class
// declares exactly these (and its power board's `powered` and `boot`).
inline std::vector<std::pair<std::string, std::uint64_t>> fields(const HousePowerModel& m) {
    std::vector<std::pair<std::string, std::uint64_t>> out;
    std::set<std::string> seen;
    const auto add = [&](const std::string& name, std::uint64_t count) {
        if (seen.insert(name).second) out.emplace_back(name, count ? count : 1);
    };
    for (const auto& [id, kernel] : m.kernels) {
        (void)id;
        for (const auto& name : kernel.inputs) add(name, 1);
        for (const auto& name : kernel.outputs) add(name, 1);
    }
    for (const auto& [name, value] : m.state) { (void)value; add(name, 1); }
    if (!m.kernels.empty()) { add("contract_limit_a", 1); add("gen_rpm", 1); }
    for (const auto* name : extra_columns) add(name, 1);
    for (const auto* name : scalar_fields) add(name, 1);
    std::uint64_t outlets = 0;
    for (const auto& rack : m.racks) outlets += rack.outlets.size();
    for (const auto* name : branch_fields) add(name, m.branches.size());
    for (const auto* name : feeder_fields) add(name, m.feeders.size());
    for (const auto* name : panel_fields) add(name, m.panels.size());
    for (const auto* name : transformer_fields) add(name, m.transformers.size());
    add("rack_wall_w", m.racks.size());
    add("rack_outlet_connected", outlets);
    add("rack_outlet_volts", outlets);
    for (const auto& item : overrides) {
        const auto kernel = m.kernels.find(item.kernel);
        if (kernel != m.kernels.end() &&
            std::find(kernel->second.inputs.begin(), kernel->second.inputs.end(), item.input) != kernel->second.inputs.end())
            add(std::string(item.kernel) + "." + item.input, 1);
    }
    if (const auto strip = m.kernels.find("rack_strip"); strip != m.kernels.end()) {
        for (const auto& name : strip->second.inputs) add("rack_strip." + name, 1);
        for (const auto& name : strip->second.outputs) add("rack_strip." + name, 1);
    }
    return out;
}
}  // namespace house_power_layout

// The machine's structure as every one of its rows saves it (magic 'HPWR', version 1): its kernels' column schemas, its
// columns' starting values, panels, feeders, breakers, light branches, isolation transformers and rack strips. The one
// definition of the format, read back in house_power_core.cpp.
// A machine board's actual supply, identified by its branch or its rack-strip outlet owner.
struct HousePowerDelivery {
    std::string board, branch, rack_owner;
    // Canvas ports must be single words, including on the far side of the power machine.
    static std::string port_for(const std::string& identity) { return "mains/" + identity; }
    std::string port() const { return port_for(board); }
    double volts(const HousePowerModel& m) const {
        const auto feed=std::ranges::find(m.branches,branch,&HousePowerModel::Breaker::id);
        if (feed==m.branches.end()) return 0.;
        if (rack_owner.empty()) return feed->outlet_v();
        for (const auto& rack : m.racks) if (rack.branch==branch)
            for (const auto& outlet : rack.outlets) if (outlet.owner==rack_owner)
                return outlet.connected ? outlet.volts : 0.;
        return 0.;
    }
};
struct HousePowerSettings {
    HousePowerModel model;
    std::vector<HousePowerDelivery> deliveries;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("HPWR"), deliveries.empty()?1:2)) return false;
        const auto& m = model;
        w(m.service_rating)(m.building);
        w(std::uint64_t(m.kernels.size()));
        for (const auto& [id, kernel] : m.kernels) w(id)(kernel.inputs)(kernel.outputs);
        w(std::uint64_t(m.state.size()));
        for (const auto& [name, value] : m.state) w(name)(value);
        w(std::uint64_t(m.panels.size()));
        for (const auto& [id, panel] : m.panels) w(id)(panel.label)(panel.rating)(panel.service_only);
        w(std::uint64_t(m.feeders.size()));
        for (const auto& f : m.feeders)
            w(f.id)(f.label)(f.panel)(std::int32_t(f.source))(f.switched)(f.loop_ohm)(f.gauge)(f.insulation)(f.length_m);
        w(std::uint64_t(m.branches.size()));
        for (const auto& b : m.branches)
            w(b.id)(b.label)(b.panel)(b.room)(b.card)(b.feeder)(b.rating)(b.meter_w)(std::int32_t(b.protection));
        w(std::uint64_t(m.light_branches.size()));
        for (const auto& [name, id] : m.light_branches) w(name)(id);
        w(std::uint64_t(m.transformers.size()));
        for (const auto& t : m.transformers) w(t.id)(t.room)(t.branch)(t.card)(t.rated_v)(t.rated_a)(t.efficiency);
        w(std::uint64_t(m.racks.size()));
        for (const auto& rack : m.racks) {
            w(rack.id)(rack.branch)(std::uint64_t(rack.columns.size()));
            for (const auto& [name, value] : rack.columns) w(name)(value);
            w(std::uint64_t(rack.outlets.size()));
            for (const auto& o : rack.outlets) w(std::int32_t(o.index))(o.owner)(o.admittance);
        }
        if (!deliveries.empty()) {
            w(std::uint64_t(deliveries.size()));
            for (const auto& delivery : deliveries) w(delivery.board)(delivery.branch)(delivery.rack_owner);
        }
        return w.ok;
    }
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
// The publish row's pins (all returns): 0 the service Norton (BoundaryNorton), 1 the generator card's request
// (GeneratorLinkRequest), 2 the transfer switches' blades (text lines: "feeder" source, -1 utility, 0 off, 1 backed), 3 each lamp
// group's light level (text lines: "group" level, its branch volts over 120, clamped 0..1). Pins 2 and 3 are U8 text tensors,
// sent when their text changes: the Phong raster row's ports 27 and 33. Pins 4 onwards are the actual board supply
// deliveries (float64 volts), each named by its board.
ITool* make_house_power(PowerStage stage);
}
