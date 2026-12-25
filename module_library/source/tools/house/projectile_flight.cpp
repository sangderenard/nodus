#include "projectile_flight.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <string_view>

namespace studio::machines {
namespace {
bool finite(const ShotVector& values) {return std::ranges::all_of(values,[](double value){return std::isfinite(value);});}
bool positive(double value) {return std::isfinite(value)&&value>0.;}
bool nonnegative(double value) {return std::isfinite(value)&&value>=0.;}
template<std::size_t N> std::string_view text(const char (&value)[N]) {
    const auto end=std::find(value,value+N,'\0');return end==value+N?std::string_view{}:std::string_view(value,end-value);
}
bool valid_profile(const BallisticMaterialProfile& p) {
    return positive(p.toughness_j_m3)&&positive(p.yield_strength_pa)&&positive(p.hardness_pa)&&positive(p.density_kg_m3)&&
        nonnegative(p.ductility)&&p.ductility<=1.&&nonnegative(p.ricochet_angle_deg)&&p.ricochet_angle_deg<=90.&&
        p.has_shell<=1&&!p.reserved&&(p.has_shell?positive(p.shell_wall_m):p.shell_wall_m==0.);
}
bool valid_state(const FlightState& s) {
    return s.ticket&&s.shot&&finite(s.origin)&&finite(s.position)&&finite(s.velocity)&&positive(s.mass_kg)&&positive(s.diameter_m)&&
        positive(s.length_m)&&positive(s.hardness_pa)&&std::isfinite(s.yaw_rad)&&std::isfinite(s.tumble_rad_s)&&
        nonnegative(s.integrity)&&s.integrity<=1.&&nonnegative(s.flight_s);
}
bool correlated(const FlightState& state,const FlightState& expected) {
    return state.ticket==expected.ticket&&state.shot==expected.shot&&state.calibre==expected.calibre&&
        state.origin==expected.origin&&state.mass_kg==expected.mass_kg&&state.length_m==expected.length_m&&state.hardness_pa==expected.hardness_pa;
}
enum class Stage {announce,ready,trajectory_send,trajectory_wait,geometry_send,geometry_wait,material_send,material_wait,bound_send,resolution_wait,blocked};
struct Track {
    std::uint64_t actor{},item{};
    FlightState state{};
    Stage stage{Stage::announce};
    ProjectileFlightProgress::Status progress{ProjectileFlightProgress::Status::ready};
    FlightAdvance advance{};
    FlightSegment segment{};
    std::uint64_t geometry_stream{},geometry_sequence{};
    ProjectileGeometryResult crossing{};
    std::int64_t material_ticket{};
    MaterialAnswer material{};
    BallisticMaterialProfile terminal{};
    std::uint64_t impact_ordinal{};
};

class ProjectileFlight final : public ITool {
public:
    const char* id_cstr() const noexcept override{return "projectile_flight";}
    const char* name_cstr() const noexcept override{return "Projectile flight custody";}
    bool serialize(OutputArchive& out) const override{return settings_.serialize(out);}
    bool deserialize(InputArchive& in) override {
        ProjectileFlightSettings next;house::Reader r{in};std::uint64_t n{};
        std::uint32_t magic{},version{};
        if(!r(magic)(version).ok||magic!=house::magic("HPFL")||version<1||version>2||
           !r(next.capacity)(n).ok||!next.capacity||next.capacity>4096||n>4096)return false;
        std::map<std::string,BallisticMaterialProfile> profiles;
        while(n--) {
            BallisticMaterialEntry entry;
            if(!r(entry.material)(entry.profile)(entry.terminal).ok||entry.material.empty()||entry.material.size()>=matlib_name_bytes||
                entry.profile.empty()||!valid_profile(entry.terminal)||!profiles.emplace(entry.material,entry.terminal).second)return false;
            next.materials.push_back(std::move(entry));
        }
        if(version==2&&(!r(next.max_flight_s).ok||!positive(next.max_flight_s)))return false;
        settings_=std::move(next);profiles_=std::move(profiles);tracks_.clear();next_material_ticket_=1;return true;
    }
    void initialize(const ToolInitContext&) override{}
    void shutdown() override{}
    void tick(double,HostAPI&) override{}
    void render(RenderContext&) override{}
    int32_t row_port_count() const override{return 11;}
    ToolRowPort row_port(int pin) const override {
        switch(pin) {
        case 0:return {ToolPortKind::Argument,0.f,.1f,"actor launch",sizeof(ActorShotLaunch)};
        case 1:return {ToolPortKind::Argument,0.f,.2f,"flight tick",sizeof(ProjectileFlightTick)};
        case 2:return {ToolPortKind::Return,1.f,.2f,"trajectory advance",sizeof(FlightAdvance)};
        case 3:return {ToolPortKind::Argument,0.f,.3f,"trajectory segment",sizeof(FlightSegment)};
        case 4:return {ToolPortKind::Return,1.f,.4f,"posed traversal query",sizeof(ProjectileGeometryQuery)};
        case 5:return {ToolPortKind::Argument,0.f,.4f,"posed traversal result",sizeof(ProjectileGeometryResult)};
        case 6:return {ToolPortKind::Return,1.f,.6f,"material query",sizeof(MaterialQuery)};
        case 7:return {ToolPortKind::Argument,0.f,.6f,"material answer",sizeof(MaterialAnswer)};
        case 8:return {ToolPortKind::Return,1.f,.8f,"bound impact",sizeof(BoundProjectileImpact)};
        case 9:return {ToolPortKind::Argument,0.f,.8f,"impact resolution",sizeof(ProjectileFlightResolution)};
        default:return {ToolPortKind::Return,1.f,.95f,"flight progress",sizeof(ProjectileFlightProgress)};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;if(!context.row_ports)return;
        const auto& ports=*context.row_ports;std::size_t used{};
        for(ActorShotLaunch launch{};tracks_.size()<settings_.capacity&&ports.consume(ports.host,0,&launch,sizeof(launch),&used);) {
            const auto& state=launch.launch.state;
            if(used!=sizeof(launch)||launch.launch.status!=ShotLaunch::Status::accepted||!valid_state(state)||tracks_.contains(state.shot))continue;
            Track track;track.actor=launch.actor;track.item=launch.item;track.state=state;
            tracks_.emplace(state.shot,std::move(track));
        }
        for(ProjectileFlightTick tick{};ports.consume(ports.host,1,&tick,sizeof(tick),&used);) {
            auto track=find(tick.ticket,tick.shot,Stage::ready);
            if(used!=sizeof(tick)||!track||!finite(tick.wind_m_s)||!nonnegative(tick.air_density_kg_m3)||
                !nonnegative(tick.drag_coefficient)||!nonnegative(tick.gravity_m_s2)||!positive(tick.dt_s)||tick.expected_flight_s!=track->state.flight_s||
                !tick.geometry_stream||!tick.geometry_sequence)continue;
            track->advance={track->state,tick.wind_m_s,tick.air_density_kg_m3,tick.drag_coefficient,tick.gravity_m_s2,tick.dt_s};
            track->geometry_stream=tick.geometry_stream;track->geometry_sequence=tick.geometry_sequence;
            track->stage=Stage::trajectory_send;
        }
        for(FlightSegment segment{};ports.consume(ports.host,3,&segment,sizeof(segment),&used);) {
            auto track=find(segment.end.ticket,segment.end.shot,Stage::trajectory_wait);
            if(used!=sizeof(segment)||!track||!valid_state(segment.end)||!correlated(segment.end,track->state)||
                segment.start!=track->state.position||segment.dt_s!=track->advance.dt_s||segment.end.flight_s!=track->state.flight_s+segment.dt_s||
                !nonnegative(segment.speed_m_s)||!nonnegative(segment.kinetic_energy_j))continue;
            track->segment=segment;track->stage=Stage::geometry_send;
        }
        for(ProjectileGeometryResult hit{};ports.consume(ports.host,5,&hit,sizeof(hit),&used);) {
            auto track=find(hit.segment.end.ticket,hit.segment.end.shot,Stage::geometry_wait);
            if(used!=sizeof(hit)||!track||hit.reserved||hit.segment.start!=track->segment.start||
                !correlated(hit.segment.end,track->segment.end)||hit.segment.end.position!=track->segment.end.position||
                hit.segment.end.flight_s!=track->segment.end.flight_s||hit.segment.dt_s!=track->segment.dt_s||
                hit.geometry_stream!=track->geometry_stream||hit.geometry_sequence!=track->geometry_sequence)continue;
            if(hit.kind==ProjectileGeometryResult::Kind::unavailable) {
                announce(*track,ProjectileFlightProgress::Status::geometry_unavailable);continue;
            }
            if(!hit.geometry_stream||!hit.geometry_sequence)continue;
            if(hit.kind==ProjectileGeometryResult::Kind::miss) {
                track->state=track->segment.end;announce(*track,track->segment.kinetic_energy_j>0.&&
                    (!settings_.max_flight_s||track->state.flight_s<=settings_.max_flight_s)?
                    ProjectileFlightProgress::Status::ready:ProjectileFlightProgress::Status::stopped);continue;
            }
            const auto& tr=hit.traversal;
            const auto& start=track->segment.start;const auto& end=track->segment.end.position;
            const auto distance=std::hypot(end[0]-start[0],end[1]-start[1],end[2]-start[2]);
            if(hit.kind!=ProjectileGeometryResult::Kind::crossing||tr.ticket!=track->state.ticket||tr.shot!=track->state.shot||
                tr.reserved||!finite(tr.entry)||!finite(tr.exit)||!finite(tr.normal)||!nonnegative(tr.t_in_m)||
                !nonnegative(tr.t_out_m)||tr.t_out_m<tr.t_in_m||tr.t_in_m>distance||track->impact_ordinal==UINT64_MAX)continue;
            track->crossing=hit;++track->impact_ordinal;track->stage=Stage::material_send;
        }
        for(MaterialAnswer answer{};ports.consume(ports.host,7,&answer,sizeof(answer),&used);) {
            if(used!=sizeof(answer))continue;
            const auto at=std::ranges::find_if(tracks_,[&](const auto& item){return item.second.stage==Stage::material_wait&&item.second.material_ticket==answer.ticket;});
            if(at==tracks_.end())continue;
            auto& track=at->second;
            if(answer.result||answer.assignment.instance!=track.crossing.traversal.instance||answer.assignment.material!=answer.material) {
                announce(track,ProjectileFlightProgress::Status::material_unavailable);continue;
            }
            const auto profile=profiles_.find(std::string(text(answer.name)));
            if(profile==profiles_.end()) {announce(track,ProjectileFlightProgress::Status::material_unavailable);continue;}
            track.material=answer;track.terminal=profile->second;track.stage=Stage::bound_send;
        }
        for(ProjectileFlightResolution result{};ports.consume(ports.host,9,&result,sizeof(result),&used);) {
            auto track=find(result.state.ticket,result.state.shot,Stage::resolution_wait);
            if(used!=sizeof(result)||!track||result.reserved||result.continued>1||!valid_state(result.state)||
                !correlated(result.state,track->state)||result.state.flight_s<track->state.flight_s||result.state.flight_s>track->segment.end.flight_s||
                result.geometry_stream!=track->crossing.geometry_stream||result.geometry_sequence!=track->crossing.geometry_sequence||
                result.ordinal!=track->impact_ordinal)continue;
            track->state=result.state;announce(*track,result.continued&&
                (!settings_.max_flight_s||track->state.flight_s<=settings_.max_flight_s)?
                ProjectileFlightProgress::Status::ready:ProjectileFlightProgress::Status::stopped);
        }
        for(auto it=tracks_.begin();it!=tracks_.end();) {
            auto& track=it->second;
            const auto publish=[&](int pin,const auto& value){return ports.can_publish(ports.host,pin,1)&&ports.publish(ports.host,pin,&value,sizeof(value));};
            switch(track.stage) {
            case Stage::announce: {
                const ProjectileFlightProgress progress{track.actor,track.item,track.state,track.progress};
                if(publish(10,progress)) {
                    if(track.progress==ProjectileFlightProgress::Status::stopped){it=tracks_.erase(it);continue;}
                    track.stage=track.progress==ProjectileFlightProgress::Status::ready?Stage::ready:Stage::blocked;
                }
                break;
            }
            case Stage::trajectory_send:if(publish(2,track.advance))track.stage=Stage::trajectory_wait;break;
            case Stage::geometry_send: {
                const ProjectileGeometryQuery query{track.segment,track.geometry_stream,track.geometry_sequence};
                if(publish(4,query))track.stage=Stage::geometry_wait;break;
            }
            case Stage::material_send: {
                if(next_material_ticket_==std::numeric_limits<std::int64_t>::max()) {context.succeeded=false;return;}
                MaterialQuery query{};query.ticket=next_material_ticket_;query.by=1;query.instance=track.crossing.traversal.instance;
                if(publish(6,query)){track.material_ticket=next_material_ticket_++;track.stage=Stage::material_wait;}
                break;
            }
            case Stage::bound_send: {
                const BoundProjectileImpact impact{track.actor,track.item,track.crossing.geometry_stream,track.crossing.geometry_sequence,track.impact_ordinal,
                    track.advance,track.segment,track.crossing.traversal,track.material,track.terminal};
                if(publish(8,impact))track.stage=Stage::resolution_wait;break;
            }
            default:break;
            }
            ++it;
        }
    }
private:
    static void announce(Track& track,ProjectileFlightProgress::Status status){track.progress=status;track.stage=Stage::announce;}
    Track* find(std::uint64_t ticket,std::uint64_t shot,Stage stage) {
        const auto at=tracks_.find(shot);
        return at!=tracks_.end()&&at->second.state.ticket==ticket&&at->second.stage==stage?&at->second:nullptr;
    }
    ProjectileFlightSettings settings_;
    std::map<std::string,BallisticMaterialProfile> profiles_;
    std::map<std::uint64_t,Track> tracks_;
    std::int64_t next_material_ticket_{1};
};
}
ITool* make_projectile_flight(){return new ProjectileFlight();}
}
