#include "house/playback_presented.h"
#include "house/projectile_signals.h"
#include "house/walk_world.cpp"
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>

namespace studio::machines {
namespace {
struct Pose { Vec eye{}, direction{}; int room{-1}; bool panoramic{}; };
struct PresentedFrame { std::uint64_t ticket{}, ordinal{}; Pose pose; };
constexpr std::size_t presentation_history=256;

bool finite(const Vec& v) {
    return std::ranges::all_of(v,[](double x){return std::isfinite(x);});
}
bool unit_vector(const Vec& v) {
    return finite(v) && std::abs(dot(v,v)-1.)<=1e-6;
}
template<std::size_t N> std::string packet_text(const std::array<char,N>& text) {
    const auto end=std::ranges::find(text,'\0');
    if (end==text.end() || !std::all_of(end,text.end(),[](char c){return c==0;})) return {};
    return {text.begin(),end};
}

std::optional<Pose> recorded_pose(const PlaybackPresented& presented,const std::filesystem::path& take) {
    if (presented.frame_ordinal==playback_panorama_frame) {
        std::ifstream file(take/"panorama.pose",std::ios::binary);
        RecordedPanoramaPose pose{};
        if (!file.read(reinterpret_cast<char*>(&pose),sizeof(pose)) || file.peek()!=std::char_traits<char>::eof() ||
            pose.magic!=house::magic("VCPP") || pose.version!=1 || pose.request.ticket!=presented.take_ticket ||
            pose.request.room<0 || !pose.request.height || pose.request.width!=2*pose.request.height ||
            !finite(pose.request.eye)) return {};
        return Pose{pose.request.eye,presented.direction,pose.request.room,true};
    }
    std::ifstream file(take/"camera.frames",std::ios::binary | std::ios::ate);
    const auto bytes=file.tellg();
    if (bytes<std::streamoff(sizeof(RecordedCameraHeader))) return {};
    const auto records=std::uint64_t(bytes-std::streamoff(sizeof(RecordedCameraHeader)));
    if (records%sizeof(RecordedCameraFrame) || presented.frame_ordinal>=records/sizeof(RecordedCameraFrame)) return {};
    file.seekg(0);
    RecordedCameraHeader header{};
    if (!file.read(reinterpret_cast<char*>(&header),sizeof(header)) || header.magic!=house::magic("VCPF") ||
        header.version!=1 || header.ticket!=presented.take_ticket) return {};
    file.seekg(std::streamoff(sizeof(header)+presented.frame_ordinal*sizeof(RecordedCameraFrame)));
    RecordedCameraFrame record{};
    if (!file.read(reinterpret_cast<char*>(&record),sizeof(record)) || record.ordinal!=presented.frame_ordinal ||
        !record.camera.frame_order || record.camera.reserved || record.camera.panoramic>1 ||
        !finite(record.camera.eye) || !unit_vector(record.camera.direction)) return {};
    // A perspective frame has a fixed rendered direction. A spherical frame may be looked around.
    if (!record.camera.panoramic && dot(record.camera.direction,presented.direction)<1.-1e-6) return {};
    return Pose{record.camera.eye,presented.direction,-1,record.camera.panoramic!=0};
}

// Recording journeys use the existing standing walk control. Apply the same authored room
// resolution used by the live PATHER, with its stair-tread and freight-deck geometry for
// frames between named landing floors.
int recorded_room(const navigation::Routes& routes,const Pose& pose,int prior_room) {
    navigation::Position position{pose.eye[0],pose.eye[1],pose.eye[2],WalkActor::eye_height};
    const double foot=position.y-position.height;
    const auto& card=routes.card;
    if (card.lift.enabled() && card.lift.deck(position.x,position.z) &&
        foot>=card.lift.base[1]-WalkState::step_height && foot<=card.lift.base[1]+card.lift.travel+WalkState::step_height) {
        position.aboard=true;
        position.lift_height=foot-card.lift.base[1];
    }
    const int hint=pose.room>=0?pose.room:prior_room;
    const int direct=routes.room_at(position,hint);
    if (direct>=0) return direct;
    for (const auto& tread:card.stair_treads) {
        if (std::abs(foot-tread.surface.origin[1])>WalkState::step_height || !tread.surface.contains(position.x,position.z)) continue;
        const auto& portal=card.doors[tread.portal];
        if (hint==portal.a || hint==portal.b) return hint;
        return std::abs(foot-portal.start[1])<=std::abs(foot-portal.end[1])?portal.a:portal.b;
    }
    return -1;
}

class PlaybackPresentedRow final : public ITool {
    PlaybackSettings settings_;
    navigation::Routes routes_;
    std::map<std::string,std::deque<PresentedFrame>> presented_;
    struct Pending { MapOrder order; std::string identity; PresentedFrame frame; };
    std::optional<Pending> pending_;
    std::optional<ShotRequest> pending_shot_;
    std::optional<PlaybackEvent> ordered_pending_;
public:
    const char* id_cstr() const noexcept override { return "playback_presented"; }
    const char* name_cstr() const noexcept override { return "Presented playback avatar"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override { pending_.reset(); pending_shot_.reset(); ordered_pending_.reset(); presented_.clear(); }
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        PlaybackSettings s;
        if (!s.deserialize(in)) return false;
        settings_=std::move(s);
        routes_.install(settings_.navigation);
        pending_.reset(); pending_shot_.reset(); ordered_pending_.reset(); presented_.clear();
        return true;
    }
    int32_t row_port_count() const override { return 6; }
    ToolRowPort row_port(int32_t pin) const override {
        if (!pin) return {ToolPortKind::Argument,0.f,.5f,"presented",sizeof(PlaybackPresented)};
        if (pin==1) return {ToolPortKind::Return,1.f,.5f,"occupant",sizeof(MapOrder)};
        if (pin==2) return {ToolPortKind::Argument,0.f,.8f,"trigger",sizeof(PlaybackTrigger)};
        if(pin==3)return {ToolPortKind::Return,1.f,.8f,"shot_request",sizeof(ShotRequest)};
        if(pin==4)return {ToolPortKind::Argument,0.f,.9f,"events",sizeof(PlaybackEvent)};
        return {ToolPortKind::Return,1.f,.9f,"ordered map",sizeof(MapPlaybackEvent)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if (!context.row_ports) return;
        const auto& p=*context.row_ports;
        if (pending_shot_) send_shot(p);
        // Retain FIFO order, with one bounded turn's worth of admitted presentation events.
        // A click can arrive after later transient presentations, but only accepted frames
        // enter the history; never bypass a queued map update when consuming the trigger.
        for (std::size_t i=0;i<64 && p.can_publish(p.host,1,1);++i)
            if (!present(p)) break;
        if (!pending_ && !pending_shot_ && p.can_publish(p.host,1,1) &&
            p.can_publish(p.host,3,1)) trigger(p);
        // The new device lane carries presentations and clicks in one FIFO. Its map output
        // keeps the same ordering so a later pose cannot overtake use admission.
        if(!pending_&&!pending_shot_)
            for(std::size_t i=0;i<64;++i)if(!ordered(p))break;
    }
private:
    std::optional<MapUseCandidate> use_candidate(const PlaybackPresented& event) const {
        if(!unit_vector(event.direction))return {};
        const auto identity=packet_text(event.identity);
        const auto actor=presented_.find(identity);
        if(actor==presented_.end()||actor->second.empty())return {};
        const auto& frame=actor->second.back();
        if(frame.ticket!=event.take_ticket||frame.ordinal!=event.frame_ordinal)return {};
        // Perspective recordings have no saved pixel lens map yet. Their central ray remains valid.
        if(!frame.pose.panoramic&&dot(frame.pose.direction,event.direction)<1.-1e-6)return {};
        return MapUseCandidate{event.identity,frame.pose.room,
            {frame.pose.eye[0],frame.pose.eye[1]-WalkActor::eye_height,frame.pose.eye[2]},frame.pose.eye,event.direction};
    }
    std::optional<Pending> prepare_present(const PlaybackPresented& event) const {
        const auto identity=packet_text(event.identity);
        if (identity.empty() || !event.take_ticket || !unit_vector(event.direction) ||
            identity.size()>=settings_.identity_bytes ||
            std::ranges::find(settings_.reserved,identity)!=settings_.reserved.end()) return {};
        const auto prior=presented_.find(identity);
        if (prior==presented_.end() && presented_.size()+settings_.reserved.size()>=settings_.capacity) return {};
        auto pose=recorded_pose(event,std::filesystem::u8path(settings_.directory)/("take-"+std::to_string(event.take_ticket)));
        if (!pose) return {};
        const int room=recorded_room(routes_,*pose,prior==presented_.end()?-1:prior->second.back().pose.room);
        if (room<0 || (pose->room>=0 && pose->room!=room)) return {};
        pose->room=room;
        MapOrder order{MapOrder::occupant};
        order.a=room;
        order.feet={pose->eye[0],pose->eye[1]-WalkActor::eye_height,pose->eye[2]};
        order.identity=event.identity;
        return Pending{order,identity,{event.take_ticket,event.frame_ordinal,*pose}};
    }
    void remember(const Pending& pending) {
        auto& history=presented_[pending.identity];
        const auto& frame=pending.frame;
        std::erase_if(history,[&](const PresentedFrame& previous){return previous.ticket==frame.ticket&&previous.ordinal==frame.ordinal;});
        history.push_back(frame);
        if(history.size()>presentation_history)history.pop_front();
    }
    bool ordered(const ToolRowPortAccess& p) {
        if(!ordered_pending_) {
            PlaybackEvent event{};
            std::size_t used{};
            if(!p.consume(p.host,4,&event,sizeof(event),&used))return false;
            if(used!=sizeof(event)||event.reserved||event.kind>PlaybackEvent::trigger)return true;
            ordered_pending_=event;
        }
        const auto& event=*ordered_pending_;
        if(event.kind==PlaybackEvent::trigger) {
            if(p.connected&&!p.connected(p.host,3)){ordered_pending_.reset();return true;}
            if(!p.can_publish(p.host,3,1))return false;
            pending_shot_=prepare_shot({event.frame,event.calibre});
            ordered_pending_.reset();
            if(pending_shot_)send_shot(p);
            return !pending_shot_;
        }
        if(!p.can_publish(p.host,5,1))return false;
        MapPlaybackEvent map{};
        if(event.kind==PlaybackEvent::present) {
            const auto pending=prepare_present(event.frame);
            if(pending) {
                map.frame={pending->order.identity,pending->order.a,pending->order.feet,pending->frame.pose.eye,pending->frame.pose.direction};
                if(!p.publish(p.host,5,&map,sizeof(map)))return false;
                remember(*pending);
            }
        } else {
            const auto candidate=use_candidate(event.frame);
            if(candidate) {
                map.kind=MapPlaybackEvent::use;map.frame=*candidate;
                if(!p.publish(p.host,5,&map,sizeof(map)))return false;
            }
        }
        ordered_pending_.reset();
        return true;
    }
    bool present(const ToolRowPortAccess& p) {
        if (!pending_) {
            PlaybackPresented event{};
            std::size_t size{};
            if (!p.consume(p.host,0,&event,sizeof(event),&size)) return false;
            if (size!=sizeof(event)) return true;
            pending_=prepare_present(event);
            if(!pending_)return true;
        }
        if (p.publish(p.host,1,&pending_->order,sizeof(MapOrder))) {
            remember(*pending_);
            pending_.reset();
            return true;
        }
        return false;
    }
    void send_shot(const ToolRowPortAccess& p) {
        if (p.can_publish(p.host,3,1) && p.publish(p.host,3,&*pending_shot_,sizeof(ShotRequest))) {
            ++settings_.next_shot_ticket;
            pending_shot_.reset();
        }
    }
    void trigger(const ToolRowPortAccess& p) {
        PlaybackTrigger event{};
        std::size_t size{};
        if (!p.consume(p.host,2,&event,sizeof(event),&size) || size!=sizeof(event)) return;
        pending_shot_=prepare_shot(event);
        if(pending_shot_)send_shot(p);
    }
    std::optional<ShotRequest> prepare_shot(const PlaybackTrigger& event) const {
        const auto identity=packet_text(event.frame.identity);
        if (packet_text(event.calibre).empty() || !unit_vector(event.frame.direction) ||
            settings_.next_shot_ticket==std::numeric_limits<std::uint64_t>::max()) return {};
        const auto avatar=presented_.find(identity);
        if (avatar==presented_.end()) return {};
        const auto& history=avatar->second;
        const auto frame=std::ranges::find_if(history,[&](const PresentedFrame& accepted){
            return accepted.ticket==event.frame.take_ticket && accepted.ordinal==event.frame.frame_ordinal;
        });
        if (frame==history.end()) return {};
        return ShotRequest{settings_.next_shot_ticket,frame->pose.eye,event.frame.direction,event.calibre};
    }
};
}
ITool* make_playback_presented() { return new PlaybackPresentedRow; }
}
#ifndef STUDIO_MACHINE_ROW
HOUSE_ROW_PLUGIN(studio::machines::make_playback_presented())
#endif
