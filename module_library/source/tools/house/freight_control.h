#pragma once
#include "freight_lift.h"
#include "row_settings.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

namespace studio::freight {
template<bool Input> class Control final : public ITool {
    State last_{};
    bool sent_{};
public:
    const char* id_cstr() const noexcept override { return Input?"freight_control_in":"freight_control_out"; }
    const char* name_cstr() const noexcept override { return Input?"Freight stations":"Freight position"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive&) const override { return true; }
    bool deserialize(InputArchive&) override { sent_=false; return true; }
    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t) const override {
        if constexpr(Input) return {ToolPortKind::Argument,0,.5f,"station",sizeof(Request)};
        return {ToolPortKind::Return,1,.5f,"car",sizeof(State)};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded=true;
        if (!ctx.object || !ctx.row_ports) return;
        const auto& p=*ctx.row_ports;
        auto f=[&](const char* field)->double& {
            uint64_t n{}; const char* type{};
            auto* x=ctx.object->field(ctx.object->host,field,&n,&type);
            if (!x || n!=1 || !type || std::strcmp(type,"float64")) throw std::runtime_error(field);
            return *static_cast<double*>(x);
        };
        if constexpr(Input) {
            auto& pending=f("order");
            auto& gate=f("gate");
            auto& run=f("cycle");
            size_t used{};
            for (Request req{};p.consume(p.host,0,&req,sizeof(req),&used);) {
                if (used!=sizeof(req)) continue;
                f("occupied")=req.occupied; f("keyed")=req.keyed;
                if (!req.keyed) pending=0.;
                else if (req.command>=up && req.command<=lock) pending=req.command;
            }
            // Close the car gate before dispatch. The hydraulic row owns
            // motion and rail interlocks. Its returned limits release the gate.
            const double dt=std::max(0.,ctx.dt);
            const bool trip=pending==up || pending==down;
            const bool dock=f("direction")==0. && (f("at_bottom")!=0. || f("at_top")!=0.);
            gate=std::clamp(gate+(dock && !trip ? dt : -dt)*1.5,0.,1.);
            auto& command=f("command");
            command=0.;
            if (!trip || gate==0.) { command=pending; pending=0.; }
            f("dt_s")=dt;
            run=(f("initialized")==0 || command || f("direction") || f("command_seen"))?1.:0.;
            f("initialized")=1.;
        } else {
            State next{f("position_out_m"),f("gate_open"),f("gate"),f("pressure_pa"),f("motor_w"),
                       f("flow_l_min"),int(f("movement")),bool(f("rail_locked_out")),bool(f("at_bottom")),bool(f("at_top"))};
            if (sent_ && next.height==last_.height && next.direction==last_.direction &&
                next.gate==last_.gate && next.locked==last_.locked && next.leaves==last_.leaves) return;
            if (p.can_publish(p.host,0,1) && p.publish(p.host,0,&next,sizeof(next))) {
                if (std::getenv("NODUS_VIDEO_PROFILE") && (!sent_ || next.direction!=last_.direction ||
                    next.gate==1. && last_.gate!=1. || int(next.height)!=int(last_.height)))
                    std::fprintf(stderr,"[freight] height=%.3f motion=%d gate=%.2f rail=%d motor=%.0f W pressure=%.0f Pa flow=%.1f L/min\n",
                                 next.height,next.direction,next.gate,int(next.locked),next.motor,next.pressure,next.flow);
                sent_=true; last_=next;
            }
        }
    }
};
}
