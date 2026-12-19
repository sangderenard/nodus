// The house's power, below its transformer. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens
// here. The simulation is the one studio_house_power.cpp stepped in the shell; its compiled laws are law rows now.
#include "house_power_core.h"

#include "row_settings.h"

#include "tool_api.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace studio::machines {

using Model = HousePowerModel;

double Model::read(std::string_view column) const {
    const auto value=state.find(column);
    return value==state.end()?0.:value->second;
}

Model::Supply Model::supply(const std::string& id) const {
    if (id=="utility") return Supply::utility;
    if (feeders.empty()) return id=="transfer"?Supply::battery:Supply::utility;
    auto it=std::ranges::find(feeders,id,&Feeder::id);
    return it==feeders.end()?Supply::off:it->source;
}

bool Model::panel_closed(std::string_view panel) const {
    const auto& own=panels.at(std::string(panel));
    return (own.service_only || transfer_closed) && own.closed && !own.tripped;
}

double Model::branch_feed(const Breaker& branch) const {
    if ((branch.ground_open && !branch.outlet_open()) || !branch.closed || branch.tripped || !panel_closed(branch.panel) || supply(branch.feeder)==Supply::off) return 0.;
    const auto f=std::ranges::find(feeders,branch.feeder,&Feeder::id);
    const auto source_v=read(supply(branch.feeder)==Supply::battery?"panel_v":"mains_v");
    return std::max(0.,source_v-(f==feeders.end()?0.:f->drop_v));
}

std::string Model::save_text() const {
    std::ostringstream out;
    out << "house-power-v1\n" << std::setprecision(17)
        << "service " << utility_closed << ' ' << read("gen_mode") << ' ' << read("utility_kwh") << ' ' << read("battery_soc") << '\n';
    out << "export " << read("contract_active") << ' ' << read("contract_rate") << ' '
        << read("export_kwh") << ' ' << read("export_credit") << '\n';
    out << "disconnect " << transfer_closed << '\n';
    for (const auto& [id,panel]:panels) out << "panel " << id << ' ' << panel.closed << ' ' << panel.tripped << '\n';
    for (const auto& feed:feeders) out << "feeder " << feed.id << ' ' << int(feed.source) << '\n';
    for (const auto& row:branches) out << "branch " << row.id << ' ' << row.closed << ' ' << row.tripped
        << ' ' << row.card_installed << ' ' << row.card_w << ' ' << row.card_var
        << ' ' << row.ground_open << ' ' << row.leakage_a << '\n';
    for (const auto& unit:transformers) out << "transformer " << unit.id << ' ' << unit.card_installed << ' ' << unit.timing << '\n';
    return out.str();
}

void Model::restore(const std::string& text) {
    std::istringstream in(text);
    std::string line;
    if (!std::getline(in,line) || line!="house-power-v1") return;
    while (std::getline(in,line)) {
        std::istringstream row(line);
        std::string type,id;
        row >> type;
        if (type=="service") {
            bool utility{};
            double mode{},kwh{},soc{};
            if (row >> utility >> mode >> kwh >> soc && mode>=0 && mode<=2 && std::floor(mode)==mode &&
                std::isfinite(kwh) && kwh>=0. && soc>=0. && soc<=1.) {
                utility_closed=utility;
                state["gen_mode"]=mode;
                state["utility_kwh"]=kwh;
                state["battery_soc"]=soc;
                state["bank_ocv"]=41.6+12.8*soc;
            }
        } else if (type=="export") {
            double enabled{},rate{},sold{},credit{};
            if (row>>enabled>>rate>>sold>>credit && rate>=0 && sold>=0 && credit>=0 &&
                std::isfinite(rate+sold+credit)) {
                state["contract_active"]=enabled>.5?1.:0.;
                state["contract_rate"]=rate;
                state["export_kwh"]=sold;
                state["export_credit"]=credit;
            }
        } else if (type=="disconnect") {
            bool closed{};
            if (row>>closed) transfer_closed=closed;
        } else if (type=="panel") {
            bool closed{},tripped{};
            if (!(row >> id >> closed >> tripped)) continue;
            // Earlier house saves called the existing clinical panel "grotto-panel".
            if (id=="grotto-panel" && !panels.contains(id)) id="clinical-panel";
            if (id=="branch-transfer") transfer_closed=closed && !tripped;
            else if (panels.contains(id)) {
                panels.at(id).closed=closed; panels.at(id).tripped=tripped;
            }
        } else if (type=="transformer") {
            bool card{},timing{};
            if (row >> id >> card >> timing) {
                const auto unit=std::ranges::find(transformers,id,&Transformer::id);
                if (unit!=transformers.end()) {
                    unit->card_installed=card;
                    unit->timing=timing;
                }
            }
        } else if (type=="feeder") {
            int position{};
            if (row>>id>>position && position>=-1 && position<=1) {
                auto it=std::ranges::find(feeders,id,&Feeder::id);
                if (it!=feeders.end()) it->source=static_cast<Supply>(position);
            }
        } else if (type=="branch") {
            bool closed{},tripped{},card{};
            double demand{};
            if (!(row >> id >> closed >> tripped >> card >> demand)) continue;
            const auto branch=std::find_if(branches.begin(),branches.end(),[&](const auto& b){return b.id==id;});
            if (branch==branches.end() || !std::isfinite(demand)) continue;
            branch->closed=closed;
            branch->tripped=tripped;
            branch->card_installed=card && !branch->card.empty();
            branch->card_w=std::clamp(demand,0.,240.*branch->rating);
            double vars{},leakage{};
            bool ground{};
            if (row>>vars>>ground>>leakage && std::isfinite(vars) && std::isfinite(leakage)) {
                branch->card_var=std::clamp(vars,0.,240.*branch->rating);
                if (branch->protection!=Protection::none) {
                    branch->ground_open=ground;
                    branch->leakage_a=std::max(0.,leakage);
                }
            }
        }
    }
}


// ---------------------------------------------------------------------------------------------------------------------
// The power machine as rows. The step the shell once ran in one function, calling eight compiled kernels, is a run of
// rows in one table with the compiled laws as law rows (the CPU law row, object mode: its `columns` are the table
// object's fields) between them. A house row never calls a law: it writes the law's input columns, the law row runs,
// the next house row reads its output columns. Row order (the flow rows are the table's own: flow_if, flow_loop,
// flow_break, flow_end; a Break's condition is the named field, expect 1; an If's condition is the named field):
//
//   house_power_in            ports (clock, service volts, orders, generator reading, sunlight); the orders' effects; asks
//                             for a step ("power_step_due") and, for an order that must read the detector, a detection
//   flow_if power_detect_pending
//     law gaussian-current-detector
//   flow_end
//   house_power_detect_out    finishes the order that asked for the detection
//   flow_if power_step_due
//     house_power_pre         dt, the supply and the demand; zeroes the loops' indices
//     flow_if power_house_side            (the house itself; not a building under its own can)
//       law start, law transfer, law feeder
//       house_power_supply_in; law supply; house_power_supply_out
//       flow_loop; house_power_transformer_in; flow_break power_done_transformer; law transformer;
//         house_power_transformer_out; flow_end
//     flow_end
//     flow_loop; house_power_branch_in; flow_break power_done_branch;
//       flow_if power_detect_pending; law gaussian-current-detector; flow_end
//       house_power_branch_room_in; law room; house_power_branch_out; flow_end
//     flow_loop; house_power_rack_in; flow_break power_done_rack; law rack_strip; house_power_rack_out; flow_end
//     house_power_close
//     flow_if power_meter_due; law meter; flow_end
//     house_power_meter_out
//   flow_end
//   house_power_probe_in      the game's meter: asks the detector what it reads where it is held
//   flow_if power_detect_pending
//     law gaussian-current-detector
//   flow_end
//   house_power_publish       the meter's reading, the service Norton, the generator card's request
//
// Where the old code overrode a kernel's input for one call (supply, transformer, room, the detector, the rack strip)
// the house row writes the override into the field "<kernel>.<input>", which that law row names as its column. Every
// other column is the field of the column's own name (the kernel schemas' inputs and outputs, and the columns this
// code also reads: dt, mains_v, utility_v, utility_w, source_w, ... as listed in extra_columns below; each is optional
// if no law uses it). A law's outputs are read from their own names, and the rack strip's from "rack_strip.<output>".
// The machine's own state is float64 fields too, the readers' (the shell's HousePower::take) in place of the owned
// HousePowerModel* the old state pin published:
//   power_utility_closed power_transfer_closed power_utility_var power_crank_angle power_engine_ready
//   power_grid_voltage power_revision power_answered power_save_serial (counts every request to save)
//   power_probe_index power_probe_outlet power_probe_offset and the reading power_probe_{watts,amps,volts,vars,ohms,
//   residual,trip}
//   branch_{closed,tripped,card_installed,card_w,card_var,ground_open,leakage_a,volts,amps,active_a,reactive_a}[branches]
//   feeder_{source,amps,drop_v}[feeders]   (source: -1 utility, 0 off, 1 battery)    panel_{closed,tripped}[panels in id order]
//   transformer_{card_installed,timing,work_fraction,field_bytes,primary_v,primary_w,secondary_v,secondary_a,load_ohm}[transformers]
//   rack_wall_w[racks]  rack_outlet_connected[outlets]  rack_outlet_volts[outlets]   (outlets across racks, in rack order)
// Machine control, between its rows: power_started power_step_due power_step_dt power_pending_dt power_last_clock
// power_have_clock power_changed power_detect_pending power_detect_kind power_detect_branch power_detect_ticket
// power_house_side power_meter_due power_idx_{transformer,branch,rack} power_done_{transformer,branch,rack}
// branch_room_trip[branches] feeder_pending[feeders].
// ---------------------------------------------------------------------------------------------------------------------
namespace {
constexpr const char* kStageNames[] = {
    "house_power_in", "house_power_detect_out", "house_power_pre", "house_power_supply_in", "house_power_supply_out",
    "house_power_transformer_in", "house_power_transformer_out", "house_power_branch_in", "house_power_branch_room_in",
    "house_power_branch_out", "house_power_rack_in", "house_power_rack_out", "house_power_close", "house_power_meter_out",
    "house_power_probe_in", "house_power_publish"};

constexpr const char* extra_columns[] = {
    "dt", "mains_v", "utility_v", "load_w", "utility_load_w", "source", "selected_source", "transfer_utility_v",
    "transfer_utility_ohm", "battery_soc", "battery_soc_next", "utility_out_t", "utility_out_t_next", "ags_latch",
    "ags_latch_next", "gen_ok_t", "gen_ok_t_next", "utility_w", "source_w", "panel_v", "load_a",
    "actual_utility_branch_w", "utility_kwh", "utility_kwh_next", "export_kwh", "export_kwh_next", "export_credit",
    "credit_next", "bank_ocv", "bank_ocv_next", "room_amps", "room_trip", "secondary_v", "secondary_a",
    "secondary_load_ohm", "primary_w", "contract_active", "contract_rate", "contract_limit_a", "pv_available_a",
    "gen_rpm", "gen_v", "gen_line_v", "gen_hz", "gen_output_w", "gen_fuel", "engine_running", "gen_mode", "gen_run",
    "gen_demand_w", "detected_w", "detected_a", "detected_v", "inductive_var", "resistive_ohm", "imbalance_a",
    "ground_trip", "bank_charge_limit_a"};

constexpr const char* scalar_fields[] = {
    "power_utility_closed", "power_transfer_closed", "power_utility_var", "power_crank_angle", "power_engine_ready",
    "power_grid_voltage", "power_revision", "power_answered", "power_save_serial", "power_probe_index",
    "power_probe_outlet", "power_probe_offset", "power_probe_watts", "power_probe_amps", "power_probe_volts",
    "power_probe_vars", "power_probe_ohms", "power_probe_residual", "power_probe_trip", "power_started",
    "power_step_due", "power_step_dt", "power_pending_dt", "power_last_clock", "power_have_clock", "power_changed",
    "power_detect_pending", "power_detect_kind", "power_detect_branch", "power_detect_ticket", "power_house_side",
    "power_meter_due", "power_idx_transformer", "power_idx_branch", "power_idx_rack", "power_done_transformer",
    "power_done_branch", "power_done_rack"};

struct Override { const char* kernel; const char* input; };
constexpr Override overrides[] = {
    {"supply", "utility_v"}, {"supply", "utility_ohm"}, {"supply", "bank_charge_limit_a"},
    {"transformer", "primary_v"}, {"transformer", "secondary_nominal_v"}, {"transformer", "secondary_limit_a"},
    {"transformer", "efficiency"}, {"transformer", "analog_amps"}, {"transformer", "work_fraction"},
    {"transformer", "field_bytes"}, {"transformer", "winding_card"},
    {"room", "room_v"}, {"room", "room_limit_a"}, {"room", "room_card"}, {"room", "room_meter_w"},
    {"room", "room_card_w"},
    {"gaussian-current-detector", "sense_v"}, {"gaussian-current-detector", "active_a"},
    {"gaussian-current-detector", "quadrature_a"}, {"gaussian-current-detector", "offset_sigma"},
    {"gaussian-current-detector", "line_a"}, {"gaussian-current-detector", "return_a"}};

constexpr const char* detector = "gaussian-current-detector";
constexpr std::size_t no_index = std::size_t(-1);
constexpr std::uint64_t kMaxEntities = 4096;

// ---- the settings: the machine's structure -------------------------------------------------------------------------
void put(house::Writer& w, const Model& m) {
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
}

bool get(house::Reader& r, Model& m) {
    std::uint64_t n{};
    if (!r(m.service_rating)(m.building)(n).ok || n > kMaxEntities || !std::isfinite(m.service_rating)) return false;
    for (std::uint64_t i = 0; i < n; ++i) {
        std::string id;
        Model::Kernel kernel;
        if (!r(id)(kernel.inputs)(kernel.outputs).ok || id.empty()) return false;
        m.kernels[id] = std::move(kernel);
    }
    if (!r(n).ok || n > kMaxEntities * 4) return false;
    for (std::uint64_t i = 0; i < n; ++i) {
        std::string name;
        double value{};
        if (!r(name)(value).ok || name.empty() || !std::isfinite(value)) return false;
        m.state[name] = value;
    }
    if (!r(n).ok || n > kMaxEntities) return false;
    for (std::uint64_t i = 0; i < n; ++i) {
        std::string id;
        Model::Panel panel;
        if (!r(id)(panel.label)(panel.rating)(panel.service_only).ok || id.empty() || !std::isfinite(panel.rating))
            return false;
        m.panels[id] = std::move(panel);
    }
    if (!r(n).ok || n > kMaxEntities) return false;
    for (std::uint64_t i = 0; i < n; ++i) {
        Model::Feeder f;
        std::int32_t source{};
        if (!r(f.id)(f.label)(f.panel)(source)(f.switched)(f.loop_ohm)(f.gauge)(f.insulation)(f.length_m).ok ||
            source < -1 || source > 1 || !std::isfinite(f.loop_ohm) || !std::isfinite(f.length_m))
            return false;
        f.source = Model::Supply(source);
        m.feeders.push_back(std::move(f));
    }
    if (!r(n).ok || n > kMaxEntities) return false;
    for (std::uint64_t i = 0; i < n; ++i) {
        Model::Breaker b;
        std::int32_t protection{};
        if (!r(b.id)(b.label)(b.panel)(b.room)(b.card)(b.feeder)(b.rating)(b.meter_w)(protection).ok || protection < 0 ||
            protection > 2 || !std::isfinite(b.rating) || !std::isfinite(b.meter_w) || b.rating <= 0. || b.meter_w < 0.)
            return false;
        b.protection = Model::Protection(protection);
        b.card_w = b.meter_w;
        m.branches.push_back(std::move(b));
    }
    if (!r(n).ok || n > kMaxEntities) return false;
    for (std::uint64_t i = 0; i < n; ++i) {
        std::string name, id;
        if (!r(name)(id).ok) return false;
        m.light_branches.emplace(std::move(name), std::move(id));
    }
    if (!r(n).ok || n > kMaxEntities) return false;
    for (std::uint64_t i = 0; i < n; ++i) {
        Model::Transformer t;
        if (!r(t.id)(t.room)(t.branch)(t.card)(t.rated_v)(t.rated_a)(t.efficiency).ok || !(t.rated_v > 0.) ||
            !(t.rated_a > 0.) || !(t.efficiency > 0. && t.efficiency <= 1.))
            return false;
        m.transformers.push_back(std::move(t));
    }
    if (!r(n).ok || n > kMaxEntities) return false;
    for (std::uint64_t i = 0; i < n; ++i) {
        auto& rack = m.racks.emplace_back();
        std::uint64_t columns{}, outlets{};
        if (!r(rack.id)(rack.branch)(columns).ok || columns > kMaxEntities * 4) return false;
        for (std::uint64_t k = 0; k < columns; ++k) {
            std::string name;
            double value{};
            if (!r(name)(value).ok || !std::isfinite(value)) return false;
            rack.columns[name] = value;
        }
        if (!r(outlets).ok || outlets > kMaxEntities) return false;
        for (std::uint64_t k = 0; k < outlets; ++k) {
            auto& o = rack.outlets.emplace_back();
            std::int32_t index{};
            if (!r(index)(o.owner)(o.admittance).ok || index < 0 || !std::isfinite(o.admittance)) return false;
            o.index = index;
        }
    }
    return true;
}

std::size_t branch_index(const Model& m, std::string_view id) {
    const auto at = std::ranges::find(m.branches, id, &Model::Breaker::id);
    return at == m.branches.end() ? no_index : std::size_t(at - m.branches.begin());
}

// A transformer's room feed: its branch, in its room (the photo studio's lighting branch feeds its room as well).
std::size_t unit_branch(const Model& m, const Model::Transformer& unit) {
    for (std::size_t i = 0; i < m.branches.size(); ++i) {
        const auto& row = m.branches[i];
        if (row.id == unit.branch && (row.room == unit.room || (row.id == "studio-lighting" && unit.room == "photo_studio")))
            return i;
    }
    return no_index;
}

// The structure must hold together; a machine that does not is refused on load.
bool consistent(const Model& m) {
    if (m.kernels.empty())
        return m.branches.empty() && m.panels.empty() && m.feeders.empty() && m.transformers.empty() && m.racks.empty();
    if (m.branches.empty() || !(m.service_rating > 0.)) return false;
    for (const auto* id : {"start", "transfer", "feeder", "supply", "meter", "room"})
        if (!m.kernels.contains(id)) return false;
    if (!m.transformers.empty() && !m.kernels.contains("transformer")) return false;
    if (!m.racks.empty() && !m.kernels.contains("rack_strip")) return false;
    for (const auto& [id, kernel] : m.kernels)
        if (kernel.inputs.empty() || kernel.outputs.empty()) return false;
    for (const auto& b : m.branches)
        if (!m.panels.contains(b.panel) || b.id.empty()) return false;
    for (const auto& f : m.feeders)
        if (!f.panel.empty() && !m.panels.contains(f.panel)) return false;
    for (const auto& t : m.transformers)
        if (unit_branch(m, t) == no_index) return false;
    for (const auto& rack : m.racks)
        if (branch_index(m, rack.branch) == no_index) return false;
    return true;
}

// ---- the table object's fields -------------------------------------------------------------------------------------
std::size_t outlet_count(const Model& m) {
    std::size_t total{};
    for (const auto& rack : m.racks) total += rack.outlets.size();
    return total;
}

// The machine's state, as it is in the table object this turn: loaded into the working model, stored back after.
class Frame {
public:
    Frame(const ToolTableObject& object, const Model& base, Model& model) : m(model), object_(object), base_(base) {}
    Model& m;

    bool open() {
        const auto count = [&](std::size_t n) { return std::uint64_t(std::max<std::size_t>(n, 1)); };
        for (const auto& [name, value] : base_.state) {
            (void)value;
            auto* p = find(name, 1);
            if (!p) return false;
            state_.emplace_back(name, p);
        }
        for (const auto* name : extra_columns)
            if (!base_.state.contains(name))
                if (auto* p = find(name, 1)) state_.emplace_back(name, p);
        for (const auto* name : scalar_fields)
            if (!need(name, 1)) return false;
        const auto b = count(base_.branches.size()), fe = count(base_.feeders.size()), pa = count(base_.panels.size()),
                   t = count(base_.transformers.size()), ra = count(base_.racks.size()), o = count(outlet_count(base_));
        for (const auto* name : {"branch_closed", "branch_tripped", "branch_card_installed", "branch_card_w",
                                 "branch_card_var", "branch_ground_open", "branch_leakage_a", "branch_volts",
                                 "branch_amps", "branch_active_a", "branch_reactive_a", "branch_room_trip"})
            if (!need(name, b)) return false;
        for (const auto* name : {"feeder_source", "feeder_amps", "feeder_drop_v", "feeder_pending"})
            if (!need(name, fe)) return false;
        for (const auto* name : {"panel_closed", "panel_tripped"})
            if (!need(name, pa)) return false;
        for (const auto* name : {"transformer_card_installed", "transformer_timing", "transformer_work_fraction",
                                 "transformer_field_bytes", "transformer_primary_v", "transformer_primary_w",
                                 "transformer_secondary_v", "transformer_secondary_a", "transformer_load_ohm"})
            if (!need(name, t)) return false;
        if (!need("rack_wall_w", ra) || !need("rack_outlet_connected", o) || !need("rack_outlet_volts", o)) return false;
        for (const auto& item : overrides) {
            const auto kernel = base_.kernels.find(item.kernel);
            if (kernel == base_.kernels.end() ||
                std::ranges::find(kernel->second.inputs, item.input) == kernel->second.inputs.end())
                continue;
            if (!need(std::string(item.kernel) + "." + item.input, 1)) return false;
        }
        if (const auto strip = base_.kernels.find("rack_strip"); strip != base_.kernels.end() && !base_.racks.empty()) {
            for (const auto& name : strip->second.inputs)
                if (!need("rack_strip." + name, 1)) return false;
            for (const auto& name : strip->second.outputs)
                if (!need("rack_strip." + name, 1)) return false;
        }
        return true;
    }
    // A named field's first element (a scalar), or the array.
    double& s(const std::string& name) { return *ptr_.at(name); }
    double* a(const std::string& name) { return ptr_.at(name); }
    // A law's override column: written when it is there (an override whose kernel has no such input is not).
    void put(const std::string& kernel, const std::string& input, double value) {
        const auto at = ptr_.find(kernel + "." + input);
        if (at != ptr_.end()) *at->second = value;
    }

    void load() {
        for (const auto& [name, p] : state_) m.state[name] = *p;
        m.utility_closed = s("power_utility_closed") != 0.;
        m.transfer_closed = s("power_transfer_closed") != 0.;
        m.utility_var = s("power_utility_var");
        m.crank_angle = s("power_crank_angle");
        m.engine_ready = s("power_engine_ready") != 0.;
        m.grid_voltage = s("power_grid_voltage");
        m.revision = std::uint64_t(s("power_revision"));
        m.answered = std::uint64_t(s("power_answered"));
        m.probe = {int(s("power_probe_index")), s("power_probe_outlet") != 0., s("power_probe_offset")};
        m.probe_reading = {s("power_probe_watts"), s("power_probe_amps"), s("power_probe_volts"), s("power_probe_vars"),
                           s("power_probe_ohms"), s("power_probe_residual"), s("power_probe_trip") != 0.};
        for (std::size_t i = 0; i < m.branches.size(); ++i) {
            auto& b = m.branches[i];
            b.closed = a("branch_closed")[i] != 0.;
            b.tripped = a("branch_tripped")[i] != 0.;
            b.card_installed = a("branch_card_installed")[i] != 0.;
            b.card_w = a("branch_card_w")[i];
            b.card_var = a("branch_card_var")[i];
            b.ground_open = a("branch_ground_open")[i] != 0.;
            b.leakage_a = a("branch_leakage_a")[i];
            b.volts = a("branch_volts")[i];
            b.amps = a("branch_amps")[i];
            b.active_a = a("branch_active_a")[i];
            b.reactive_a = a("branch_reactive_a")[i];
        }
        for (std::size_t i = 0; i < m.feeders.size(); ++i) {
            auto& f = m.feeders[i];
            f.source = Model::Supply(int(a("feeder_source")[i]));
            f.amps = a("feeder_amps")[i];
            f.drop_v = a("feeder_drop_v")[i];
        }
        std::size_t k{};
        for (auto& [id, panel] : m.panels) {
            (void)id;
            panel.closed = a("panel_closed")[k] != 0.;
            panel.tripped = a("panel_tripped")[k] != 0.;
            ++k;
        }
        for (std::size_t i = 0; i < m.transformers.size(); ++i) {
            auto& t = m.transformers[i];
            t.card_installed = a("transformer_card_installed")[i] != 0.;
            t.timing = a("transformer_timing")[i] != 0.;
            t.work_fraction = a("transformer_work_fraction")[i];
            t.field_bytes = a("transformer_field_bytes")[i];
            t.primary_v = a("transformer_primary_v")[i];
            t.primary_w = a("transformer_primary_w")[i];
            t.secondary_v = a("transformer_secondary_v")[i];
            t.secondary_a = a("transformer_secondary_a")[i];
            t.load_ohm = a("transformer_load_ohm")[i];
        }
        std::size_t outlet{};
        for (std::size_t i = 0; i < m.racks.size(); ++i) {
            m.racks[i].wall_w = a("rack_wall_w")[i];
            for (auto& o : m.racks[i].outlets) {
                o.connected = a("rack_outlet_connected")[outlet] != 0.;
                o.volts = a("rack_outlet_volts")[outlet];
                ++outlet;
            }
        }
    }
    void store() {
        for (const auto& [name, p] : state_) *p = m.state[name];
        s("power_utility_closed") = m.utility_closed;
        s("power_transfer_closed") = m.transfer_closed;
        s("power_utility_var") = m.utility_var;
        s("power_crank_angle") = m.crank_angle;
        s("power_engine_ready") = m.engine_ready;
        s("power_grid_voltage") = m.grid_voltage;
        s("power_revision") = double(m.revision);
        s("power_answered") = double(m.answered);
        s("power_probe_index") = m.probe.index;
        s("power_probe_outlet") = m.probe.outlet;
        s("power_probe_offset") = m.probe.offset;
        s("power_probe_watts") = m.probe_reading.watts;
        s("power_probe_amps") = m.probe_reading.amps;
        s("power_probe_volts") = m.probe_reading.volts;
        s("power_probe_vars") = m.probe_reading.vars;
        s("power_probe_ohms") = m.probe_reading.ohms;
        s("power_probe_residual") = m.probe_reading.residual;
        s("power_probe_trip") = m.probe_reading.trip;
        for (std::size_t i = 0; i < m.branches.size(); ++i) {
            const auto& b = m.branches[i];
            a("branch_closed")[i] = b.closed;
            a("branch_tripped")[i] = b.tripped;
            a("branch_card_installed")[i] = b.card_installed;
            a("branch_card_w")[i] = b.card_w;
            a("branch_card_var")[i] = b.card_var;
            a("branch_ground_open")[i] = b.ground_open;
            a("branch_leakage_a")[i] = b.leakage_a;
            a("branch_volts")[i] = b.volts;
            a("branch_amps")[i] = b.amps;
            a("branch_active_a")[i] = b.active_a;
            a("branch_reactive_a")[i] = b.reactive_a;
        }
        for (std::size_t i = 0; i < m.feeders.size(); ++i) {
            const auto& f = m.feeders[i];
            a("feeder_source")[i] = double(int(f.source));
            a("feeder_amps")[i] = f.amps;
            a("feeder_drop_v")[i] = f.drop_v;
        }
        std::size_t k{};
        for (const auto& [id, panel] : m.panels) {
            (void)id;
            a("panel_closed")[k] = panel.closed;
            a("panel_tripped")[k] = panel.tripped;
            ++k;
        }
        for (std::size_t i = 0; i < m.transformers.size(); ++i) {
            const auto& t = m.transformers[i];
            a("transformer_card_installed")[i] = t.card_installed;
            a("transformer_timing")[i] = t.timing;
            a("transformer_work_fraction")[i] = t.work_fraction;
            a("transformer_field_bytes")[i] = t.field_bytes;
            a("transformer_primary_v")[i] = t.primary_v;
            a("transformer_primary_w")[i] = t.primary_w;
            a("transformer_secondary_v")[i] = t.secondary_v;
            a("transformer_secondary_a")[i] = t.secondary_a;
            a("transformer_load_ohm")[i] = t.load_ohm;
        }
        std::size_t outlet{};
        for (std::size_t i = 0; i < m.racks.size(); ++i) {
            a("rack_wall_w")[i] = m.racks[i].wall_w;
            for (const auto& o : m.racks[i].outlets) {
                a("rack_outlet_connected")[outlet] = o.connected;
                a("rack_outlet_volts")[outlet] = o.volts;
                ++outlet;
            }
        }
    }
private:
    double* find(const std::string& name, std::uint64_t at_least) const {
        std::uint64_t count{};
        const char* storage{};
        auto* p = static_cast<double*>(object_.field(object_.host, name.c_str(), &count, &storage));
        return p && storage && std::string_view(storage) == "float64" && count >= at_least ? p : nullptr;
    }
    bool need(const std::string& name, std::uint64_t at_least) {
        auto* p = find(name, at_least);
        if (p) ptr_[name] = p;
        return p != nullptr;
    }
    const ToolTableObject& object_;
    const Model& base_;
    std::vector<std::pair<std::string, double*>> state_;
    std::unordered_map<std::string, double*> ptr_;
};

// ---- what the stages do ----------------------------------------------------------------------------------------------
void request_step(Frame& f, double seconds) {
    f.s("power_step_due") = 1.;
    f.s("power_step_dt") = std::max(f.s("power_step_dt"), seconds);
    f.s("power_changed") = 1.;
}
// The house applied a change: a step with no time passing, and the state is due to be saved.
void apply(Frame& f) {
    request_step(f, 0.);
    f.s("power_save_serial") += 1.;
}

// Ask the detector what it reads (the detector law row runs under power_detect_pending).
bool ask_detect(Frame& f, int kind, std::size_t branch, double ticket, double sense_v, double active_a,
                double quadrature_a, double leakage, double offset) {
    if (!f.m.kernels.contains(detector)) return false;
    const auto current = std::hypot(active_a, quadrature_a);
    f.put(detector, "sense_v", sense_v);
    f.put(detector, "active_a", active_a);
    f.put(detector, "quadrature_a", quadrature_a);
    f.put(detector, "offset_sigma", offset);
    f.put(detector, "line_a", current + leakage);
    f.put(detector, "return_a", current);
    f.s("power_detect_pending") = 1.;
    f.s("power_detect_kind") = kind;
    f.s("power_detect_branch") = double(branch);
    f.s("power_detect_ticket") = ticket;
    return true;
}
Model::Reading detected(const Model& m) {
    return {m.read("detected_w"), m.read("detected_a"), m.read("detected_v"), m.read("inductive_var"),
            m.read("resistive_ohm"), m.read("imbalance_a"), m.read("ground_trip") > .5};
}

Model::Breaker* branch_of(Model& m, int index) {
    return index >= 0 && std::size_t(index) < m.branches.size() ? &m.branches[std::size_t(index)] : nullptr;
}
void set_sunlight(Model& m, double fraction) {
    m.state["pv_available_a"] = m.authored_pv_amps * std::clamp(fraction, 0., 1.);
}

class HousePowerRow final : public ITool {
public:
    explicit HousePowerRow(PowerStage stage) : stage_(stage) {}
    const char* id_cstr() const noexcept override { return kStageNames[int(stage_)]; }
    const char* name_cstr() const noexcept override { return kStageNames[int(stage_)]; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: the machine's structure (magic 'HPWR', version 1): its kernels' column schemas, its columns' starting
    // values, panels, feeders, breakers, light branches, isolation transformers and rack strips.
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("HPWR"), 1)) return false;
        put(w, base_);
        return w.ok;
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        Model fresh;
        if (!house::open_settings(r, house::magic("HPWR"), 1) || !get(r, fresh) || !consistent(fresh)) return false;
        for (const auto& [id, kernel] : fresh.kernels) {
            (void)id;
            for (const auto& name : kernel.inputs) fresh.state.try_emplace(name, 0.);
            for (const auto& name : kernel.outputs) fresh.state.try_emplace(name, 0.);
        }
        // what the machine starts from: the grid at the utility voltage the law's input starts at, and the solar
        // array's authored current
        fresh.grid_voltage = fresh.state.contains("utility_v") ? fresh.state.at("utility_v") : 120.;
        fresh.authored_pv_amps = fresh.state.contains("pv_available_a") ? fresh.state.at("pv_available_a") : 0.;
        if (!fresh.kernels.empty()) {
            fresh.state["contract_limit_a"] = fresh.service_rating;
            fresh.state["gen_rpm"] = 0.;
        }
        base_ = std::move(fresh);
        m_ = base_;
        return true;
    }
    int32_t row_port_count() const override {
        return stage_ == PowerStage::in ? 5 : stage_ == PowerStage::publish ? 2 : 0;
    }
    ToolRowPort row_port(int32_t pin) const override {
        if (stage_ == PowerStage::in) switch (pin) {
            case 0: return {ToolPortKind::Argument, 0.f, .2f, "room clock", std::uint32_t(sizeof(ClockSample))};
            case 1: return {ToolPortKind::Argument, 0.f, .4f, "service volts", std::uint32_t(sizeof(BoundaryVolts))};
            case 2: return {ToolPortKind::Argument, 0.f, .6f, "orders", std::uint32_t(sizeof(HousePowerOrder))};
            case 3: return {ToolPortKind::Argument, 0.f, .8f, "generator reading", std::uint32_t(sizeof(GeneratorLinkReading))};
            default: return {ToolPortKind::Argument, 0.f, .95f, "sunlight", std::uint32_t(sizeof(double))};
        }
        return pin == 0 ? ToolRowPort{ToolPortKind::Return, 1.f, .33f, "service norton", std::uint32_t(sizeof(BoundaryNorton))}
                        : ToolRowPort{ToolPortKind::Return, 1.f, .67f, "generator request", std::uint32_t(sizeof(GeneratorLinkRequest))};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.object || base_.kernels.empty()) return;
        if ((stage_ == PowerStage::in || stage_ == PowerStage::publish) && !context.row_ports) return;
        Frame f(*context.object, base_, m_);
        if (!f.open()) return;
        if (stage_ != PowerStage::in && f.s("power_started") == 0.) return;
        switch (stage_) {
        case PowerStage::in: stage_in(f, *context.row_ports); break;
        case PowerStage::detect_out: stage_detect_out(f); break;
        case PowerStage::pre: stage_pre(f); break;
        case PowerStage::supply_in: stage_supply_in(f); break;
        case PowerStage::supply_out: stage_supply_out(f); break;
        case PowerStage::transformer_in: stage_transformer_in(f); break;
        case PowerStage::transformer_out: stage_transformer_out(f); break;
        case PowerStage::branch_in: stage_branch_in(f); break;
        case PowerStage::branch_room_in: stage_branch_room_in(f); break;
        case PowerStage::branch_out: stage_branch_out(f); break;
        case PowerStage::rack_in: stage_rack_in(f); break;
        case PowerStage::rack_out: stage_rack_out(f); break;
        case PowerStage::close: stage_close(f); break;
        case PowerStage::meter_out: stage_meter_out(f); break;
        case PowerStage::probe_in: stage_probe_in(f); break;
        case PowerStage::publish: stage_publish(f, *context.row_ports); break;
        }
    }

private:
    // ---- the orders and the machine's first turn -----------------------------------------------------------------------
    // The state everything starts from: the structure's own values and the columns' starting values.
    void begin(Frame& f) {
        m_ = base_;
        f.store();
        f.s("power_started") = 1.;
        for (std::size_t i = 0; i < m_.branches.size(); ++i) f.a("branch_closed")[i] = 1.;
        for (std::size_t i = 0; i < m_.feeders.size(); ++i) f.a("feeder_pending")[i] = 0.;
        for (std::size_t i = 0; i < m_.panels.size(); ++i) f.a("panel_closed")[i] = 1.;
        for (std::size_t i = 0; i < outlet_count(m_); ++i) f.a("rack_outlet_connected")[i] = 1.;
        f.s("power_utility_closed") = f.s("power_transfer_closed") = 1.;
        f.s("power_probe_index") = -1.;
        request_step(f, 0.);
    }

    // true: the order must wait for the detector, and the orders behind it for the next turn.
    bool obey(Frame& f, const HousePowerOrder& order) {
        auto& m = f.m;
        const auto* v = order.value;
        const double ticket = double(order.ticket);
        switch (order.kind) {
        case HousePowerOrder::switch_branch:
            if (auto* b = branch_of(m, order.index)) {
                if (b->tripped) { b->tripped = false; b->closed = true; }
                else b->closed = !b->closed;
                apply(f);
            }
            break;
        case HousePowerOrder::test_ground:
            if (auto* b = branch_of(m, order.index)) {
                if (b->protection == Model::Protection::none || b->outlet_v() <= 0.) break;
                return ask_detect(f, 1, std::size_t(order.index), ticket, b->volts, b->active_a, b->reactive_a, .006, 0.);
            }
            break;
        case HousePowerOrder::reset_ground:
            if (auto* b = branch_of(m, order.index)) {
                if (!b->ground_open) break;
                b->ground_open = false;
                const double volts = m.branch_feed(*b);
                if (volts <= 0.) { b->ground_open = true; apply(f); break; }
                return ask_detect(f, 2, std::size_t(order.index), ticket, volts, 0., 0., b->leakage_a, 0.);
            }
            break;
        case HousePowerOrder::set_leakage:
            if (auto* b = branch_of(m, order.index)) {
                if (b->protection == Model::Protection::none || !std::isfinite(v[0]) || v[0] < 0.) break;
                b->leakage_a = v[0];
                apply(f);
            }
            break;
        case HousePowerOrder::adjust_reactive:
            if (auto* b = branch_of(m, order.index)) {
                if (!b->card_installed) break;
                b->card_var = std::clamp(b->card_var + v[0], 0., 240. * b->rating);
                apply(f);
            }
            break;
        case HousePowerOrder::swap_card:
            if (auto* b = branch_of(m, order.index)) {
                if (b->card.empty()) break;
                b->card_installed = !b->card_installed;
                apply(f);
            }
            break;
        case HousePowerOrder::adjust_card:
            if (auto* b = branch_of(m, order.index)) {
                if (!b->card_installed) break;
                b->card_w = std::clamp(b->card_w + v[0], 0., 240. * b->rating);
                apply(f);
            }
            break;
        case HousePowerOrder::select_supply:
            if (order.index >= 0 && std::size_t(order.index) < m.feeders.size()) {
                auto& feeder = m.feeders[std::size_t(order.index)];
                const auto source = Model::Supply(int(v[0]));
                if (!feeder.switched || feeder.source == source) break;
                if (feeder.source != Model::Supply::off && source != Model::Supply::off) {
                    // Open both poles before engaging the opposite bus: a step with the feeder off, then the
                    // feeder on the next turn.
                    feeder.source = Model::Supply::off;
                    f.a("feeder_pending")[std::size_t(order.index)] = double(int(source)) + 2.;
                    request_step(f, 0.);
                } else {
                    feeder.source = source;
                    apply(f);
                }
            }
            break;
        case HousePowerOrder::switch_transfer: m.transfer_closed = !m.transfer_closed; apply(f); break;
        case HousePowerOrder::switch_panel: {
            if (order.index < 0 || std::size_t(order.index) >= m.panels.size()) break;
            auto at = m.panels.begin();
            std::advance(at, order.index);
            auto& panel = at->second;
            if (panel.tripped) { panel.tripped = false; panel.closed = true; }
            else panel.closed = !panel.closed;
            apply(f);
            break;
        }
        case HousePowerOrder::switch_utility: m.utility_closed = !m.utility_closed; apply(f); break;
        case HousePowerOrder::export_contract:
            if (std::isfinite(v[1]) && v[1] >= 0.) {
                m.state["contract_active"] = v[0] > .5 ? 1. : 0.;
                m.state["contract_rate"] = v[1];
                apply(f);
            }
            break;
        case HousePowerOrder::cycle_generator:
            m.state["gen_mode"] = std::fmod(m.read("gen_mode") + 1., 3.);
            apply(f);
            break;
        case HousePowerOrder::transformer_card:
        case HousePowerOrder::transformer_timing: {
            if (order.index < 0 || std::size_t(order.index) >= m.transformers.size()) break;
            auto& unit = m.transformers[std::size_t(order.index)];
            if (order.kind == HousePowerOrder::transformer_card) unit.card_installed = !unit.card_installed;
            else {
                unit.timing = !unit.timing;
                if (!unit.timing) unit.work_fraction = 0.;
            }
            apply(f);
            break;
        }
        case HousePowerOrder::sample_transformer:
            if (order.index >= 0 && std::size_t(order.index) < m.transformers.size()) {
                auto& unit = m.transformers[std::size_t(order.index)];
                unit.work_fraction = std::clamp(v[0], 0., 1.);
                unit.field_bytes = v[1];
            }
            break;
        case HousePowerOrder::rack_connected:
            if (order.index >= 0 && std::size_t(order.index) < m.racks.size()) {
                auto& outlets = m.racks[std::size_t(order.index)].outlets;
                if (order.index2 >= 0 && std::size_t(order.index2) < outlets.size())
                    outlets[std::size_t(order.index2)].connected = v[0] > .5;
            }
            break;
        case HousePowerOrder::sunlight: set_sunlight(m, v[0]); break;
        case HousePowerOrder::generator:
            // the panel card's last reading: Engine Sim ran on the house's own tick
            m.state["gen_rpm"] = v[0];
            m.crank_angle = v[1];
            m.state["gen_v"] = v[2];
            m.state["gen_line_v"] = v[3];
            m.state["gen_hz"] = v[4];
            m.state["gen_output_w"] = v[5];
            m.state["gen_fuel"] = v[6];
            m.state["engine_running"] = v[7] > .5 ? 1. : 0.;
            m.engine_ready = true;
            break;
        case HousePowerOrder::save: f.s("power_save_serial") += 1.; break;
        case HousePowerOrder::meter_probe: m.probe = {order.index, v[0] > .5, v[1]}; break;
        default: break;
        }
        return false;
    }

    void stage_in(Frame& f, const ToolRowPortAccess& ports) {
        auto& m = f.m;
        const bool first = f.s("power_started") == 0.;
        if (first) begin(f);
        f.load();
        bool changed = first;
        std::size_t used{};
        // A feeder that was opened first is engaged now.
        for (std::size_t i = 0; i < m.feeders.size(); ++i)
            if (const auto pending = f.a("feeder_pending")[i]; pending > 0.) {
                m.feeders[i].source = Model::Supply(int(pending) - 2);
                f.a("feeder_pending")[i] = 0.;
                apply(f);
                changed = true;
            }
        // the utility supply: the backbone's volts at the house transformer's 240 V secondary, 120 V a leg
        for (BoundaryVolts volts{}; ports.consume(ports.host, 1, &volts, sizeof(volts), &used);) {
            if (used != sizeof(volts)) continue;
            double magnitude = 0.;
            for (int k = 0; k < 3; ++k) magnitude = std::max(magnitude, std::hypot(volts.re[k], volts.im[k]));
            m.grid_voltage = magnitude / 2.;
        }
        for (HousePowerOrder order{}; ports.consume(ports.host, 2, &order, sizeof(order), &used);) {
            if (used != sizeof(order)) continue;
            changed = true;
            if (obey(f, order)) break;   // it waits for the detector: its ticket is answered by detect_out
            m.answered = std::max(m.answered, order.ticket);
        }
        // the sun on the solar array, from the heavens
        for (double sunlight{}; ports.consume(ports.host, 4, &sunlight, sizeof(sunlight), &used);)
            if (used == sizeof(sunlight) && std::isfinite(sunlight)) {
                set_sunlight(m, sunlight);
                changed = true;
            }
        for (ClockSample sample{}; ports.consume(ports.host, 0, &sample, sizeof(sample), &used);) {
            if (used != sizeof(sample) || !std::isfinite(sample.seconds)) continue;
            if (f.s("power_have_clock") != 0.) f.s("power_pending_dt") += std::max(0., sample.seconds - f.s("power_last_clock"));
            f.s("power_last_clock") = sample.seconds;
            f.s("power_have_clock") = 1.;
        }
        for (GeneratorLinkReading r{}; ports.consume(ports.host, 3, &r, sizeof(r), &used);) {
            if (used != sizeof(r)) continue;
            // the generator card's reading: Engine Sim ran on the house's own tick
            m.state["gen_rpm"] = r.rpm;
            m.crank_angle = r.crank_angle_deg;
            m.state["gen_v"] = r.phase_v;
            m.state["gen_line_v"] = r.line_v;
            m.state["gen_hz"] = r.frequency_hz;
            m.state["gen_output_w"] = r.output_w;
            m.state["gen_fuel"] = r.fuel_frac;
            m.state["engine_running"] = r.running > .5 ? 1. : 0.;
            m.engine_ready = true;
        }
        if (f.s("power_pending_dt") >= .25) {
            request_step(f, f.s("power_pending_dt"));
            f.s("power_pending_dt") = 0.;
        }
        if (changed) f.s("power_changed") = 1.;
        f.store();
    }

    // The order that asked the detector is finished by what it read.
    void stage_detect_out(Frame& f) {
        const int kind = int(f.s("power_detect_kind"));
        if (f.s("power_detect_pending") == 0. || (kind != 1 && kind != 2)) return;
        f.load();
        auto& m = f.m;
        if (auto* b = branch_of(m, int(f.s("power_detect_branch")))) {
            if (detected(m).trip) b->ground_open = true;
            apply(f);
        }
        m.answered = std::max(m.answered, std::uint64_t(f.s("power_detect_ticket")));
        f.s("power_detect_pending") = 0.;
        f.store();
    }

    // ---- the step ---------------------------------------------------------------------------------------------------
    void stage_pre(Frame& f) {
        f.load();
        auto& m = f.m;
        auto& s = m.state;
        s["dt"] = f.s("power_step_dt");
        f.s("power_idx_transformer") = f.s("power_idx_branch") = f.s("power_idx_rack") = 0.;
        f.s("power_done_transformer") = f.s("power_done_branch") = f.s("power_done_rack") = 0.;
        f.s("power_house_side") = f.s("power_meter_due") = m.building ? 0. : 1.;
        if (m.building) s["mains_v"] = m.utility_closed ? m.grid_voltage : 0.;
        else {
            s["utility_v"] = m.utility_closed ? m.grid_voltage : 0.;
            s["load_w"] = s["utility_load_w"] = 0.;
            for (const auto& branch : m.branches) {
                if ((branch.ground_open && !branch.outlet_open()) || !branch.closed || branch.tripped ||
                    !m.panel_closed(branch.panel) || m.supply(branch.feeder) == Model::Supply::off)
                    continue;
                auto& demand = s[m.supply(branch.feeder) == Model::Supply::battery ? "load_w" : "utility_load_w"];
                demand += branch.card_installed ? (branch.outlet_open() ? 0. : branch.card_w) : branch.meter_w;
                for (const auto& unit : m.transformers) if (unit.branch == branch.id) demand += unit.primary_w;
                for (const auto& rack : m.racks) if (rack.branch == branch.id) demand += rack.wall_w;
            }
            for (const auto& fd : m.feeders)
                if (!fd.panel.empty() && m.panel_closed(fd.panel) && fd.source != Model::Supply::off)
                    s[fd.source == Model::Supply::battery ? "load_w" : "utility_load_w"] += fd.amps * fd.drop_v;
        }
        f.store();
    }

    void stage_supply_in(Frame& f) {
        f.load();
        auto& s = f.m.state;
        s["source"] = s["selected_source"];
        f.put("supply", "utility_v", s["transfer_utility_v"]);
        f.put("supply", "utility_ohm", s["transfer_utility_ohm"]);
        f.put("supply", "bank_charge_limit_a", s["battery_soc"] >= 1. ? 0. : s["bank_charge_limit_a"]);
        f.store();
    }
    void stage_supply_out(Frame& f) {
        f.load();
        auto& s = f.m.state;
        s["utility_out_t"] = s["utility_out_t_next"];
        s["ags_latch"] = s["ags_latch_next"];
        s["gen_ok_t"] = s["gen_ok_t_next"];
        f.store();
    }

    void stage_transformer_in(Frame& f) {
        f.load();
        auto& m = f.m;
        const auto i = std::size_t(f.s("power_idx_transformer"));
        f.s("power_done_transformer") = i >= m.transformers.size() ? 1. : 0.;
        if (i < m.transformers.size()) {
            auto& unit = m.transformers[i];
            unit.primary_v = m.branch_feed(m.branches[unit_branch(m, unit)]);
            f.put("transformer", "primary_v", unit.primary_v);
            f.put("transformer", "secondary_nominal_v", unit.rated_v);
            f.put("transformer", "secondary_limit_a", unit.rated_a);
            f.put("transformer", "efficiency", unit.efficiency);
            f.put("transformer", "analog_amps", .12);
            f.put("transformer", "work_fraction", unit.timing ? unit.work_fraction : 0.);
            f.put("transformer", "field_bytes", unit.field_bytes);
            f.put("transformer", "winding_card", unit.card_installed ? 1. : 0.);
        }
        f.store();
    }
    void stage_transformer_out(Frame& f) {
        f.load();
        auto& m = f.m;
        const auto i = std::size_t(f.s("power_idx_transformer"));
        if (i < m.transformers.size()) {
            auto& unit = m.transformers[i];
            unit.secondary_v = m.state["secondary_v"];
            unit.secondary_a = m.state["secondary_a"];
            unit.load_ohm = m.state["secondary_load_ohm"];
            unit.primary_w = m.state["primary_w"];
        }
        f.s("power_idx_transformer") += 1.;
        f.store();
    }

    // A room feed: its volts (a ground fault that the protection sees opens it), then the room law's input.
    void stage_branch_in(Frame& f) {
        f.load();
        auto& m = f.m;
        const auto i = std::size_t(f.s("power_idx_branch"));
        f.s("power_done_branch") = i >= m.branches.size() ? 1. : 0.;
        f.s("power_detect_pending") = 0.;
        if (i < m.branches.size()) {
            auto& branch = m.branches[i];
            branch.volts = m.branch_feed(branch);
            if (branch.protection != Model::Protection::none && branch.volts > 0. && !branch.ground_open &&
                branch.leakage_a > 0.)
                ask_detect(f, 4, i, 0., branch.volts, 0., 0., branch.leakage_a, 0.);
        }
        f.store();
    }
    void stage_branch_room_in(Frame& f) {
        f.load();
        auto& m = f.m;
        const auto i = std::size_t(f.s("power_idx_branch"));
        auto& branch = m.branches[i];
        if (f.s("power_detect_pending") != 0. && int(f.s("power_detect_kind")) == 4 && detected(m).trip) {
            branch.ground_open = true;
            if (!branch.outlet_open()) branch.volts = 0.;
        }
        f.s("power_detect_pending") = 0.;
        f.put("room", "room_v", branch.volts);
        f.put("room", "room_limit_a", branch.rating);
        f.put("room", "room_card", branch.card_installed ? 1. : 0.);
        f.put("room", "room_meter_w", branch.meter_w);
        f.put("room", "room_card_w", branch.outlet_open() ? 0. : branch.card_w);
        f.store();
    }
    void stage_branch_out(Frame& f) {
        f.load();
        auto& m = f.m;
        const auto i = std::size_t(f.s("power_idx_branch"));
        auto& branch = m.branches[i];
        branch.amps = m.state["room_amps"];
        for (const auto& unit : m.transformers)
            if (unit.branch == branch.id && unit.primary_v > 0.) branch.amps += unit.primary_w / unit.primary_v;
        f.a("branch_room_trip")[i] = m.state["room_trip"];
        f.s("power_idx_branch") += 1.;
        f.store();
    }

    // A rack strip: the wall's volts and its outlets' admittances in, the strip's draw and its outlets' volts out.
    void stage_rack_in(Frame& f) {
        f.load();
        auto& m = f.m;
        const auto i = std::size_t(f.s("power_idx_rack"));
        f.s("power_done_rack") = i >= m.racks.size() ? 1. : 0.;
        if (i < m.racks.size()) {
            auto& rack = m.racks[i];
            rack.columns["wall_v"] = m.branches[branch_index(m, rack.branch)].volts;
            for (const auto& outlet : rack.outlets)
                rack.columns["outlet_" + std::to_string(outlet.index) + "_admittance_s"] =
                    outlet.connected ? outlet.admittance : 0.;
            for (const auto& name : m.kernels.at("rack_strip").inputs) {
                const auto at = rack.columns.find(name);
                f.s("rack_strip." + name) = at == rack.columns.end() ? 0. : at->second;
            }
        }
        f.store();
    }
    void stage_rack_out(Frame& f) {
        f.load();
        auto& m = f.m;
        const auto i = std::size_t(f.s("power_idx_rack"));
        if (i < m.racks.size()) {
            auto& rack = m.racks[i];
            auto& branch = m.branches[branch_index(m, rack.branch)];
            for (const auto& name : m.kernels.at("rack_strip").outputs) rack.columns[name] = f.s("rack_strip." + name);
            const auto amps = std::max(0., rack.columns["strip_a"]);
            rack.wall_w = branch.volts * amps;
            branch.amps += amps;
            for (auto& outlet : rack.outlets) {
                const auto at = rack.columns.find("outlet_" + std::to_string(outlet.index) + "_v");
                outlet.volts = outlet.connected && at != rack.columns.end() ? at->second : 0.;
            }
        }
        f.s("power_idx_rack") += 1.;
        f.store();
    }

    // What the rooms drew: trips, the panels' totals, the feeders' drops, and what is left of the step before the meter.
    void stage_close(Frame& f) {
        f.load();
        auto& m = f.m;
        auto& s = m.state;
        std::map<std::string, double> panel_amps, panel_quadrature;
        double utility_w = 0., transfer_w = 0.;
        for (std::size_t i = 0; i < m.branches.size(); ++i) {
            auto& branch = m.branches[i];
            branch.active_a = branch.amps;
            branch.reactive_a = branch.card_installed && branch.outlet_v() >= 96. ? branch.card_var / branch.volts : 0.;
            branch.amps = std::hypot(branch.active_a, branch.reactive_a);
            if (f.a("branch_room_trip")[i] > .5 || branch.amps > branch.rating) branch.tripped = true;
            if (branch.tripped) branch.amps = 0.;
            if (branch.tripped) branch.volts = 0.;
            if (!branch.tripped) {
                panel_amps[branch.panel] += branch.active_a;
                panel_quadrature[branch.panel] += branch.reactive_a;
            }
        }
        for (auto& [id, panel] : m.panels) {
            panel_amps[id] = std::hypot(panel_amps[id], panel_quadrature[id]);
            if (panel_amps[id] > panel.rating) panel.tripped = true;
        }
        for (auto& fd : m.feeders) {
            fd.amps = !fd.panel.empty() && m.panel_closed(fd.panel) ? panel_amps[fd.panel] : 0.;
            fd.drop_v = fd.amps * fd.loop_ohm;
            (fd.source == Model::Supply::battery ? transfer_w : utility_w) += fd.amps * fd.drop_v;
        }
        double utility_var = 0.;
        for (auto& branch : m.branches) {
            branch.volts = m.branch_feed(branch);
            if (branch.volts == 0.) {
                branch.active_a = branch.reactive_a = branch.amps = 0.;
                for (auto& unit : m.transformers) if (unit.branch == branch.id)
                    unit.primary_v = unit.primary_w = unit.secondary_v = unit.secondary_a = unit.load_ohm = 0.;
                for (auto& rack : m.racks) if (rack.branch == branch.id) {
                    rack.wall_w = 0.;
                    for (auto& outlet : rack.outlets) outlet.volts = 0.;
                }
            }
            const bool backed = m.supply(branch.feeder) == Model::Supply::battery;
            (backed ? transfer_w : utility_w) += branch.volts * branch.active_a;
            if (!backed) utility_var += branch.volts * branch.reactive_a;
        }
        m.utility_var = utility_var;
        if (m.building) s["utility_w"] = utility_w;
        else {
            // Meter final outlet deliveries after room and panel trips. Preserve the compiled charger draw.
            const double nominal_transfer_w = s["panel_v"] * s["load_a"];
            s["source_w"] = transfer_w + std::max(0., s["source_w"] - nominal_transfer_w);
            s["actual_utility_branch_w"] = utility_w;
        }
        f.store();
    }

    // The step ends: the meter's results are the state (a building has no meter), and the machine has stepped.
    void stage_meter_out(Frame& f) {
        f.load();
        auto& m = f.m;
        auto& s = m.state;
        if (f.s("power_meter_due") != 0.) {
            s["utility_kwh"] = s["utility_kwh_next"];
            s["export_kwh"] = m.read("export_kwh_next");
            s["export_credit"] = m.read("credit_next");
            s["battery_soc"] = s["battery_soc_next"];
            s["bank_ocv"] = s["bank_ocv_next"];
            if (s["mains_v"] > 0. && s["utility_w"] / s["mains_v"] > m.service_rating) m.utility_closed = false;
        }
        ++m.revision;
        f.s("power_step_due") = 0.;
        f.s("power_step_dt") = 0.;
        f.s("power_meter_due") = 0.;
        f.s("power_changed") = 1.;
        f.store();
    }

    // ---- the game's meter, and what the machine tells the world ------------------------------------------------------------
    void stage_probe_in(Frame& f) {
        if (f.s("power_changed") == 0.) return;
        f.load();
        auto& m = f.m;
        f.s("power_detect_pending") = 0.;
        const auto& probe = m.probe;
        if (probe.index >= 0 && std::size_t(probe.index) < m.branches.size()) {
            const auto& b = m.branches[std::size_t(probe.index)];
            const double v = probe.outlet ? b.outlet_v() : b.volts;
            // The mounted room load card is the addressable receptacle load. Fixed lights, transformers and rack
            // feeds remain on the branch.
            const double active = probe.outlet ? (b.card_installed && v >= 96. ? b.card_w / v : 0.) : b.active_a;
            ask_detect(f, 3, std::size_t(probe.index), 0., v, active, v > 0. ? b.reactive_a : 0.,
                       b.outlet_v() > 0. ? b.leakage_a : 0., probe.offset);
        }
        f.store();
    }

    void stage_publish(Frame& f, const ToolRowPortAccess& ports) {
        f.load();
        auto& m = f.m;
        if (f.s("power_detect_pending") != 0. && int(f.s("power_detect_kind")) == 3) {
            m.probe_reading = detected(m);
            f.s("power_detect_pending") = 0.;
        }
        if (f.s("power_changed") != 0. && ports.can_publish(ports.host, 0, 1)) {
            // What the house draws from the utility, at the volts it has there, as a constant admittance on the
            // 240 V winding: Y = conj(S) / |V|^2, the same in every phase slot (the backbone reads its port's).
            BoundaryNorton norton{};
            if (m.utility_closed) {
                const double v = std::max(1., 2. * m.grid_voltage);
                const double watts = m.read("utility_w"), vars = m.utility_var;
                for (int k = 0; k < 3; ++k) {
                    norton.admittance_re[k] = watts / (v * v);
                    norton.admittance_im[k] = -vars / (v * v);
                }
            }
            if (ports.publish(ports.host, 0, &norton, sizeof(norton))) f.s("power_changed") = 0.;
        }
        // The run and demand to the generator card, when they change.
        const GeneratorLinkRequest request{m.read("gen_run") > .5 ? 1. : 0., std::max(0., m.read("gen_demand_w"))};
        if ((request.start != request_.start || request.demand_w != request_.demand_w) &&
            ports.can_publish(ports.host, 1, 1) && ports.publish(ports.host, 1, &request, sizeof(request)))
            request_ = request;
        f.store();
    }

    PowerStage stage_;
    Model base_, m_;
    GeneratorLinkRequest request_{-1., -1.};
};
}  // namespace

ITool* make_house_power(PowerStage stage) { return new HousePowerRow(stage); }
}  // namespace studio::machines
