// One keyboard focus at a time. Resolve actions against the machine's installed layout.
#include "terminal.h"
#include <cstring>
namespace studio::machines {
namespace {
class TerminalSwitch final : public ITool {
    TerminalSettings settings_;
    TerminalFocus focus_{};
    int selected_{-1};
    bool changed_{};
    std::optional<TerminalDelivery> pending_;
    InventoryPickupRay aim_{};
    std::array<std::uint64_t,raster_panel_pin+raster_panel_count> frames_{};
    void send_video(const ToolRowPortAccess& p) {
        if(!changed_ || !focus_.session || !frames_[focus_.feed] || !p.can_publish(p.host,1,1)) return;
        const auto id=frames_[focus_.feed];
        NodusTensorDesc desc{};
        if(nodus_tensor_describe(id,&desc)!=NODUS_OK || desc.dtype!=NODUS_DTYPE_U8 || desc.rank!=3 ||
           !desc.shape[0] || !desc.shape[1] || (desc.shape[2]!=3 && desc.shape[2]!=4) ||
           desc.total_bytes>terminal_limit || desc.shape[0]*desc.shape[1]>(terminal_limit-sizeof(TerminalUpdate))/4) return;
        const auto count=std::size_t(desc.shape[0]*desc.shape[1]);
        std::vector<std::uint8_t> rgba(count*4);
        if(nodus_tensor_read(id,0,rgba.data(),desc.total_bytes)!=std::int64_t(desc.total_bytes)) return;
        if(desc.shape[2]==3) for(std::size_t i=count;i-->0;) {
            std::memmove(&rgba[i*4],&rgba[i*3],3);
            rgba[i*4+3]=255;
        }
        if(auto packet=terminal_picture(focus_,int(desc.shape[1]),int(desc.shape[0]),rgba)) {
            if(p.publish(p.host,1,&packet,sizeof(packet))) changed_=false;
            else nodus_tensor_destroy(packet);
        }
    }
public:
    const char* id_cstr() const noexcept override { return "terminal_switch"; }
    const char* name_cstr() const noexcept override { return "Terminal switch"; }
    void initialize(const ToolInitContext&) override {}
    ~TerminalSwitch() override { shutdown(); }
    void shutdown() override {
        for(auto& id:frames_) { if(id) nodus_tensor_destroy(id); id=0; }
    }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        shutdown(); focus_={}; selected_=-1; changed_=false; pending_.reset(); aim_={};
        return settings_.deserialize(in);
    }
    int32_t row_port_count() const override { return 4+int(settings_.screens.size()); }
    ToolRowPort row_port(int32_t pin) const override {
        if(pin==0) return {ToolPortKind::Argument,0.f,.2f,"input",sizeof(TerminalInput)};
        if(pin==1) return {ToolPortKind::Return,1.f,.1f,"terminal picture",8};
        if(pin==2) return {ToolPortKind::Argument,0.f,.6f,"aim",sizeof(InventoryPickupRay)};
        if(pin==row_port_count()-1) return {ToolPortKind::Argument,0.f,.8f,"glass frames",sizeof(TerminalGlass)};
        if(pin<3 || pin>=row_port_count()) return {};
        return {ToolPortKind::Return,1.f,float(pin)/row_port_count(),settings_.screens[pin-3].glass.c_str(),sizeof(TerminalDelivery)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if(!context.row_ports) return;
        const auto& p=*context.row_ports;
        std::size_t used{};
        for(InventoryPickupRay r{};p.consume(p.host,2,&r,sizeof(r),&used);)
            if(used==sizeof(r)) aim_=r;
        for(TerminalGlass f{};p.consume(p.host,row_port_count()-1,&f,sizeof(f),&used);) {
            if(used!=sizeof(f) || !f.image) continue;
            if(f.feed<0 || f.feed>=int(frames_.size())) { nodus_tensor_destroy(f.image); continue; }
            auto& last=frames_[f.feed];
            if(last) nodus_tensor_destroy(last);
            last=f.image;
            if(focus_.session && focus_.feed==f.feed) changed_=true;
        }
        for(;;) {
            if(pending_) {
                const int pin=3+selected_;
                if((!p.connected || p.connected(p.host,pin)) &&
                   (!p.can_publish(p.host,pin,1) || !p.publish(p.host,pin,&*pending_,sizeof(*pending_)))) return;
                pending_.reset();
                if(!focus_.session) selected_=-1;
            }
            TerminalInput event{};
            if(!p.consume(p.host,0,&event,sizeof(event),&used)) { send_video(p); return; }
            if(used!=sizeof(event)) continue;
            if(!event.session) { // Also sent by the stream on disconnect.
                if(selected_>=0) { pending_.emplace(); focus_={}; changed_=false; }
                continue;
            }
            if(event.screen<0 || event.screen>=int(settings_.screens.size())) continue;
            const auto& s=settings_.screens[event.screen];
            if(selected_<0) {
                if(settings_.aimed(aim_)!=event.screen) continue;
                selected_=event.screen;
                focus_={event.session,s.feed};
                changed_=true;
            }
            if(selected_!=event.screen || event.session!=focus_.session) continue;
            auto& d=pending_.emplace();
            d.event=event;
            if(event.activate>=0 && event.activate<int(s.widgets.size())) {
                const auto& button=s.widgets[event.activate];
                if(button.kind=="action" && !button.destination.starts_with("window.") &&
                   button.destination.size()<d.action.size())
                    std::memcpy(d.action.data(),button.destination.data(),button.destination.size());
            }
        }
    }
};
}
ITool* make_terminal_switch() { return new TerminalSwitch(); }
} // namespace studio::machines
