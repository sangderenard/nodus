#include "house/hal_navigation.h"
#include "house/house_map.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include <algorithm>
#include <charconv>
#include <cctype>
#include <limits>
#include <optional>
#include <string>
#include <sstream>
#include <stdexcept>

namespace studio::machines {
namespace {
class HalSupplyRow final : public ITool {
    HalSupplySettings settings_;
    std::array<bool,3> signals_{};
    bool socket_{};
    std::optional<HalSupply> sent_;
    std::optional<HalSupply> pending_;
public:
    const char* id_cstr() const noexcept override{return "hal_supply";}
    const char* name_cstr() const noexcept override{return "HAL physical supply";}
    bool serialize(OutputArchive& out) const override{return settings_.serialize(out);}
    bool deserialize(InputArchive& in) override{signals_={};socket_=false;sent_.reset();pending_.reset();return settings_.deserialize(in);}
    void initialize(const ToolInitContext&) override{}
    void shutdown() override{}
    void tick(double,HostAPI&) override{}
    void render(RenderContext&) override{}
    int32_t row_port_count() const override{return 9;}
    ToolRowPort row_port(int32_t pin) const override {
        static constexpr const char* names[]{"HAL power good","Resident power good","DB25 seated","installed sockets",
            "panel supply","receiver supply","navigation supply","pather supply","model supply"};
        return {pin>=4?ToolPortKind::Return:ToolPortKind::Argument,pin>=4?1.f:0.f,.12f*pin,names[pin],
                static_cast<std::uint32_t>(pin>=4?sizeof(HalSupply):pin==3?sizeof(std::uint64_t):sizeof(std::int32_t))};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;if(!context.row_ports)return;
        const auto& ports=*context.row_ports;std::size_t used{};
        const auto connected=[&](int pin){return ports.connected && ports.connected(ports.host,pin);};
        const auto send_pending=[&] {
            if(!pending_)return true;
            for(int pin=4;pin<row_port_count();++pin)
                if(connected(pin)&&!ports.can_publish(ports.host,pin,1))return false;
            for(int pin=4;pin<row_port_count();++pin)
                if(connected(pin)&&!ports.publish(ports.host,pin,&*pending_,sizeof(*pending_)))
                    throw std::runtime_error("Cannot publish HAL physical supply");
            sent_=pending_;pending_.reset();return true;
        };
        if(!send_pending())return;
        for(int pin=0;pin<3;++pin) {
            std::int32_t value{};
            if(ports.consume(ports.host,pin,&value,sizeof(value),&used)&&used==sizeof(value))signals_[pin]=value!=0;
        }
        std::uint64_t handle{};
        if(ports.consume(ports.host,3,&handle,sizeof(handle),&used)) {
            NodusTensorDesc desc{};
            std::int64_t header[3]{};
            std::int64_t installed{};
            socket_=used==sizeof(handle)&&handle&&nodus_tensor_describe(handle,&desc)==NODUS_OK&&
                desc.dtype==NODUS_DTYPE_I64&&desc.rank==1&&desc.total_bytes>=sizeof(header)&&
                nodus_tensor_read(handle,0,header,sizeof(header))==sizeof(header)&&header[0]>0&&
                std::uint64_t(header[0])<=desc.total_bytes/(2*sizeof(std::int64_t))&&settings_.socket<std::uint64_t(header[0])&&
                nodus_tensor_read(handle,(3+header[0]+settings_.socket)*sizeof(std::int64_t),&installed,sizeof(installed))==sizeof(installed)&&
                installed==static_cast<std::int64_t>(settings_.socket+1);
            if(handle)nodus_tensor_destroy(handle);
        }
        const HalSupply actual{std::uint8_t(signals_[0]&&signals_[1]),std::uint8_t(signals_[2]),std::uint8_t(socket_)};
        if(!sent_ || *sent_!=actual)pending_=actual;
        send_pending();
    }
};

std::string normalized(std::string_view source) {
    std::string cooked;
    for(unsigned char c:source) {
        if(c=='_'||std::isspace(c)) {
            if(!cooked.empty()&&cooked.back()!=' ')cooked+=' ';
        } else cooked+=char(std::tolower(c));
    }
    if(!cooked.empty()&&cooked.back()==' ')cooked.pop_back();
    return cooked;
}
template<std::size_t N> std::string text_of(const char (&text)[N]) {
    return {text,std::find(text,text+N,'\0')};
}

class HalNavigation final : public ITool {
    HalSupply supply_{};
    navigation::Decisions decisions_{};
    navigation::ActorNavigation actor_{};
    std::optional<HalNavigationOrder> active_;
    std::optional<HalNavigationReply> reply_;
    bool submitted_{};
    std::int32_t portal_{-1};

    HalNavigationReply response(HalNavigationStatus status,std::string_view text) const {
        HalNavigationReply result{};
        result.ticket=active_->ticket;result.status=status;result.room=actor_.room;result.portal=portal_;
        result.eye={actor_.position.x,actor_.position.y,actor_.position.z};
        std::copy_n(text.begin(),std::min(text.size(),result.text.size()-1),result.text.begin());
        return result;
    }
    std::string describe() const {
        std::ostringstream text;
        text<<"HAL power "<<int(supply_.powered)<<", DB25 "<<int(supply_.connected)<<", socket "<<int(supply_.socket)<<". ";
        if(!actor_.present||decisions_.room!=actor_.room){text<<"Resident location awaiting observation.";return text.str();}
        text<<"Resident in "<<text_of(decisions_.name)<<".";
        for(int i=0;i<decisions_.count && i<int(decisions_.exits.size());++i) {
            const auto& exit=decisions_.exits[i];
            text<<" "<<exit.portal<<": "<<text_of(exit.name)<<(exit.available?"":" (unavailable)")<<".";
        }
        return text.str();
    }
public:
    const char* id_cstr() const noexcept override{return "hal_navigation";}
    const char* name_cstr() const noexcept override{return "HAL Dungeon Master navigation";}
    bool serialize(OutputArchive& out) const override{house::Writer w{out};return house::open_settings(w,house::magic("HDMN"),1);}
    bool deserialize(InputArchive& in) override{
        supply_={};decisions_={};actor_={};active_.reset();reply_.reset();submitted_=false;portal_=-1;
        house::Reader r{in};return house::open_settings(r,house::magic("HDMN"),1);
    }
    void initialize(const ToolInitContext&) override{}
    void shutdown() override{}
    void tick(double,HostAPI&) override{}
    void render(RenderContext&) override{}
    int32_t row_port_count() const override{return 6;}
    ToolRowPort row_port(int32_t pin) const override {
        switch(pin) {
        case 0:return {ToolPortKind::Argument,0.f,.1f,"text order",sizeof(HalNavigationOrder)};
        case 1:return {ToolPortKind::Argument,0.f,.2f,"Resident navigation",sizeof(navigation::ResidentNavigationReport)};
        case 2:return {ToolPortKind::Argument,0.f,.3f,"Resident decisions",sizeof(navigation::Decisions)};
        case 3:return {ToolPortKind::Return,1.f,.3f,"journey request",sizeof(navigation::JourneyRequest)};
        case 4:return {ToolPortKind::Return,1.f,.5f,"text reply",sizeof(HalNavigationReply)};
        default:return {ToolPortKind::Argument,0.f,.8f,"HAL supply",sizeof(HalSupply)};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;if(!context.row_ports)return;
        const auto& p=*context.row_ports;std::size_t used{};
        for(HalSupply supply{};p.consume(p.host,5,&supply,sizeof(supply),&used);)if(used==sizeof(supply))supply_=supply;
        for(navigation::Decisions choices{};p.consume(p.host,2,&choices,sizeof(choices),&used);)
            if(used==sizeof(choices)&&choices.count>=0&&choices.count<=int(choices.exits.size()))decisions_=choices;
        for(navigation::ResidentNavigationReport report{};p.consume(p.host,1,&report,sizeof(report),&used);) {
            if(used!=sizeof(report))continue;
            actor_=report.actor;
            const auto& result=report.result;
            if(report.completed&&active_&&submitted_&&result.ticket==active_->ticket) {
                reply_=response(result.status?HalNavigationStatus::arrived:HalNavigationStatus::blocked,
                    result.status?"Resident reached the doorway destination.":"Resident's walk was blocked.");
                reply_->room=result.arrival_room;reply_->eye=result.eye;
            }
        }
        if(reply_ && p.can_publish(p.host,4,1) && p.publish(p.host,4,&*reply_,sizeof(*reply_))) {
            reply_.reset();active_.reset();submitted_=false;portal_=-1;
        }
        if(reply_)return;
        if(!active_) {
            HalNavigationOrder order{};
            if(!p.consume(p.host,0,&order,sizeof(order),&used)||used!=sizeof(order))return;
            active_=order;
        }
        if(submitted_)return;
        const auto end=std::find(active_->command.begin(),active_->command.end(),'\0');
        const auto command=normalized({active_->command.data(),std::size_t(end-active_->command.begin())});
        if(!active_->ticket||active_->ticket>9007199254740991ULL||end==active_->command.end()) {
            reply_=response(HalNavigationStatus::refused,"Invalid text order.");return;
        }
        if(command=="inspect"||command=="look"){reply_=response(HalNavigationStatus::observed,describe());return;}
        if(!command.starts_with("go ")||!supply_.powered||!supply_.connected||!supply_.socket||
           !actor_.present||actor_.room!=decisions_.room||actor_.room<0||
           (actor_.flags&(map_console::frozen|map_console::banned|map_console::unconscious))) {
            reply_=response(HalNavigationStatus::refused,describe());return;
        }
        const auto target=command.substr(3);
        int number=-1;
        const auto numeric=std::from_chars(target.data(),target.data()+target.size(),number);
        const bool by_number=numeric.ec==std::errc{}&&numeric.ptr==target.data()+target.size();
        const navigation::Decision* selected=nullptr;
        for(int i=0;i<decisions_.count;++i) {
            const auto& exit=decisions_.exits[i];
            if(!(by_number?exit.portal==number:normalized(text_of(exit.name))==target))continue;
            if(selected || !exit.available){reply_=response(HalNavigationStatus::refused,describe());return;}
            selected=&exit;
        }
        if(!selected){reply_=response(HalNavigationStatus::refused,describe());return;}
        if(p.can_publish(p.host,3,1)) {
            const navigation::JourneyRequest journey{active_->ticket,actor_.room,selected->portal,0};
            if(p.publish(p.host,3,&journey,sizeof(journey))){submitted_=true;portal_=selected->portal;}
        }
    }
};
}
ITool* make_hal_supply(){return new HalSupplyRow();}
ITool* make_hal_navigation(){return new HalNavigation();}
}
