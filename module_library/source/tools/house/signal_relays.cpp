// Game I/O relays and terrain fibers. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "signal_relays.h"
#include "confine_claim.h"

#include "row_settings.h"
#include "tool_api.h"
#include "walk_world.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <numbers>
#include <optional>
#include <string_view>
#include <vector>

namespace studio::machines {
namespace {
class Relay final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "signal_relay"; }
    const char* name_cstr() const noexcept override { return "Signal relay"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: the relay's kind, byte widths, header, popup kind, popup none and resident flag (magic 'HSRL', version 1).
    bool serialize(OutputArchive& out) const override {
        return c_.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        SignalRelay c;
        if (!house::open_settings(r, house::magic("HSRL"), 1) ||
            !r(c.kind)(c.in_bytes)(c.out_bytes)(c.header_bytes)(c.popup_kind)(c.popup_none)(c.resident_capable).ok ||
            c.kind > SignalRelay::player_seat || c.in_bytes > (1u<<20) || c.out_bytes > (1u<<20) ||
            c.popup_none >= 32 || (c.kind != SignalRelay::pass && c.in_bytes == 0) ||
            (c.kind == SignalRelay::player_seat && (c.in_bytes != sizeof(PlayerCommand) || c.out_bytes != sizeof(WalkOrder))))
            return false;
        c_ = c;
        pending_.clear();
        look_=walk_={};
        use_=false;
        return true;
    }
    int32_t row_port_count() const override { return c_.kind==SignalRelay::player_seat ? 5 : c_.kind==SignalRelay::ai_route ? 3 : 2; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin==4) return {ToolPortKind::Argument,0.f,.3f,"reins",8};
        if (pin==3) return {ToolPortKind::Argument,0.f,.1f,"seat receipts",sizeof(WalkReceipt)};
        if (pin==2) return {ToolPortKind::Argument,0.f,.9f,"receivers swapped",1};
        return {pin?ToolPortKind::Return:ToolPortKind::Argument,float(pin),.5f,pin?"event out":"event in",
                pin?c_.out_bytes:c_.in_bytes};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if (!context.row_ports) return;
        const auto& port=*context.row_ports;
        std::size_t used{};
        for (std::uint8_t swap{}; c_.kind>=SignalRelay::ai_route && port.consume(port.host,2,&swap,1,&used);)
            if (used==1) swapped_=swap!=0;
        if (c_.kind==SignalRelay::player_seat) {
            seat(port,context);
            return;
        }
        if (!port.can_publish(port.host,1,1)) return;
        if (pending_.empty()) {
            std::vector<unsigned char> in(c_.in_bytes);
            if (!port.consume(port.host,0,in.data(),in.size(),&used) || used!=in.size()) return;
            pending_.assign(c_.out_bytes,0);
            std::memcpy(pending_.data(),in.data(),std::min<std::size_t>(in.size(),pending_.size()));
            if (c_.kind==SignalRelay::dispatch && in[0]==c_.popup_kind &&
                in.size()>=c_.header_bytes+sizeof(std::uint32_t)) {
                std::uint32_t offered{};
                std::memcpy(&offered,in.data()+c_.header_bytes,sizeof(offered));
                const auto eligible=offered & ((std::uint32_t{1}<<c_.popup_none)-1);
                const std::uint32_t chosen=eligible?std::uint32_t(std::countr_zero(eligible)):c_.popup_none;
                std::memcpy(pending_.data()+c_.header_bytes,&chosen,sizeof(chosen));
            }
            if (c_.kind==SignalRelay::ai_route && pending_.size()>=in.size()+sizeof(std::int64_t)) {
                const std::int64_t resident=c_.resident_capable && !swapped_;
                std::memcpy(pending_.data()+in.size(),&resident,sizeof(resident));
            }
        }
        if (port.publish(port.host,1,pending_.data(),pending_.size())) pending_.clear();
    }
private:
    // One of each kind waits: turns add up, and a step that has to wait grows by the next, so a slow reader never falls behind.
    void seat(const ToolRowPortAccess& port,const ToolStackContext& context) {
        std::size_t used{};
        for (WalkReceipt told{}; port.consume(port.host,3,&told,sizeof(told),&used);) {}
        // What the body has to walk with, 0 to 1; how taut the lead it hangs on is, and which way it is taut; where the body faces.
        for (std::uint64_t handle{}; port.consume(port.host,4,&handle,sizeof(handle),&used);)
            if (used==sizeof(handle) && handle)
                if (const auto told=claim_numbers(handle); told.size()==reins_.size() &&
                    std::ranges::all_of(told,[](double v) { return std::isfinite(v); })) std::ranges::copy(told,reins_.begin());
        for (PlayerCommand told{}; port.consume(port.host,0,&told,sizeof(told),&used);) {
            if (used!=sizeof(told) || !swapped_) continue;
            const auto& p=told.command.parameters;
            if (told.command.operation==WalkOperation::look) {
                look_.parameters[0]+=p[0];
                look_.parameters[1]+=p[1];
                look_.operation=WalkOperation::look;
                rests_=0;
            } else if (told.command.operation==WalkOperation::use) use_=true;
            else if (told.command.operation==WalkOperation::walk) {
                const auto waited=walk_.operation==WalkOperation::walk?walk_.parameters[0]:0.;
                walk_=told.command;
                walk_.parameters[0]=std::min(waited+p[0],.1);
            }
        }
        if (!swapped_) {
            look_=walk_={};
            use_=false;
            rests_=0;
        } else face(context);
        const auto send=[&](const WalkCommand& command) {
            const WalkOrder order{ticket_+1,command};
            if (!port.can_publish(port.host,1,1) || !port.publish(port.host,1,&order,sizeof(order))) return false;
            ++ticket_;
            return true;
        };
        if (look_.operation==WalkOperation::look && send(look_)) look_={};
        if (use_ && look_.operation!=WalkOperation::look && send({WalkOperation::use})) use_=false;
        if (walk_.operation==WalkOperation::walk && send(held(walk_))) walk_={};
    }
    // Turns the body the way its lead faces, once the lead has not turned for a while. The word on where the body faces comes some
    // passes after it was turned, so it is not turned again before that word has changed.
    void face(const ToolStackContext& context) {
        if (!context.object || !context.object->field) return;
        const auto numbers=[&](const char* name,std::uint64_t least)->const double* {
            std::uint64_t count{};
            const char* storage{};
            const auto* at=static_cast<const double*>(context.object->field(context.object->host,name,&count,&storage));
            return at && count>=least && storage && std::string_view(storage)=="float64" ? at : nullptr;
        };
        const auto *lead=numbers("lead",5),*own=numbers("observation",7);
        if (!lead || !own || !(own[6]>0.) || !std::isfinite(lead[3]+lead[4]+own[3]+own[4])) return;
        rests_=std::min(rests_+1,1000);
        if (own[3]!=turned_[0] || own[4]!=turned_[1]) waits_=0;
        if (rests_<20 || (waits_>0 && --waits_>0)) return;
        const double yaw=std::remainder(lead[3]-own[3],2.*std::numbers::pi),pitch=lead[4]-own[4];
        if (std::abs(yaw)<.002 && std::abs(pitch)<.002) return;
        look_={WalkOperation::look,{yaw/own[6],-pitch/own[6]}};
        turned_={own[3],own[4]};
        rests_=0;
        waits_=120;
    }
    // A step as the reins let it be taken.
    WalkCommand held(WalkCommand step) const {
        const auto& [power,taut,out_x,out_z,face_x,face_z]=reins_;
        auto& p=step.parameters;
        const double outward=(p[1]*face_x-p[2]*face_z)*out_x+(p[1]*face_z+p[2]*face_x)*out_z;
        if (outward>0. && taut>0.) {
            p[1]-=taut*outward*(face_x*out_x+face_z*out_z);
            p[2]-=taut*outward*(face_x*out_z-face_z*out_x);
        }
        p[0]*=std::clamp(power,0.,1.);
        return step;
    }
    SignalRelay c_{};
    std::array<double,6> reins_{1.,0.,0.,0.,1.,0.};
    std::vector<unsigned char> pending_;
    bool swapped_{}, use_{};
    int rests_{}, waits_{};                 // passes since the lead last turned; passes to wait for word of a turn
    std::array<double,2> turned_{};         // where the body faced when it was last turned
    WalkCommand look_{}, walk_{};
    std::int64_t ticket_{};
};

class Terrain final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "terrain_relay"; }
    const char* name_cstr() const noexcept override { return "Terrain geometry"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: the region's byte size, receiver and forward (magic 'HTRL', version 1).
    bool serialize(OutputArchive& out) const override {
        return TerrainRelaySettings{bytes_, receiver_, forward_}.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::uint32_t bytes{};
        bool receiver{}, forward{};
        if (!house::open_settings(r, house::magic("HTRL"), 1) || !r(bytes)(receiver)(forward).ok || bytes < 8 || bytes > (1u<<28))
            return false;
        bytes_ = bytes;
        receiver_ = receiver;
        forward_ = forward;
        newest_.clear();
        return true;
    }
    int32_t row_port_count() const override { return receiver_ ? 3 : 4; }
    ToolRowPort row_port(int32_t pin) const override {
        constexpr const char* sender[]{"Topology in","Pond","Irrigation","Soil"};
        constexpr const char* receiver[]{"Topology in","Ground","Report"};
        return {pin?ToolPortKind::Return:ToolPortKind::Argument,float(pin),.5f,
                receiver_?receiver[pin]:sender[pin],bytes_};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if (!context.row_ports) return;
        const auto& ports=*context.row_ports;
        std::vector<unsigned char> packet(bytes_);
        std::size_t used{};
        std::uint64_t newest_revision{};
        while (ports.consume(ports.host,0,packet.data(),packet.size(),&used)) {
            std::uint64_t revision{};
            if (used!=packet.size()) continue;
            std::memcpy(&revision,packet.data(),sizeof(revision));
            if (revision>newest_revision) { newest_revision=revision; newest_=packet; }
        }
        if (!newest_revision) return;
        if (!receiver_) {
            for (int pin=1;pin<4;++pin)
                if (ports.can_publish(ports.host,pin,1)) ports.publish(ports.host,pin,newest_.data(),newest_.size());
            return;
        }
        if (forward_ && ports.can_publish(ports.host,1,1)) ports.publish(ports.host,1,newest_.data(),newest_.size());
        if (ports.can_publish(ports.host,2,1)) ports.publish(ports.host,2,newest_.data(),newest_.size());
    }
private:
    std::uint32_t bytes_{8};
    bool receiver_{}, forward_{};
    std::vector<unsigned char> newest_;
};
} // namespace

ITool* make_signal_relay() { return new Relay(); }
ITool* make_terrain_relay() { return new Terrain(); }
} // namespace studio::machines
