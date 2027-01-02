// The outermost device view. While a glass has focus, the house receives no
// keyboard or mouse gestures. Escape belongs to the application.
#include "terminal.h"
#include "pixel_canvas.h"
#include <chrono>
#include <deque>

namespace studio::machines {
namespace {
class TerminalView final : public ITool {
    enum Pin { input, info, wheel, picture, pointer, aim, game, display, scroll,
               frame, dot, keyboard, video, focus, connection, count };
    static constexpr int key_f=9,key_q=20,enter=40,tab=43,f11=68,left_ctrl=224,right_ctrl=228;
    TerminalSettings settings_;
    const ToolRowPortAccess* ports_{};
    InventoryPickupRay ray_{};
    NodusShellInputV2 previous_{};
    std::array<std::uint64_t,8> suppressed_{};
    std::deque<TerminalInput> pending_;
    std::optional<std::int32_t> notify_;
    std::uint64_t session_{};
    int selected_{-1},choice_{-1},width_{1280},height_{720},sw_{},sh_{};
    double x_{.5},y_{.5};
    bool connected_{},focused_{true},full_{},dirty_{},neutral_{},hide_pointer_{};
    std::vector<std::uint8_t> pixels_;
    PixelCanvas background_;
    int highlighted_{-1};

    template<class T> bool take(int pin,T& v) {
        std::size_t used{};
        return ports_->consume(ports_->host,pin,&v,sizeof(v),&used) && used==sizeof(v);
    }
    bool can(int pin) const { return ports_->can_publish(ports_->host,pin,1)!=0; }
    template<class T> bool send(int pin,const T& v) {
        return can(pin) && ports_->publish(ports_->host,pin,&v,sizeof(v));
    }
    static bool held(const NodusShellInputV2& sample,int code) {
        return (sample.devices.keys[code/64]>>(code%64))&1;
    }
    const TerminalScreen& screen() const { return settings_.screens[selected_]; }
    using Rect=std::array<double,4>;
    Rect viewport() const {
        Rect r{0.,0.,1.,1.};
        if(!full_) for(const auto& w:screen().widgets) if(w.kind=="surface") r=w.bounds;
        if(sw_ && sh_) {
            const double scale=std::min(r[2]*width_/sw_,r[3]*height_/sh_);
            const double w=scale*sw_/width_,h=scale*sh_/height_;
            r={r[0]+(r[2]-w)*.5,r[1]+(r[3]-h)*.5,w,h};
        }
        return r;
    }
    void flush() {
        if(notify_ && send(focus,*notify_)) notify_.reset();
        if(neutral_ && send(game,NodusShellInputV2{})) neutral_=false;
        if(hide_pointer_ && send(dot,NodusShellPointer{})) hide_pointer_=false;
        while(!pending_.empty() && send(keyboard,pending_.front())) pending_.pop_front();
    }
    void leave() {
        if(!session_) return;
        session_=0;
        selected_=choice_=-1;
        notify_=0;
        neutral_=true;
        pixels_.clear();
        background_={};
        sw_=sh_=0;
        pending_.clear();
        if(connected_) pending_.emplace_back(); // release all keys, even after backpressure
        for(int k=0;k<8;++k) suppressed_[k]|=previous_.devices.keys[k];
    }
    void deliver(const NodusShellInputV2& keys,int activate=-1,double turns=0.) {
        flush();
        if(pending_.size()>=64) { leave(); return; }
        const auto [left,top,w,h]=viewport();
        pending_.push_back({session_,selected_,activate,keys,(x_-left)/w,(y_-top)/h,turns});
        flush();
    }
    int pointed() const {
        if(!full_) for(int i=0;i<int(screen().widgets.size());++i) {
            const auto& w=screen().widgets[i];
            if(w.kind=="action" && w.contains(x_,y_)) return i;
        }
        return -1;
    }
    void hand(NodusShellInputV2 sample) {
        const auto pressed=[&](int k) { return held(sample,k) && !held(previous_,k); };
        // A modifier held while entering must never disable the release chord.
        if(session_ && (held(sample,left_ctrl)||held(sample,right_ctrl)) && held(sample,key_q)) {
            previous_=sample;
            leave();
            return;
        }
        if(!session_ && connected_ && focused_ && pressed(key_f) && !(suppressed_[0]&(1ull<<key_f))) {
            const int target=settings_.aimed(ray_);
            if(target>=0) {
                selected_=target;
                session_=std::uint64_t(std::chrono::steady_clock::now().time_since_epoch().count())|1;
                notify_=1;
                full_=false;
                dirty_=neutral_=hide_pointer_=true;
                x_=y_=.5;
                previous_=sample;
                for(int k=0;k<8;++k) suppressed_[k]=sample.devices.keys[k];
                deliver({});
                return;
            }
        }
        for(int k=0;k<8;++k) {
            suppressed_[k]&=sample.devices.keys[k];
            sample.devices.keys[k]&=~suppressed_[k];
        }
        if(!session_) {
            previous_=sample;
            send(game,sample);
            return;
        }
        if(!std::isfinite(sample.devices.mouse_dx) || !std::isfinite(sample.devices.mouse_dy)) return;
        if(sample.devices.mouse_dx || sample.devices.mouse_dy) {
            x_=std::clamp(x_+sample.devices.mouse_dx/width_,0.,1.);
            y_=std::clamp(y_+sample.devices.mouse_dy/height_,0.,1.);
            choice_=-1;
            dirty_=true;
        }
        const auto& widgets=screen().widgets;
        if(!full_ && pressed(tab)) {
            for(int n=0;n<int(widgets.size());++n) {
                choice_=(choice_+1)%int(widgets.size());
                if(widgets[choice_].kind=="action") break;
            }
            dirty_=true;
        }
        int activate=sample.mouse_presses[0] ? pointed() : pressed(enter) ? choice_ : -1;
        const auto dest=activate<0 ? std::string{} : widgets[activate].destination;
        const bool toggle=pressed(f11) || dest=="window.toggle";
        previous_=sample;
        if(dest=="window.leave") { leave(); return; }
        if(toggle) {
            full_=!full_;
            background_={};
            dirty_=true;
            choice_=-1;
            return;
        }
        deliver(sample,activate);
    }
    void receive(std::uint64_t id) {
        NodusTensorDesc desc{};
        TerminalUpdate update{};
        if(!session_ || !id || nodus_tensor_describe(id,&desc)!=NODUS_OK || desc.dtype!=NODUS_DTYPE_U8 ||
           desc.rank!=1 || desc.total_bytes<=sizeof(update) || desc.total_bytes>terminal_limit ||
           nodus_tensor_read(id,0,&update,sizeof(update))!=sizeof(update) || update.session!=session_ ||
           update.feed!=screen().feed || !update.width || !update.height ||
           std::uint64_t(update.width)*update.height>(terminal_limit-sizeof(update))/4 ||
           desc.total_bytes-sizeof(update)!=std::uint64_t(update.width)*update.height*4) return;
        std::vector<std::uint8_t> bytes(desc.total_bytes-sizeof(update));
        if(nodus_tensor_read(id,sizeof(update),bytes.data(),bytes.size())!=std::int64_t(bytes.size())) return;
        pixels_=std::move(bytes);
        background_={};
        sw_=int(update.width);
        sh_=int(update.height);
        dirty_=true;
    }
    PixelCanvas paint(int hover) const {
        PixelCanvas c(width_,height_);
        const PixelColor ink{12,19,27},paper{234,243,249},aqua{93,221,203},bar{28,45,59};
        c.clear(ink);
        const auto [x,y,w,h]=viewport();
        if(sw_) c.picture(pixels_.data(),sw_,sh_,float(x*width_),float(y*height_),float(w*width_),float(h*height_));
        else {
            const std::string waiting="Waiting for video";
            c.text((width_-2*c.text_width(waiting))*.5f,height_*.5f-12,waiting,2,aqua);
        }
        if(!full_) {
            for(int k=0;k<int(screen().widgets.size());++k) {
                const auto& item=screen().widgets[k];
                if(item.kind=="surface") continue;
                const auto& r=item.bounds;
                const float l=float(r[0]*width_),t=float(r[1]*height_),bw=float(r[2]*width_),bh=float(r[3]*height_);
                const bool on=k==hover,title=item.kind=="text";
                c.box(l,t,bw-1,bh-1,on ? aqua : bar);
                const float tw=std::max(1.f,c.text_width(item.label));
                const float scale=std::max(.5f,std::min({2.5f,(bw-18)/tw,bh/20}));
                c.text(l+(title ? 14 : (bw-tw*scale)*.5f),t+(bh-11*scale)*.5f,item.label,scale,on ? ink : title ? aqua : paper);
            }
        }
        return c;
    }
    std::uint64_t compose() {
        // Moving the cursor doesn't resample the live monitor. Repaint just
        // when the source, viewport or highlighted widget actually changes.
        const int hover=choice_>=0 ? choice_ : pointed();
        if(background_.width!=width_ || background_.height!=height_ || hover!=highlighted_) {
            background_=paint(hover);
            highlighted_=hover;
        }
        PixelCanvas c=background_;
        const PixelColor ink{12,19,27},paper{234,243,249};
        const float px=float(x_*width_),py=float(y_*height_);
        for(int k=0;k<=16;++k)
            c.line(px,py+k,px+std::min(k,16-k)*.8f+k*.24f,py+k,k<15 ? paper : ink);
        return c.frame();
    }
public:
    const char* id_cstr() const noexcept override { return "terminal_view"; }
    const char* name_cstr() const noexcept override { return "Terminal view"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        if(!settings_.deserialize(in)) return false;
        leave(); connected_=false; pending_.clear(); ray_={};
        return true;
    }
    int32_t row_port_count() const override { return count; }
    ToolRowPort row_port(int32_t pin) const override {
        static constexpr const char* names[]{"input","display info","wheel","picture","pointer","aim",
            "input to house","info to house","wheel to house","picture out","pointer out","devices","video","keyboard focus","connected"};
        static constexpr std::uint32_t sizes[]{sizeof(NodusShellInputV2),sizeof(NodusShellDisplayInfo),8,8,sizeof(NodusShellPointer),
            sizeof(InventoryPickupRay),sizeof(NodusShellInputV2),sizeof(NodusShellDisplayInfo),8,8,sizeof(NodusShellPointer),sizeof(TerminalInput),8,4,4};
        if(pin<0 || pin>=count) return {};
        const bool out=(pin>=game && pin<=keyboard) || pin==focus;
        return {out?ToolPortKind::Return:ToolPortKind::Argument,out?1.f:0.f,(pin+1.f)/(float(count)+1.f),names[pin],sizes[pin]};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if(!context.row_ports) return;
        ports_=context.row_ports;
        for(std::int32_t link{};take(connection,link);) {
            connected_=link!=0;
            if(!connected_) { leave(); pending_.clear(); ray_={}; }
        }
        for(NodusShellDisplayInfo size{};can(display) && take(info,size);) {
            focused_=size.focused && size.visible;
            if(!focused_) leave();
            if(size.width && size.height && std::uint64_t(size.width)*size.height<=terminal_limit/4 &&
               (width_!=int(size.width) || height_!=int(size.height))) {
                width_=int(size.width); height_=int(size.height); dirty_=true;
            }
            send(display,size);
        }
        for(InventoryPickupRay r{};take(aim,r);) ray_=r;
        flush();
        for(std::uint64_t id{};take(video,id);) { receive(id); if(id) nodus_tensor_destroy(id); }
        bool terminal_turn=session_!=0;
        for(NodusShellInputV2 sample{};(session_ || (!neutral_ && can(game))) && take(input,sample);) {
            hand(sample);
            terminal_turn|=session_!=0;
            flush();
        }
        for(double turns{};(terminal_turn || can(scroll)) && take(wheel,turns);) {
            if(session_) {
                auto keys=previous_;
                keys.devices.mouse_dx=keys.devices.mouse_dy=0.;
                for(auto& presses:keys.mouse_presses) presses=0;
                deliver(keys,-1,turns);
            } else if(!terminal_turn) send(scroll,turns);
        }
        for(NodusShellPointer p{};(session_ || can(dot)) && take(pointer,p);) if(!session_) send(dot,p);
        for(std::uint64_t id{};(session_ || can(frame)) && take(picture,id);) {
            if(session_ || !send(frame,id)) nodus_tensor_destroy(id);
        }
        if(session_ && dirty_ && can(frame)) {
            if(auto id=compose()) {
                if(send(frame,id)) dirty_=false;
                else nodus_tensor_destroy(id);
            }
        }
        flush();
    }
};
}
ITool* make_terminal_view() { return new TerminalView(); }
} // namespace studio::machines
