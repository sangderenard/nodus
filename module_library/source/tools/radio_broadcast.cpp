#include "house/pixel_frame.h"
#include "house/row_settings.h"
#include "tool_api.h"

namespace studio::machines {
class RadioBroadcast final : public ITool {
public:
    ~RadioBroadcast() override{if(frame_)nodus_tensor_destroy(frame_);}
    const char* id_cstr() const noexcept override{return "radio_broadcast";}
    const char* name_cstr() const noexcept override{return "In-game radio broadcast";}
    void initialize(const ToolInitContext&) override{}
    void shutdown() override{}
    void tick(double,HostAPI&) override{}
    void render(RenderContext&) override{}
    int32_t row_port_count() const override{return 2;}
    ToolRowPort row_port(int32_t pin) const override{
        return {pin?ToolPortKind::Return:ToolPortKind::Argument,float(pin),.5f,pin?"radio video":"programme video",8};
    }
    void execute_stack(ToolStackContext& context) override{
        context.succeeded=true;
        if(!context.row_ports)return;
        const auto& p=*context.row_ports;
        if(!p.can_publish(p.host,1,1))return;
        if(!frame_){
            std::size_t bytes{};
            if(!p.consume(p.host,0,&frame_,sizeof(frame_),&bytes))return;
            if(bytes!=sizeof(frame_)||!pixel_frame_valid(frame_)){
                if(frame_)nodus_tensor_destroy(frame_);
                frame_=0;
                return;
            }
        }
        if(p.publish(p.host,1,&frame_,sizeof(frame_)))frame_=0;
    }
private:
    std::uint64_t frame_{};
};
ITool* make_radio_broadcast(){return new RadioBroadcast();}
}
HOUSE_ROW_PLUGIN(studio::machines::make_radio_broadcast())
