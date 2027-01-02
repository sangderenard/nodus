// Light and Light Controls. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "light_board.h"

#include "pixel_canvas.h"
#include "row_settings.h"
#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace studio::machines {
namespace {

template<class T> T* columns(const ToolTableObject& table, const char* name, std::size_t n = 1) {
    std::uint64_t count{};
    const char* kind{};
    auto* data = table.field(table.host,name,&count,&kind);
    const std::string_view expected = std::is_same_v<T,double> ? "float64" : "int64";
    if (!data || count != n || !kind || kind != expected) throw std::runtime_error("Invalid board field " + std::string(name));
    return static_cast<T*>(data);
}
double table_dt(const ToolTableObject& table) {
    std::uint64_t count{};
    const char* kind{};
    const auto* dt = static_cast<const double*>(table.field(table.host,"dt",&count,&kind));
    return dt && count && kind && std::string_view(kind) == "float64" && std::isfinite(*dt) ? *dt : 0.;
}

enum class LightStage { in, out };

class Light final : public ITool {
public:
    explicit Light(LightStage stage) : stage_(stage) {}
    ~Light() override {
        if (pending_) nodus_tensor_destroy(pending_);
        if (profile_pending_) nodus_tensor_destroy(profile_pending_);
    }
    const char* id_cstr() const noexcept override { return stage_ == LightStage::in ? "light_in" : "light_out"; }
    // Settings: the map seed, Ethernet address, stops, sources and source lists (magic 'LITE', version 1).
    bool serialize(OutputArchive& out) const override { return c_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        LightConfig c;
        if (!c.deserialize(in)) return false;
        c_ = std::move(c);
        observed_seed_ = c_.map_seed;
        return true;
    }
    const char* name_cstr() const noexcept override { return stage_ == LightStage::in ? "Light in" : "Light out"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return stage_ == LightStage::in ? 12 : 5; }
    ToolRowPort row_port(int32_t i) const override {
        if (stage_ == LightStage::out) {
            switch (i) {
            case 0: return {ToolPortKind::Return,1.f,.3f,"state",sizeof(LightState)};
            case 1: return {ToolPortKind::Return,1.f,.35f,"source mix",8};
            case 2: return {ToolPortKind::Return,1.f,.4f,"lighting",8};
            case 3: return {ToolPortKind::Return,1.f,.45f,"sources",8};
            default: return {ToolPortKind::Return,1.f,.5f,"profile frame",8};
            }
        }
        switch (i) {
        case 0: return {ToolPortKind::Argument,0.f,.5f,"ray_in",8};
        case 1: return {ToolPortKind::Return,1.f,.5f,"ray_work",8};
        case 2: return {ToolPortKind::Return,1.f,.75f,"route_order",sizeof(LightRoute)};
        case 3: return {ToolPortKind::Argument,0.f,.75f,"route_reply",sizeof(LightRoute)};
        case 4: return {ToolPortKind::Argument,0.f,.25f,"controls",sizeof(LightPanelOut)};
        case 5: return {ToolPortKind::Argument,0.f,.25f,"rate",sizeof(double)};
        case 6: return {ToolPortKind::Argument,0.f,.25f,"hold",sizeof(std::uint8_t)};
        case 7: return {ToolPortKind::Argument,0.f,.25f,"link",sizeof(std::uint8_t)};
        case 8: return {ToolPortKind::Argument,0.f,.3f,"seed",sizeof(std::uint32_t)};
        case 9: return {ToolPortKind::Argument,0.f,.35f,"limits",sizeof(LightLimitControl)};
        case 10: return {ToolPortKind::Argument,0.f,.4f,"branch light levels",8};
        default: return {ToolPortKind::Argument,0.f,.45f,"emitter readings",8};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports || !context.object) return;
        const auto& port = *context.row_ports;
        const auto& table = *context.object;
        std::uint64_t probe{};
        const char* kind{};
        if (!table.field(table.host,"adjustments",&probe,&kind)) return;   // not Light's table: nothing to do
        try {
            if (stage_ == LightStage::out) { finish(table,port); return; }
            if (!started_) start(table);
            bool sent = false, changed = false;
            std::size_t size{};
            if (!pending_) port.consume(port.host,0,&pending_,sizeof(pending_),&size);
            if (pending_ && port.can_publish(port.host,1,1) && port.publish(port.host,1,&pending_,sizeof(pending_))) {
                pending_ = 0;
                sent = true;
            }
            if (order_ && port.can_publish(port.host,2,1) && port.publish(port.host,2,&*order_,sizeof(LightRoute))) order_.reset();
            LightRoute reply{};
            if (port.consume(port.host,3,&reply,sizeof(reply),&size) && size == sizeof(reply) && reply[0] == sequence_) {
                *columns<std::int64_t>(table,"route") = reply[1];
                reply_ = reply;
                changed = true;
            }
            LightPanelOut sample{};
            if (port.consume(port.host,4,&sample,sizeof(sample),&size) && size == sizeof(sample)) {
                auto* settings = columns<double>(table,"adjustments",light_adjustment_count);
                for (std::size_t i = 0; i < sample.chamber.size(); ++i)
                    if (!panel_ || (*panel_)[i] != sample.chamber[i]) settings[i] = sample.chamber[i];
                panel_ = sample.chamber;
                if (sample.command >= 0) source_control(table,sample.command,sample.steps);
                changed = true;
            }
            double rate{};
            if (port.consume(port.host,5,&rate,sizeof(rate),&size) && size == sizeof(rate) && std::isfinite(rate)) {
                columns<double>(table,"adjustments",light_adjustment_count)[light_slot_rate] = std::clamp(rate,.05,4.);
                changed = true;
            }
            std::uint8_t pressed{};
            if (port.consume(port.host,6,&pressed,sizeof(pressed),&size) && size == sizeof(pressed) && pressed) {
                auto& hold = *columns<std::int64_t>(table,"hold");
                hold = !hold;
                changed = true;
            }
            if (port.consume(port.host,7,&pressed,sizeof(pressed),&size) && size == sizeof(pressed) && pressed) {
                reply_.reset();
                order_ = LightRoute{++sequence_,c_.ethernet_address,80};
                changed = true;
            }
            for (std::uint32_t seed{}; port.consume(port.host,8,&seed,sizeof(seed),&size);)
                if (size == sizeof(seed)) observed_seed_ = seed;
            for (LightLimitControl control{}; port.consume(port.host,9,&control,sizeof(control),&size);) {
                if (size != sizeof(control)) continue;
                auto& value = *columns<std::int64_t>(table,control.which ? "exposure_limit" : "light_limit");
                const auto stops = control.which ? c_.exposure_limits : c_.scene_limits;
                value = control.steps ? std::clamp<std::int64_t>(value+control.steps,0,stops-1) : (value+1)%stops;
                changed = true;
            }
            if (!c_.sources.empty()) {
                for (int pin : {10,11}) {
                    std::uint64_t handle{};
                    while (port.consume(port.host,pin,&handle,sizeof(handle),&size)) {
                        if (size != sizeof(handle) || !handle) continue;
                        NodusTensorDesc desc{};
                        std::string text;
                        if (nodus_tensor_describe(handle,&desc)==NODUS_OK && desc.dtype==NODUS_DTYPE_U8 &&
                            desc.rank==1 && desc.total_bytes<=1024*1024) {
                            text.resize(std::size_t(desc.total_bytes));
                            if (nodus_tensor_read(handle,0,text.data(),text.size())!=std::int64_t(text.size())) text.clear();
                        }
                        nodus_tensor_destroy(handle);
                        std::istringstream lines(text);
                        std::string group,profile;
                        double gain{};
                        auto* gains=columns<double>(table,pin==10 ? "branch_light_gain" : "emitter_light_gain",c_.sources.size());
                        while (lines >> std::quoted(group)) {
                            if (pin==11 && !(lines >> std::quoted(profile))) break;
                            if (!(lines >> gain)) break;
                            if (!std::isfinite(gain) || gain<0.) continue;
                            for (std::size_t i=0;i<c_.sources.size();++i)
                                if (c_.sources[i].second==group && (pin==10 || c_.sources[i].first==profile) && gains[i]!=gain) {
                                    gains[i]=gain;
                                    *columns<double>(table,"light_mix_due")=1.;
                                    ++columns<std::int64_t>(table,"source_selection",5)[4];
                                    changed=true;
                                }
                        }
                    }
                }
            }
            changed |= step(table,table_dt(table),sent);
            *columns<double>(table,"light_changed") = changed ? 1. : 0.;
            auto* reply_field = columns<std::int64_t>(table,"light_reply",4);
            reply_field[0] = reply_.has_value();
            for (int i = 0; i < 3; ++i) reply_field[1+i] = reply_ ? (*reply_)[std::size_t(i)] : 0;
        } catch (const std::exception&) {
            context.succeeded = false;
        }
    }

private:
    // The thermal law answered earlier in this very tick: its temperatures are taken, and the board's state published.
    void finish(const ToolTableObject& table, const ToolRowPortAccess& port) {
        if (auto& ready = *columns<double>(table,"thermal_ready"); ready != 0.) {
            std::copy_n(columns<double>(table,"thermal_next",48),48,columns<double>(table,"temperature",48));
            ready = 0.;
        }
            if (*columns<double>(table,"light_changed") != 0.) {
                LightState state{};
                std::copy_n(columns<double>(table,"adjustments",light_adjustment_count),light_adjustment_count,state.settings.begin());
                state.phase = *columns<double>(table,"phase");
                state.optical_load = *columns<double>(table,"optical_load");
                std::copy_n(columns<double>(table,"hull",3),3,state.hull.begin());
                std::copy_n(columns<double>(table,"temperature",48),48,state.temperature.begin());
                state.jobs = *columns<std::int64_t>(table,"jobs");
                state.hold = *columns<std::int64_t>(table,"hold");
                state.light_limit = *columns<std::int64_t>(table,"light_limit");
                state.exposure_limit = *columns<std::int64_t>(table,"exposure_limit");
                if (!c_.sources.empty()) std::copy_n(columns<std::int64_t>(table,"source_selection",5),5,state.selection);
                const auto* reply_field = columns<std::int64_t>(table,"light_reply",4);
                state.has_reply = reply_field[0] != 0;
                for (int i = 0; i < 3; ++i) state.reply[std::size_t(i)] = reply_field[1+i];
                state.revision = ++revision_;
                lit_state_ = state;
                state_due_ = true;
                lighting_due_ = true;
            }
            if (state_due_ && port.can_publish(port.host,0,1) && port.publish(port.host,0,&lit_state_,sizeof(lit_state_)))
                state_due_=false;
            if (!c_.sources.empty() && *columns<double>(table,"light_mix_due") != 0.) {
                const auto n = 3*c_.sources.size();
                const auto* controls = columns<double>(table,"source_mix",n);
                const auto* branch = columns<double>(table,"branch_light_gain",c_.sources.size());
                const auto* emitters = columns<double>(table,"emitter_light_gain",c_.sources.size());
                lit_mix_.assign(controls,controls+n);
                for (std::size_t i=0;i<c_.sources.size();++i)
                    lit_mix_[3*i]*=emitters[i]>=0. ? emitters[i] : branch[i];
                *columns<double>(table,"light_mix_due")=0.;
                mix_due_=lighting_due_=true;
            }
            if (mix_due_ && port.can_publish(port.host,1,1)) {
                const std::uint64_t shape[]{lit_mix_.size()};
                auto handle = nodus_tensor_create(NODUS_DTYPE_F64,1,shape);
                const auto bytes=lit_mix_.size()*sizeof(double);
                if (handle && nodus_tensor_write(handle,0,lit_mix_.data(),bytes) == std::int64_t(bytes) &&
                    port.publish(port.host,1,&handle,sizeof(handle))) {
                    mix_due_=false;
                }
                else if (handle) nodus_tensor_destroy(handle);
            }
            // The draw's lighting: the newest state and mix as one record to the Phong board.
            if (lighting_due_ && lit_state_.revision && port.can_publish(port.host,2,1)) {
                const std::uint64_t shape[]{sizeof(LightState)+lit_mix_.size()*sizeof(double)};
                auto handle = nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
                if (handle && nodus_tensor_write(handle,0,&lit_state_,sizeof(LightState)) == std::int64_t(sizeof(LightState)) &&
                    (lit_mix_.empty() || nodus_tensor_write(handle,sizeof(LightState),lit_mix_.data(),
                        lit_mix_.size()*sizeof(double)) == std::int64_t(lit_mix_.size()*sizeof(double))) &&
                    port.publish(port.host,2,&handle,sizeof(handle))) lighting_due_ = false;
                else if (handle) nodus_tensor_destroy(handle);
            }
            // The sources, once: the list the draw reads the mix against.
            if (!sources_sent_ && !c_.sources.empty() && port.can_publish(port.host,3,1)) {
                std::string text;
                for (const auto& [profile,group] : c_.sources) {
                    std::ostringstream line;
                    line << std::quoted(profile) << ' ' << std::quoted(group) << '\n';
                    text += line.str();
                }
                const std::uint64_t shape[]{text.size()};
                auto handle = nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
                if (handle && nodus_tensor_write(handle,0,text.data(),std::int64_t(text.size())) == std::int64_t(text.size()) &&
                    port.publish(port.host,3,&handle,sizeof(handle))) sources_sent_ = true;
                else if (handle) nodus_tensor_destroy(handle);
            }
            // The Light profile display: drawn again when the selection or the mix changed, sent when its wire takes it.
            if (c_.profile_width > 0 && c_.profile_height > 0 && !c_.sources.empty() && lit_state_.revision) {
                std::vector<double> drawn(lit_mix_);
                drawn.insert(drawn.end(),std::begin(lit_state_.selection),std::end(lit_state_.selection));
                if (drawn != profile_drawn_) {
                    profile_drawn_ = drawn;
                    if (profile_pending_) nodus_tensor_destroy(profile_pending_);
                    profile_pending_ = draw_profile();
                }
            }
            if (profile_pending_ && port.can_publish(port.host,4,1) &&
                port.publish(port.host,4,&profile_pending_,sizeof(profile_pending_))) profile_pending_ = 0;
    }
    // The display of the sources' mix (the old shell's update_light_profiles): the title, one line a profile or group with its
    // priority, intensity bar and falloff, the selected line marked, seven lines at a time.
    std::uint64_t draw_profile() const {
        const auto* selection = lit_state_.selection;
        const bool grouped = selection[1] != 0, priority = selection[2] != 0, all = selection[3] != 0;
        const auto& list = c_.source_lists[grouped ? 1 : 0];
        struct Row { std::string name; double intensity{1.}, priority{}, falloff{2.}; bool mixed{}, selected{}; };
        std::vector<Row> rows;
        for (std::size_t i = 0; i < list.size(); ++i) {
            Row row{list[i],1.,0.,2.,false,!all && std::size_t(selection[0]) == i};
            bool first = true;
            for (std::size_t s = 0; s < c_.sources.size(); ++s) {
                const auto& [profile,group] = c_.sources[s];
                if ((grouped ? group : profile) != row.name || 3*s+2 >= lit_mix_.size()) continue;
                const double v[3]{lit_mix_[3*s],lit_mix_[3*s+1],lit_mix_[3*s+2]};
                if (first) { row.intensity = v[0]; row.priority = v[1]; row.falloff = v[2]; }
                else if (v[0] != row.intensity || v[1] != row.priority || v[2] != row.falloff) row.mixed = true;
                first = false;
            }
            rows.push_back(std::move(row));
        }
        constexpr PixelColor ink{235,242,224,255}, dim{143,192,167,255};
        PixelCanvas canvas(c_.profile_width,c_.profile_height);
        canvas.clear({19,35,31,255});
        const std::string title = std::string(grouped ? "TRIANGLE GROUP" : "EMISSIVE PROFILE") + (all ? "   ALL" : "") +
                                  (priority ? "   [PRIORITY]" : "   [INTENSITY]");
        canvas.text(10,8,title,1.25f,ink);
        canvas.text(10,32,"SOURCE                         PRI     INTENSITY     FALLOFF",1.f,dim);
        const auto selected = std::find_if(rows.begin(),rows.end(),[](const auto& row) { return row.selected; });
        const auto index = std::size_t(selected-rows.begin());
        constexpr std::size_t visible = 7;
        const auto first = rows.size() > visible && !all ? std::min(index > 3 ? index-3 : 0,rows.size()-visible) : 0;
        for (auto i = first; i < std::min(first+visible,rows.size()); ++i) {
            const auto& row = rows[i];
            const auto y = 52.f+25.f*float(i-first);
            if (row.selected || all) canvas.box(5,y-4,470,23,{35,69,54,255});
            const auto name = row.name.size() > 27 ? "..."+row.name.substr(row.name.size()-24) : row.name;
            canvas.text(10,y,name,1.f,ink);
            if (row.mixed) { canvas.text(258,y,"mixed",1.f,dim); continue; }
            canvas.text(258,y,std::to_string(int(row.priority)),1.f,ink);
            canvas.text(324,y,std::to_string(int(std::lround(row.intensity*100)))+"%",1.f,ink);
            canvas.box(314,y+12,89,3,{39,69,57,255});
            canvas.box(314,y+12,float(row.intensity)*89.f/4.f,3,dim);
            char falloff[12]{};
            std::snprintf(falloff,sizeof(falloff),"%.1f",row.falloff);
            canvas.text(432,y,falloff,1.f,ink);
        }
        return canvas.frame();
    }
    void start(const ToolTableObject& table) {
        constexpr LightKnobs defaults{1.1,1.,1.,1.,1.,.025,1.,1.};
        std::copy(defaults.begin(),defaults.end(),columns<double>(table,"adjustments",light_adjustment_count));
        *columns<std::int64_t>(table,"light_limit") = c_.scene_limits-1;
        *columns<std::int64_t>(table,"exposure_limit") = c_.exposure_limits-1;
        std::fill_n(columns<double>(table,"temperature",48),48,920.);
        if (!c_.sources.empty()) {
            auto* values = columns<double>(table,"source_mix",3*c_.sources.size());
            std::fill_n(columns<double>(table,"branch_light_gain",c_.sources.size()),c_.sources.size(),1.);
            std::fill_n(columns<double>(table,"emitter_light_gain",c_.sources.size()),c_.sources.size(),-1.);
            for (std::size_t i=0; i<c_.sources.size(); ++i) {
                values[3*i] = 1.;
                values[3*i+1] = 0.;
                values[3*i+2] = c_.sources[i].first.starts_with("led-lens-") ? 6. : 2.;
            }
            std::fill_n(columns<std::int64_t>(table,"source_selection",5),5,0);
            *columns<double>(table,"light_mix_due") = 1.;
        }
        seed_elapsed_ = 1.;
        started_ = true;
        step(table,0.,false);
    }
    void source_control(const ToolTableObject& table, std::int64_t command, std::int64_t steps) {
        if (c_.sources.empty()) return;
        auto* state = columns<std::int64_t>(table,"source_selection",5);
        auto& index = state[0];
        auto& grouped = state[1];
        auto& priority = state[2];
        auto& all = state[3];
        if (command == light_source_priority) priority = !priority;
        else if (command == light_source_all) all = !all;
        else if (command == light_source_group) {
            grouped = !grouped;
            index = 0;
        } else if (command == light_source_select) {
            const auto count = static_cast<std::int64_t>(c_.source_lists[grouped].size());
            index = ((index+steps)%count + count)%count;
        } else if (command == light_source_adjust || command == light_source_falloff) {
            const auto& selected = c_.source_lists[grouped].at(index);
            auto* values = columns<double>(table,"source_mix",3*c_.sources.size());
            for (std::size_t i=0; i<c_.sources.size(); ++i) {
                if (!all && (grouped ? c_.sources[i].second : c_.sources[i].first) != selected) continue;
                auto* mix = values + 3*i;
                if (command == light_source_falloff) mix[2] = std::clamp(mix[2]+.1*steps,0.,6.);
                else if (priority) mix[1] = std::clamp(mix[1]+double(steps),-10.,10.);
                else mix[0] = std::clamp(mix[0]+.05*steps,0.,4.);
            }
            *columns<double>(table,"light_mix_due") = 1.;
        } else return;
        ++state[4];
    }
    bool step(const ToolTableObject& table, double seconds, bool activity) {
        const auto dt = std::clamp(seconds,0.,1./60.);
        auto& load = *columns<double>(table,"optical_load");
        if (activity) {
            load = std::min(1., load+.24);
            ++*columns<std::int64_t>(table,"jobs");
        }
        const auto* setting = columns<double>(table,"adjustments",light_adjustment_count);
        const auto period = setting[light_slot_refresh];
        if (dt == 0. && seed_elapsed_ < period) return activity;
        load *= std::exp(-dt/6.);
        if ((seed_elapsed_ += dt) >= period) {
            seed_elapsed_ = 0.;
            auto seed = observed_seed_;
            auto* hull = columns<double>(table,"hull",3);
            for (int i = 0; i < 3; ++i) {
                seed = seed*1664525u+1013904223u;
                hull[i] = 6.283185307179586*(seed >> 8)/16777216.;
            }
        }
        auto& phase = *columns<double>(table,"phase");
        if (!*columns<std::int64_t>(table,"hold")) phase = std::fmod(phase+dt*setting[light_slot_rate],6.283185307179586);
        auto* previous = columns<double>(table,"temperature",48);
        auto* neighbor_in = columns<double>(table,"thermal_neighbors",48);
        auto* load_in = columns<double>(table,"thermal_load",48);
        auto* radius_in = columns<double>(table,"thermal_radius",48);
        *columns<double>(table,"thermal_dt") = dt;
        *columns<double>(table,"thermal_diffusion") = setting[light_slot_diffusion];
        *columns<double>(table,"thermal_cooling") = setting[light_slot_cooling];
        for (int ring=0; ring<3; ++ring) for (int sector=0; sector<16; ++sector) {
            const auto i = ring*16+sector;
            const double neighbors = .25*(previous[ring*16+(sector+15)%16]+previous[ring*16+(sector+1)%16]+
                                          previous[std::max(0,ring-1)*16+sector]+previous[std::min(2,ring+1)*16+sector]);
            const double spot = .5+.5*std::cos(sector*.392699081698724-phase);
            const auto hotspot = .975 + setting[light_slot_contrast]*(.55+.85*spot-.975);
            neighbor_in[i] = neighbors;
            load_in[i] = (170.+540.*load)*hotspot*setting[light_slot_heat];
            radius_in[i] = ring*.5;
        }
        // The law row after this one computes thermal_next; light_out takes it into temperature in this same tick.
        *columns<double>(table,"thermal_ready") = 1.;
        return true;
    }

    LightStage stage_;
    LightConfig c_;
    std::uint64_t pending_{};
    std::uint32_t observed_seed_{};
    double seed_elapsed_{};
    std::optional<LightRoute> order_, reply_;
    std::optional<LightKnobs> panel_;
    std::int64_t sequence_{};
    std::uint64_t revision_{};
    bool started_{}, lighting_due_{}, state_due_{}, mix_due_{};
    LightState lit_state_{};
    std::vector<double> lit_mix_, profile_drawn_;
    std::uint64_t profile_pending_{};
    bool sources_sent_{};
};

enum class PanelStage { in, out };

class Panel final : public ITool {
public:
    explicit Panel(PanelStage stage) : stage_(stage) {}
    const char* id_cstr() const noexcept override { return stage_ == PanelStage::in ? "light_panel_in" : "light_panel_out"; }
    // Settings: each knob's low, high, initial and step (magic 'LPAN', version 1).
    bool serialize(OutputArchive& out) const override { return c_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        LightPanelConfig c;
        if (!c.deserialize(in)) return false;
        c_ = c;
        started_ = false;
        return true;
    }
    const char* name_cstr() const noexcept override { return stage_ == PanelStage::in ? "Light Controls in" : "Light Controls out"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // in: 0 automation, 1..8 absolute knob positions, 9 signed turns of a fitted knob.
    // out: 0 out to Light (LightPanelOut), 1 positions out (LightKnobs), 2..7 source commands in (int64 steps).
    int32_t row_port_count() const override {
        return stage_ == PanelStage::in ? 2 + light_adjustment_count : 2 + light_source_commands;
    }
    ToolRowPort row_port(int32_t i) const override {
        if (stage_ == PanelStage::in) {
            if (i == 0) return {ToolPortKind::Argument,0.f,.5f,"automation",sizeof(LightServoLanes)};
            if (i == 1+light_adjustment_count) return {ToolPortKind::Argument,0.f,.5f,"detents",sizeof(LightPanelTurn)};
            return {ToolPortKind::Argument,0.f,.5f,"knob",sizeof(double)};
        }
        if (i == 0) return {ToolPortKind::Return,1.f,.5f,"controls",sizeof(LightPanelOut)};
        if (i == 1) return {ToolPortKind::Return,1.f,.8f,"positions",sizeof(LightKnobs)};
        return {ToolPortKind::Argument,0.f,.5f,"source command",sizeof(std::int64_t)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports || !context.object) return;
        const auto& port = *context.row_ports;
        const auto& table = *context.object;
        std::uint64_t probe{};
        const char* kind{};
        if (!table.field(table.host,"position",&probe,&kind)) return;   // not Light Controls' table: nothing to do
        try {
            auto* position = columns<double>(table,"position",light_adjustment_count);
            auto& moved = *columns<double>(table,"panel_changed");
            if (stage_ == PanelStage::out) {
                // The servo law answered earlier in this very tick: its positions are taken, and sent on.
                if (auto& ready = *columns<double>(table,"servo_ready"); ready != 0.) {
                    const auto* next = columns<double>(table,"servo_next",light_adjustment_count);
                    for (int i = 0; i < light_adjustment_count; ++i) {
                        const auto value = std::clamp(next[i],0.,1.);
                        changed_ = changed_ || value != position[i];
                        position[i] = value;
                    }
                    ready = 0.;
                }
                if (moved != 0.) { changed_ = true; moved = 0.; }
                if (changed_ && port.can_publish(port.host,1,1)) {
                    LightKnobs out{};
                    std::copy_n(position,light_adjustment_count,out.begin());
                    port.publish(port.host,1,&out,sizeof(out));
                }
                if (!port.can_publish(port.host,0,1)) return;
                LightPanelOut sample;
                std::size_t size{};
                for (int i=0; i<light_source_commands; ++i)
                    if (port.consume(port.host,2+i,&sample.steps,sizeof(sample.steps),&size) &&
                        size == sizeof(sample.steps)) {
                        sample.command = i;
                        break;
                    }
                if (!changed_ && sample.command < 0) return;
                for (std::size_t i=0; i<sample.chamber.size(); ++i)
                    sample.chamber[i] = std::lerp(c_.knobs[i].low,c_.knobs[i].high,position[i]);
                if (port.publish(port.host,0,&sample,sizeof(sample))) changed_ = false;
                return;
            }
            if (!started_) {
                for (int i=0; i<light_adjustment_count; ++i) {
                    const auto& k = c_.knobs[std::size_t(i)];
                    position[i] = (k.initial-k.low)/(k.high-k.low);
                }
                moved = 1.;
                started_ = true;
            }
            LightServoLanes lanes{};
            std::size_t size{};
            while (port.consume(port.host,0,lanes.data(),sizeof(lanes),&size))
                if (size == sizeof(lanes) && std::all_of(lanes.begin(),lanes.end(),[](double v){ return std::isfinite(v); }))
                    lanes_ = lanes;
            for (int i = 0; i < light_adjustment_count; ++i) {
                double input{};
                if (port.consume(port.host,1+i,&input,sizeof(input),&size) && size == sizeof(input) && std::isfinite(input)) {
                    position[i] = std::clamp(input,0.,1.);
                    moved = 1.;
                }
            }
            for (LightPanelTurn turn{}; port.consume(port.host,1+light_adjustment_count,&turn,sizeof(turn),&size);) {
                if (size!=sizeof(turn) || turn.channel<0 || turn.channel>=light_adjustment_count) continue;
                const auto& knob = c_.knobs[turn.channel];
                auto& at = position[turn.channel];
                at = std::clamp(at + (turn.steps ? turn.steps : 1) * knob.step / (knob.high-knob.low), 0., 1.);
                moved = 1.;
            }
            step(table,table_dt(table));
        } catch (const std::exception&) {
            context.succeeded = false;
        }
    }
private:
    void step(const ToolTableObject& table, double dt) {
        if (!dt || std::all_of(lanes_.begin(),lanes_.end(),[](double item) { return item == 0.; })) return;
        *columns<double>(table,"servo_dt") = dt;
        auto* channel = columns<double>(table,"servo_channel",light_adjustment_count);
        for (int i = 0; i < light_adjustment_count; ++i) channel[i] = double(i+1);
        for (std::size_t lane=0; lane<lanes_.size(); ++lane)
            *columns<double>(table,("servo_lane_"+std::to_string(lane/2+1)+(lane%2 ? "_value" : "_channel")).c_str()) = lanes_[lane];
        // The law row after this one computes servo_next for every knob; light_panel_out takes it in this same tick.
        *columns<double>(table,"servo_ready") = 1.;
    }
    PanelStage stage_;
    LightPanelConfig c_;
    LightServoLanes lanes_{};
    bool started_{}, changed_{true};
};

} // namespace

ITool* make_light_in() { return new Light(LightStage::in); }
ITool* make_light_out() { return new Light(LightStage::out); }
ITool* make_light_panel_in() { return new Panel(PanelStage::in); }
ITool* make_light_panel_out() { return new Panel(PanelStage::out); }

} // namespace studio::machines
