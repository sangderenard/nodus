#include "house/avatar_circulation.h"
#include "house/projectile_batch.h"

#include <cmath>
#include <map>
#include <numeric>
#include <optional>

namespace studio::machines {
namespace {
using projectile_batch::Fields;
constexpr auto sink=std::numeric_limits<std::uint32_t>::max();
using Point=std::array<double,3>;
double distance(const Point& a,const Point& b) {
    return std::hypot(a[0]-b[0],a[1]-b[1],a[2]-b[2]);
}
struct OpenWound { AvatarVesselWound event; std::uint32_t junction{}; double radius{},length{}; };
struct Actor {
    std::vector<double> volume;
    std::vector<OpenWound> wounds;
    double elapsed{};
    AvatarCirculationHealth health{};
    bool health_map{},health_network{},health_dirty{};
};
struct Transfer { std::uint32_t from{},to{}; double radius{},length{},head{},amount{}; bool one_way{}; };
class Circulation final:public ITool {
public:
    const char* id_cstr() const noexcept override {return "avatar_circulation";}
    const char* name_cstr() const noexcept override {return "Avatar circulation";}
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override {return 3;}
    ToolRowPort row_port(int32_t pin) const override {
        if(pin==0)return {ToolPortKind::Argument,0.f,.5f,"wounds",sizeof(AvatarVesselWound)};
        return {ToolPortKind::Return,1.f,.5f,pin==1?"health":"health observation",sizeof(AvatarCirculationHealth)};
    }
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        if(!settings_.write(w))return false;
        w(std::uint64_t(actors_.size()));
        for(const auto& [id,a]:actors_)w(id)(a.volume)(a.wounds)(a.elapsed)(a.health)(a.health_map)(a.health_network)(a.health_dirty);
        return w.ok;
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in}; AvatarCirculationSettings s;
        if(!s.read(r)||s.actors==0||s.junctions.empty()||s.lines.empty()||s.parts.empty())return false;
        std::vector<double> capacity(s.junctions.size()); double radius_sum{},length_sum{};
        std::uint32_t core=sink;
        for(const auto& l:s.lines) {
            if(l.from>=s.junctions.size()||l.to>=s.junctions.size()||l.kind>AvatarVesselLine::pump||!(l.diameter_m>0))return false;
            const double len=distance(s.junctions[l.from],s.junctions[l.to]);
            const double radius=l.diameter_m*.5;
            const double half=radius*radius*len*.5;
            if(!std::isfinite(half)||!(half>0))return false;
            capacity[l.from]+=half;capacity[l.to]+=half;radius_sum+=radius;length_sum+=len;
            if(l.kind==AvatarVesselLine::pump){if(core!=sink)return false;core=l.to;}
        }
        if(core==sink||std::ranges::any_of(capacity,[](double x){return !(x>0)||!std::isfinite(x);}))return false;
        const double total=std::accumulate(capacity.begin(),capacity.end(),0.);
        for(auto& c:capacity)c/=total;
        for(const auto& p:s.parts)if(p.actor>=s.actors||p.reserved)return false;
        std::uint64_t count{};if(!r(count).ok||count>s.actors)return false;
        std::map<std::uint64_t,Actor> actors;
        for(std::uint64_t i=0;i<count;++i) {
            std::uint64_t id{};Actor a;
            if(!r(id)(a.volume)(a.wounds)(a.elapsed)(a.health)(a.health_map)(a.health_network)(a.health_dirty).ok||id>=s.actors||a.volume.size()!=capacity.size()||a.health.actor!=id||actors.contains(id)||!std::isfinite(a.elapsed)||a.elapsed<0)return false;
            if(std::ranges::any_of(a.volume,[](double x){return !std::isfinite(x)||x<0;}))return false;
            for(const auto& wound:a.wounds)if(wound.junction>=capacity.size()||wound.event.actor!=id||!(wound.radius>0)||!(wound.length>0)||!std::isfinite(wound.radius)||!std::isfinite(wound.length))return false;
            if(!a.health_dirty)a.health_network=true;
            actors.emplace(id,std::move(a));
        }
        // A body authored into the map has circulation before its first wound.
        // Preserve restored actors and seed only the distinct bound body slots.
        for(const auto& part:s.parts) {
            auto [it,inserted]=actors.try_emplace(part.actor);
            if(!inserted)continue;
            auto& actor=it->second;
            actor.volume=capacity;
            actor.health={part.actor,1.,1.,0,0};
            actor.health_map=actor.health_network=true;
        }
        settings_=std::move(s);capacity_=std::move(capacity);actors_=std::move(actors);core_=core;
        radius_scale_=radius_sum/settings_.lines.size();length_scale_=length_sum/settings_.lines.size();
        active_.reset();transfers_.clear();cursor_=0;count_=0;status_=false;return true;
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded=true;if(!ctx.object||!ctx.row_ports||capacity_.empty())return;
        const Fields f(*ctx.object);const auto& p=*ctx.row_ports;
        f.value("circulation_ready",1,0)=0.;auto& computed=f.count("circulation_computed");
        const double elapsed=std::isfinite(ctx.dt)&&ctx.dt>0?ctx.dt:0.;
        for(auto& [id,a]:actors_)a.elapsed+=elapsed;
        if(active_&&computed) {
            auto& a=actors_.at(*active_);
            if(status_) {
                a.health={*active_,total(a),f.value("system_pressure",64,0),std::uint32_t(f.value("is_unconscious",64,0)!=0.),0};
                a.health_map=a.health_network=true;a.health_dirty=false;active_.reset();status_=false;
            } else {
                for(std::size_t i=0;i<count_;++i) {
                    auto& t=transfers_[cursor_+i];t.amount=f.value("transfer",64,i);
                    if(!std::isfinite(t.amount))throw std::runtime_error("Nonfinite circulation transfer");
                }
                cursor_+=count_;count_=0;
                if(cursor_==transfers_.size()) {apply(a);a.elapsed=std::max(0.,a.elapsed-step_);a.health_dirty=true;status_=true;}
            }
        }
        computed=0;
        for(auto& [id,a]:actors_) {
            if(a.health_map&&publish(p,1,a.health))a.health_map=false;
            if(a.health_network&&publish(p,2,a.health))a.health_network=false;
        }
        if(!active_) {
            AvatarVesselWound w{};std::size_t n{};
            while(p.consume(p.host,0,&w,sizeof(w),&n))if(n==sizeof(w))admit(w);
            auto it=actors_.upper_bound(last_);
            for(std::size_t i=0;i<actors_.size();++i) {
                if(it==actors_.end())it=actors_.begin();
                if(!it->second.health_map&&!it->second.health_network&&(it->second.health_dirty||it->second.elapsed>0)&&!it->second.wounds.empty()) {
                    active_=last_=it->first;
                    if(it->second.health_dirty)status_=true;else begin(it->second);
                    break;
                }
                ++it;
            }
        }
        if(!active_)return;
        const auto& a=actors_.at(*active_);
        count_=status_?1:std::min<std::size_t>(64,transfers_.size()-cursor_);
        if(!count_)throw std::runtime_error("Empty circulation batch");
        for(std::size_t i=0;i<64;++i) {
            const Transfer neutral{core_,core_,1.,1.,0.,0.,false};
            const auto& t=status_?neutral:transfers_[cursor_+std::min(i,count_-1)];
            const auto put=[&](const char* name,double v){f.value(name,64,i)=v;};
            put("volume_a",a.volume[t.from]);put("volume_b",t.to==sink?0.:a.volume[t.to]);
            put("capacity_a",capacity_[t.from]);put("capacity_b",t.to==sink?1.:capacity_[t.to]);
            put("pump_head",t.head);put("radius",t.radius);put("length",t.length);
            put("step_seconds",status_?0.:step_);put("one_way",t.one_way?1.:0.);
            put("system_volume",total(a));put("core_volume",a.volume[core_]);put("core_capacity",capacity_[core_]);
            put("pressure_threshold",AvatarCirculationSettings::unconscious_pressure);put("viscosity",AvatarCirculationSettings::normalized_viscosity);
        }
        f.value("circulation_ready",1,0)=1.;
    }
private:
    static bool publish(const ToolRowPortAccess& p,int pin,const AvatarCirculationHealth& health) {
        return (p.connected&&!p.connected(p.host,pin))||(p.can_publish(p.host,pin,1)&&p.publish(p.host,pin,&health,sizeof(health)));
    }
    static double total(const Actor& a){return std::accumulate(a.volume.begin(),a.volume.end(),0.);}
    void admit(const AvatarVesselWound& w) {
        if(w.actor>=settings_.actors||w.kind>AvatarVesselWound::vessel_hit||w.reserved||!(w.aperture_m>0)||!std::isfinite(w.aperture_m)||std::ranges::any_of(w.local_entry,[](double x){return !std::isfinite(x);}))return;
        const auto part=std::ranges::find_if(settings_.parts,[&](const auto& p){return p.actor==w.actor&&p.instance==w.instance;});
        if(part==settings_.parts.end())return;
        if(w.kind==AvatarVesselWound::tissue&&w.vessel!=UINT64_MAX)return;
        std::size_t best=settings_.lines.size();double nearest=std::numeric_limits<double>::infinity();std::uint32_t junction{};
        for(std::size_t i=0;i<settings_.lines.size();++i) {
            const auto& l=settings_.lines[i];if(l.region!=part->region||(w.kind==AvatarVesselWound::vessel_hit&&i!=w.vessel))continue;
            for(auto j:{l.from,l.to}) {const double d=distance(settings_.junctions[j],w.local_entry);if(d<nearest){nearest=d;best=i;junction=j;}}
        }
        if(best>=settings_.lines.size())return;
        auto [it,inserted]=actors_.try_emplace(w.actor);auto& a=it->second;
        if(inserted){a.volume=capacity_;a.health={w.actor,1.,1.,0,0};}
        if(std::ranges::any_of(a.wounds,[&](const OpenWound& old){const auto& v=old.event;return v.ticket==w.ticket&&v.shot==w.shot&&v.ordinal==w.ordinal&&v.instance==w.instance&&v.kind==w.kind&&v.vessel==w.vessel;}))return;
        const auto& l=settings_.lines[best];const double diameter=std::min(w.aperture_m,l.diameter_m);
        a.wounds.push_back({w,junction,diameter*.5/radius_scale_,diameter/length_scale_});
    }
    void begin(const Actor& a) {
        transfers_.clear();cursor_=0;status_=false;step_=std::min(a.elapsed,.02);
        for(const auto& l:settings_.lines)transfers_.push_back({l.from,l.to,l.diameter_m*.5/radius_scale_,distance(settings_.junctions[l.from],settings_.junctions[l.to])/length_scale_,l.kind==AvatarVesselLine::pump?total(a):0.,0.,l.kind==AvatarVesselLine::pump});
        for(const auto& w:a.wounds)transfers_.push_back({w.junction,sink,w.radius,w.length,0.,0.,true});
    }
    // The law computes signed requested transport. Shared donors are reduced
    // together to the volume available at the start of the native time step.
    void apply(Actor& a) {
        std::vector<double> outgoing(a.volume.size()),change(a.volume.size());
        for(auto& t:transfers_) {
            if(t.amount<0){if(t.to==sink)t.amount=0.;else {std::swap(t.from,t.to);t.amount=-t.amount;}}
            outgoing[t.from]+=t.amount;
        }
        for(const auto& t:transfers_) {
            const double amount=outgoing[t.from]>a.volume[t.from]?t.amount*a.volume[t.from]/outgoing[t.from]:t.amount;
            change[t.from]-=amount;if(t.to!=sink)change[t.to]+=amount;
        }
        for(std::size_t i=0;i<a.volume.size();++i)a.volume[i]=std::max(0.,a.volume[i]+change[i]);
    }
    AvatarCirculationSettings settings_;
    std::vector<double> capacity_;
    std::map<std::uint64_t,Actor> actors_;
    std::vector<Transfer> transfers_;
    std::optional<std::uint64_t> active_;
    std::uint64_t last_{};std::uint32_t core_{};
    double radius_scale_{},length_scale_{},step_{};
    std::size_t cursor_{},count_{};bool status_{};
};
}
ITool* make_avatar_circulation(){return new Circulation;}
}
HOUSE_ROW_PLUGIN(studio::machines::make_avatar_circulation())
