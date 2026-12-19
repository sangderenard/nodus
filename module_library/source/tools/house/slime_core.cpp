// The DT rack's Slime Core and DT System boards. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header
// opens here.
//
// Neither row calls a law or runs a chip. The compiled slime laws are CPU law rows (cpu_fabric_dispatch) and the
// integrator and the dt policy are deployed Python rows (python_row_workflow.h), all in the same table as these two
// rows; the rows share the table object's fields. A row writes a law's or chip's input fields and raises its guard
// field; the law or chip row, placed after it in the table, runs in the same pass of the table's loop; the row reads
// its outputs on the next pass of that loop, which is still the same tick. The guard fields (int64, optional) are what
// a flow_if row's `condition` names, so the law and chip rows run only on the pass they were asked:
//   slime_core   chip_run         the integrator's stage row (RK4, one stage per pass; see below)
//                law_run          the scalar law row (strand, or each particle lane when the card is scalar)
//                batch_law_run    the batch law row (the particle card)
//   dt_system    chip_run         the dt policy row (step_s, peak_speed, step_limit_s, reset, window_s -> next_dt_s)
// A step is the chip's answer, the law's answer and maybe the event law's answer, in that order, and takes the passes
// it takes, all inside one tick. Table order (each board's own table):
//   flow_loop | [house row] | flow_break (<board>_done) | flow_if chip_run | chip row | flow_end |
//   flow_if law_run | law row | flow_end | flow_if batch_law_run | batch law row | flow_end | flow_end(loop)
// with <board>_done slime_core_done or dt_system_done (int64, optional, 1): the row sets it to 1 when it has nothing
// left to answer this tick (slime_core: no step in flight and nothing taken this pass; dt_system: no policy answer
// awaited). The law columns are the table's fields by the
// names the settings' law_bind give each port; the particle columns are fields too (65536 values each, reset_vx 1).
//
// The integrator is the RK4 step split by stage across the law: slime_core's table (the dt_system's is the one above) is
//   flow_loop | slime_core | flow_break (slime_core_done) |
//   flow_if chip_run | slime_stage (Python row) | flow_end |
//   flow_if rk_law | slime_law_port (feed) | flow_end |
//   flow_if law_run | scalar law | flow_end | flow_if batch_law_run | batch law | flow_end |
//   flow_if rk_law | slime_law_port (take) | flow_end | flow_end(loop)
// A step is asked with the packed buffers (state 5 rows and controls 12 rows, `lanes` doubles a row, column-major, packed
// to the active lane count in the leading bytes of the byte fields) and rk_stage 0, rk_done 0. Each pass of the loop the
// stage row does one RK4 stage: it reads the last stage's derivatives (rk_d), writes the next stage's point (rk_x), and
// raises rk_law and the law guard it wants (law_run for a strand and its drops, batch_law_run for the particle cloud).
// The feed copies rk_x and the controls into the law's input columns, the law row runs, the take copies the law's
// derivative columns into rk_d: the stage's derivatives come from the law row in the same tick. After the fourth stage the
// row combines, writes the advanced state, lowers rk_law and the law guards and raises rk_done. slime_core leaves
// chip_run raised, and takes the answer, only once rk_done is up.
#include "slime_core.h"
#include "row_settings.h"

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

// A guard field: int64, optional.
void set_guard(const ToolTableObject& table,const char* name,int64_t value) {
    uint64_t size{};
    const char* storage{};
    auto* field=table.field(table.host,name,&size,&storage);
    if (field && size>=1 && storage && std::string_view(storage)=="int64") *static_cast<int64_t*>(field)=value;
}

double* f64_field(const ToolTableObject& table,const std::string& name,std::uint64_t need) {
    uint64_t size{};
    const char* storage{};
    auto* field=table.field(table.host,name.c_str(),&size,&storage);
    if (!field || size<need || !storage || std::string_view(storage)!="float64") return nullptr;
    return static_cast<double*>(field);
}

bool valid_order(const std::vector<std::string>& order) {
    std::set<std::string> seen;
    for (const auto& pin : order)
        if (std::ranges::find(slime_ports,pin)==slime_ports.end() || !seen.insert(pin).second) return false;
    return order.size()<=slime_ports.size();
}

struct DtSystem {
    using Range = DtRange;

    void request_steer(const ToolTableObject& table,double used,double speed,bool reset) {
        step_reset(table)=reset;
        step_field(table,"step_s")=used;
        step_field(table,"peak_speed")=speed;
        step_field(table,"window_s")=window;
        step_field(table,"step_limit_s")=limit;
        set_guard(table,"chip_run",1);
    }

    void take_steer(const ToolTableObject& table) {
        steering=false;
        next=step_field(table,"next_dt_s");
        if (!(next>0.) || !std::isfinite(next)) throw std::runtime_error("Invalid managed dt proposal");
    }

    // What follows a window's policy answer.
    void settle(const LawMetrics& metrics) {
        if (metrics.advanced) {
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

    double window{1./60.},limit{1./240.},next{};
    Range window_range{1./1000.,1.,1./1000.},limit_range{1.e-5,1./60.,1.e-5};
    double elapsed{},remaining{},active_window{};
    std::uint64_t request_id{};
    std::optional<LawStep> pending;
    bool running{true}, manual_window{}, room_scheduled{}, steering{};
    LawMetrics held_metrics{};
    unsigned manual{},substeps{},last_substeps{};
    std::uint64_t clock_due{},clock_returned{},clock_runs{},clock_offers{};
    double last_step_s{}, last_clock{};
    bool have_clock{};

    void execute(ToolStackContext& context) {
        const auto& ports=*context.row_ports;
        const auto& table=*context.object;
        set_guard(table,"chip_run",0);
        if (steering) {
            // The policy row ran after the request, in the same tick: read its answer.
            take_steer(table);
            settle(held_metrics);
        }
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
        while (!steering && slime_receive(context,metrics,2)) {
            if (!pending || pending->id!=metrics.id) continue;
            if (metrics.advanced) {
                request_steer(table,pending->seconds,metrics.peak_speed,metrics.reset);
                held_metrics=metrics;
                steering=true;
            } else settle(metrics);
        }
        if (steering || pending || !ports.can_publish(ports.host,1,1)) return;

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
    std::array<SlimeDial,slime_dials.size()> dials{};
    bool reset_dt{true};
    std::optional<LawMetrics> law_reply;
    std::vector<double> next_state, tick_controls;
    std::vector<std::string> order, batch_order;
    std::array<std::size_t,slime_ports.size()> port_indices{};
    std::map<std::string,std::string> law_bind;
    enum Card { empty, scalar, batch };
    Card card=scalar;

    // The particle columns: fields of the table's object, named by law_bind; a column no law names is kept here.
    bool has_particles{};
    std::array<std::vector<double>,SL_COLUMNS> spare;
    std::vector<uint8_t> events;
    SlimeParticleColumns view{};
    bool attached{}, seed_pending{};
    double particle_x0{};

    SlimeState state;
    double fill{};
    int held_drop{-1};
    bool held{}, dirty{true};
    std::size_t next_drop{};
    std::uint64_t steps{}, splits{};
    std::array<double,slime_ports.size()> own_fields{};
    std::array<double*,slime_ports.size()> fields{};

    // The step in flight: asked of the chip, then of the law, until its metrics can be answered.
    enum class Phase { idle, chip, strand_law, strand_event, cloud_law, cloud_event };
    struct Active { LawStep step{}; bool reset{}; std::size_t lanes{}; unsigned events{}; };
    Phase phase=Phase::idle;
    Active active;

    const std::string& bound(std::size_t pin) const {
        const auto found=law_bind.find(slime_ports[pin]);
        return found==law_bind.end() ? names[pin] : found->second;
    }
    std::array<std::string,slime_ports.size()> names=[] {
        std::array<std::string,slime_ports.size()> n;
        for (std::size_t i=0;i<n.size();++i) n[i]=slime_ports[i];
        return n;
    }();

    bool has_event_card() const { return order.size()==slime_ports.size(); }

    SlimeBreakMode break_mode() const {
        return has_event_card() ? SlimeBreakMode(int(dials[slime_original_dials].value)) : SlimeBreakMode::detach_drop;
    }

    void configure(std::array<SlimeDial,slime_dials.size()> new_dials,std::vector<std::string> new_order,
                   std::vector<std::string> new_batch_order,std::map<std::string,std::string> binds) {
        dials=new_dials;
        order=std::move(new_order);
        batch_order=std::move(new_batch_order);
        law_bind=std::move(binds);
        for (std::size_t i=0;i<order.size();++i)
            port_indices[i]=std::size_t(std::ranges::find(slime_ports,order[i])-slime_ports.begin());
        has_particles=!batch_order.empty();
        events.assign(has_particles ? SLIME_PARTICLE_COUNT : 0,0);
        card=scalar;
        reset();
    }

    void reset() {
        reset_dt=true;
        if (phase!=Phase::idle) {
            // Abandon the step in flight; the dt board retries its time with a fresh controller.
            law_reply=LawMetrics{active.step.id,0.,false,true};
            phase=Phase::idle;
        }
        const int scene=int(dials[slime_scene_dial].value);
        state.cloud.count=has_particles && scene ? SLIME_PARTICLE_COUNT : 0;
        seed_pending=state.cloud.count!=0;
        state.strand = {dials[0].value,dials[1].value,dials[2].value,dials[3].value,dials[5].value};
        state.drops = {};
        state.rest_length=dials[6].value;
        fill=dials[4].value;
        held_drop=-1;
        next_drop=0;
        dirty=true;
    }

    // Takes the table's fields for the law ports (scalar) and, in a cloud, the particle columns.
    void attach(const ToolTableObject& table) {
        const std::set<std::string_view> scalar_pins(order.begin(),order.end());
        for (std::size_t pin=0;pin<fields.size();++pin) {
            fields[pin]=&own_fields[pin];
            if (!scalar_pins.contains(slime_ports[pin])) continue;
            fields[pin]=f64_field(table,bound(pin),1);
            if (!fields[pin]) throw std::runtime_error("Missing Slime law field "+bound(pin));
        }
        attached=false;
        if (!state.cloud.count) return;
        const std::set<std::string_view> batch_pins(batch_order.begin(),batch_order.end());
        view.count=SLIME_PARTICLE_COUNT;
        view.broken=events.data();
        for (std::size_t pin=0;pin<SL_COLUMNS;++pin) {
            const auto need=pin==SL_RESET_VX ? 1u : view.count;
            view.port[pin]=f64_field(table,bound(pin),need);
            if (view.port[pin]) continue;
            if (batch_pins.contains(slime_ports[pin])) throw std::runtime_error("Missing Slime particle column "+bound(pin));
            spare[pin].resize(need);
            view.port[pin]=spare[pin].data();
        }
        attached=true;
        particle_x0=view.port[SL_X][0];
    }

    void seed() {
        const int scene=int(dials[slime_scene_dial].value);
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
        particle_x0=view.port[SL_X][0];
    }

    // The scalar law's inputs for a strand or drop, written to its fields; the law row answers before the next pass.
    void evaluate(const ToolTableObject& table,const SlimeParticle& particle,bool grabbed,bool drop) {
        const std::array inputs{particle.x,particle.y,particle.vx,particle.vy,fill,dials[5].value,
            dials[6].value,dials[7].value,dials[8].value,grabbed ? 1. : 0.,drop ? 1. : 0.};
        for (std::size_t i=0;i<inputs.size();++i) *fields[i]=inputs[i];
        if (has_event_card()) {
            // The event settings follow the mode dial in the authored panel.
            for (std::size_t i=0;i<slime_event_inputs;++i)
                *fields[slime_original_ports+i]=dials[slime_original_dials+1+i].value;
        }
        set_guard(table,"law_run",1);
    }

    void ask_particle_law(const ToolTableObject& table) {
        set_guard(table,card==batch ? "batch_law_run" : "law_run",1);
    }

    // The points the integrator moves: the strand, then each live drop.
    std::size_t collect(std::array<SlimeParticle*,SlimeGeometry::drops+1>& points,
                        std::array<bool,SlimeGeometry::drops+1>& grabbed) {
        points={&state.strand};
        grabbed={};
        grabbed[0]=held && held_drop<0;
        std::size_t lanes=1;
        for (std::size_t i=0;i<state.drops.size();++i) {
            if (!state.drops[i].radius) continue;
            grabbed[lanes]=held && int(i)==held_drop;
            points[lanes++]=&state.drops[i];
        }
        return lanes;
    }

    // The integrator row's fields. Its row takes the bytes it is sent, so only the used part is written.
    void ask_chip(const ToolTableObject& table) {
        const auto state_bytes=next_state.size()*sizeof(double), control_bytes=tick_controls.size()*sizeof(double);
        uint64_t size{};
        const char* storage{};
        auto* state_field=static_cast<uint8_t*>(table.field(table.host,"state",&size,&storage));
        if (!state_field || size<state_bytes || !storage || std::string_view(storage)!="uint8")
            throw std::runtime_error("Missing Slime law buffers");
        auto* control_field=static_cast<uint8_t*>(table.field(table.host,"controls",&size,&storage));
        if (!control_field || size<control_bytes || !storage || std::string_view(storage)!="uint8")
            throw std::runtime_error("Missing Slime law buffers");
        std::memcpy(state_field,next_state.data(),state_bytes);
        std::memcpy(control_field,tick_controls.data(),control_bytes);
        step_reset(table)=active.reset;
        step_field(table,"step_s")=active.step.seconds;
        // The chip's stage protocol (slime_integrator.pyrow): `lanes` is how many lanes the packed buffers hold, the
        // stage counter starts at 0 and the chip raises rk_done after its last stage.
        set_guard(table,"lanes",std::int64_t(active.lanes));
        set_guard(table,"rk_stage",0);
        set_guard(table,"rk_done",0);
        set_guard(table,"chip_run",1);
    }

    // The chip's whole step is done when it has raised rk_done (a table with no such field has a one-call chip).
    static bool chip_finished(const ToolTableObject& table) {
        uint64_t size{};
        const char* storage{};
        const auto* field=static_cast<const int64_t*>(table.field(table.host,"rk_done",&size,&storage));
        return !field || size<1 || !storage || std::string_view(storage)!="int64" || *field!=0;
    }

    double read_chip(const ToolTableObject& table) {
        const auto state_bytes=next_state.size()*sizeof(double);
        uint64_t size{};
        const char* storage{};
        auto* state_field=static_cast<uint8_t*>(table.field(table.host,"state",&size,&storage));
        if (!state_field || size<state_bytes) throw std::runtime_error("Missing Slime law buffers");
        std::memcpy(next_state.data(),state_field,state_bytes);
        return step_field(table,"peak_speed");
    }

    void sample_particles() {
        if (!state.cloud.count || !attached) return;
        for (unsigned i=0;i<view.count;++i)
            state.cloud.points[i]={float(view.port[SL_X][i]),float(view.port[SL_Y][i]),float(view.port[SL_DROP][i])};
    }

    // A step arrives: its metrics at once when nothing is asked of the chip, else once the chip and law have answered.
    std::optional<LawMetrics> begin_step(const ToolTableObject& table,const LawStep& step) {
        if (card==empty) return LawMetrics{step.id,0.,false,false};
        if (reset_dt && !step.initial_proposal) return LawMetrics{step.id,0.,false,true};
        active={step,reset_dt,0,0};
        if (step.begin) {
            if (state.cloud.count) {
                const auto lanes=std::size_t(view.count);
                slime_force(&view,dials[7].value,dials[8].value,held);
                for (std::size_t pin=0;pin<slime_event_inputs;++pin)
                    std::fill_n(view.port[SL_MARGIN+pin],view.count,dials[slime_original_dials+1+pin].value);
                next_state.resize(5*lanes);
                tick_controls.resize(12*lanes);
                for (std::size_t i=0; i<5; ++i)
                    std::copy_n(view.port[i],lanes,next_state.data()+i*lanes);
                for (std::size_t i=0; i<6; ++i) {
                    std::copy_n(view.port[SL_SIZE+i],lanes,tick_controls.data()+i*lanes);
                    std::copy_n(view.port[SL_MARGIN+i],lanes,tick_controls.data()+(i+6)*lanes);
                }
            } else {
                std::array<SlimeParticle*,SlimeGeometry::drops+1> points{};
                std::array<bool,SlimeGeometry::drops+1> grabbed{};
                const auto lanes=collect(points,grabbed);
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
        }
        active.lanes=next_state.size()/5;
        ask_chip(table);
        phase=Phase::chip;
        return std::nullopt;
    }

    LawMetrics answer(double speed) {
        phase=Phase::idle;
        return {active.step.id,speed,true,active.reset};
    }

    // One pass on: what the chip or the law row left in the fields since the request.
    std::optional<LawMetrics> continue_step(const ToolTableObject& table) {
        const auto step=active.step;
        const auto lanes=active.lanes;
        switch (phase) {
        case Phase::chip: {
            if (!chip_finished(table)) return std::nullopt;   // a stage of the step is still going round the loop
            speed=read_chip(table);
            reset_dt=false;
            if (!step.finish) return answer(speed);
            if (state.cloud.count) {
                for (std::size_t i=0; i<4; ++i)
                    std::copy_n(next_state.data()+i*lanes,lanes,view.port[i]);
                ask_particle_law(table);
                phase=Phase::cloud_law;
                return std::nullopt;
            }
            std::array<SlimeParticle*,SlimeGeometry::drops+1> points{};
            std::array<bool,SlimeGeometry::drops+1> grabbed{};
            const auto count=collect(points,grabbed);
            for (std::size_t i=0; i<count; ++i) {
                auto& point=*points[i];
                point.x=next_state[i]; point.y=next_state[count+i];
                point.vx=next_state[2*count+i]; point.vy=next_state[3*count+i];
                if (i && !grabbed[i] && point.y+point.radius>=330.) point={};
            }
            evaluate(table,state.strand,grabbed[0],false);
            phase=Phase::strand_law;
            return std::nullopt;
        }
        case Phase::strand_law: {
            auto& strand=state.strand;
            strand.y=std::max(*fields[14],strand.y);
            strand.radius=dials[5].value;
            state.rest_length=dials[6].value;
            const auto mode=break_mode();
            if (mode!=SlimeBreakMode::disabled && std::hypot(strand.x,strand.y)>*fields[15]) {
                // Evaluate the event at the integrated tip with the pre-step fill.
                evaluate(table,strand,held && held_drop<0,false);
                phase=Phase::strand_event;
                return std::nullopt;
            }
            fill=std::min(1.,next_state[4*lanes]);
            ++steps;
            dirty=true;
            return answer(speed);
        }
        case Phase::strand_event: {
            auto& strand=state.strand;
            if (break_mode()==SlimeBreakMode::detach_drop) {
                std::size_t slot=next_drop;
                if (held && int(slot)==held_drop) slot=(slot+1)%state.drops.size();
                next_drop=(slot+1)%state.drops.size();
                const auto drop_vx=has_event_card() ? *fields[slime_drop_vx] : strand.vx*.5;
                const auto drop_vy=has_event_card() ? *fields[slime_drop_vy] : strand.vy*.5;
                state.drops[slot]={strand.x,strand.y,drop_vx,drop_vy,*fields[16]};
            }
            strand={*fields[17],*fields[18],*fields[19],*fields[20],strand.radius};
            fill=has_event_card() ? *fields[slime_reset_fill] : 0.;
            ++splits;
            ++steps;
            dirty=true;
            return answer(speed);
        }
        case Phase::cloud_law: {
            const int mode=int(break_mode());
            active.events=slime_finish_tick(&view,mode,next_state.data()+4*lanes);
            if (active.events) {
                ask_particle_law(table);
                phase=Phase::cloud_event;
                return std::nullopt;
            }
            ++steps;
            dirty=true;
            return answer(speed);
        }
        case Phase::cloud_event:
            slime_apply_events(&view,int(break_mode()));
            splits+=active.events;
            ++steps;
            dirty=true;
            return answer(speed);
        case Phase::idle: break;
        }
        return std::nullopt;
    }
    double speed{};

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
    SlimeCoreRow() { core_.configure(core_.dials,{},{},{}); }
    const char* id_cstr() const noexcept override { return "slime_core"; }
    const char* name_cstr() const noexcept override { return "Slime core"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: the dials, the scalar and batch law's port order, and the table field each law port is (magic 'HSLC',
    // version 1).
    bool serialize(OutputArchive& out) const override {
        return SlimeCoreSettings{core_.dials,core_.order,core_.batch_order,core_.law_bind}.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::array<SlimeDial,slime_dials.size()> dials{};
        std::vector<std::string> order, batch_order, pins, fields;
        if (!house::open_settings(r, house::magic("HSLC"), 1) || !r(dials)(order)(batch_order)(pins)(fields).ok ||
            !valid_order(order) || !valid_order(batch_order) || pins.size()!=fields.size() ||
            (!order.empty() && order.size()!=slime_original_ports && order.size()!=slime_ports.size()))
            return false;
        std::map<std::string,std::string> binds;
        for (std::size_t i=0;i<pins.size();++i) {
            if (std::ranges::find(slime_ports,pins[i])==slime_ports.end() || fields[i].empty() ||
                !binds.emplace(pins[i],fields[i]).second) return false;
        }
        for (const auto& dial : dials)
            if (!std::isfinite(dial.value) || !std::isfinite(dial.low) || !std::isfinite(dial.high) ||
                !std::isfinite(dial.step) || dial.low>dial.high) return false;
        core_.configure(dials,std::move(order),std::move(batch_order),std::move(binds));
        published_=false;
        return true;
    }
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
        const auto& table = *context.object;
        try {
            // The law and chip rows ran since the last pass: their guards are spent.
            // The chip stays asked while its stages go round the loop; its own stage turns the law guards.
            if (core.phase != SlimeCore::Phase::chip || SlimeCore::chip_finished(table)) set_guard(table,"chip_run",0);
            set_guard(table,"law_run",0);
            set_guard(table,"batch_law_run",0);
            bool changed = !published_, progressed = false;
            for (SlimeCard seated; slime_receive(context,seated,4);) {
                const auto card = seated == SlimeCard::empty ? SlimeCore::empty :
                    seated == SlimeCard::batch && core.has_particles ? SlimeCore::batch : SlimeCore::scalar;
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
            core.attach(table);
            if (core.seed_pending && core.attached) {
                core.seed();
                core.seed_pending = false;
            }
            if (core.phase != SlimeCore::Phase::idle) {
                core.law_reply = core.continue_step(table);
                changed = progressed = true;
            } else if (!core.law_reply && ports.can_publish(ports.host,3,1)) {
                LawStep step;
                if (slime_receive(context,step,2)) {
                    core.law_reply = core.begin_step(table,step);
                    changed = progressed = true;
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
                s.particle_x0 = core.particle_x0;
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
            // The loop's exit: nothing is in flight and nothing was taken this pass. A step takes a few passes; one
            // that takes many has no chip or law row answering, and is given up rather than looped on.
            const bool idle = core.phase == SlimeCore::Phase::idle && !core.law_reply;
            passes_ = idle ? 0 : passes_+1;
            if (passes_ > 16) { core.reset(); passes_ = 0; }
            set_guard(table,"slime_core_done",idle && !progressed ? 1 : 0);
        } catch (...) {
            passes_ = 0;
            set_guard(*context.object,"slime_core_done",1);
            context.succeeded = false;
        }
    }
private:
    SlimeCore core_;
    SlimeCoreStatus status_;
    int passes_{};
    bool published_{};
};

class DtSystemRow final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "dt_system"; }
    const char* name_cstr() const noexcept override { return "DT system"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: the window and step limit and their dial ranges (magic 'HDTS', version 1).
    bool serialize(OutputArchive& out) const override {
        return DtSystemSettings{dt_.window,dt_.limit,dt_.window_range,dt_.limit_range}.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        double window{}, limit{};
        DtRange window_range{}, limit_range{};
        if (!house::open_settings(r, house::magic("HDTS"), 1) || !r(window)(limit)(window_range)(limit_range).ok ||
            !(window>0.) || !(limit>0.) || !std::isfinite(window) || !std::isfinite(limit) ||
            !(window_range.low<=window_range.high) || !(limit_range.low<=limit_range.high) ||
            !std::isfinite(window_range.step) || !std::isfinite(limit_range.step) ||
            !std::isfinite(window_range.low) || !std::isfinite(window_range.high) ||
            !std::isfinite(limit_range.low) || !std::isfinite(limit_range.high))
            return false;
        dt_.window=window;
        dt_.limit=limit;
        dt_.window_range=window_range;
        dt_.limit_range=limit_range;
        return true;
    }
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
            // The loop's exit: no policy answer is awaited. One awaited for many passes has no chip row answering.
            passes_ = dt_.steering ? passes_+1 : 0;
            if (passes_ > 16) throw std::runtime_error("The dt policy chip did not answer");
            set_guard(*context.object,"dt_system_done",dt_.steering ? 0 : 1);
            DtStatus s{dt_.window,dt_.limit,dt_.next,dt_.last_step_s,dt_.clock_due,dt_.clock_returned,dt_.clock_runs,
                       dt_.clock_offers,dt_.running,dt_.room_scheduled,dt_.last_substeps};
            if (std::memcmp(&s,&status_,sizeof(s)) && ports.can_publish(ports.host,5,1) &&
                ports.publish(ports.host,5,&s,sizeof(s)))
                status_ = s;
        } catch (...) {
            passes_ = 0;
            dt_.steering = false;
            set_guard(*context.object,"dt_system_done",1);
            context.succeeded = false;
        }
    }
private:
    int passes_{};
    DtSystem dt_;
    DtStatus status_{-1.};
};
} // namespace

ITool* make_slime_core() { return new SlimeCoreRow(); }
ITool* make_dt_system() { return new DtSystemRow(); }
} // namespace studio::machines
