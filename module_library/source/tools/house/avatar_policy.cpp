#include "avatar_policy.h"
#include "avatar_io_trace.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <limits>
#include <numbers>
#include <optional>
#include <random>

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
        if(!(at[0]>=0.&&at[0]<=15.&&at[1]>=0.&&at[1]<=double(INT32_MAX))||at[0]!=std::floor(at[0])||at[1]!=std::floor(at[1])||
            !std::all_of(at+2,at+5,[](double v){return std::isfinite(v);}))return {};
        return ActorEntry{std::int64_t(at[0]),std::int64_t(at[1]),{at[2],at[3],at[4]}};
    }
};
bool active(const ActorEntry& entry) {return !(entry.flags&(map_console::banned|map_console::frozen|map_console::unconscious));}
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
        house::Reader r{in};AvatarPolicySettings next;std::uint32_t magic{},version{};
        if(!r(magic)(version).ok||magic!=house::magic("HAVL")||version<1||version>3||
            !r(next.identity)(next.decision_seconds)(next.minimum_fire_distance)(next.maximum_fire_distance).ok||
            next.identity.empty()||!(next.decision_seconds>0.&&next.decision_seconds<=.1)||!(next.minimum_fire_distance>0.&&
            next.maximum_fire_distance>=next.minimum_fire_distance&&std::isfinite(next.maximum_fire_distance)))return false;
        next.training=version>=2;
        if(next.training&&(!r(next.survival_rate)(next.hit_reward)(next.hit_penalty)(next.discount).ok||
            !std::isfinite(next.survival_rate)||next.survival_rate<0.||!std::isfinite(next.hit_reward)||next.hit_reward<0.||
            !std::isfinite(next.hit_penalty)||next.hit_penalty<0.||!(next.discount>=0.&&next.discount<=1.)))return false;
        if(version==3&&(!r(next.exploration_rate).ok||!std::isfinite(next.exploration_rate)||
            next.exploration_rate<0.||next.exploration_rate>1.))return false;
        settings_=std::move(next);map_.clear();pose_.reset();awaiting_=0;inference_pending_=received_reply_=false;next_ticket_=1;
        elapsed_=alive_=received_=credited_=rewarded_alive_=rewarded_received_=rewarded_credited_=0.;
        prediction_.reset();selection_.reset();previous_.reset();reward_.reset();samples_.clear();
        std::seed_seq seed(settings_.identity.begin(),settings_.identity.end());random_.seed(seed);
        const char* trace=std::getenv("NODUS_AVATAR_TRACE");trace_=trace&&*trace=='1';
        traced_orders_=traced_training_=0;last_weights_.clear();
        pending_updates_=0;training_inflight_=false;return true;
    }
    void initialize(const ToolInitContext&) override{}
    void shutdown() override{}
    void tick(double,HostAPI&) override{}
    void render(RenderContext&) override{}
    int32_t row_port_count() const override{return settings_.training?16:7;}
    ToolRowPort row_port(int pin) const override {
        switch(pin) {
        case 0:return {ToolPortKind::Argument,0.f,.1f,"map observation",8};
        case 1:return {ToolPortKind::Argument,0.f,.2f,"walker observation",sizeof(ActorWalkObservation)};
        case 2:return {ToolPortKind::Argument,0.f,.3f,"prediction",8};
        case 3:return {ToolPortKind::Return,1.f,.3f,"inference observation",8};
        case 4:return {ToolPortKind::Return,1.f,.5f,"actor order",sizeof(WalkOrder)};
        case 5:return {ToolPortKind::Argument,0.f,.5f,"actor receipt",sizeof(WalkReceipt)};
        case 6:return {ToolPortKind::Argument,0.f,.8f,"avatar hit feedback",sizeof(AvatarHitFeedback)};
        case 7:return {ToolPortKind::Return,1.f,.65f,"reward transition",sizeof(AvatarRewardRequest)};
        case 8:return {ToolPortKind::Argument,0.f,.65f,"reward result",sizeof(AvatarRewardResponse)};
        case 9:return {ToolPortKind::Return,1.f,.7f,"learning",8};
        case 10:return {ToolPortKind::Return,1.f,.75f,"training observation",8};
        case 11:return {ToolPortKind::Return,1.f,.8f,"training target",8};
        default:return {ToolPortKind::Argument,0.f,.95f,update_ports_[pin-12],8};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;if(!context.row_ports)return;
        const auto& ports=*context.row_ports;std::size_t used{};
        for(std::uint64_t handle{};ports.consume(ports.host,0,&handle,sizeof(handle),&used);) {
            bool accepted = false;
            NodusTensorDesc desc{};
            if(used==sizeof(handle)&&handle&&nodus_tensor_describe(handle,&desc)==NODUS_OK&&desc.dtype==NODUS_DTYPE_F64&&desc.rank==1&&desc.total_bytes>=0&&
                desc.total_bytes%sizeof(double)==0&&
                desc.total_bytes<=std::int64_t((map_state::header+4096*4101)*sizeof(double))) {
                std::vector<double> next(std::size_t(desc.total_bytes/sizeof(double)));
                if (nodus_tensor_read(handle,0,next.data(),desc.total_bytes)==desc.total_bytes) {
                    map_ = std::move(next);
                    accepted = true;
                }
            }
            if (map_trace_.first(settings_.identity, ports)) {
                const MapView map(map_);
                const auto entry = accepted ? map.entry(map.actor(settings_.identity)) : std::nullopt;
                AvatarIoTrace::map("receive", settings_.identity.c_str(), context.tick_id,
                    accepted && map_.size() >= map_state::header ? map_[map_state::revision] : -1.,
                    entry ? entry->flags : -1, entry ? entry->room : -1, accepted);
            }
            if(handle)nodus_tensor_destroy(handle);
        }
        for (ActorWalkObservation p{};ports.consume(ports.host,1,&p,sizeof(p),&used);) {
            const bool accepted = used==sizeof(p)&&valid_pose(p);
            if (accepted) pose_=p;
            if (pose_trace_.first(settings_.identity, ports))
                AvatarIoTrace::pose("receive", settings_.identity.c_str(), context.tick_id, p, accepted);
        }
        for(WalkReceipt receipt{};ports.consume(ports.host,5,&receipt,sizeof(receipt),&used);)
            if(used==sizeof(receipt)&&receipt.ticket==awaiting_)received_reply_=true;
        if(awaiting_&&received_reply_&&pose_&&pose_->receipt.ticket==awaiting_) {
            if(trace_&&(traced_orders_<=8||traced_orders_%100==0))
                std::fprintf(stderr,"[avatar %s] receipt %lld result %lld eye %.6f %.6f %.6f\n",settings_.identity.c_str(),
                    static_cast<long long>(awaiting_),static_cast<long long>(pose_->receipt.result),pose_->eye[0],pose_->eye[1],pose_->eye[2]);
            if(previous_&&previous_->ticket==std::uint64_t(awaiting_)) {
                if(pose_->receipt.result<0)previous_.reset();else previous_->accepted=true;
            }
            awaiting_=0;received_reply_=false;
        }
        const MapView map(map_);const auto actor=map.actor(settings_.identity);const auto own=map.entry(actor);
        for(AvatarHitFeedback hit{};ports.consume(ports.host,6,&hit,sizeof(hit),&used);)
            if(used==sizeof(hit)&&own) {
                if(hit.victim==actor)received_+=hit.received_hits;
                if(hit.shooter==actor)credited_+=hit.credited_hits;
            }
        const bool is_active=own&&active(*own);
        if(is_active&&std::isfinite(context.dt)&&context.dt>0.) {alive_+=context.dt;elapsed_+=context.dt;}
        if(settings_.training)take_reward(ports);
        if(inference_pending_) {
            if(settings_.training&&!take_updates(ports)) {context.succeeded=false;return;}
            std::uint64_t handle{};
            if(!prediction_&&ports.consume(ports.host,2,&handle,sizeof(handle),&used)) {
                std::array<double,avatar_candidates> values{};
                NodusTensorDesc desc{};
                const bool valid=used==sizeof(handle)&&handle&&nodus_tensor_describe(handle,&desc)==NODUS_OK&&desc.dtype==NODUS_DTYPE_F64&&
                    desc.total_bytes==sizeof(values)&&nodus_tensor_read(handle,0,values.data(),sizeof(values))==sizeof(values);
                if(handle)nodus_tensor_destroy(handle);
                if(!valid) {context.succeeded=false;return;}
                prediction_=values;
            }
            if(!prediction_||pending_updates_)return;
            const bool was_training=training_inflight_;
            if(was_training) {samples_.pop_front();samples_.pop_front();training_inflight_=false;}
            const auto& values=*prediction_;
            std::optional<std::size_t> best;
            if(is_active&&!was_training)for(std::size_t i=0;i<values.size();++i)
                if(candidates_[i].eligible&&std::isfinite(values[i])&&(!best||values[i]>values[*best]))best=i;
            // The greedy value still supplies the Q-learning bootstrap. A
            // training actor also explores eligible actions, choosing once
            // per prediction so FIFO backpressure cannot change its choice.
            if(best&&!selection_) {
                selection_=best;
                if(settings_.training&&std::bernoulli_distribution(settings_.exploration_rate)(random_)) {
                    std::array<std::size_t,avatar_candidates> eligible{};std::size_t count{};
                    for(std::size_t i=0;i<values.size();++i)
                        if(candidates_[i].eligible&&std::isfinite(values[i]))eligible[count++]=i;
                    selection_=eligible[std::uniform_int_distribution<std::size_t>(0,count-1)(random_)];
                }
            }
            // The prior action's target uses only its admitted observation and
            // the network's next eligible value, or zero for an actual stop.
            if(previous_&&previous_->accepted&&(!is_active||best)&&
                !request_reward(ports,is_active,best?values[*best]:0.))return;
            // Close exactly two real transitions at the same carrier weights.
            // The next action must be selected by a fresh inference *after*
            // the learning update, never by the update's concurrent prediction.
            const bool batch_due=settings_.training&&samples_.size()+std::size_t(bool(reward_))>=2;
            if(best&&selection_&&!batch_due) {
                if(!ports.can_publish(ports.host,4,1))return;
                const auto selected=*selection_;
                const WalkOrder order{next_ticket_,candidates_[selected].command};
                if(!ports.publish(ports.host,4,&order,sizeof(order))) {context.succeeded=false;return;}
                ++traced_orders_;
                if(trace_&&(traced_orders_<=8||traced_orders_%100==0))
                    std::fprintf(stderr,"[avatar %s] order %lld action %zu greedy %zu operation %lld\n",settings_.identity.c_str(),
                        static_cast<long long>(order.ticket),selected,*best,static_cast<long long>(order.command.operation));
                if(settings_.training&&std::ranges::all_of(values,[](double v){return std::isfinite(v);})) {
                    Previous action{};action.ticket=std::uint64_t(next_ticket_);action.sample.values=values;
                    action.sample.chosen=selected;action.sample.observations=flatten();
                    action.alive=rewarded_alive_;action.credited=rewarded_credited_;action.received=rewarded_received_;
                    previous_=std::move(action);
                }
                awaiting_=next_ticket_++;elapsed_=0.;
            }
            prediction_.reset();selection_.reset();inference_pending_=false;
        }
        if(awaiting_||inference_pending_)return;
        if(!is_active&&previous_&&previous_->accepted) {if(!request_reward(ports,false,0.))return;}
        if(settings_.training&&samples_.size()+std::size_t(bool(reward_))>=2) {
            if(!reward_&&samples_.size()>=2) {
                candidates_={};send_inference(context,ports,samples_.back().observations);
            }
        } else if(is_active&&pose_&&elapsed_>=settings_.decision_seconds) {
            candidates_=avatar_actions(settings_,*pose_,map_,alive_,received_);
            send_inference(context,ports,flatten());
        }
    }
private:
    using Observations=std::array<double,avatar_candidates*avatar_features>;
    struct Sample {Observations observations{};std::array<double,avatar_candidates> values{};std::size_t chosen{};};
    struct Previous {std::uint64_t ticket{};Sample sample;double alive{},credited{},received{};bool accepted{};};
    struct Reward {AvatarRewardRequest request;Sample sample;};
    static constexpr const char* update_ports_[4]{"weight update input_weight","weight update hidden_bias",
        "weight update output_weight","weight update output_bias"};
    Observations flatten() const {
        Observations output{};
        for(std::size_t i=0;i<candidates_.size();++i)std::ranges::copy(candidates_[i].observation,output.begin()+i*avatar_features);
        return output;
    }
    bool request_reward(const ToolRowPortAccess& ports,bool alive,double future_value) {
        if(!previous_)return true;
        if(reward_||!ports.can_publish(ports.host,7,1))return false;
        const auto& action=*previous_;
        const AvatarRewardRequest request{action.ticket,double(alive),credited_-action.credited,settings_.discount,future_value,
            settings_.hit_penalty,settings_.hit_reward,received_-action.received,alive_-action.alive,settings_.survival_rate};
        if(!ports.publish(ports.host,7,&request,sizeof(request)))return false;
        rewarded_alive_=alive_;rewarded_credited_=credited_;rewarded_received_=received_;
        reward_=Reward{request,action.sample};previous_.reset();return true;
    }
    void take_reward(const ToolRowPortAccess& ports) {
        std::size_t used{};
        for(AvatarRewardResponse response{};ports.consume(ports.host,8,&response,sizeof(response),&used);) {
            if(used!=sizeof(response)||!reward_||response.request!=reward_->request||
                !std::isfinite(response.step_reward)||!std::isfinite(response.training_target))continue;
            auto sample=reward_->sample;
            // Unchosen candidate targets remain the carrier's actual prior
            // predictions. Only the committed action receives a new target.
            sample.values[sample.chosen]=response.training_target;
            samples_.push_back(std::move(sample));reward_.reset();
        }
    }
    bool take_updates(const ToolRowPortAccess& ports) {
        constexpr std::array<std::size_t,4> counts{384,24,24,1};
        for(std::size_t i=0;i<counts.size();++i) {
            if(!(pending_updates_&(1u<<i)))continue;
            std::uint64_t handle{};std::size_t used{};
            if(!ports.consume(ports.host,12+int(i),&handle,sizeof(handle),&used))continue;
            NodusTensorDesc desc{};
            const bool valid=used==sizeof(handle)&&handle&&nodus_tensor_describe(handle,&desc)==NODUS_OK&&
                desc.dtype==NODUS_DTYPE_F64&&desc.total_bytes==counts[i]*sizeof(double);
            if(valid&&trace_&&i==0) {
                std::vector<double> weights(counts[i]);
                if(nodus_tensor_read(handle,0,weights.data(),desc.total_bytes)==desc.total_bytes) {
                    if(training_inflight_&&!last_weights_.empty()) {
                        double delta{};for(std::size_t j=0;j<weights.size();++j)delta+=std::abs(weights[j]-last_weights_[j]);
                        ++traced_training_;
                        if(traced_training_<=8||traced_training_%100==0)
                            std::fprintf(stderr,"[avatar %s] training %llu weight delta %.12g\n",settings_.identity.c_str(),
                                static_cast<unsigned long long>(traced_training_),delta);
                    }
                    last_weights_=std::move(weights);
                }
            }
            if(handle)nodus_tensor_destroy(handle);
            if(!valid)return false;
            pending_updates_&=~(1u<<i);
        }
        return true;
    }
    static std::uint64_t make_tensor(const double* values,std::size_t count,const std::uint64_t* shape,int rank) {
        const auto tensor=nodus_tensor_create(NODUS_DTYPE_F64,rank,shape);
        if(!tensor)return 0;
        if(nodus_tensor_write(tensor,0,values,count*sizeof(double))==count*sizeof(double))return tensor;
        nodus_tensor_destroy(tensor);return 0;
    }
    void send_inference(ToolStackContext& context,const ToolRowPortAccess& ports,const Observations& input) {
        if(!ports.can_publish(ports.host,3,1))return;
        const bool training=settings_.training&&samples_.size()>=2;
        const std::array<int,4> pins{3,9,10,11};
        const std::size_t count=settings_.training?pins.size():1;
        for(std::size_t i=1;i<count;++i)if(!ports.can_publish(ports.host,pins[i],1))return;
        const std::uint64_t shape[]{avatar_candidates,avatar_features};
        std::array<std::uint64_t,4> handles{make_tensor(input.data(),input.size(),shape,2)};
        if(settings_.training) {
            const double flag=double(training);const std::uint64_t scalar_shape=1;
            std::array<double,2*avatar_candidates*avatar_features> observations{};
            std::array<double,2*avatar_candidates> targets{};
            if(training)for(std::size_t i=0;i<2;++i) {
                std::ranges::copy(samples_[i].observations,observations.begin()+i*input.size());
                std::ranges::copy(samples_[i].values,targets.begin()+i*avatar_candidates);
            }
            // The carrier's learning flag is zero when these compulsory
            // input buffers are unused. No artificial sample is learned.
            const std::uint64_t observation_shape[]{2,avatar_candidates,avatar_features},target_shape[]{2,avatar_candidates,1};
            handles[1]=make_tensor(&flag,1,&scalar_shape,1);
            handles[2]=make_tensor(observations.data(),observations.size(),observation_shape,3);
            handles[3]=make_tensor(targets.data(),targets.size(),target_shape,3);
        }
        if(std::ranges::any_of(handles.begin(),handles.begin()+count,[](auto handle){return !handle;})) {
            for(auto handle:handles)if(handle)nodus_tensor_destroy(handle);return;
        }
        for(std::size_t i=0;i<count;++i)if(!ports.publish(ports.host,pins[i],&handles[i],sizeof(handles[i]))) {
            for(std::size_t j=i;j<count;++j)nodus_tensor_destroy(handles[j]);context.succeeded=false;return;
        }
        inference_pending_=true;training_inflight_=training;pending_updates_=settings_.training?15:0;
    }
    AvatarPolicySettings settings_;
    std::vector<double> map_;
    std::optional<ActorWalkObservation> pose_;
    AvatarIoTrace map_trace_, pose_trace_;
    std::array<AvatarCandidate,avatar_candidates> candidates_{};
    std::optional<std::array<double,avatar_candidates>> prediction_;
    std::optional<std::size_t> selection_;
    std::optional<Previous> previous_;
    std::optional<Reward> reward_;
    std::deque<Sample> samples_;
    unsigned pending_updates_{};
    std::int64_t awaiting_{},next_ticket_{1};
    bool inference_pending_{},received_reply_{},training_inflight_{};
    std::mt19937_64 random_;
    bool trace_{};
    std::uint64_t traced_orders_{},traced_training_{};
    std::vector<double> last_weights_;
    double elapsed_{},alive_{},received_{},credited_{},rewarded_alive_{},rewarded_received_{},rewarded_credited_{};
};
}
ITool* make_avatar_policy(){return new AvatarPolicy();}
}
