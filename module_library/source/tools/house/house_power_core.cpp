// The house's power, below its transformer. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens
// here. The simulation below is the one studio_house_power.cpp stepped in the shell, moved unchanged.
#include "house_power_core.h"

#include "tool_api.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace studio::machines {

using Model = HousePowerModel;

void Model::Kernel::run(Columns& state,const Columns& override) {
    for (std::size_t i=0; i<inputs.size(); ++i) {
        const auto alternate = override.find(inputs[i]);
        feed[i] = alternate==override.end() ? state[inputs[i]] : alternate->second;
    }
    call(feed.data(),result.data());
    for (std::size_t i=0; i<outputs.size(); ++i) {
        if (!std::isfinite(result[i])) throw std::runtime_error("House power produced a nonfinite "+outputs[i]);
        state[outputs[i]]=result[i];
    }
}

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

void HousePowerCore::step(double seconds) {
    auto& s=m.state;
    auto& branches_=m.branches;
    auto& transformers_=m.transformers;
    auto& racks_=m.racks;
    auto& feeders_=m.feeders;
    auto& kernels_=m.kernels;
    s["dt"]=seconds;
    if (m.building) s["mains_v"]=m.utility_closed?m.grid_voltage:0.;
    else {
    s["utility_v"]=m.utility_closed?m.grid_voltage:0.;
    s["load_w"]=s["utility_load_w"]=0.;
    for (const auto& branch:branches_) {
        if ((branch.ground_open && !branch.outlet_open()) || !branch.closed || branch.tripped || !m.panel_closed(branch.panel) || m.supply(branch.feeder)==Model::Supply::off) continue;
        auto& demand=s[m.supply(branch.feeder)==Model::Supply::battery?"load_w":"utility_load_w"];
        demand+=branch.card_installed?(branch.outlet_open()?0.:branch.card_w):branch.meter_w;
        for (const auto& unit:transformers_) if (unit.branch==branch.id) demand+=unit.primary_w;
        for (const auto& rack:racks_) if (rack.branch==branch.id) demand+=rack.wall_w;
    }
    for (const auto& f:feeders_) if (!f.panel.empty() && m.panel_closed(f.panel) && f.source!=Model::Supply::off)
        s[f.source==Model::Supply::battery?"load_w":"utility_load_w"]+=f.amps*f.drop_v;
    kernels_.at("start").run(s);
    kernels_.at("transfer").run(s);
    kernels_.at("feeder").run(s);
    s["source"]=s.at("selected_source");
    Model::Columns supply_inputs{{"utility_v",s.at("transfer_utility_v")},{"utility_ohm",s.at("transfer_utility_ohm")}};
    if (s.at("battery_soc")>=1.) supply_inputs.emplace("bank_charge_limit_a",0.);
    kernels_.at("supply").run(s,supply_inputs);
    s["utility_out_t"]=s.at("utility_out_t_next");
    s["ags_latch"]=s.at("ags_latch_next");
    s["gen_ok_t"]=s.at("gen_ok_t_next");
    for (auto& unit:transformers_) {
        const auto branch=std::find_if(branches_.begin(),branches_.end(),
                                      [&](const auto& row){return row.id==unit.branch &&
                                          (row.room==unit.room || (row.id=="studio-lighting" && unit.room=="photo_studio"));});
        if (branch==branches_.end()) throw std::runtime_error("Transformer has no room feed: "+unit.id);
        unit.primary_v=m.branch_feed(*branch);
        kernels_.at("transformer").run(s,{{"primary_v",unit.primary_v},{"secondary_nominal_v",unit.rated_v},
            {"secondary_limit_a",unit.rated_a},{"efficiency",unit.efficiency},{"analog_amps",.12},
            {"work_fraction",unit.timing?unit.work_fraction:0.},{"field_bytes",unit.field_bytes},
            {"winding_card",unit.card_installed?1.:0.}});
        unit.secondary_v=s.at("secondary_v");
        unit.secondary_a=s.at("secondary_a");
        unit.load_ohm=s.at("secondary_load_ohm");
        unit.primary_w=s.at("primary_w");
    }
    }

    std::map<std::string,double> panel_amps, panel_quadrature;
    double utility_w=0., transfer_w=0.;
    for (auto& branch:branches_) {
        branch.volts=m.branch_feed(branch);
        if (branch.protection!=Model::Protection::none && branch.volts>0. && !branch.ground_open &&
            branch.leakage_a>0. && detect(branch.volts,0.,0.,branch.leakage_a).trip) {
            branch.ground_open=true;
            if (!branch.outlet_open()) branch.volts=0.;
        }
        kernels_.at("room").run(s,{{"room_v",branch.volts},{"room_limit_a",branch.rating},
            {"room_card",branch.card_installed?1.:0.},{"room_meter_w",branch.meter_w},{"room_card_w",branch.outlet_open()?0.:branch.card_w}});
        branch.amps=s.at("room_amps");
        for (const auto& unit:transformers_)
            if (unit.branch==branch.id && unit.primary_v>0.) branch.amps+=unit.primary_w/unit.primary_v;
        for (auto& rack:racks_) {
            if (rack.branch!=branch.id) continue;
            rack.columns["wall_v"]=branch.volts;
            for (const auto& outlet:rack.outlets)
                rack.columns["outlet_"+std::to_string(outlet.index)+"_admittance_s"]=outlet.connected?outlet.admittance:0.;
            kernels_.at("rack_strip").run(rack.columns);
            const auto amps=std::max(0.,rack.columns.at("strip_a"));
            rack.wall_w=branch.volts*amps;
            branch.amps+=amps;
            for (auto& outlet:rack.outlets)
                outlet.volts=outlet.connected?rack.columns.at("outlet_"+std::to_string(outlet.index)+"_v"):0.;
        }
        branch.active_a=branch.amps;
        branch.reactive_a=branch.card_installed && branch.outlet_v()>=96.?branch.card_var/branch.volts:0.;
        branch.amps=std::hypot(branch.active_a,branch.reactive_a);
        if (s.at("room_trip")>.5 || branch.amps>branch.rating) branch.tripped=true;
        if (branch.tripped) branch.amps=0.;
        if (branch.tripped) branch.volts=0.;
        if (!branch.tripped) {
            panel_amps[branch.panel]+=branch.active_a;
            panel_quadrature[branch.panel]+=branch.reactive_a;
        }
    }
    for (auto& [id,panel]:m.panels) {
        panel_amps[id]=std::hypot(panel_amps[id],panel_quadrature[id]);
        if (panel_amps[id]>panel.rating) panel.tripped=true;
    }
    for (auto& f:feeders_) {
        f.amps=!f.panel.empty() && m.panel_closed(f.panel)?panel_amps[f.panel]:0.;
        f.drop_v=f.amps*f.loop_ohm;
        (f.source==Model::Supply::battery?transfer_w:utility_w)+=f.amps*f.drop_v;
    }
    double utility_var=0.;
    for (auto& branch:branches_) {
        branch.volts=m.branch_feed(branch);
        if (branch.volts==0.) {
            branch.active_a=branch.reactive_a=branch.amps=0.;
            for (auto& unit:transformers_) if (unit.branch==branch.id)
                unit.primary_v=unit.primary_w=unit.secondary_v=unit.secondary_a=unit.load_ohm=0.;
            for (auto& rack:racks_) if (rack.branch==branch.id) {
                rack.wall_w=0.;
                for (auto& outlet:rack.outlets) outlet.volts=0.;
            }
        }
        const bool backed=m.supply(branch.feeder)==Model::Supply::battery;
        (backed?transfer_w:utility_w)+=branch.volts*branch.active_a;
        if (!backed) utility_var+=branch.volts*branch.reactive_a;
    }
    if (m.building) {
        s["utility_w"]=utility_w;
        m.utility_var=utility_var;
        ++m.revision;
        return;
    }
    // Meter final outlet deliveries after room and panel trips. Preserve the compiled charger draw.
    const double nominal_transfer_w=s.at("panel_v")*s.at("load_a");
    s["source_w"]=transfer_w+std::max(0.,s.at("source_w")-nominal_transfer_w);
    s["actual_utility_branch_w"]=utility_w;
    kernels_.at("meter").run(s);
    s["utility_kwh"]=s.at("utility_kwh_next");
    s["export_kwh"]=m.read("export_kwh_next");
    s["export_credit"]=m.read("credit_next");
    s["battery_soc"]=s.at("battery_soc_next");
    s["bank_ocv"]=s.at("bank_ocv_next");
    if (s.at("mains_v")>0. && s.at("utility_w")/s.at("mains_v")>m.service_rating) m.utility_closed=false;
    m.utility_var=utility_var;
    ++m.revision;
}

void HousePowerCore::apply() { step(0.); m.save_due=true; }

void HousePowerCore::set_sunlight_fraction(double fraction) {
    m.state["pv_available_a"]=m.authored_pv_amps*std::clamp(fraction,0.,1.);
}

Model::Reading HousePowerCore::detect(double v,double i,double q,double leakage,double offset) {
    auto& detector=m.kernels.at("gaussian-current-detector");
    const auto current=std::hypot(i,q);
    detector.run(m.state,{{"sense_v",v},{"active_a",i},{"quadrature_a",q},{"offset_sigma",offset},
                          {"line_a",current+leakage},{"return_a",current}});
    return {m.read("detected_w"),m.read("detected_a"),m.read("detected_v"),m.read("inductive_var"),
            m.read("resistive_ohm"),m.read("imbalance_a"),m.read("ground_trip")>.5};
}

Model::Reading HousePowerCore::measure(const Model::Breaker& b,bool outlet,double offset) {
    const double v=outlet?b.outlet_v():b.volts;
    // The mounted room load card is the addressable receptacle load.
    // Fixed lights, transformers and rack feeds remain on the branch.
    const double active=outlet?(b.card_installed && v>=96.?b.card_w/v:0.):b.active_a;
    return detect(v,active,v>0.?b.reactive_a:0.,b.outlet_v()>0.?b.leakage_a:0.,offset);
}

// What the game's meter reads where it is held, so the shell shows it from the state without running the detector.
void HousePowerCore::take_probe() {
    const auto& probe=m.probe;
    if (probe.index<0 || std::size_t(probe.index)>=m.branches.size() ||
        !m.kernels.contains("gaussian-current-detector")) return;
    m.probe_reading=measure(m.branches[std::size_t(probe.index)],probe.outlet,probe.offset);
}

void HousePowerCore::set_leakage(Model::Breaker& b,double amps) {
    if (b.protection==Model::Protection::none || !std::isfinite(amps) || amps<0.) return;
    b.leakage_a=amps;
    apply();
}

void HousePowerCore::test_ground(Model::Breaker& b) {
    if (b.protection==Model::Protection::none || b.outlet_v()<=0.) return;
    if (detect(b.volts,b.active_a,b.reactive_a,.006).trip) b.ground_open=true;
    apply();
}

void HousePowerCore::reset_ground(Model::Breaker& b) {
    if (!b.ground_open) return;
    b.ground_open=false;
    const double v=m.branch_feed(b);
    if (v<=0. || detect(v,0.,0.,b.leakage_a).trip) b.ground_open=true;
    apply();
}

void HousePowerCore::adjust_reactive(Model::Breaker& b,double delta) {
    if (!b.card_installed) return;
    b.card_var=std::clamp(b.card_var+delta,0.,240.*b.rating);
    apply();
}

void HousePowerCore::switch_branch(Model::Breaker& branch) {
    if (branch.tripped) { branch.tripped=false; branch.closed=true; }
    else branch.closed=!branch.closed;
    apply();
}

void HousePowerCore::select_supply(const std::string& id,Model::Supply source) {
    auto it=std::ranges::find(m.feeders,id,&Model::Feeder::id);
    if (it==m.feeders.end() || !it->switched) return;
    auto& feed=it->source;
    if (feed==source) return;
    // Open both poles before engaging the opposite bus. Downstream
    // mains, trips and branch breaker handles keep their own positions.
    if (feed!=Model::Supply::off && source!=Model::Supply::off) {
        feed=Model::Supply::off;
        step(0.);
    }
    feed=source;
    apply();
}

void HousePowerCore::switch_panel(std::string_view id) {
    auto& panel=m.panels.at(std::string(id));
    if (panel.tripped) { panel.tripped=false; panel.closed=true; }
    else panel.closed=!panel.closed;
    apply();
}

void HousePowerCore::swap_card(Model::Breaker& branch) {
    if (branch.card.empty()) return;
    branch.card_installed=!branch.card_installed;
    apply();
}

void HousePowerCore::adjust_card(Model::Breaker& branch,double delta) {
    if (!branch.card_installed) return;
    branch.card_w=std::clamp(branch.card_w+delta,0.,240.*branch.rating);
    apply();
}

void HousePowerCore::export_contract(bool enabled,double rate) {
    if (!std::isfinite(rate) || rate<0.) return;
    m.state["contract_active"]=enabled?1.:0.;
    m.state["contract_rate"]=rate;
    apply();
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

namespace {
class HousePowerMachine final : public ITool {
public:
    HousePowerMachine(std::string id, HousePowerCore core) : id_(std::move(id)), core_(std::move(core)) {}
    const char* id_cstr() const noexcept override { return id_.c_str(); }
    const char* name_cstr() const noexcept override { return "House power"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 8; }
    ToolRowPort row_port(int32_t pin) const override {
        switch (pin) {
        case 0: return {ToolPortKind::Argument, 0.f, .25f, "room clock", std::uint32_t(sizeof(ClockSample))};
        case 1: return {ToolPortKind::Argument, 0.f, .5f, "service volts", std::uint32_t(sizeof(BoundaryVolts))};
        case 2: return {ToolPortKind::Argument, 0.f, .75f, "orders", std::uint32_t(sizeof(HousePowerOrder))};
        case 3: return {ToolPortKind::Return, 1.f, .33f, "service norton", std::uint32_t(sizeof(BoundaryNorton))};
        case 4: return {ToolPortKind::Return, 1.f, .67f, "state", std::uint32_t(sizeof(HousePowerModel*))};
        case 6: return {ToolPortKind::Argument, 0.f, .95f, "generator reading", std::uint32_t(sizeof(GeneratorLinkReading))};
        case 7: return {ToolPortKind::Return, 1.f, .9f, "generator request", std::uint32_t(sizeof(GeneratorLinkRequest))};
        default: return {ToolPortKind::Argument, 0.f, .9f, "sunlight", std::uint32_t(sizeof(double))};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        auto& m = core_.m;
        bool changed = false;
        std::size_t used{};
        // the utility supply: the backbone's volts at the house transformer's 240 V secondary, 120 V a leg
        for (BoundaryVolts volts{}; ports.consume(ports.host, 1, &volts, sizeof(volts), &used);) {
            if (used != sizeof(volts)) continue;
            double magnitude = 0.;
            for (int k = 0; k < 3; ++k) magnitude = std::max(magnitude, std::hypot(volts.re[k], volts.im[k]));
            m.grid_voltage = magnitude / 2.;
        }
        for (HousePowerOrder order{}; ports.consume(ports.host, 2, &order, sizeof(order), &used);)
            if (used == sizeof(order)) {
                obey(order);
                m.answered = std::max(m.answered, order.ticket);
                changed = true;
            }
        // the sun on the solar array, from the heavens
        for (double sunlight{}; ports.consume(ports.host, 5, &sunlight, sizeof(sunlight), &used);)
            if (used == sizeof(sunlight) && std::isfinite(sunlight)) {
                core_.set_sunlight_fraction(sunlight);
                changed = true;
            }
        for (ClockSample sample{}; ports.consume(ports.host, 0, &sample, sizeof(sample), &used);) {
            if (used != sizeof(sample) || !std::isfinite(sample.seconds)) continue;
            if (have_clock_) pending_ += std::max(0., sample.seconds - last_clock_);
            last_clock_ = sample.seconds;
            have_clock_ = true;
        }
        // Its first step, once it has its supply: the state everything starts from.
        if (!started_) {
            core_.step(0.);
            started_ = changed = true;
        }
        for (GeneratorLinkReading r{}; ports.consume(ports.host, 6, &r, sizeof(r), &used);) {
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
        if (pending_ >= .25) {
            core_.step(pending_);
            pending_ = 0.;
            changed = true;
        }
        if (changed) {
            core_.take_probe();
            outbox_ = std::make_unique<HousePowerModel>(m);
            m.save_due = false;
            norton_due_ = true;
        }
        if (norton_due_ && ports.can_publish(ports.host, 3, 1)) {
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
            ports.publish(ports.host, 3, &norton, sizeof(norton));
            norton_due_ = false;
        }
        // The run and demand to the generator card, when they change.
        const GeneratorLinkRequest request{m.read("gen_run") > .5 ? 1. : 0., std::max(0., m.read("gen_demand_w"))};
        if ((request.start != request_.start || request.demand_w != request_.demand_w) &&
            ports.can_publish(ports.host, 7, 1) && ports.publish(ports.host, 7, &request, sizeof(request)))
            request_ = request;
        if (outbox_ && ports.can_publish(ports.host, 4, 1)) {
            auto* state = outbox_.release();
            if (!ports.publish(ports.host, 4, &state, sizeof(state))) delete state;
        }
    }
private:
    GeneratorLinkRequest request_{-1., -1.};
    HousePowerModel::Breaker* branch(int index) {
        auto& rows = core_.m.branches;
        return index >= 0 && std::size_t(index) < rows.size() ? &rows[std::size_t(index)] : nullptr;
    }
    void obey(const HousePowerOrder& order) {
        auto& m = core_.m;
        const auto* v = order.value;
        switch (order.kind) {
        case HousePowerOrder::switch_branch: if (auto* b = branch(order.index)) core_.switch_branch(*b); break;
        case HousePowerOrder::test_ground: if (auto* b = branch(order.index)) core_.test_ground(*b); break;
        case HousePowerOrder::reset_ground: if (auto* b = branch(order.index)) core_.reset_ground(*b); break;
        case HousePowerOrder::set_leakage: if (auto* b = branch(order.index)) core_.set_leakage(*b, v[0]); break;
        case HousePowerOrder::adjust_reactive: if (auto* b = branch(order.index)) core_.adjust_reactive(*b, v[0]); break;
        case HousePowerOrder::swap_card: if (auto* b = branch(order.index)) core_.swap_card(*b); break;
        case HousePowerOrder::adjust_card: if (auto* b = branch(order.index)) core_.adjust_card(*b, v[0]); break;
        case HousePowerOrder::select_supply:
            if (order.index >= 0 && std::size_t(order.index) < m.feeders.size())
                core_.select_supply(m.feeders[std::size_t(order.index)].id, HousePowerModel::Supply(int(v[0])));
            break;
        case HousePowerOrder::switch_transfer: m.transfer_closed = !m.transfer_closed; core_.apply(); break;
        case HousePowerOrder::switch_panel: {
            auto at = m.panels.begin();
            if (order.index < 0 || std::size_t(order.index) >= m.panels.size()) break;
            std::advance(at, order.index);
            core_.switch_panel(at->first);
            break;
        }
        case HousePowerOrder::switch_utility: m.utility_closed = !m.utility_closed; core_.apply(); break;
        case HousePowerOrder::export_contract: core_.export_contract(v[0] > .5, v[1]); break;
        case HousePowerOrder::cycle_generator:
            m.state["gen_mode"] = std::fmod(m.read("gen_mode") + 1., 3.);
            core_.apply();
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
            core_.apply();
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
        case HousePowerOrder::sunlight: core_.set_sunlight_fraction(v[0]); break;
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
        case HousePowerOrder::save: m.save_due = true; break;
        case HousePowerOrder::meter_probe: m.probe = {order.index, v[0] > .5, v[1]}; break;
        default: break;
        }
    }

    std::string id_;
    HousePowerCore core_;
    std::unique_ptr<HousePowerModel> outbox_;
    double pending_{}, last_clock_{};
    bool have_clock_{}, started_{}, norton_due_{};
};
}  // namespace

ITool* make_house_power(std::string id, HousePowerCore core) {
    return new HousePowerMachine(std::move(id), std::move(core));
}
}  // namespace studio::machines
