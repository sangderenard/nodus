// The native FPS head's controls for the fitted Go To machine.
#include "house/go_to_view.h"
#include "house/pixel_canvas.h"
#include "nodus_shell_contract.h"
#include <chrono>
#include <optional>

namespace studio::machines {
namespace {
using namespace navigation;
class GoToView final : public ITool {
    enum Pin { input, info, wheel, picture, pointer, reply, input_out, info_out,
               wheel_out, picture_out, pointer_out, selection, link, pins };
    static constexpr int go=10, enter=40, escape=41, backspace=42, tab=43, space=44, down=81, up=82;
    GoToViewSettings settings_;
    NodusShellInputV2 before_{};
    std::vector<std::size_t> matches_;
    std::string query_, message_;
    std::optional<FpsDestination> request_;
    std::uint64_t active_{}, frame_{}, retained_{};
    std::size_t selected_{};
    int width_{1280}, height_{720};
    bool connected_{}, open_{}, objects_{}, dirty_{}, release_{};

    void release_picture(std::uint64_t& frame) {
        if (frame) nodus_tensor_destroy(frame);
        frame=0;
    }
    void filter() {
        matches_.clear();
        for (std::size_t i=0; i<settings_.names.size(); ++i) {
            if ((settings_.addresses[i][1]>=0)!=objects_) continue;
            std::string label=settings_.names[i];
            for (auto& c:label) if (c>='A' && c<='Z') c=char(c-'A'+'a');
            if (label.find(query_)!=std::string::npos) matches_.push_back(i);
        }
        selected_=0;
        dirty_=true;
    }
    static bool held(const NodusShellInputV2& event,int key) {
        return (event.devices.keys[key/64]>>(key%64))&1u;
    }
    void handle(const NodusShellInputV2& event) {
        const auto press=[&](int key) { return held(event,key) && !held(before_,key); };
        if (press(go) && !open_) {
            open_=true;
            query_.clear();
            filter();
            release_=true;
            return;
        }
        if (!open_) return;
        if (press(escape)) { open_=false; return; }
        if (press(tab)) { objects_=!objects_; query_.clear(); filter(); }
        if (press(down) && selected_+1<matches_.size()) { ++selected_; dirty_=true; }
        if (press(up) && selected_) { --selected_; dirty_=true; }
        if (press(enter) && connected_ && !active_ && selected_<matches_.size()) {
            const auto& target=settings_.addresses[matches_[selected_]];
            const auto now=std::chrono::steady_clock::now().time_since_epoch();
            const auto ticket=std::uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(now).count());
            request_=FpsDestination{ticket,target[0],target[1]};
            active_=ticket;
            message_="Travelling to "+settings_.names[matches_[selected_]];
            open_=false;
        }
        if (press(backspace) && !query_.empty()) { query_.pop_back(); filter(); }
        if (query_.size()<48) {
            for (int key=4;key<=29;++key) if (press(key)) { query_+=char('a'+key-4); filter(); }
            for (int key=30;key<=39;++key) if (press(key)) { query_+=char('0'+(key-29)%10); filter(); }
            if (press(space)) { query_+=' '; filter(); }
        }
    }
    std::uint64_t draw() const {
        PixelCanvas c(width_,height_);
        constexpr PixelColor bg{12,20,24}, panel{26,44,52}, text{226,236,233}, accent{105,217,208};
        c.clear(bg);
        c.text(24,18,"GO TO",3,accent);
        c.text(24,62,objects_?"Objects  |  Tab: map nodes":"Map nodes  |  Tab: objects",2,text);
        c.text(24,88,"Type to filter: "+query_,2,text);
        const std::size_t rows=std::size_t(std::max(1,(height_-178)/26));
        const std::size_t first=selected_>=rows?selected_-rows+1:0;
        for (std::size_t i=first; i<matches_.size() && i-first<rows; ++i) {
            const float y=122.f+26.f*float(i-first);
            if (i==selected_) c.box(16,y-4,float(width_-32),24,panel);
            auto label=settings_.names[matches_[i]];
            while (!label.empty() && PixelCanvas::text_width(label)*2>width_-54) label.pop_back();
            c.text(24,y,label,2,i==selected_?accent:text);
        }
        c.text(24,float(height_-46),connected_?(matches_.empty()?"No matching destinations":message_):"Go To machine link unavailable",1.5f,accent);
        c.text(24,float(height_-24),"Up / Down: select    Enter: go    Esc: close",1.5f,text);
        return c.frame();
    }

public:
    ~GoToView() override { shutdown(); }
    const char* id_cstr() const noexcept override { return "go_to_view"; }
    const char* name_cstr() const noexcept override { return "Go To controls"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override { release_picture(frame_); release_picture(retained_); }
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override {return settings_.serialize(out);}
    bool deserialize(InputArchive& in) override {return settings_.deserialize(in);}
    int32_t row_port_count() const override { return pins; }
    ToolRowPort row_port(int32_t pin) const override {
        static constexpr const char* names[pins]{"input","info","wheel","picture","pointer","status",
            "input out","info out","wheel out","picture out","pointer out","select","link"};
        static constexpr std::uint32_t sizes[pins]{sizeof(NodusShellInputV2),sizeof(NodusShellDisplayInfo),8,8,
            sizeof(NodusShellPointer),sizeof(JourneyResult),sizeof(NodusShellInputV2),sizeof(NodusShellDisplayInfo),
            8,8,sizeof(NodusShellPointer),sizeof(FpsDestination),4};
        if (pin<0 || pin>=pins) return {};
        const bool out=pin>=input_out && pin<=selection;
        return {out?ToolPortKind::Return:ToolPortKind::Argument,out?1.f:0.f,
            .10f+.12f*float(out?pin-input_out:pin==link?6:pin),names[pin],sizes[pin]};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if (!context.row_ports) return;
        const auto& p=*context.row_ports;
        const auto can=[&](int pin) {return p.can_publish(p.host,pin,1)!=0;};
        const auto take=[&](int pin,auto& record) {
            std::size_t bytes{};
            return p.consume(p.host,pin,&record,sizeof(record),&bytes) && bytes==sizeof(record);
        };
        const auto put=[&](int pin,const auto& record) {
            return can(pin) && p.publish(p.host,pin,&record,sizeof(record));
        };
        for (std::int32_t up_now{};take(link,up_now);) {
            connected_=up_now!=0;
            if (!connected_) { active_=0; request_.reset(); message_.clear(); }
            dirty_=true;
        }
        for (JourneyResult result{};take(reply,result);) if (result.ticket==active_) {
            active_=0;
            message_=result.status?"Arrived":result.action==JourneyAction::cancelled?"Travel cancelled":"Route blocked";
            dirty_=true;
        }
        for (NodusShellDisplayInfo i{};can(info_out) && take(info,i);) {
            const auto w=std::clamp(i.width,320u,3840u),h=std::clamp(i.height,240u,2160u);
            if (int(w)!=width_ || int(h)!=height_) { width_=int(w); height_=int(h); dirty_=true; }
            put(info_out,i);
        }
        for (NodusShellInputV2 event{};!release_ && can(input_out) && take(input,event);) {
            const bool was_open=open_;
            handle(event);
            before_=event;
            if (!open_ && !was_open) put(input_out,event);
        }
        if (release_) {
            NodusShellInputV2 still{};
            still.devices.mouse_captured=before_.devices.mouse_captured;
            if (put(input_out,still)) release_=false;
        }
        for (double delta{};(open_ || can(wheel_out)) && take(wheel,delta);)
            if (!open_) put(wheel_out,delta);
        for (NodusShellPointer dot{};can(pointer_out) && take(pointer,dot);)
            put(pointer_out,open_?NodusShellPointer{}:dot);
        if (request_ && put(selection,*request_)) request_.reset();
        if (open_) {
            for (std::uint64_t incoming{};take(picture,incoming);) {
                release_picture(retained_);
                retained_=incoming;
            }
            if (dirty_) {
                release_picture(frame_);
                frame_=draw();
                dirty_=false;
            }
            if (frame_ && put(picture_out,frame_)) frame_=0;
        } else {
            release_picture(frame_);
            if (retained_ && put(picture_out,retained_)) retained_=0;
            for (std::uint64_t incoming{};!retained_ && can(picture_out) && take(picture,incoming);)
                if (!put(picture_out,incoming)) { retained_=incoming; break; }
        }
    }
};
}
}
HOUSE_ROW_PLUGIN(new studio::machines::GoToView)
