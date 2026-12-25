#include "house/projectile_flight.h"
#include "house/data_dish.h"
#include <algorithm>
#include <cmath>
#include <map>

namespace studio::machines {
namespace {
class ProjectileClock final : public ITool {
public:
    const char* id_cstr() const noexcept override{return "projectile_clock";}
    const char* name_cstr() const noexcept override{return "Ballistic clock";}
    bool serialize(OutputArchive& out) const override{return settings_.serialize(out);}
    bool deserialize(InputArchive& in) override {
        ProjectileClockSettings next;
        house::Reader r{in};
        if(!house::open_settings(r,house::magic("HPCK"),1)||
           !r(next.period_s)(next.air_density_kg_m3)(next.drag_coefficient)
             (next.gravity_m_s2)(next.wind_m_s).ok||
           !std::isfinite(next.period_s)||next.period_s<=0.||
           !std::isfinite(next.air_density_kg_m3)||next.air_density_kg_m3<=0.||
           !std::isfinite(next.drag_coefficient)||next.drag_coefficient<0.||
           !std::isfinite(next.gravity_m_s2)||next.gravity_m_s2<0.||
           !std::ranges::all_of(next.wind_m_s,[](double value){return std::isfinite(value);}))
            return false;
        settings_=next;tracks_.clear();geometry_={};return true;
    }
    void initialize(const ToolInitContext&) override{}
    void shutdown() override{}
    void tick(double,HostAPI&) override{}
    void render(RenderContext&) override{}
    int32_t row_port_count() const override{return 3;}
    ToolRowPort row_port(int32_t pin) const override {
        if(pin==0)return {ToolPortKind::Argument,0.f,.25f,"flight progress",sizeof(ProjectileFlightProgress)};
        if(pin==1)return {ToolPortKind::Argument,0.f,.75f,"source geometry reference",sizeof(RecordedGeometryReference)};
        if(pin==2)return {ToolPortKind::Return,1.f,.5f,"flight tick",sizeof(ProjectileFlightTick)};
        return {};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if(!context.row_ports)return;
        const auto& ports=*context.row_ports;
        if(std::isfinite(context.dt)&&context.dt>0.) {
            for(auto& [shot,track]:tracks_)track.credit+=context.dt;
        }
        std::size_t bytes{};
        for(RecordedGeometryReference reference{};ports.consume(ports.host,1,&reference,sizeof(reference),&bytes);) {
            if(bytes==sizeof(reference)&&reference.source_stream&&reference.sequence>=reference.source_stream)
                geometry_=reference;
        }
        for(ProjectileFlightProgress progress{};ports.consume(ports.host,0,&progress,sizeof(progress),&bytes);) {
            if(bytes!=sizeof(progress)||!progress.state.shot||!progress.state.ticket||
               !std::isfinite(progress.state.flight_s)||progress.state.flight_s<0.)continue;
            if(progress.status!=ProjectileFlightProgress::Status::ready) {
                tracks_.erase(progress.state.shot);
                continue;
            }
            auto& track=tracks_[progress.state.shot];
            track.state=progress.state;
            track.ready=true;
        }
        if(!geometry_.source_stream)return;
        for(auto& [shot,track]:tracks_) {
            if(!track.ready||!std::isfinite(track.credit)||track.credit<settings_.period_s)continue;
            const ProjectileFlightTick tick{track.state.ticket,shot,settings_.wind_m_s,
                settings_.air_density_kg_m3,settings_.drag_coefficient,settings_.gravity_m_s2,
                settings_.period_s,track.state.flight_s,geometry_.source_stream,geometry_.sequence};
            if(!ports.can_publish(ports.host,2,1))break;
            if(!ports.publish(ports.host,2,&tick,sizeof(tick)))break;
            track.credit-=settings_.period_s;
            track.ready=false;
        }
    }
private:
    struct Track {FlightState state{};double credit{};bool ready{};};
    ProjectileClockSettings settings_;
    RecordedGeometryReference geometry_{};
    std::map<std::uint64_t,Track> tracks_;
};
}
ITool* make_projectile_clock(){return new ProjectileClock();}
}
HOUSE_ROW_PLUGIN(studio::machines::make_projectile_clock())
