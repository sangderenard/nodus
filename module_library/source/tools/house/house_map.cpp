// The House Map's register. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "house_map.h"
#include "avatar_circulation.h"

#include "row_settings.h"
#include "walk_world.h"
#include "walk_signals.h"
#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cmath>
#include <string_view>
#include <stdexcept>
#include <optional>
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
        return HouseMapSettings{local_, std::uint64_t(capacity_), std::uint64_t(identity_bytes_), hit_groups_,learning_actors_,circulation_enabled_}.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::int64_t local{};
        std::uint64_t capacity{}, bytes{};
        std::uint32_t magic{}, version{};
        std::vector<AvatarHitGroup> groups;
        std::vector<std::string> actors;bool circulation{};
        if (!r(magic)(version).ok || magic != house::magic("HMAP") || version<1||version>4 ||
            !r(local)(capacity)(bytes).ok || (version>=2 && !r(groups).ok)||(version>=3&&!r(actors).ok)||(version>=4&&!r(circulation).ok)) return false;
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
        learning_sent_.resize(learning_actors_.size());admission_sent_.clear();circulation_enabled_=circulation;
        local_ = local; capacity_ = std::size_t(capacity); identity_bytes_ = std::size_t(bytes);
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
    int32_t row_port_count() const override { return circulation_health_pin()+(circulation_enabled_?2:0); }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin < pins) return {ToolPortKind::Argument,0.f,.5f,console_pins[pin],sizeof(std::int64_t)};
        if (pin == pins) return {ToolPortKind::Argument,0.f,.8f,"orders",sizeof(MapOrder)};
        if (pin == pins+1) return {ToolPortKind::Return,1.f,.8f,"state",sizeof(std::uint64_t)};
        if (pin == pins+2) return {ToolPortKind::Return,1.f,.9f,"resident place",sizeof(ResidentPlace)};
        if (pin == pins+3) return {ToolPortKind::Argument,0.f,.9f,"resident moves",sizeof(MapOrder)};
        if (pin == pins+4) return {ToolPortKind::Return,1.f,.7f,"console state",sizeof(std::uint64_t)};
        if(pin==pins+5)return {ToolPortKind::Argument,0.f,.7f,"playback moves",sizeof(MapOrder)};
        if(pin==pins+6)return {ToolPortKind::Argument,0.f,.7f,"actor moves",sizeof(MapOrder)};
        if(pin==pins+7)return {ToolPortKind::Argument,0.f,.7f,"local moves",sizeof(MapOrder)};
        if(pin==pins+8)return {ToolPortKind::Return,1.f,.7f,"avatar state",sizeof(std::uint64_t)};
        if(pin==pins+9)return {ToolPortKind::Return,1.f,.7f,"network state",sizeof(std::uint64_t)};
        if(pin==pins+10)return {ToolPortKind::Argument,0.f,.85f,"ordered playback",sizeof(MapPlaybackEvent)};
        if(pin==pins+11)return {ToolPortKind::Return,1.f,.85f,"admitted use",sizeof(AdmittedUse)};
        if(pin==pins+12)return {ToolPortKind::Return,1.f,.85f,"admitted fire",sizeof(AdmittedFire)};
        if(pin==pins+13)return {ToolPortKind::Argument,0.f,.95f,"live fire",sizeof(LiveFireIntent)};
        if(pin==pins+14)return {ToolPortKind::Argument,0.f,.96f,"confirmed avatar impact",sizeof(ConfirmedAvatarImpact)};
        if(pin==pins+15)return {ToolPortKind::Return,1.f,.96f,"avatar hit feedback",sizeof(AvatarHitFeedback)};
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
        for (MapOrder order; ports.consume(ports.host,pins+5,&order,sizeof(order),&size);)
            if (size == sizeof(order) && order.kind == MapOrder::occupant) apply(o,order);
        for (MapOrder order; ports.consume(ports.host,pins+6,&order,sizeof(order),&size);)
            if (size == sizeof(order) && order.kind == MapOrder::occupant) apply(o,order);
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
        send(o,ports);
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
        return AdmittedUse{std::uint64_t(index),request.eye,request.direction};
    }
    std::optional<std::uint64_t> live_actor(const ToolTableObject& o,const LiveFireIntent& intent) const {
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
        return std::uint64_t(index);
    }
    bool playback(const ToolTableObject& o,const ToolRowPortAccess& ports) {
        if(!playback_pending_) {
            MapPlaybackEvent event{};std::size_t size{};
            if(!ports.consume(ports.host,pins+10,&event,sizeof(event),&size))return false;
            if(size!=sizeof(event)||event.kind>MapPlaybackEvent::trigger)return true;
            playback_pending_=event;
        }
        const auto& event=*playback_pending_;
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
    void send(const ToolTableObject& o, const ToolRowPortAccess& ports) {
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
        const auto copy_state=[&](int pin,std::vector<double>& sent) {
            if (state_==sent || !ports.can_publish(ports.host,pin,1)) return;
            const std::uint64_t shape = state_.size();
            const auto signal = nodus_tensor_create(NODUS_DTYPE_F64,1,&shape);
            const auto size = std::int64_t(state_.size()*sizeof(double));
            if (signal && nodus_tensor_write(signal,0,state_.data(),size) == size &&
                ports.publish(ports.host,pin,&signal,sizeof(signal))) sent = state_;
            else if (signal) nodus_tensor_destroy(signal);
        };
        copy_state(pins+4,console_sent_);
        if(!ports.connected || ports.connected(ports.host,pins+8))copy_state(pins+8,avatar_sent_);
        if(!ports.connected || ports.connected(ports.host,pins+9))copy_state(pins+9,network_sent_);
        for(std::size_t i=0;i<learning_actors_.size();++i)
            if(ports.connected&&ports.connected(ports.host,pins+16+int(i)))copy_state(pins+16+int(i),learning_sent_[i]);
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
    std::vector<std::int64_t> admission_sent_;
    bool circulation_enabled_{};
    ResidentPlace resident_sent_{-1.};
};
} // namespace

ITool* make_house_map() { return new HouseMap(); }
} // namespace studio::machines
