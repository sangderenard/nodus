#include "avatar_policy.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <optional>

namespace studio::machines {
namespace {
struct ActorEntry {std::int64_t flags{},room{};Vec feet{};};
struct MapView {
    const std::vector<double>& values;
    std::size_t count{},stride{};
    explicit MapView(const std::vector<double>& state):values(state) {
        namespace s=map_state;
        if(state.size()<s::header)return;
        const auto capacity=state[s::capacity],n=state[s::count],bytes=state[s::identity_bytes];
        if(!(capacity>0.&&capacity<=4096.&&n>=0.&&n<=capacity&&bytes>=2.&&bytes<=4096.)||
            capacity!=std::floor(capacity)||n!=std::floor(n)||bytes!=std::floor(bytes))return;
        const auto width=s::slot_values+std::size_t(bytes);
        if(state.size()!=s::header+std::size_t(capacity)*width)return;
        count=std::size_t(n);stride=width;
    }
    std::size_t actor(std::string_view identity) const {
        for(std::size_t i=0;i<count;++i) {
            const auto at=map_state::header+i*stride+map_state::slot_values;
            if(identity.size()>=stride-map_state::slot_values)continue;
            if(values[at+identity.size()]!=0.)continue;
            if(std::equal(identity.begin(),identity.end(),values.begin()+at,[](char ch,double code){return double(static_cast<unsigned char>(ch))==code;}))return i;
        }
        return count;
    }
    std::optional<ActorEntry> entry(std::size_t i) const {
        if(i>=count)return {};
        const auto* at=values.data()+map_state::header+i*stride;
        if(!(at[0]>=0.&&at[0]<=7.&&at[1]>=0.&&at[1]<=double(INT32_MAX))||at[0]!=std::floor(at[0])||at[1]!=std::floor(at[1])||
            !std::all_of(at+2,at+5,[](double v){return std::isfinite(v);}))return {};
        return ActorEntry{std::int64_t(at[0]),std::int64_t(at[1]),{at[2],at[3],at[4]}};
    }
};
bool active(const ActorEntry& entry) {return !(entry.flags&(map_console::banned|map_console::frozen));}
bool valid_pose(const ActorWalkObservation& p) {
    return p.room>=0&&std::ranges::all_of(p.eye,[](double x){return std::isfinite(x);})&&std::isfinite(p.yaw)&&std::isfinite(p.pitch)&&
        std::isfinite(p.eye_level)&&p.eye_level>0.&&std::isfinite(p.sensitivity)&&p.sensitivity>0.&&std::isfinite(p.move_speed)&&p.move_speed>0.;
}
}

std::array<AvatarCandidate,avatar_candidates> avatar_actions(const AvatarPolicySettings& settings,const ActorWalkObservation& pose,
    const std::vector<double>& state,double seconds_alive,double received_hits) {
    std::array<AvatarCandidate,avatar_candidates> result{};
    const MapView map(state);
    const auto self=map.actor(settings.identity);
    const auto own=map.entry(self);
    if(!own||!active(*own)||!valid_pose(pose))return result;
    std::optional<ActorEntry> threat;
    double distance=std::numeric_limits<double>::infinity();
    for(std::size_t i=0;i<map.count;++i) {
        if(i==self)continue;
        const auto entry=map.entry(i);
        if(!entry||!active(*entry)||entry->room!=pose.room)continue;
        const double d=std::hypot(entry->feet[0]-pose.eye[0],entry->feet[2]-pose.eye[2]);
        if(d<distance){distance=d;threat=entry;}
    }
    const auto yaw=pose.yaw;
    const auto desired=threat&&distance>0.?std::atan2(threat->feet[2]-pose.eye[2],threat->feet[0]-pose.eye[0]):yaw;
    const auto bearing=std::remainder(desired-yaw,2.*std::numbers::pi);
    const auto pitch=threat?std::atan2(threat->feet[1]+WalkActor::eye_height-pose.eye[1],distance):pose.pitch;
    const auto move=[&](double angle,bool run){return WalkCommand{WalkOperation::walk,{settings.decision_seconds,std::cos(angle),std::sin(angle),double(run)}};};
    // The NN, not these candidate constructors, chooses among legal physical actions.
    result[0].command={WalkOperation::stop};result[0].eligible=true;
    result[1].command=move(bearing+std::numbers::pi,true);result[1].eligible=bool(threat);
    result[2].command=move(bearing,false);result[2].eligible=true;
    result[3].command=move(bearing-std::numbers::pi/2,true);result[3].eligible=true;
    result[4].command=move(bearing+std::numbers::pi/2,true);result[4].eligible=true;
    result[5].command={WalkOperation::look,{bearing/pose.sensitivity,(pose.pitch-pitch)/pose.sensitivity}};result[5].eligible=bool(threat);
    result[6].command={WalkOperation::fire};result[6].eligible=threat&&distance>=settings.minimum_fire_distance&&distance<=settings.maximum_fire_distance&&
        std::abs(bearing)<.03&&std::abs(pose.pitch-pitch)<.03;
    result[7].command={WalkOperation::use};result[7].eligible=true;
    for(std::size_t i=0;i<result.size();++i) {
        auto& f=result[i].observation;
        // Ordered exactly as avatar_learning.OBSERVATION. Unobserved health/energy, cover, portal state and light are neutral.
        f[1]=1.;f[3]=seconds_alive;
        f[4]=result[i].command.operation==WalkOperation::walk?pose.move_speed*settings.decision_seconds:0.;
        f[5]=threat?threat->feet[1]-own->feet[1]:0.;
        f[8]=threat?std::min(distance/settings.maximum_fire_distance,1.):1.;
        f[9]=threat?std::sin(bearing):0.;f[10]=threat?std::cos(bearing):0.;
        f[12]=received_hits;f[15]=2.*double(i)/double(result.size()-1)-1.;
    }
    return result;
}

namespace {
class AvatarPolicy final : public ITool {
public:
    const char* id_cstr() const noexcept override{return "avatar_policy";}
    const char* name_cstr() const noexcept override{return "Avatar NN controls";}
    bool serialize(OutputArchive& out) const override{return settings_.serialize(out);}
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};AvatarPolicySettings next;
        if(!house::open_settings(r,house::magic("HAVL"),1)||!r(next.identity)(next.decision_seconds)(next.minimum_fire_distance)(next.maximum_fire_distance).ok||
            next.identity.empty()||!(next.decision_seconds>0.&&next.decision_seconds<=.1)||!(next.minimum_fire_distance>0.&&
            next.maximum_fire_distance>=next.minimum_fire_distance&&std::isfinite(next.maximum_fire_distance)))return false;
        settings_=std::move(next);map_.clear();pose_.reset();awaiting_=0;inference_pending_=received_reply_=false;next_ticket_=1;elapsed_=alive_=received_=credited_=0.;return true;
    }
    void initialize(const ToolInitContext&) override{}
    void shutdown() override{}
    void tick(double,HostAPI&) override{}
    void render(RenderContext&) override{}
    int32_t row_port_count() const override{return 7;}
    ToolRowPort row_port(int pin) const override {
        switch(pin) {
        case 0:return {ToolPortKind::Argument,0.f,.1f,"map observation",8};
        case 1:return {ToolPortKind::Argument,0.f,.2f,"walker observation",sizeof(ActorWalkObservation)};
        case 2:return {ToolPortKind::Argument,0.f,.3f,"prediction",8};
        case 3:return {ToolPortKind::Return,1.f,.3f,"inference observation",8};
        case 4:return {ToolPortKind::Return,1.f,.5f,"actor order",sizeof(WalkOrder)};
        case 5:return {ToolPortKind::Argument,0.f,.5f,"actor receipt",sizeof(WalkReceipt)};
        default:return {ToolPortKind::Argument,0.f,.8f,"avatar hit feedback",sizeof(AvatarHitFeedback)};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;if(!context.row_ports)return;
        const auto& ports=*context.row_ports;std::size_t used{};
        for(std::uint64_t handle{};ports.consume(ports.host,0,&handle,sizeof(handle),&used);) {
            NodusTensorDesc desc{};
            if(used==sizeof(handle)&&handle&&nodus_tensor_describe(handle,&desc)==NODUS_OK&&desc.dtype==NODUS_DTYPE_F64&&desc.rank==1&&desc.total_bytes>=0&&
                desc.total_bytes%sizeof(double)==0&&
                desc.total_bytes<=std::int64_t((map_state::header+4096*4101)*sizeof(double))) {
                std::vector<double> next(std::size_t(desc.total_bytes/sizeof(double)));
                if(nodus_tensor_read(handle,0,next.data(),desc.total_bytes)==desc.total_bytes)map_=std::move(next);
            }
            if(handle)nodus_tensor_destroy(handle);
        }
        for(ActorWalkObservation p{};ports.consume(ports.host,1,&p,sizeof(p),&used);)
            if(used==sizeof(p)&&valid_pose(p))pose_=p;
        for(WalkReceipt receipt{};ports.consume(ports.host,5,&receipt,sizeof(receipt),&used);)
            if(used==sizeof(receipt)&&receipt.ticket==awaiting_)received_reply_=true;
        if(awaiting_&&received_reply_&&pose_&&pose_->receipt.ticket==awaiting_) {awaiting_=0;received_reply_=false;}
        const MapView map(map_);const auto actor=map.actor(settings_.identity);const auto own=map.entry(actor);
        for(AvatarHitFeedback hit{};ports.consume(ports.host,6,&hit,sizeof(hit),&used);)
            if(used==sizeof(hit)&&own) {
                if(hit.victim==actor)received_+=hit.received_hits;
                if(hit.shooter==actor)credited_+=hit.credited_hits;
            }
        if(own&&active(*own)&&std::isfinite(context.dt)&&context.dt>0.) {alive_+=context.dt;elapsed_+=context.dt;}
        if(inference_pending_&&ports.can_publish(ports.host,4,1)) {
            std::uint64_t handle{};
            if(ports.consume(ports.host,2,&handle,sizeof(handle),&used)) {
                std::array<double,avatar_candidates> values{};
                NodusTensorDesc desc{};
                const bool valid=used==sizeof(handle)&&handle&&nodus_tensor_describe(handle,&desc)==NODUS_OK&&desc.dtype==NODUS_DTYPE_F64&&
                    desc.total_bytes==sizeof(values)&&nodus_tensor_read(handle,0,values.data(),sizeof(values))==sizeof(values);
                if(handle)nodus_tensor_destroy(handle);
                inference_pending_=false;
                std::optional<std::size_t> best;
                if(valid&&own&&active(*own))for(std::size_t i=0;i<values.size();++i)
                    if(candidates_[i].eligible&&std::isfinite(values[i])&&(!best||values[i]>values[*best]))best=i;
                if(best) {
                    const WalkOrder order{next_ticket_,candidates_[*best].command};
                    if(!ports.publish(ports.host,4,&order,sizeof(order))) {context.succeeded=false;return;}
                    awaiting_=next_ticket_++;elapsed_=0.;
                }
            }
        }
        if(awaiting_||inference_pending_||!pose_||elapsed_<settings_.decision_seconds||!own||!active(*own)||!ports.can_publish(ports.host,3,1))return;
        candidates_=avatar_actions(settings_,*pose_,map_,alive_,received_);
        std::array<double,avatar_candidates*avatar_features> input{};
        for(std::size_t i=0;i<candidates_.size();++i)std::ranges::copy(candidates_[i].observation,input.begin()+i*avatar_features);
        const std::uint64_t shape[]{avatar_candidates,avatar_features};
        const auto tensor=nodus_tensor_create(NODUS_DTYPE_F64,2,shape);
        if(!tensor)return;
        if(nodus_tensor_write(tensor,0,input.data(),sizeof(input))!=sizeof(input)||!ports.publish(ports.host,3,&tensor,sizeof(tensor)))nodus_tensor_destroy(tensor);
        else inference_pending_=true;
    }
private:
    AvatarPolicySettings settings_;
    std::vector<double> map_;
    std::optional<ActorWalkObservation> pose_;
    std::array<AvatarCandidate,avatar_candidates> candidates_{};
    std::int64_t awaiting_{},next_ticket_{1};
    bool inference_pending_{},received_reply_{};
    double elapsed_{},alive_{},received_{},credited_{};
};
}
ITool* make_avatar_policy(){return new AvatarPolicy();}
}
