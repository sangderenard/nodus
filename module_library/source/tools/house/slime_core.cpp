// The DT rack's Slime Core and DT System boards. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header
// opens here.
#include "slime_core.h"

#include "python_row_tool.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string_view>

namespace studio::machines {
namespace {
template<class T> bool slime_receive(ToolStackContext& context,T& packet,int input=0) {
    const auto& ports = *context.row_ports;
    std::size_t bytes{};
    if (!ports.consume(ports.host,input,&packet,sizeof(packet),&bytes)) return false;
    if (bytes != sizeof(packet)) throw std::runtime_error("Invalid Slime FIFO packet size");
    return true;
}

template<class T> void slime_send(ToolStackContext& context,const T& packet,int output=1) {
    const auto& ports = *context.row_ports;
    if (!ports.publish(ports.host,output,&packet,sizeof(packet)))
        throw std::runtime_error("Slime output FIFO rejected a packet");
}

double& step_field(const ToolTableObject& table,const char* name) {
    uint64_t size{};
    const char* storage{};
    auto* field=table.field(table.host,name,&size,&storage);
    if (!field || size!=1 || !storage || std::string_view(storage)!="float64")
        throw std::runtime_error(std::string("Invalid timing field ")+name);
    return *static_cast<double*>(field);
}

int64_t& step_reset(const ToolTableObject& table) {
    uint64_t size{};
    const char* storage{};
    auto* field=table.field(table.host,"reset",&size,&storage);
    if (!field || size!=1 || !storage || std::string_view(storage)!="int64")
        throw std::runtime_error("Missing timing reset field");
    return *static_cast<int64_t*>(field);
}

void run_timing_chip(nodus::python_row::Interpreter& row,const ToolTableObject& table) {
    std::string error;
    if (row.execute_table(table,&error)!=nodus::python_row::Interpreter::TableResult::Executed)
        throw std::runtime_error(error);
}

class SlimeLawChip {
public:
    explicit SlimeLawChip(const std::filesystem::path& source) : row_(descriptor(source)) {}

    void bind(nodus::python_row::TableCall call) {
        std::string error;
        if (!row_.bind_table_call(std::move(call),&error)) throw std::runtime_error(error);
    }

    double advance(const ToolTableObject& table,std::span<double> state,
                   std::span<const double> controls,bool reset,double seconds) {
        struct Fields {
            const ToolTableObject& table;
            uint64_t state_bytes, control_bytes;
        } fields{table,state.size_bytes(),controls.size_bytes()};
        ToolTableObject view{};
        view.host=&fields;
        view.field=[](void* host,const char* name,uint64_t* count,const char** storage) -> void* {
            auto& fields=*static_cast<Fields*>(host);
            auto* data=fields.table.field(fields.table.host,name,count,storage);
            const std::string_view key(name);
            const uint64_t used=key=="state" ? fields.state_bytes : key=="controls" ? fields.control_bytes : 0;
            if (used) {
                if (!data || *count<used || !*storage || std::string_view(*storage)!="uint8") return nullptr;
                *count=used;
            }
            return data;
        };
        uint64_t size{};
        const char* storage{};
        auto* state_field=view.field(view.host,"state",&size,&storage);
        auto* control_field=view.field(view.host,"controls",&size,&storage);
        if (!state_field || !control_field) throw std::runtime_error("Missing Slime law buffers");
        std::memcpy(state_field,state.data(),state.size_bytes());
        std::memcpy(control_field,controls.data(),controls.size_bytes());
        step_reset(view)=reset;
        step_field(view,"step_s")=seconds;
        run_timing_chip(row_,view);
        std::memcpy(state.data(),state_field,state.size_bytes());
        return step_field(view,"peak_speed");
    }

private:
    static nodus::python_row::Descriptor descriptor(const std::filesystem::path& source) {
        using namespace nodus::python_row;
        Descriptor d;
        d.tool_id="nodus.studio.slime.law";
        d.tool_name="Slime law step";
        d.source_path=source.string();
        d.module_name="_nodus_slime_law";
        d.callable_name="advance";
        d.inputs={{"state",PrimitiveType::Bytes},{"controls",PrimitiveType::Bytes},
                  {"reset",PrimitiveType::Int64},{"step_s",PrimitiveType::Float64}};
        d.outputs={{"state",PrimitiveType::Bytes},{"peak_speed",PrimitiveType::Float64}};
        return d;
    }
    nodus::python_row::Interpreter row_;
};

struct DtSystem {
    using Range = DtRange;

    DtSystem(const std::filesystem::path& source,double window,double limit,Range window_range,Range limit_range)
        : chip(descriptor(source)), window(window), limit(limit),
          window_range(window_range), limit_range(limit_range) {}

    void steer(const ToolTableObject& table,double used,double speed,bool reset) {
        step_reset(table)=reset;
        step_field(table,"step_s")=used;
        step_field(table,"peak_speed")=speed;
        step_field(table,"window_s")=window;
        step_field(table,"step_limit_s")=limit;
        run_timing_chip(chip,table);
        next=step_field(table,"next_dt_s");
        if (!(next>0.) || !std::isfinite(next)) throw std::runtime_error("Invalid managed dt proposal");
    }

    static nodus::python_row::Descriptor descriptor(const std::filesystem::path& source) {
        using namespace nodus::python_row;
        Descriptor d;
        d.tool_id="nodus.studio.dt.policy";
        d.tool_name="Managed dt policy";
        d.source_path=source.string();
        d.module_name="_nodus_dt_policy";
        d.callable_name="steer";
        d.inputs={{"step_s",PrimitiveType::Float64},{"peak_speed",PrimitiveType::Float64},
                  {"step_limit_s",PrimitiveType::Float64},{"reset",PrimitiveType::Int64}};
        d.outputs={{"next_dt_s",PrimitiveType::Float64}};
        return d;
    }

    nodus::python_row::Interpreter chip;
    int module{-1};
    double window,limit,next{};
    Range window_range,limit_range;
    double elapsed{},remaining{},active_window{};
    std::uint64_t request_id{};
    std::optional<LawStep> pending;
    bool running{true}, manual_window{}, room_scheduled{};
    unsigned manual{},substeps{},last_substeps{};
    std::uint64_t clock_due{},clock_returned{},clock_runs{},clock_offers{};
    double last_step_s{}, last_clock{};
    bool have_clock{};

    void execute(ToolStackContext& context) {
        const auto& ports=*context.row_ports;
        const auto& table=*context.object;
        bool granted=false;
        RoomTurn turn;
        while (slime_receive(context,turn,3)) {
            ++clock_offers;
            clock_due+=turn.due!=0.;
            clock_returned+=turn.give_back!=0.;
            clock_runs+=turn.run!=0.;
            granted=turn.run!=0.;
        }
        RoomClockSample clock;
        while (slime_receive(context,clock,4)) {
            if (have_clock && !room_scheduled && running && std::isfinite(clock.seconds))
                elapsed+=std::max(0.,clock.seconds-last_clock);
            last_clock=clock.seconds;
            have_clock=true;
        }
        SlimeCommand order;
        while (slime_receive(context,order)) {
            if (order.dial==int(slime_window_dial))
                window=std::clamp(window+window_range.step*order.steps,window_range.low,window_range.high);
            else if (order.dial==int(slime_limit_dial))
                limit=std::clamp(limit+limit_range.step*order.steps,limit_range.low,limit_range.high);
            else if (order.dial==int(slime_dials.size()+2)) running=!running;
            else if (order.dial==int(slime_dials.size()+3) && !running) ++manual;
            else if (order.dial==slime_toggle_room_scheduling) {
                elapsed=0.;
                room_scheduled=!room_scheduled;
            }
        }
        LawMetrics metrics;
        while (slime_receive(context,metrics,2)) {
            if (!pending || pending->id!=metrics.id) continue;
            if (metrics.advanced) {
                steer(table,pending->seconds,metrics.peak_speed,metrics.reset);
                last_step_s=pending->seconds;
                ++substeps;
            }
            if (!metrics.advanced && metrics.reset) {
                // The law reset before committing this window. Retry its
                // outstanding time at the cap, with a fresh controller.
                next=0.;
                remaining=0.;
            } else if (pending->finish || !metrics.advanced) {
                if (manual_window) --manual;
                else elapsed-=active_window;
                remaining=0.;
                last_substeps=substeps;
            } else remaining-=pending->seconds;
            pending.reset();
        }
        if (pending || !ports.can_publish(ports.host,1,1)) return;

        const bool begin=remaining<=0.;
        if (begin && !(running && (room_scheduled ? granted : elapsed>=window)) && !manual) return;
        const auto span=begin ? window : remaining;
        const double cap=std::min(span,limit);
        const double seconds=std::min(cap,next>0. ? next : cap);
        const LawStep step{request_id+1,seconds,begin,seconds==span,begin && seconds==cap};
        if (!ports.publish(ports.host,1,&step,sizeof(step))) return;
        ++request_id;
        pending=step;
        if (begin) {
            manual_window=manual>0;
            active_window=room_scheduled ? 0. : span;
            remaining=span;
            substeps=0;
        }
    }
};

struct SlimeCore {
    using Law = SlimeLaw;
    std::array<SlimeDial,slime_dials.size()> dials{};
    std::unique_ptr<SlimeLawChip> law_chip;
    bool reset_dt{true};
    std::optional<LawMetrics> law_reply;
    std::vector<double> next_state, tick_controls;
    std::vector<std::string> order, batch_order;
    Law batch_law{}, law{};
    enum Card { empty, scalar, batch };
    Card card=scalar;
    struct Particles {
        std::array<std::vector<double>,SL_COLUMNS> columns;
        std::vector<uint8_t> events;
        SlimeParticleColumns view{};
        std::array<void*,SL_COLUMNS> buffers{};
        explicit Particles(const std::vector<std::string>& order) : events(SLIME_PARTICLE_COUNT) {
            view.count=SLIME_PARTICLE_COUNT;
            view.broken=events.data();
            for (std::size_t i=0;i<columns.size();++i) {
                columns[i].resize(i==SL_RESET_VX ? 1 : view.count);
                view.port[i]=columns[i].data();
            }
            std::set<std::size_t> seen;
            for (std::size_t i=0;i<order.size();++i) {
                const auto pin=std::ranges::find(slime_ports,order[i]);
                const auto index=std::size_t(pin-slime_ports.begin());
                if (pin==slime_ports.end() || !seen.insert(index).second)
                    throw std::runtime_error("Invalid Slime particle card port");
                buffers[i]=view.port[index];
            }
        }
    };
    std::unique_ptr<Particles> particles;
    SlimeState state;
    double fill{};
    int held_drop{-1};
    bool held{}, dirty{true};
    std::size_t next_drop{};
    std::uint64_t steps{}, splits{};
    std::array<std::size_t,slime_ports.size()> port_indices{};
    std::array<double,slime_ports.size()> fields{};

    bool has_event_card() const { return order.size()==slime_ports.size(); }

    SlimeBreakMode break_mode() const {
        return has_event_card() ? SlimeBreakMode(int(dials[slime_original_dials].value)) : SlimeBreakMode::detach_drop;
    }

    void reset() {
        reset_dt=true;
        const int scene=int(dials[slime_scene_dial].value);
        state.cloud.count=particles && scene ? SLIME_PARTICLE_COUNT : 0;
        if (state.cloud.count) {
            auto& view=particles->view;
            slime_seed(&view,scene);
            for (unsigned i=0;i<view.count;++i) {
                view.port[SL_X][i]+=dials[0].value-48.;
                view.port[SL_Y][i]+=dials[1].value-125.;
                view.port[SL_VX][i]+=dials[2].value-100.;
                view.port[SL_VY][i]+=dials[3].value;
                view.port[SL_FILL][i]*=dials[4].value;
                view.port[SL_SIZE][i]*=dials[5].value/21.;
                view.port[SL_LENGTH][i]*=dials[6].value/185.;
            }
        }
        state.strand = {dials[0].value,dials[1].value,dials[2].value,dials[3].value,dials[5].value};
        state.drops = {};
        state.rest_length=dials[6].value;
        fill=dials[4].value;
        held_drop=-1;
        next_drop=0;
        dirty=true;
    }

    void bind_law(const std::map<std::string, std::string>& binds, unsigned width, const char* name) {
        using nodus::python_row::PrimitiveType;
        constexpr std::array input_names{"x","y","vx","vy","fill","size","length","pointer_x","pointer_y",
            "held","drop","break_margin","drop_scale","drop_carry","reset_scale","reset_kick","refill_after_break"};
        // dx_dt and dy_dt are aliases in the baked ABI.
        constexpr std::array output_names{"vx","vy","dvx_dt","dvy_dt","dfill_dt"};
        nodus::python_row::TableCall call;
        call.name = name;
        for (auto pin : input_names) call.inputs.push_back({binds.at(pin), PrimitiveType::Float64, width});
        for (auto pin : output_names) call.outputs.push_back({binds.at(pin), PrimitiveType::Float64, width});
        call.invoke = [this, binds, width](const ToolTableObject& object) {
            const bool batched = card == batch;
            if (card == empty || (batched && width != SLIME_PARTICLE_COUNT))
                throw std::runtime_error("The seated law chip cannot serve this dt board call");
            const auto& ordered = batched ? batch_order : order;
            std::array<double*,slime_ports.size()> data{};
            for (std::size_t i=0; i<ordered.size(); ++i) {
                uint64_t count{};
                const char* storage{};
                data[i] = static_cast<double*>(object.field(object.host, binds.at(ordered[i]).c_str(), &count, &storage));
                const auto need = ordered[i] == "reset_vx" ? 1u : width;
                if (!data[i] || count < need || !storage || std::string_view(storage) != "float64")
                    throw std::runtime_error("Incompatible native law bind for " + ordered[i]);
            }
            std::array<void*,slime_ports.size()> buffers{};
            const std::int32_t extent{};
            const auto call_count = batched ? 1u : width;
            for (unsigned lane=0; lane<call_count; ++lane) {
                for (std::size_t i=0; i<ordered.size(); ++i)
                    buffers[i]=data[i]+(ordered[i]=="reset_vx" ? 0 : lane);
                (batched ? batch_law : law)(buffers.data(),&extent);
            }
        };
        law_chip->bind(std::move(call));
    }

    void evaluate(const SlimeParticle& particle, bool grabbed, bool drop) {
        const std::array inputs{particle.x,particle.y,particle.vx,particle.vy,fill,dials[5].value,
            dials[6].value,dials[7].value,dials[8].value,grabbed ? 1. : 0.,drop ? 1. : 0.};
        std::ranges::copy(inputs,fields.begin());
        std::array<void*,slime_ports.size()> buffers{};
        if (has_event_card()) {
            // The event settings follow the mode dial in the authored panel.
            for (std::size_t i=0;i<slime_event_inputs;++i)
                fields[slime_original_ports+i]=dials[slime_original_dials+1+i].value;
        }
        for (std::size_t i=0;i<order.size();++i) buffers[i]=&fields[port_indices[i]];
        const std::int32_t scalar_extent{};
        law(buffers.data(),&scalar_extent);
    }

    void evaluate_particles() {
        auto& p=*particles;
        const std::int32_t extent{};
        if (card==batch) {
            batch_law(p.buffers.data(),&extent);
            return;
        }
        std::array<void*,slime_ports.size()> buffers{};
        for (unsigned lane=0;lane<p.view.count;++lane) {
            for (std::size_t i=0;i<order.size();++i) {
                const auto pin=port_indices[i];
                buffers[i]=p.view.port[pin]+(pin==SL_RESET_VX ? 0 : lane);
            }
            law(buffers.data(),&extent);
        }
    }

    double integrate_particles(const ToolTableObject& table,const LawStep& step) {
        auto& p=*particles;
        const auto lanes=p.view.count;
        if (step.begin) {
            slime_force(&p.view,dials[7].value,dials[8].value,held);
            for (std::size_t pin=0;pin<slime_event_inputs;++pin)
                std::fill_n(p.view.port[SL_MARGIN+pin],p.view.count,dials[slime_original_dials+1+pin].value);
            next_state.resize(5 * std::size_t(lanes));
            tick_controls.resize(12 * std::size_t(lanes));
            for (std::size_t i=0; i<5; ++i)
                std::copy_n(p.view.port[i],lanes,next_state.data()+i*lanes);
            for (std::size_t i=0; i<6; ++i) {
                std::copy_n(p.view.port[SL_SIZE+i],lanes,tick_controls.data()+i*lanes);
                std::copy_n(p.view.port[SL_MARGIN+i],lanes,tick_controls.data()+(i+6)*lanes);
            }
        }
        const auto speed=law_chip->advance(table,next_state,tick_controls,reset_dt,step.seconds);
        reset_dt=false;
        if (!step.finish) return speed;
        for (std::size_t i=0; i<4; ++i)
            std::copy_n(next_state.data()+i*lanes,lanes,p.view.port[i]);
        evaluate_particles();
        const int mode=int(break_mode());
        const auto events=slime_finish_tick(&p.view,mode,next_state.data()+4*lanes);
        if (events) {
            evaluate_particles();
            slime_apply_events(&p.view,mode);
        }
        splits+=events;
        ++steps;
        dirty=true;
        return speed;
    }

    void sample_particles() {
        if (!state.cloud.count) return;
        const auto& view=particles->view;
        for (unsigned i=0;i<view.count;++i)
            state.cloud.points[i]={float(view.port[SL_X][i]),float(view.port[SL_Y][i]),float(view.port[SL_DROP][i])};
    }

    LawMetrics integrate(const ToolTableObject& table,const LawStep& step) {
        if (card==empty) return {step.id,0.,false,false};
        if (reset_dt && !step.initial_proposal) return {step.id,0.,false,true};
        const bool reset=reset_dt;
        if (state.cloud.count)
            return {step.id,integrate_particles(table,step),true,reset};
        auto& strand = state.strand;
        std::array<SlimeParticle*, SlimeGeometry::drops + 1> points{&strand};
        std::array<bool, SlimeGeometry::drops + 1> grabbed{held && held_drop<0};
        std::size_t lanes=1;
        for (std::size_t i=0;i<state.drops.size();++i) {
            if (!state.drops[i].radius) continue;
            grabbed[lanes]=held && int(i)==held_drop;
            points[lanes++]=&state.drops[i];
        }
        if (step.begin) {
            next_state.resize(5*lanes);
            tick_controls.resize(12*lanes);
            for (std::size_t i=0; i<lanes; ++i) {
                const auto& point=*points[i];
                const std::array values{point.x,point.y,point.vx,point.vy,fill};
                const std::array controls{dials[5].value,dials[6].value,dials[7].value,dials[8].value,
                    grabbed[i] ? 1. : 0., i ? 1. : 0.,
                    dials[10].value,dials[11].value,dials[12].value,dials[13].value,dials[14].value,dials[15].value};
                for (std::size_t col=0; col<values.size(); ++col) next_state[col*lanes+i]=values[col];
                for (std::size_t col=0; col<controls.size(); ++col) tick_controls[col*lanes+i]=controls[col];
            }
        }
        const auto speed=law_chip->advance(table,next_state,tick_controls,reset,step.seconds);
        reset_dt=false;
        if (!step.finish) return {step.id,speed,true,reset};
        for (std::size_t i=0; i<lanes; ++i) {
            auto& point=*points[i];
            point.x=next_state[i]; point.y=next_state[lanes+i];
            point.vx=next_state[2*lanes+i]; point.vy=next_state[3*lanes+i];
            if (i && !grabbed[i] && point.y+point.radius>=330.) point={};
        }
        evaluate(strand,grabbed[0],false);
        strand.y=std::max(fields[14],strand.y);
        strand.radius=dials[5].value;
        state.rest_length=dials[6].value;
        const auto mode=break_mode();
        if (mode!=SlimeBreakMode::disabled && std::hypot(strand.x,strand.y)>fields[15]) {
            // Evaluate the event at the integrated tip with the pre-step fill.
            evaluate(strand,held && held_drop<0,false);
            if (mode==SlimeBreakMode::detach_drop) {
                std::size_t slot=next_drop;
                if (held && int(slot)==held_drop) slot=(slot+1)%state.drops.size();
                next_drop=(slot+1)%state.drops.size();
                const auto drop_vx=has_event_card() ? fields[slime_drop_vx] : strand.vx*.5;
                const auto drop_vy=has_event_card() ? fields[slime_drop_vy] : strand.vy*.5;
                state.drops[slot]={strand.x,strand.y,drop_vx,drop_vy,fields[16]};
            }
            strand={fields[17],fields[18],fields[19],fields[20],strand.radius};
            fill=has_event_card() ? fields[slime_reset_fill] : 0.;
            ++splits;
        } else fill=std::min(1.,next_state[4*lanes]);
        ++steps;
        dirty=true;
        return {step.id,speed,true,reset};
    }

    void command(const SlimeCommand& order) {
        if (order.dial>=0 && order.dial<int(dials.size())) {
            auto& dial=dials[order.dial];
            dial.value=std::clamp(dial.value+dial.step*order.steps,dial.low,dial.high);
            if (std::size_t(order.dial)==slime_scene_dial) {
                if (card==batch) dial.value=std::max(1.,dial.value);
                reset();
            }
        } else if (order.dial==int(dials.size())) {
            held=!held;
            held_drop=-1;
            if (held) {
                double nearest=std::numeric_limits<double>::infinity();
                for (std::size_t i=0;i<state.drops.size();++i) {
                    const auto& drop=state.drops[i];
                    const auto distance=std::hypot(drop.x-dials[7].value,drop.y-dials[8].value);
                    if (drop.radius && distance<=drop.radius && distance<nearest) {
                        held_drop=int(i);
                        nearest=distance;
                    }
                }
            }
        } else if (order.dial==int(dials.size()+1)) reset();
    }
};

class SlimeCoreRow final : public ITool {
public:
    SlimeCoreRow(const char* id, SlimeCoreConfig config) : id_(id) {
        auto& c = core_;
        c.dials = config.dials;
        c.order = std::move(config.order);
        c.batch_order = std::move(config.batch_order);
        c.port_indices = config.port_indices;
        c.law = config.law;
        c.batch_law = config.batch_law;
        const bool has_particles = config.batch_law != nullptr;
        if (has_particles) c.particles = std::make_unique<Particles>(c.batch_order);
        c.law_chip = std::make_unique<SlimeLawChip>(config.law_program);
        c.bind_law(config.law_bind,1,"law_scalar");
        if (has_particles) c.bind_law(config.law_bind,SLIME_PARTICLE_COUNT,"law_batch");
        c.reset();
    }
    const char* id_cstr() const noexcept override { return id_; }
    const char* name_cstr() const noexcept override { return id_; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 6; }
    ToolRowPort row_port(int32_t pin) const override {
        const auto at = .22f+.13f*pin;
        switch (pin) {
        case 0: return {ToolPortKind::Argument,0.f,at,"controls",sizeof(SlimeCommand)};
        case 1: return {ToolPortKind::Return,1.f,at,"state",sizeof(SlimeState)};
        case 2: return {ToolPortKind::Argument,0.f,at,"step",sizeof(LawStep)};
        case 3: return {ToolPortKind::Return,1.f,at,"metrics",sizeof(LawMetrics)};
        case 4: return {ToolPortKind::Argument,0.f,at,"card",sizeof(SlimeCard)};
        default: return {ToolPortKind::Return,1.f,at,"status",sizeof(SlimeCoreStatus)};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports || !context.object) return;
        auto& core = core_;
        const auto& ports = *context.row_ports;
        try {
            bool changed = !published_;
            for (SlimeCard seated; slime_receive(context,seated,4);) {
                const auto card = seated == SlimeCard::empty ? SlimeCore::empty :
                    seated == SlimeCard::batch && core.particles ? SlimeCore::batch : SlimeCore::scalar;
                if (card == core.card) continue;
                core.card = card;
                changed = true;
                if (card == SlimeCore::batch && !core.state.cloud.count) {
                    core.dials[slime_scene_dial].value = 1.;
                    core.reset();
                }
            }
            for (SlimeCommand order; slime_receive(context,order);) {
                changed = true;
                if (order.dial >= slime_set_dial && order.dial < slime_set_dial+int(core.dials.size())) {
                    auto& dial = core.dials[std::size_t(order.dial-slime_set_dial)];
                    dial.value = std::clamp(order.elapsed,dial.low,dial.high);
                } else core.command(order);
            }
            if (!core.law_reply && ports.can_publish(ports.host,3,1)) {
                LawStep step;
                if (slime_receive(context,step,2)) {
                    core.law_reply = core.integrate(*context.object,step);
                    changed = true;
                }
            }
            if (core.law_reply && ports.publish(ports.host,3,&*core.law_reply,sizeof(LawMetrics)))
                core.law_reply.reset();
            if (core.dirty && ports.can_publish(ports.host,1,1)) {
                ++core.state.revision;
                core.sample_particles();
                slime_send(context,core.state);
                core.dirty = false;
                changed = true;
            }
            if (changed && ports.can_publish(ports.host,5,1)) {
                auto& s = status_;
                for (std::size_t i = 0; i < s.dials.size(); ++i) s.dials[i] = core.dials[i].value;
                s.fill = core.fill;
                s.particle_x0 = core.particles ? core.particles->view.port[SL_X][0] : 0.;
                s.steps = core.steps;
                s.splits = core.splits;
                s.revision = core.state.revision;
                s.strand = core.state.strand;
                s.drops = core.state.drops;
                s.held = core.held;
                s.cloud = core.state.cloud.count;
                s.card = core.card == SlimeCore::empty ? SlimeCard::empty :
                    core.card == SlimeCore::batch ? SlimeCard::batch : SlimeCard::scalar;
                s.mode = core.break_mode();
                published_ = ports.publish(ports.host,5,&s,sizeof(s)) != 0;
            }
        } catch (...) {
            context.succeeded = false;
        }
    }
private:
    using Particles = SlimeCore::Particles;
    const char* id_;
    SlimeCore core_;
    SlimeCoreStatus status_;
    bool published_{};
};

class DtSystemRow final : public ITool {
public:
    DtSystemRow(const char* id, DtConfig config)
        : id_(id), dt_(config.program,config.window,config.limit,config.window_range,config.limit_range) {}
    const char* id_cstr() const noexcept override { return id_; }
    const char* name_cstr() const noexcept override { return id_; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 6; }
    ToolRowPort row_port(int32_t pin) const override {
        const auto at = .22f+.13f*pin;
        switch (pin) {
        case 0: return {ToolPortKind::Argument,0.f,at,"controls",sizeof(SlimeCommand)};
        case 1: return {ToolPortKind::Return,1.f,at,"step",sizeof(LawStep)};
        case 2: return {ToolPortKind::Argument,0.f,at,"metrics",sizeof(LawMetrics)};
        case 3: return {ToolPortKind::Argument,0.f,at,"room turn",sizeof(RoomTurn)};
        case 4: return {ToolPortKind::Argument,0.f,at,"room clock",sizeof(RoomClockSample)};
        default: return {ToolPortKind::Return,1.f,at,"status",sizeof(DtStatus)};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports || !context.object) return;
        const auto& ports = *context.row_ports;
        try {
            dt_.execute(context);
            DtStatus s{dt_.window,dt_.limit,dt_.next,dt_.last_step_s,dt_.clock_due,dt_.clock_returned,dt_.clock_runs,
                       dt_.clock_offers,dt_.running,dt_.room_scheduled,dt_.last_substeps};
            if (std::memcmp(&s,&status_,sizeof(s)) && ports.can_publish(ports.host,5,1) &&
                ports.publish(ports.host,5,&s,sizeof(s)))
                status_ = s;
        } catch (...) {
            context.succeeded = false;
        }
    }
private:
    const char* id_;
    DtSystem dt_;
    DtStatus status_{-1.};
};
} // namespace

ITool* make_slime_core(const char* id, SlimeCoreConfig config) { return new SlimeCoreRow(id,std::move(config)); }
ITool* make_dt_system(const char* id, DtConfig config) { return new DtSystemRow(id,std::move(config)); }
} // namespace studio::machines
