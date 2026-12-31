// The House Map's register. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "house_map.h"
#include "avatar_circulation.h"
#include "avatar_io_trace.h"

#include "row_settings.h"
#include "walk_world.h"
#include "walk_signals.h"
#include "vcr_capture.h"
#include "inventory.h"
#include "machine_signals.h"
#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cmath>
#include <string_view>
#include <stdexcept>
#include <optional>
#include <set>
#include <vector>

namespace studio::machines {
namespace {
using namespace map_console;
constexpr const char* console_pins[]{"seek","freeze","mute","ban","teleport","floor","follow","zoom",
                                     "pan_left","pan_right","pan_up","pan_down"};

class HouseMap final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "house_map"; }
    bool serialize(OutputArchive& out) const override {
        return HouseMapSettings{local_, std::uint64_t(capacity_), std::uint64_t(identity_bytes_), hit_groups_,learning_actors_,circulation_enabled_,keyed_live_actors_,keyed_spawn_room_,keyed_spawn_eye_,keyed_spawn_direction_,retain_inventory_on_disconnect_,player_journeys_,seat_limits_}.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::int64_t local{};
        std::uint64_t capacity{}, bytes{};
        std::uint32_t magic{}, version{};
        std::vector<AvatarHitGroup> groups;
        std::vector<std::string> actors;bool circulation{},keyed{},retain_inventory{},player_journeys{};
        std::int64_t spawn_room{-1};std::array<double,3> spawn_eye{},spawn_direction{};
        if (!r(magic)(version).ok || magic != house::magic("HMAP") || version<1||version>8 ||
            !r(local)(capacity)(bytes).ok || (version>=2 && !r(groups).ok)||(version>=3&&!r(actors).ok)||(version>=4&&!r(circulation).ok)||(version>=5&&(!r(keyed)(spawn_room)(spawn_eye)(spawn_direction).ok||!keyed||spawn_room<0||!valid_direction(spawn_direction)||!finite(spawn_eye)))) return false;
        if (version >= 6 && !r(retain_inventory).ok) return false;
        if (version >= 7 && !r(player_journeys).ok) return false;
        std::optional<HouseMapSettings::SeatLimits> seat_limits;
        if (version >= 8) {
            auto& limits = seat_limits.emplace();
            if (!r(limits.reserved)(limits.public_seats).ok ||
                std::uint64_t(limits.reserved) + limits.public_seats >= capacity)
                return false;
        }
        if (capacity == 0 || capacity > 4096 || bytes < 2 || bytes > 4096 || local < 0 || std::uint64_t(local) >= capacity) return false;
        std::ranges::sort(groups, {}, &AvatarHitGroup::instance);
        for (std::size_t i=0;i<groups.size();++i) {
            const auto& group=groups[i];
            if (group.actor>=capacity || group.instance>UINT32_MAX || group.zone>AvatarHitGroup::limb || group.reserved ||
                !(group.weight>0. && group.weight<=1.) || (i && groups[i-1].instance==group.instance)) return false;
        }
        if(actors.size()>capacity)return false;
        for(std::size_t i=0;i<actors.size();++i)
            if(actors[i].empty()||actors[i].size()>=bytes||std::find(actors.begin(),actors.begin()+i,actors[i])!=actors.begin()+i)return false;
        hit_groups_=std::move(groups);
        learning_actors_=std::move(actors);learning_ports_.clear();learning_feedback_ports_.clear();learning_sent_.clear();
        for(const auto& actor:learning_actors_) {learning_ports_.push_back(actor+" map observation");learning_feedback_ports_.push_back(actor+" hit feedback");}
        learning_sent_.resize(learning_actors_.size());admission_sent_.clear();circulation_enabled_=circulation;keyed_live_actors_=keyed;keyed_spawn_room_=spawn_room;keyed_spawn_eye_=spawn_eye;keyed_spawn_direction_=spawn_direction;keyed_actors_.clear();departing_actors_.clear();network_cameras_.clear();movement_pending_.reset();
        local_ = local; capacity_ = std::size_t(capacity); identity_bytes_ = std::size_t(bytes);
        retain_inventory_on_disconnect_ = retain_inventory;
        player_journeys_ = player_journeys;
        seat_limits_ = seat_limits;
        state_.clear(); sent_.clear(); console_sent_.clear(); avatar_sent_.clear(); network_sent_.clear();
        playback_pending_.reset();
        return true;
    }
    const char* name_cstr() const noexcept override { return "Map console controls"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t live_use_pin() const {return pins+16+int32_t(learning_actors_.size());}
    int32_t learning_hit_pin() const {return live_use_pin()+1;}
    int32_t circulation_health_pin() const {return learning_hit_pin()+int32_t(learning_actors_.size());}
    int32_t keyed_pin() const {return circulation_health_pin()+((circulation_enabled_||keyed_live_actors_)?2:0);}
    int32_t row_port_count() const override { return keyed_pin()+(keyed_live_actors_?3:0)+(player_journeys_?2:0); }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin < pins) return {ToolPortKind::Argument,0.f,.5f,console_pins[pin],sizeof(std::int64_t)};
        if (pin == pins) return {ToolPortKind::Argument,0.f,.8f,"orders",sizeof(MapOrder)};
        if (pin == pins+1) return {ToolPortKind::Return,1.f,.8f,"state",sizeof(std::uint64_t)};
        if (pin == pins+2) return {ToolPortKind::Return,1.f,.9f,"resident place",sizeof(ResidentPlace)};
        if (pin == pins+3) return {ToolPortKind::Argument,0.f,.9f,"resident moves",sizeof(MapOrder)};
        if (pin == pins+4) return {ToolPortKind::Return,1.f,.7f,"console state",sizeof(std::uint64_t)};
        if(pin==pins+5)return {ToolPortKind::Argument,0.f,.7f,"playback moves",sizeof(MapOrder)};
        if(pin==pins+6)return {ToolPortKind::Argument,0.f,.7f,"actor moves",keyed_live_actors_?sizeof(MapActorMovement):sizeof(MapOrder)};
        if(pin==pins+7)return {ToolPortKind::Argument,0.f,.7f,"local moves",sizeof(MapOrder)};
        if(pin==pins+8)return {ToolPortKind::Return,1.f,.7f,"avatar state",sizeof(std::uint64_t)};
        if(pin==pins+9)return {ToolPortKind::Return,1.f,.7f,"network state",sizeof(std::uint64_t)};
        if(pin==pins+10)return {ToolPortKind::Argument,0.f,.85f,"ordered playback",sizeof(MapPlaybackEvent)};
        if(pin==pins+11)return {ToolPortKind::Return,1.f,.85f,"admitted use",sizeof(AdmittedUse)};
        if(pin==pins+12)return {ToolPortKind::Return,1.f,.85f,"admitted fire",sizeof(AdmittedFire)};
        if(pin==pins+13)return {ToolPortKind::Argument,0.f,.95f,"live fire",sizeof(LiveFireIntent)};
        if(pin==pins+14)return {ToolPortKind::Argument,0.f,.96f,"confirmed avatar impact",sizeof(ConfirmedAvatarImpact)};
        if(pin==pins+15)return {ToolPortKind::Return,1.f,.96f,"avatar hit feedback",sizeof(AvatarHitFeedback)};
        if(keyed_live_actors_&&pin==keyed_pin()+2)return {ToolPortKind::Return,1.f,.995f,"inventory order",sizeof(InventoryOrder)};
        if(keyed_live_actors_&&pin==keyed_pin()+1)return {ToolPortKind::Return,1.f,.99f,"recorded mode anchor",sizeof(RecordedModeAnchor)};
        if(keyed_live_actors_&&pin==keyed_pin())return {ToolPortKind::Return,1.f,.99f,"keyed actor camera",sizeof(MapActorMovement)};
        if(player_journeys_&&pin==keyed_pin()+3)return {ToolPortKind::Argument,0.f,.99f,"player destination",sizeof(MapPlayerJourney)};
        if(player_journeys_&&pin==keyed_pin()+4)return {ToolPortKind::Return,1.f,.99f,"player journey request",sizeof(navigation::PlayerJourneyRequest)};
        if(pin==live_use_pin())return {ToolPortKind::Argument,0.f,.97f,"live actor use",sizeof(LiveUseIntent)};
        if(pin==circulation_health_pin()+1)return {ToolPortKind::Return,1.f,.99f,"actor admission",sizeof(WalkEdit)};
        if(pin==circulation_health_pin())return {ToolPortKind::Argument,0.f,.98f,"circulation health",sizeof(AvatarCirculationHealth)};
        if(pin>=learning_hit_pin())return {ToolPortKind::Return,1.f,.98f,learning_feedback_ports_.at(pin-learning_hit_pin()).c_str(),sizeof(AvatarHitFeedback)};
        return {ToolPortKind::Return,1.f,.96f,learning_ports_.at(pin-pins-16).c_str(),sizeof(std::uint64_t)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.object || !context.row_ports) return;
        const auto& o = *context.object;
        const auto& ports = *context.row_ports;
        std::size_t size{};
        for(AvatarCirculationHealth health{};circulation_enabled_&&ports.consume(ports.host,circulation_health_pin(),&health,sizeof(health),&size);) {
            const auto count=*column<std::int64_t>(o,"occupant_count");
            if(size!=sizeof(health)||health.actor>=std::uint64_t(count)||health.reserved||health.unconscious>1||
                !std::isfinite(health.volume_fraction)||!std::isfinite(health.pressure)||health.volume_fraction<0.||health.pressure<0.)continue;
            auto& flags=column<std::int64_t>(o,"occupant_flags")[health.actor];
            if(health.unconscious)flags|=unconscious;else flags&=~unconscious;
        }
        for (MapOrder order; ports.consume(ports.host,pins,&order,sizeof(order),&size);)
            if (size == sizeof(order)) apply(o,order);
        for (MapOrder order; ports.consume(ports.host,pins+3,&order,sizeof(order),&size);)
            if (size == sizeof(order) && order.kind == MapOrder::occupant) {
                apply(o,order);
                tag_ = order.c;
            }
        for(MapOrder order;ports.consume(ports.host,pins+5,&order,sizeof(order),&size);)
            if(size==sizeof(order)&&order.kind==MapOrder::occupant&&!keyed_actors_.contains(order.identity))apply(o,order);
        if(keyed_live_actors_) {
            while(true) {
                if(!movement_pending_) {
                    MapActorMovement movement{};
                    if(!ports.consume(ports.host,pins+6,&movement,sizeof(movement),&size))break;
                    if(size!=sizeof(movement)||movement.order.kind!=MapOrder::occupant||movement.keyed>2)continue;
                    if(!movement.keyed){apply(o,movement.order);continue;}
                    movement_pending_=movement;
                }
                auto& movement=*movement_pending_;
                const auto& order=movement.order;
                const auto slot=slot_of(o,identity_text(order.identity));
                if(slot<0||!keyed_actors_.contains(order.identity)||order.a<0||!finite(order.feet)||!finite(movement.eye)||!valid_direction(movement.direction)) {
                    movement_pending_.reset();continue;
                }
                const auto leaving=departing_actors_.find(order.identity);
                const auto anchor=movement.keyed==2&&leaving!=departing_actors_.end()?leaving->second:0;
                const bool return_inventory = movement.keyed == 2 && (anchor || !retain_inventory_on_disconnect_);
                if(!ports.can_publish(ports.host,keyed_pin(),1)||(anchor&&!ports.can_publish(ports.host,keyed_pin()+1,1))||
                    (return_inventory&&!order_room(ports)))break;
                // The walker is returning a previously admitted action. Its
                // physical endpoint precedes any later freeze or mode change.
                column<std::int64_t>(o,"occupant_room")[slot]=order.a;
                std::copy(order.feet.begin(),order.feet.end(),column<double>(o,"occupant_feet")+3*slot);
                movement.actor_slot=std::uint64_t(slot);
                if(!ports.publish(ports.host,keyed_pin(),&movement,sizeof(movement)))break;
                if(movement.keyed==2) {
                    if(anchor) {
                        const RecordedModeAnchor request{{anchor,movement.eye,int(order.a),1024,512,1},movement.direction};
                        if(!ports.publish(ports.host,keyed_pin()+1,&request,sizeof(request)))throw std::runtime_error("Cannot publish the accepted recorded-mode anchor");
                    }
                    if (return_inventory) order_inventory(ports,authority(o,slot),inventory_put_back);
                    keyed_actors_.erase(order.identity);departing_actors_.erase(order.identity);network_cameras_.erase(order.identity);
                } else network_cameras_[order.identity]=movement;
                movement_pending_.reset();
            }
        } else for(MapOrder order;ports.consume(ports.host,pins+6,&order,sizeof(order),&size);)
            if(size==sizeof(order)&&order.kind==MapOrder::occupant)apply(o,order);
        for (MapOrder order; ports.consume(ports.host,pins+7,&order,sizeof(order),&size);)
            if (size == sizeof(order) && order.kind == MapOrder::occupant && order.a>=0 &&
                std::ranges::all_of(order.feet,[](double v){return std::isfinite(v);})) {
                const auto count=*column<std::int64_t>(o,"occupant_count");
                if (local_>=count || column<std::int64_t>(o,"occupant_flags")[local_] & (banned|frozen|unconscious)) continue;
                column<std::int64_t>(o,"occupant_room")[local_]=order.a;
                std::copy(order.feet.begin(),order.feet.end(),column<double>(o,"occupant_feet")+3*local_);
            }
        auto& command = *column<std::int64_t>(o,"panel_command");
        auto& value = *column<std::int64_t>(o,"panel_value");
        if (!command)
            for (int pin = 0; pin < pins; ++pin) {
                std::int64_t input{};
                if (ports.consume(ports.host,pin,&input,sizeof(input),&size) && size == sizeof(input)) {
                    command = pin + 1;
                    value = input;
                    break;
                }
            }
        if (command) {
            *column<std::int64_t>(o,"panel_result") = execute(o,Action(command),value);
            command = 0;
        }
        // Apply movements and panel restrictions before admitting the use. The map owns both
        // dynamic identity allocation and actor slots; an unaccepted or stale frame cannot use a machine.
        for(std::size_t i=0;i<64;++i)if(!playback(o,ports))break;

        for(LiveFireIntent intent{};ports.can_publish(ports.host,pins+12,1)&&
            ports.consume(ports.host,pins+13,&intent,sizeof(intent),&size);) {
            if(size!=sizeof(intent))continue;
            if(const auto actor=live_actor(o,intent)) {
                const AdmittedFire fire{*actor,intent.eye,intent.direction};
                if(!ports.publish(ports.host,pins+12,&fire,sizeof(fire)))throw std::runtime_error("Cannot publish admitted live fire");
            }
        }
        for(LiveUseIntent intent{};ports.can_publish(ports.host,pins+11,1)&&
            ports.consume(ports.host,live_use_pin(),&intent,sizeof(intent),&size);) {
            if(size!=sizeof(intent))continue;
            if(const auto actor=live_actor(o,intent)) {
                const AdmittedUse use{*actor,intent.eye,intent.direction};
                if(!ports.publish(ports.host,pins+11,&use,sizeof(use)))throw std::runtime_error("Cannot publish admitted live actor use");
            }
        }
        const auto feedback_connected=[&](int pin){return !ports.connected||ports.connected(ports.host,pin);};
        const auto feedback_room=[&]() {
            bool connected=feedback_connected(pins+15);
            if(connected&&!ports.can_publish(ports.host,pins+15,1))return false;
            for(std::size_t i=0;i<learning_actors_.size();++i) {
                const int pin=learning_hit_pin()+int(i);
                if(!feedback_connected(pin))continue;
                connected=true;if(!ports.can_publish(ports.host,pin,1))return false;
            }
            return connected;
        };
        for(ConfirmedAvatarImpact hit{};feedback_room()&&
            ports.consume(ports.host,pins+14,&hit,sizeof(hit),&size);) {
            if(size!=sizeof(hit))continue;
            if(const auto feedback=confirmed_impact(o,hit)) {
                if(feedback_connected(pins+15)&&!ports.publish(ports.host,pins+15,&*feedback,sizeof(*feedback)))
                    throw std::runtime_error("Cannot publish avatar hit feedback");
                for(std::size_t i=0;i<learning_actors_.size();++i) {
                    const int pin=learning_hit_pin()+int(i);const auto actor=slot_of(o,learning_actors_[i]);
                    if(actor>=0&&(std::uint64_t(actor)==feedback->shooter||std::uint64_t(actor)==feedback->victim)&&feedback_connected(pin)&&
                        !ports.publish(ports.host,pin,&*feedback,sizeof(*feedback)))throw std::runtime_error("Cannot publish actor learning feedback");
                }
                if(feedback->stopped&&!circulation_enabled_)column<std::int64_t>(o,"occupant_flags")[feedback->victim]|=frozen;
            }
        }
        if (player_journeys_) send_player_journey(o,ports);
        send(o,ports,context.tick_id);
    }
private:
    template <class T>
    static T* column(const ToolTableObject& object, const char* name) {
        std::uint64_t count{};
        const char* storage{};
        return static_cast<T*>(object.field(object.host,name,&count,&storage));
    }
    std::int64_t slot_of(const ToolTableObject& o, std::string_view identity) const {
        const auto count = *column<std::int64_t>(o,"occupant_count");
        const auto* bytes = column<std::int64_t>(o,"occupant_identity");
        for (std::int64_t i = 0; i < count; ++i) {
            const auto* first = bytes+i*std::int64_t(identity_bytes_);
            std::size_t n = 0;
            while (n < identity_bytes_ && first[n]) ++n;
            if (n == identity.size() && std::equal(identity.begin(),identity.end(),first,
                    [](char a, std::int64_t b) { return (unsigned char)a == b; })) return i;
        }
        return -1;
    }
    static bool finite(const std::array<double,3>& values){return std::ranges::all_of(values,[](double x){return std::isfinite(x);});}
    static bool valid_direction(const std::array<double,3>& d){return finite(d)&&std::abs(d[0]*d[0]+d[1]*d[1]+d[2]*d[2]-1.)<=1.e-6;}
    static std::string_view identity_text(const WalkActorIdentity& identity) {
        const auto end=std::ranges::find(identity,'\0');
        if(end==identity.end()||!std::all_of(end,identity.end(),[](char c){return c==0;}))return {};
        return {identity.data(),std::size_t(end-identity.begin())};
    }
    std::optional<std::uint64_t> keyed_slot(const ToolTableObject& o,const WalkActorIdentity& identity) const {
        if(!keyed_actors_.contains(identity)||departing_actors_.contains(identity))return {};
        const auto slot=slot_of(o,identity_text(identity));
        if(slot<0||slot==local_||(column<std::int64_t>(o,"occupant_flags")[slot]&(banned|frozen|unconscious)))return {};
        return std::uint64_t(slot);
    }
    void send_player_journey(const ToolTableObject& o,const ToolRowPortAccess& ports) {
        const auto output=keyed_pin()+4;
        if (!ports.can_publish(ports.host,output,1)) return;
        MapPlayerJourney order{};
        std::size_t bytes{};
        if (!ports.consume(ports.host,keyed_pin()+3,&order,sizeof(order),&bytes) ||
            bytes!=sizeof(order) || !order.destination.ticket) return;
        const auto& id=order.seat.identity;
        const auto slot=keyed_slot(o,id);
        const auto camera=network_cameras_.find(id);
        if (!slot || keyed_actors_.at(id)!=order.seat.session || camera==network_cameras_.end()) return;
        const auto& movement=camera->second;
        const auto& eye=movement.eye;
        const navigation::PlayerJourneyRequest request{order.seat,order.destination,
            {eye[0],eye[1],eye[2],eye[1]-movement.order.feet[1],0.,0,true,false,false,false,false,true}};
        if (!ports.publish(ports.host,output,&request,sizeof(request)))
            throw std::runtime_error("Cannot publish an admitted player's route request");
    }
    bool send_keyed(const ToolRowPortAccess& ports,const WalkEdit& edit) {
        return ports.publish(ports.host,circulation_health_pin()+1,&edit,sizeof(edit));
    }
    // The inventory's orders: only this row knows which actor a browser player is.
    bool order_room(const ToolRowPortAccess& ports) const {
        const int pin=keyed_pin()+2;
        return (ports.connected&&!ports.connected(ports.host,pin))||ports.can_publish(ports.host,pin,1);
    }
    ActorAccess authority(const ToolTableObject& o,std::uint64_t actor) const {
        return {actor, (column<std::int64_t>(o,"occupant_flags")[actor] & guest) != 0};
    }
    void order_inventory(const ToolRowPortAccess& ports,ActorAccess actor,std::int64_t action,std::int64_t target=0) const {
        const int pin=keyed_pin()+2;
        const InventoryOrder order{0,actor,action,target};
        if(!ports.connected||ports.connected(ports.host,pin))ports.publish(ports.host,pin,&order,sizeof(order));
    }
    bool apply_keyed_event(const ToolTableObject& o,const ToolRowPortAccess& ports,const MapPlaybackEvent& event) {
        if(!ports.can_publish(ports.host,circulation_health_pin()+1,1))return false;
        if(event.kind==MapPlaybackEvent::player_service) {
            const auto request=map_service(event);
            const auto& seat=request.seat;
            const auto slot=keyed_slot(o,seat.identity);
            if(!player_journeys_ || !slot || keyed_actors_.at(seat.identity)!=seat.session ||
               !request.ticket || request.target<0)return true;
            const auto actor=authority(o,*slot);
            if(actor.guest)return true;
            return send_keyed(ports,keyed_edit(WalkEdit::keyed_service,KeyedActorService{
                seat.identity,seat.session,actor,request.ticket,request.target}));
        }
        if(event.kind==MapPlaybackEvent::live_leave) {
            const auto mode=map_mode(event);
            if(!keyed_actors_.contains(mode.identity)||keyed_actors_.at(mode.identity)!=mode.session||departing_actors_.contains(mode.identity))return true;
            if(!send_keyed(ports,keyed_edit(WalkEdit::keyed_leave,mode.identity)))return false;
            departing_actors_.emplace(mode.identity,mode.return_ticket);return true;
        }
        if(event.kind==MapPlaybackEvent::live_enter) {
            const auto mode=map_mode(event);auto seat=KeyedActorSeat{mode.identity,mode.room,mode.eye,mode.direction,mode.session};
            const auto identity=identity_text(seat.identity);
            const auto session=mode.session;
            if(!session||identity.empty()||!identity.starts_with("web-")||keyed_actors_.contains(seat.identity))return true;
            if (seat_limits_ ? (mode.seat_kind != MapLiveMode::public_guest && mode.seat_kind != MapLiveMode::authenticated)
                             : (mode.seat_kind != MapLiveMode::legacy)) return true;
            const auto guest_seat = mode.seat_kind == MapLiveMode::public_guest;
            auto slot=slot_of(o,identity);
            const auto pools = open_seats(o, slot >= 0);
            if (seat_limits_ && pools[guest_seat ? 0 : 1] == 0)
                return true;
            if (slot >= 0 && bool(column<std::int64_t>(o,"occupant_flags")[slot] & guest) != guest_seat)
                return true;
            if(slot<0) {
                // A freshly qualified browser starts at the authored entrance.
                // No presentation or VCR is required to create this actor.
                seat.room=keyed_spawn_room_;seat.eye=keyed_spawn_eye_;seat.direction=keyed_spawn_direction_;
                MapOrder spawn{MapOrder::occupant};spawn.identity=seat.identity;spawn.a=seat.room;
                spawn.feet={seat.eye[0],seat.eye[1]-WalkActor::eye_height,seat.eye[2]};apply(o,spawn);
                slot=slot_of(o,identity);
                if (slot >= 0 && guest_seat) column<std::int64_t>(o,"occupant_flags")[slot] |= guest;
            }
            if(slot<0||slot==local_||(column<std::int64_t>(o,"occupant_flags")[slot]&(banned|frozen|unconscious)))return true;
            const auto* feet=column<double>(o,"occupant_feet")+3*slot;
            if(mode.room<0) {
                seat.room=column<std::int64_t>(o,"occupant_room")[slot];
                if(!valid_direction(seat.direction))seat.direction=keyed_spawn_direction_;
                seat.eye={feet[0],feet[1]+WalkActor::eye_height,feet[2]};
            } else {
                MapUseCandidate candidate{seat.identity,seat.room,{feet[0],feet[1],feet[2]},seat.eye,seat.direction};
                if(!admit(o,candidate))return true;
            }
            if(!send_keyed(ports,keyed_edit(WalkEdit::keyed_seat,seat)))return false;
            keyed_actors_.emplace(seat.identity,session);network_cameras_.erase(seat.identity);return true;
        }
        auto control=map_control(event);
        const auto actor=keyed_slot(o,control.identity);
        if(!actor||keyed_actors_.at(control.identity)!=map_control_session(event))return true;
        auto& frame=control.control;
        if(!std::ranges::all_of(frame,[](double x){return std::isfinite(x);})||std::hypot(frame[0],frame[1])>1.000001||frame[7]!=1.||
           frame[6]<0.||frame[6]>=double((signals::player_first_item+signals::player_items)<<signals::player_slot_shift)||std::floor(frame[6])!=frame[6]||
           !signals::player_choice(std::int64_t(frame[6])>>signals::player_slot_shift)||
           (std::int64_t(frame[6])&signals::player_finder))return true;
        if(const auto choice=std::int64_t(frame[6])>>signals::player_slot_shift) {
            if(!order_room(ports))return false;
            if(choice<signals::player_first_item)order_inventory(ports,authority(o,*actor),inventory_choose,choice-1);
            else order_inventory(ports,authority(o,*actor),inventory_hold,choice-signals::player_first_item);
            frame[6]=double(std::int64_t(frame[6])&((std::int64_t{1}<<signals::player_slot_shift)-1));
        }
        return send_keyed(ports,keyed_edit(WalkEdit::keyed_control,control));
    }
    std::optional<AdmittedUse> admit(const ToolTableObject& o,const MapUseCandidate& request) const {
        const auto end=std::ranges::find(request.identity,'\0');
        const std::string_view identity(request.identity.data(),std::size_t(end-request.identity.begin()));
        if(identity.empty()||end==request.identity.end()||!std::all_of(end,request.identity.end(),[](char c){return c==0;}))return {};
        const auto index=slot_of(o,identity);
        if(index<0||index==local_||(column<std::int64_t>(o,"occupant_flags")[index]&(banned|frozen|unconscious))||
           request.room<0||column<std::int64_t>(o,"occupant_room")[index]!=request.room)return {};
        const auto* feet=column<double>(o,"occupant_feet")+3*index;
        if(!std::equal(request.feet.begin(),request.feet.end(),feet))return {};
        if(!std::ranges::all_of(request.eye,[](double x){return std::isfinite(x);})||
           !std::ranges::all_of(request.direction,[](double x){return std::isfinite(x);}))return {};
        if(request.eye[0]!=feet[0]||request.eye[1]-WalkActor::eye_height!=feet[1]||request.eye[2]!=feet[2])return {};
        const auto d=request.direction;
        if(std::abs(d[0]*d[0]+d[1]*d[1]+d[2]*d[2]-1.)>1e-6)return {};
        return AdmittedUse{authority(o,index),request.eye,request.direction};
    }
    std::optional<ActorAccess> live_actor(const ToolTableObject& o,const LiveFireIntent& intent) const {
        const auto end=std::ranges::find(intent.identity,'\0');
        if(end==intent.identity.end()||!std::all_of(end,intent.identity.end(),[](char c){return c==0;}))return {};
        const std::string_view identity(intent.identity.data(),std::size_t(end-intent.identity.begin()));
        const auto index=identity.empty()?local_:slot_of(o,identity);
        if(index<0||index>=*column<std::int64_t>(o,"occupant_count")||
           (column<std::int64_t>(o,"occupant_flags")[index]&(banned|frozen|unconscious)))return {};
        if(!std::ranges::all_of(intent.eye,[](double x){return std::isfinite(x);})||
           !std::ranges::all_of(intent.direction,[](double x){return std::isfinite(x);}))return {};
        const auto d=intent.direction;
        if(std::abs(d[0]*d[0]+d[1]*d[1]+d[2]*d[2]-1.)>1e-6)return {};
        // The source is the existing native walker, and its eye at the pull is authoritative.
        // The map's independently delivered location update may already describe a later step.
        return authority(o,index);
    }
    bool playback(const ToolTableObject& o,const ToolRowPortAccess& ports) {
        if(!playback_pending_) {
            MapPlaybackEvent event{};std::size_t size{};
            if(!ports.consume(ports.host,pins+10,&event,sizeof(event),&size))return false;
            if (size==sizeof(event) && keyed_live_actors_ && event.kind==MapPlaybackEvent::network_request) {
                // The returning network subscriber needs the current roster even
                // when the world has been still since the previous connection.
                network_sent_.clear();
                return true;
            }
            if(size!=sizeof(event)||event.kind>(keyed_live_actors_?MapPlaybackEvent::player_service:MapPlaybackEvent::trigger))return true;
            playback_pending_=event;
        }
        const auto& event=*playback_pending_;
        if(event.kind>=MapPlaybackEvent::live_enter) {
            if(!apply_keyed_event(o,ports,event))return false;
            playback_pending_.reset();return true;
        }
        if(keyed_actors_.contains(event.frame.identity)){playback_pending_.reset();return true;}
        if(event.kind==MapPlaybackEvent::present) {
            MapOrder move{MapOrder::occupant};move.identity=event.frame.identity;move.a=event.frame.room;move.feet=event.frame.feet;
            apply(o,move);
        } else {
            const int pin=event.kind==MapPlaybackEvent::trigger?pins+12:pins+11;
            if(!ports.connected||ports.connected(ports.host,pin)) {
                if(!ports.can_publish(ports.host,pin,1))return false;
                if(const auto accepted=admit(o,event.frame)) {
                    if(event.kind==MapPlaybackEvent::trigger) {
                        const AdmittedFire fire{accepted->actor,accepted->eye,accepted->direction};
                        if(!ports.publish(ports.host,pin,&fire,sizeof(fire)))return false;
                    } else if(!ports.publish(ports.host,pin,&*accepted,sizeof(*accepted)))return false;
                }
            }
        }
        playback_pending_.reset();return true;
    }
    std::optional<AvatarHitFeedback> confirmed_impact(const ToolTableObject& o,const ConfirmedAvatarImpact& hit) const {
        const auto& state=hit.impact.request.state;
        const auto& traversal=hit.impact.request.traversal;
        const auto group=std::ranges::lower_bound(hit_groups_,std::uint64_t(traversal.instance),{},&AvatarHitGroup::instance);
        const auto count=std::uint64_t(*column<std::int64_t>(o,"occupant_count"));
        if(group==hit_groups_.end() || group->instance!=traversal.instance || group->actor>=count || hit.actor>=count ||
           hit.stop_actor>1 || hit.reserved || !hit.ordinal || !state.ticket || !state.shot ||
           traversal.ticket!=state.ticket || traversal.shot!=state.shot || traversal.reserved ||
           (column<std::int64_t>(o,"occupant_flags")[group->actor]&banned))return {};
        const auto finite=[](double x){return std::isfinite(x);};
        if(!std::ranges::all_of(traversal.entry,finite)||!std::ranges::all_of(traversal.exit,finite)||
           !std::ranges::all_of(traversal.normal,finite)||!finite(traversal.t_in_m)||!finite(traversal.t_out_m)||
           traversal.t_in_m<0.||traversal.t_out_m<traversal.t_in_m||
           !finite(hit.impact.values.energy_before_j)||hit.impact.values.energy_before_j<=0.)return {};
        return AvatarHitFeedback{state.ticket,state.shot,hit.ordinal,hit.actor,group->actor,hit.item,
            std::uint32_t(hit.actor!=group->actor),1,hit.stop_actor,0,group->weight};
    }
    void apply(const ToolTableObject& o, const MapOrder& order) {
        switch (order.kind) {
        case MapOrder::occupant: {
            const std::string_view identity(order.identity.data(),
                                            std::find(order.identity.begin(),order.identity.end(),'\0')-order.identity.begin());
            if (identity.empty() || identity.size() >= identity_bytes_ ||
                std::any_of(order.feet.begin(),order.feet.end(),[](double v) { return !std::isfinite(v); })) return;
            auto slot = slot_of(o,identity);
            auto& count = *column<std::int64_t>(o,"occupant_count");
            auto* flags = column<std::int64_t>(o,"occupant_flags");
            if (slot >= 0 && (flags[slot] & (banned | frozen | unconscious))) return;
            if (slot < 0) {
                if (std::size_t(count) == capacity_) return;
                slot = count++;
                auto* bytes = column<std::int64_t>(o,"occupant_identity")+slot*std::int64_t(identity_bytes_);
                std::fill_n(bytes,identity_bytes_,0);
                for (std::size_t i = 0; i < identity.size(); ++i) bytes[i] = (unsigned char)identity[i];
            }
            column<std::int64_t>(o,"occupant_room")[slot] = order.a;
            std::copy(order.feet.begin(),order.feet.end(),column<double>(o,"occupant_feet")+3*slot);
            break;
        }
        case MapOrder::crossing: {
            auto& pending = *column<std::int64_t>(o,"step_pending");
            if (pending) return;   // the previous crossing has not run yet
            *column<std::int64_t>(o,"target") = order.a;
            *column<std::int64_t>(o,"relationship") = order.b;
            *column<std::int64_t>(o,"outgoing") = order.c;
            *column<std::int64_t>(o,"expected_revision") = *column<std::int64_t>(o,"revision");
            pending = 1;
            break;
        }
        case MapOrder::place:
            *column<std::int64_t>(o,"at") = order.a;
            if (order.b) {
                *column<std::int64_t>(o,"revision") = 0;
                *column<std::int64_t>(o,"step_pending") = 0;
            }
            break;
        case MapOrder::console: {
            // One command slot; a second turn of the same control before it runs adds to it, a different one waits.
            auto& command = *column<std::int64_t>(o,"panel_command");
            auto& value = *column<std::int64_t>(o,"panel_value");
            if (command && command != order.a) return;
            value = command ? value+order.b : order.b;
            command = order.a;
            break;
        }
        case MapOrder::seed:
            local_ = order.a;
            *column<std::int64_t>(o,"occupant_selected") = order.a;
            *column<std::int64_t>(o,"monitor_floor") = -1;
            *column<std::int64_t>(o,"monitor_floors") = order.b;
            break;
        }
    }
    bool execute(const ToolTableObject& o, Action action, std::int64_t value) const {
        auto& selected = *column<std::int64_t>(o,"occupant_selected");
        const auto count = *column<std::int64_t>(o,"occupant_count");
        auto* flags = column<std::int64_t>(o,"occupant_flags");
        const auto active = [&](std::int64_t slot) { return slot >= 0 && slot < count && !(flags[slot] & banned); };
        auto& follow_ = *column<std::int64_t>(o,"monitor_follow");
        auto& zoom_ = *column<std::int64_t>(o,"monitor_zoom");
        auto& pan_x_ = *column<std::int64_t>(o,"monitor_pan_x");
        auto& pan_y_ = *column<std::int64_t>(o,"monitor_pan_y");
        switch (action) {
        case seek: {
            std::vector<std::int64_t> entries;
            for (std::int64_t i = 0; i < count; ++i) if (active(i)) entries.push_back(i);
            if (entries.empty() || !value) return false;
            const auto size = std::int64_t(entries.size());
            const auto current = std::find(entries.begin(),entries.end(),selected);
            const std::int64_t index = current == entries.end() ? (value > 0 ? -1 : 0) : current-entries.begin();
            selected = entries[std::size_t((index+value%size+size)%size)];
            auto& angle = *column<std::int64_t>(o,"occupant_seek");
            angle = (angle+value%24)%24;
            return true;
        }
        case select:
            if (!active(value)) return false;
            selected = value;
            return true;
        case floor: {
            const std::int64_t n = *column<std::int64_t>(o,"monitor_floors")+1;
            auto& level = *column<std::int64_t>(o,"monitor_floor");
            level = (level+1+value%n+n)%n-1;
            follow_ = pan_x_ = pan_y_ = 0;
            return true;
        }
        case follow:
            follow_ = value == 0 ? !follow_ : value > 0;
            return true;
        case zoom:
            zoom_ = std::clamp(zoom_+std::clamp<std::int64_t>(value,-8,8),std::int64_t{0},std::int64_t{8});
            if (!zoom_) pan_x_ = pan_y_ = 0;
            return true;
        case pan_left: case pan_right: case pan_up: case pan_down:
            if (follow_) zoom_ = std::max<std::int64_t>(zoom_,2);
            follow_ = 0;
            if (!zoom_) zoom_ = 1;
            if (action == pan_left) pan_x_ = std::max<std::int64_t>(pan_x_-1,-12);
            if (action == pan_right) pan_x_ = std::min<std::int64_t>(pan_x_+1,12);
            if (action == pan_up) pan_y_ = std::max<std::int64_t>(pan_y_-1,-12);
            if (action == pan_down) pan_y_ = std::min<std::int64_t>(pan_y_+1,12);
            return true;
        default: break;
        }
        if (!active(selected)) return false;
        switch (action) {
        case freeze: flags[selected] ^= frozen; return true;
        case mute: flags[selected] ^= muted; return true;
        case ban:
            if (selected == local_) return false;
            flags[selected] |= banned;
            selected = local_;
            return true;
        case teleport: {
            if (!active(local_) || selected == local_) return false;
            auto* feet = column<double>(o,"occupant_feet");
            std::copy_n(feet+3*local_,3,feet+3*selected);
            auto* rooms = column<std::int64_t>(o,"occupant_room");
            rooms[selected] = rooms[local_];
            return true;
        }
        default: return false;
        }
    }
    std::array<std::size_t,2> open_seats(const ToolTableObject& o, bool owns_slot = false) const {
        if (!seat_limits_) return {};
        const auto occupied = *column<std::int64_t>(o,"occupant_count");
        const auto free = capacity_ - std::min(capacity_, std::size_t(std::max<std::int64_t>(0, occupied)));
        const auto* flags = column<std::int64_t>(o,"occupant_flags");
        std::size_t public_used = 0, reserved_used = 0;
        for (const auto& [identity, session] : keyed_actors_) {
            const auto slot = slot_of(o,identity_text(identity));
            if (slot < 0) continue;
            if (flags[slot] & guest) ++public_used;
            else ++reserved_used;
        }
        const auto reserved = seat_limits_->reserved - std::min<std::size_t>(reserved_used, seat_limits_->reserved);
        const auto public_spaces = seat_limits_->public_seats - std::min<std::size_t>(public_used, seat_limits_->public_seats);
        if (owns_slot) return {public_spaces,reserved};
        return {std::min(public_spaces, free - std::min(reserved,free)), std::min(reserved,free)};
    }
    void send(const ToolTableObject& o, const ToolRowPortAccess& ports, uint64_t tick) {
        namespace s = map_state;
        state_.assign(s::header,0.);
        const auto i64 = [&](const char* name) { return double(*column<std::int64_t>(o,name)); };
        state_[s::at] = i64("at");
        state_[s::revision] = i64("revision");
        state_[s::step_pending] = i64("step_pending");
        state_[s::count] = i64("occupant_count");
        state_[s::selected] = i64("occupant_selected");
        state_[s::seek] = i64("occupant_seek");
        state_[s::floor] = i64("monitor_floor");
        state_[s::floors] = i64("monitor_floors");
        state_[s::zoom] = i64("monitor_zoom");
        state_[s::pan_x] = i64("monitor_pan_x");
        state_[s::pan_y] = i64("monitor_pan_y");
        state_[s::follow] = i64("monitor_follow");
        state_[s::capacity] = double(capacity_);
        state_[s::identity_bytes] = double(identity_bytes_);
        const auto* flags = column<std::int64_t>(o,"occupant_flags");
        const auto* rooms = column<std::int64_t>(o,"occupant_room");
        const auto* feet = column<double>(o,"occupant_feet");
        const auto* bytes = column<std::int64_t>(o,"occupant_identity");
        for (std::size_t i = 0; i < capacity_; ++i) {
            state_.insert(state_.end(),{double(flags[i]),double(rooms[i]),feet[3*i],feet[3*i+1],feet[3*i+2]});
            for (std::size_t k = 0; k < identity_bytes_; ++k) state_.push_back(double(bytes[i*identity_bytes_+k]));
        }
        if (state_ != sent_ && ports.can_publish(ports.host,pins+1,1)) {
            const std::uint64_t shape = state_.size();
            const auto signal = nodus_tensor_create(NODUS_DTYPE_F64,1,&shape);
            const auto size = std::int64_t(state_.size()*sizeof(double));
            if (signal && nodus_tensor_write(signal,0,state_.data(),size) == size &&
                ports.publish(ports.host,pins+1,&signal,sizeof(signal))) sent_ = state_;
            else if (signal) nodus_tensor_destroy(signal);
        }
        // Each native subscriber gets its own handle of the same state, when it changes.
        const auto copy_state=[&](int pin,std::vector<double>& sent,const std::vector<double>& values) {
            if (values==sent || !ports.can_publish(ports.host,pin,1)) return false;
            const std::uint64_t shape = values.size();
            const auto signal = nodus_tensor_create(NODUS_DTYPE_F64,1,&shape);
            const auto size = std::int64_t(values.size()*sizeof(double));
            if (signal && nodus_tensor_write(signal,0,values.data(),size) == size &&
                ports.publish(ports.host,pin,&signal,sizeof(signal))) {
                sent = values;
                return true;
            }
            if (signal) nodus_tensor_destroy(signal);
            return false;
        };
        copy_state(pins+4,console_sent_,state_);
        if(!ports.connected || ports.connected(ports.host,pins+8))copy_state(pins+8,avatar_sent_,state_);
        if(!ports.connected || ports.connected(ports.host,pins+9)) {
            if(!keyed_live_actors_)copy_state(pins+9,network_sent_,state_);
            else {
                // Only the network copy carries the optional camera trailer. A
                // camera exists only after the map accepted a physical movement.
                auto network=state_;
                const auto start=network.size();
                network.insert(network.end(),{double(map_state::network_camera_magic),seat_limits_ ? 3. : 1.,0.});
                if (seat_limits_) {
                    const auto pools = open_seats(o);
                    network.insert(network.end(),{double(pools[0]),double(pools[1]),0.});
                    // The player machine answers the seat request itself. A text
                    // head needs neither a camera movement nor a renderer.
                    for (const auto& [identity,session] : keyed_actors_) {
                        const auto slot=slot_of(o,identity_text(identity));
                        if (slot<0 || departing_actors_.contains(identity)) continue;
                        network.insert(network.end(),{double(slot),double(std::uint32_t(session)),
                            double(std::uint32_t(session>>32))});
                        ++network[start+5];
                    }
                }
                for(const auto& [identity,movement]:network_cameras_) {
                    const auto actor=keyed_actors_.find(identity);
                    if (seat_limits_ && departing_actors_.contains(identity)) continue;
                    if(actor==keyed_actors_.end()||slot_of(o,identity_text(identity))!=std::int64_t(movement.actor_slot))continue;
                    const auto session=actor->second;
                    network.insert(network.end(),{double(movement.actor_slot),double(std::uint32_t(session)),
                        double(std::uint32_t(session>>32)),double(movement.keyed)});
                    network.insert(network.end(),movement.eye.begin(),movement.eye.end());
                    network.insert(network.end(),movement.direction.begin(),movement.direction.end());
                    ++network[start+2];
                }
                copy_state(pins+9,network_sent_,network);
            }
        }
        for (std::size_t i = 0; i < learning_actors_.size(); ++i) {
            const int pin = pins + 16 + int(i);
            const auto& identity = learning_actors_[i];
            if (ports.connected && ports.connected(ports.host, pin) && copy_state(pin, learning_sent_[i], state_) &&
                learning_trace_.first(identity, ports)) {
                const auto actor = slot_of(o, identity);
                AvatarIoTrace::map("send", identity.c_str(), tick, state_[s::revision],
                                   actor >= 0 ? flags[actor] : -1, actor >= 0 ? rooms[actor] : -1, true);
            }
        }
        const auto gate_pin=circulation_health_pin()+1;
        if(circulation_enabled_&&ports.connected&&ports.connected(ports.host,gate_pin)) {
            if(admission_sent_.size()!=learning_actors_.size()+1)admission_sent_.assign(learning_actors_.size()+1,-1);
            for(std::size_t i=0;i<admission_sent_.size();++i) {
                const auto actor=i?slot_of(o,learning_actors_[i-1]):local_;
                if(actor<0)continue;
                const auto blocked=std::int64_t((flags[actor]&(frozen|banned|unconscious))!=0);
                if(admission_sent_[i]==blocked)continue;
                WalkEdit edit{};edit.kind=WalkEdit::actor_admission;edit.index=int(i)-1;edit.values[0]=double(blocked);
                if(!ports.can_publish(ports.host,gate_pin,1)||!ports.publish(ports.host,gate_pin,&edit,sizeof(edit)))break;
                admission_sent_[i]=blocked;
            }
        }
        ResidentPlace place{};
        if (const auto slot = slot_of(o,"Resident"); slot >= 0)
            place = {1.,double(flags[slot]),double(rooms[slot]),{feet[3*slot],feet[3*slot+1],feet[3*slot+2]},double(tag_)};
        if (!(place == resident_sent_) && ports.can_publish(ports.host,pins+2,1) &&
            ports.publish(ports.host,pins+2,&place,sizeof(place))) resident_sent_ = place;
    }

    std::int64_t local_{0};
    std::size_t capacity_{8}, identity_bytes_{64};
    std::int64_t tag_{};
    std::vector<double> state_, sent_, console_sent_, avatar_sent_, network_sent_;
    std::optional<MapPlaybackEvent> playback_pending_;
    std::vector<AvatarHitGroup> hit_groups_;
    std::vector<std::string> learning_actors_,learning_ports_,learning_feedback_ports_;
    std::vector<std::vector<double>> learning_sent_;
    AvatarIoTrace learning_trace_;
    std::vector<std::int64_t> admission_sent_;
    bool circulation_enabled_{},keyed_live_actors_{},retain_inventory_on_disconnect_{},player_journeys_{};
    std::optional<HouseMapSettings::SeatLimits> seat_limits_;
    std::int64_t keyed_spawn_room_{-1};std::array<double,3> keyed_spawn_eye_{},keyed_spawn_direction_{};
    std::map<WalkActorIdentity,std::uint64_t> keyed_actors_;
    std::map<WalkActorIdentity,std::uint64_t> departing_actors_;
    std::optional<MapActorMovement> movement_pending_;
    std::map<WalkActorIdentity,MapActorMovement> network_cameras_;
    ResidentPlace resident_sent_{-1.};
};
} // namespace

ITool* make_house_map() { return new HouseMap(); }
} // namespace studio::machines
