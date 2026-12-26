#pragma once

#include "heavens_ephemeris.h"
#include "pose_change.h"
#include "row_settings.h"
#include "tool_api.h"
#include "walk_signals.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <span>
#include <stdexcept>
#include <vector>

namespace studio::machines {

struct ChickenFlockSettings {
    static constexpr std::array<const char*,3> columns{"observation","connections","neurons"};
    std::uint64_t agents{};
    double interval{};
    std::array<double,3> origin{};
    std::vector<std::int32_t> pose;
    std::vector<std::array<double,2>> spawn;
    // The rest of the food chain, when the map gives it bodies: the agents after the hens, kind by kind. Each body is modelled at
    // `buried` under the coop's origin, looking along +z, and is there while its agent is not alive.
    struct Kind { std::uint64_t count{}; double stock{}, least{}; };   // kg of a grown one, and of the smallest that lives
    static constexpr double buried=1.;
    std::vector<Kind> others;
    std::int32_t others_pose{};      // the first one's pose; the next agents' follow
    std::uint64_t world{};           // numbers in the controller's world; a row of it is x, z, stock, hydration, wellness, heading, age
    double yard_z{}, yard_drop{};    // past this z they stand on the yard, so much lower than the run's floor

    std::uint64_t bodies() const { std::uint64_t n{}; for (const auto& k:others) n+=k.count; return n; }
    std::array<std::uint64_t,2> shape(int pin) const {
        return {agents,pin==2?6u:8u};
    }

    bool valid() const {
        if (pose.empty() || agents<pose.size() || spawn.size()!=pose.size() || !std::isfinite(interval) || interval<=0. ||
            !std::ranges::all_of(origin, [](double x){return std::isfinite(x);})) return false;
        auto sorted=pose;
        std::ranges::sort(sorted);
        if (sorted.front()<=0 || std::ranges::adjacent_find(sorted)!=sorted.end()) return false;
        if (!others.empty() && (others_pose<=0 || pose.size()+bodies()!=agents || world<agents*7 || !(yard_drop>=0.) ||
            !std::ranges::all_of(others,[](const auto& k){return k.stock>0. && k.least>0.;}))) return false;
        return std::ranges::all_of(spawn, [](auto p){return std::isfinite(p[0]) && std::isfinite(p[1]);});
    }

    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w,house::magic("HCHK"),others.empty()?1:2)) return false;
        w(interval)(agents)(pose);
        for (auto value:origin) w(value);
        for (const auto& p:spawn) w(p[0])(p[1]);
        if (!others.empty()) w(others)(others_pose)(world)(yard_z)(yard_drop);
        return w.ok;
    }

    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t magic{}, version{};
        r(magic)(version);
        if (!r.ok || magic!=house::magic("HCHK") || version<1 || version>2) return false;
        r(interval)(agents)(pose);
        if (!r.ok) return false;
        spawn.resize(pose.size());
        for (auto& value:origin) r(value);
        for (auto& p:spawn) r(p[0])(p[1]);
        others.clear();
        if (version==2) r(others)(others_pose)(world)(yard_z)(yard_drop);
        return r.ok && valid();
    }

    // The body of the k-th agent after the hens, from its row of the world: as big as its stock makes it.
    WalkEdit body(std::size_t k, std::span<const double,7> row) const {
        const Kind* kind=others.data();
        for (std::size_t i=k; i>=kind->count; ++kind) i-=std::size_t(kind->count);
        WalkEdit result{WalkEdit::pose,others_pose+std::int32_t(k),0,{1.,0.,0.,0.,0.,1.,0.,0.,0.,0.,1.,0.,0.,0.,0.,1.}};
        if (!(row[2]>=kind->least)) return result;
        const double size=std::clamp(std::cbrt(row[2]/kind->stock),.35,1.6), c=std::cos(row[5])*size, s=std::sin(row[5])*size;
        const std::array<double,3> model{origin[0],origin[1]-buried,origin[2]},
            at{origin[0]+row[0],origin[1]-(row[1]>yard_z?yard_drop:0.),origin[2]+row[1]};
        auto& m=result.values;
        m[0]=c; m[2]=-s; m[5]=size; m[8]=s; m[10]=c;
        for (int i=0;i<3;++i) m[12+i]=at[i]-(m[i]*model[0]+m[4+i]*model[1]+m[8+i]*model[2]);
        return result;
    }

    WalkEdit edit(std::size_t bird, std::span<const double,5> sample) const {
        const std::array<double,3> pivot{origin[0]+spawn[bird][0],origin[1],origin[2]+spawn[bird][1]};
        const std::array<double,3> moved{origin[0]+sample[0],origin[1]+sample[4],origin[2]+sample[1]};
        const auto turn=pose_rigid({0.,1.,0.},sample[2],pivot,moved);
        const auto peck=pose_rigid({1.,0.,0.},sample[3],pivot,pivot);
        const auto transform=pose_product(turn,peck);
        WalkEdit result{WalkEdit::pose,pose[bird],0,{}};
        std::ranges::copy(transform,result.values.begin());
        return result;
    }
};

// The two wire rows surround one Python controller call on the flock's board.
// No second observation batch leaves before the carrier replies to the first.
template<bool Input> class ChickenFlockWire final : public ITool {
public:
    const char* id_cstr() const noexcept override { return Input ? "chicken_flock_in" : "chicken_flock_out"; }
    const char* name_cstr() const noexcept override { return Input ? "Flock prediction" : "Flock observations and poses"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out); }
    bool deserialize(InputArchive& in) override { return settings_.deserialize(in); }
    int32_t row_port_count() const override { return Input ? 2 : 5; }
    ToolRowPort row_port(int32_t pin) const override {
        if constexpr (Input) {
            if (pin == 1) return {ToolPortKind::Argument,0.f,.75f,"environment",sizeof(EnvironmentReading)};
            return {ToolPortKind::Argument,0.f,.5f,"prediction",sizeof(std::uint64_t)};
        }
        if (pin==3) return {ToolPortKind::Return,1.f,.8f,"hen poses",sizeof(WalkEdit)};
        if (pin==4) return {ToolPortKind::Return,1.f,.95f,"world",sizeof(std::uint64_t)};   // the first rows of the world: every agent's own
        return {ToolPortKind::Return,1.f,.2f*float(pin+1),settings_.columns.at(pin),sizeof(std::uint64_t)};
    }

    void execute_stack(ToolStackContext& ctx) override {
        if (!ctx.object || !ctx.row_ports) {ctx.succeeded=false;return;}
        const auto& object=*ctx.object;
        const auto& ports=*ctx.row_ports;
        const auto field=[&](const char* name, std::size_t length) {
            std::uint64_t count{};const char* storage{};
            auto* data=object.field(object.host,name,&count,&storage);
            if (!data || count!=length || !storage || std::strcmp(storage,"float64")) throw std::runtime_error(name);
            return std::span<double>{static_cast<double*>(data),length};
        };
        auto& cycle=field("flock_cycle",1)[0];
        auto& cursor=field("flock_send_cursor",1)[0];
        if constexpr (Input) {
            EnvironmentReading environment{};
            std::size_t received{};
            if (ports.consume(ports.host,1,&environment,sizeof(environment),&received) &&
                received==sizeof(environment) && std::isfinite(environment.sky.sun_elevation_deg) &&
                std::isfinite(environment.sky.rain_mm_h) && environment.sky.rain_mm_h>=0.) {
                const auto sky=field("sky",2);
                sky[0]=environment.sky.sun_elevation_deg;
                sky[1]=environment.sky.rain_mm_h;
            }
            cycle=0.;
            if (cursor!=0.) return;
            if (field("started",1)[0]==0.) {cycle=1.;return;}
            auto& accrued=field("flock_elapsed",1)[0];
            if (std::isfinite(ctx.dt) && ctx.dt>0.) accrued=std::min(settings_.interval,accrued+ctx.dt);
            if (accrued<settings_.interval) return;
            // Prepare both destinations before taking the only queued reply.
            const auto prediction=field("prediction",settings_.agents*3);
            auto& dt=field("dt_s",1)[0];
            std::vector<double> reply(prediction.size());
            std::uint64_t tensor{};std::size_t size{};
            if (!ports.consume(ports.host,0,&tensor,sizeof(tensor),&size)) return;
            NodusTensorDesc desc{};
            const auto bytes=static_cast<std::int64_t>(prediction.size_bytes());
            const bool valid=size==sizeof(tensor) && tensor && nodus_tensor_describe(tensor,&desc)==NODUS_OK &&
                desc.dtype==NODUS_DTYPE_F64 && desc.total_bytes==prediction.size_bytes() &&
                nodus_tensor_read(tensor,0,reply.data(),bytes)==bytes &&
                std::ranges::all_of(reply,[](double x){return std::isfinite(x);});
            if (tensor) nodus_tensor_destroy(tensor);
            if (!valid) {cursor=1.;return;}  // request the same observation again
            std::ranges::copy(reply,prediction.begin());
            dt=settings_.interval;
            accrued=0.;
            cycle=1.;
        } else {
            if (cycle!=0.) cursor=1.;
            if (cursor==0.) return;
            for (;cursor<=3.;++cursor) {
                const int pin=int(cursor)-1;
                if (!ports.can_publish(ports.host,pin,1)) return;
                const auto shape=settings_.shape(pin);
                const auto values=field(settings_.columns[pin],shape[0]*shape[1]);
                const auto bytes=static_cast<std::int64_t>(values.size_bytes());
                const auto tensor=nodus_tensor_create(NODUS_DTYPE_F64,2,shape.data());
                if (!tensor) return;
                if (nodus_tensor_write(tensor,0,values.data(),bytes)!=bytes ||
                    !ports.publish(ports.host,pin,&tensor,sizeof(tensor))) {
                    nodus_tensor_destroy(tensor);
                    return;
                }
            }
            const auto samples=field("pose",settings_.pose.size()*5);
            for (;cursor<=3.+double(settings_.pose.size());++cursor) {
                if (!ports.can_publish(ports.host,3,1)) return;
                const auto bird=std::size_t(cursor)-4;
                const auto edit=settings_.edit(bird,std::span<const double,5>{samples.data()+5*bird,5});
                if (!ports.publish(ports.host,3,&edit,sizeof(edit))) return;
            }
            if (!settings_.others.empty()) {
                const auto world=field("world",settings_.world);
                const auto hens=settings_.pose.size(), agents=std::size_t(settings_.agents);
                for (;cursor<=3.+double(agents);++cursor) {
                    if (!ports.can_publish(ports.host,3,1)) return;
                    const auto agent=std::size_t(cursor)-4;
                    const auto edit=settings_.body(agent-hens,std::span<const double,7>{world.data()+7*agent,7});
                    if (!ports.publish(ports.host,3,&edit,sizeof(edit))) return;
                }
                if (ports.can_publish(ports.host,4,1)) {
                    const std::array<std::uint64_t,2> shape{agents,7};
                    const auto bytes=std::int64_t(agents*7*sizeof(double));
                    const auto tensor=nodus_tensor_create(NODUS_DTYPE_F64,2,shape.data());
                    if (tensor && (nodus_tensor_write(tensor,0,world.data(),bytes)!=bytes || !ports.publish(ports.host,4,&tensor,sizeof(tensor))))
                        nodus_tensor_destroy(tensor);
                }
            }
            cursor=0.;
        }
    }

private:
    ChickenFlockSettings settings_;
};

}  // namespace studio::machines
