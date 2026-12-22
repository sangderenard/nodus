// The Blueprint's display: the old shell's update_blueprint drawn on a PixelCanvas (house/blueprint_display.h).
// Machine code.
#include "blueprint_display.h"

#include "blueprint_rows.h"
#include "pixel_canvas.h"
#include "row_settings.h"
#include "tool_api.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

namespace studio::machines {
namespace {
using V3 = std::array<double,3>;
double dot(const V3& a, const V3& b) { return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; }
V3 minus(const V3& a, const V3& b) { return {a[0]-b[0],a[1]-b[1],a[2]-b[2]}; }

class BlueprintDisplay final : public ITool {
public:
    ~BlueprintDisplay() override { if (pending_) nodus_tensor_destroy(pending_); }
    const char* id_cstr() const noexcept override { return "blueprint_display"; }
    const char* name_cstr() const noexcept override { return "Blueprint display"; }
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        BlueprintDisplaySettings next;
        if (!next.deserialize(in)) return false;
        s_ = std::move(next);
        drawings_loaded_ = false;
        drawings_.clear();
        changed_ = have_status_;
        return true;
    }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 3; }
    ToolRowPort row_port(int32_t pin) const override {
        static constexpr const char* names[]{"status","slide","picture"};
        if (pin < 0 || pin > 2) return {};
        if (pin == 0) return {ToolPortKind::Argument,0.f,.3f,names[0],sizeof(BlueprintStatus)};
        return {pin == 1 ? ToolPortKind::Argument : ToolPortKind::Return,pin == 1 ? 0.f : 1.f,pin == 1 ? .7f : .5f,names[pin],8};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& port = *context.row_ports;
        std::size_t bytes{};
        for (BlueprintStatus status{}; port.consume(port.host,0,&status,sizeof(status),&bytes);) {
            if (bytes != sizeof(status)) continue;
            if (!have_status_ || status.channel != status_.channel || status.reference != status_.reference) changed_ = true;
            status_ = status;
            have_status_ = true;
        }
        for (std::uint64_t handle{}; port.consume(port.host,1,&handle,sizeof(handle),&bytes);) {
            if (bytes != sizeof(handle)) continue;
            std::vector<std::uint8_t> file;
            NodusTensorDesc desc{};
            if (handle && nodus_tensor_describe(handle,&desc) == NODUS_OK && desc.dtype == NODUS_DTYPE_U8 && desc.rank == 1 &&
                desc.shape[0] && desc.shape[0] <= 256ull*1024*1024) {
                file.resize(std::size_t(desc.shape[0]));
                if (nodus_tensor_read(handle,0,file.data(),file.size()) != std::int64_t(file.size())) file.clear();
            }
            if (handle) nodus_tensor_destroy(handle);
            int w{}, h{};
            if (!file.empty() && pixel_bmp(file,slide_,w,h)) {
                slide_w_ = w;
                slide_h_ = h;
                if (have_status_ && status_.channel == 0) changed_ = true;   // a reference card does not show the slide
            }
        }
        // One texture per change of the data, and none before the data of the shown channel is here.
        if (changed_ && ready() && draw()) changed_ = false;
        if (pending_ && port.can_publish(port.host,2,1) && port.publish(port.host,2,&pending_,sizeof(pending_))) pending_ = 0;
    }
private:
    bool ready() const { return have_status_ && (status_.channel == 0 ? !slide_.empty() : !s_.cards.empty()); }
    // The reference library's drawings, read once: the first run is the row's load event.
    void load_drawings() {
        drawings_loaded_ = true;
        for (const auto& card : s_.cards) {
            if (card.drawing.empty() || s_.folder.empty() || drawings_.count(card.drawing)) continue;
            const std::filesystem::path name = std::filesystem::u8path(card.drawing).filename();
            std::ifstream in(std::filesystem::u8path(s_.folder)/name,std::ios::binary);
            const std::vector<std::uint8_t> file((std::istreambuf_iterator<char>(in)),{});
            Drawing d;
            if (pixel_bmp(file,d.rgba,d.w,d.h)) drawings_.emplace(card.drawing,std::move(d));
        }
    }
    bool draw() {
        if (!drawings_loaded_) load_drawings();
        PixelCanvas canvas(s_.width,s_.height);
        const float k = float(s_.width)/3840.f;
        if (status_.channel == 0) {
            canvas.picture(slide_.data(),slide_w_,slide_h_,0.f,0.f,float(s_.width),float(s_.height));
        } else {
            const auto index = std::size_t(std::max<std::int64_t>(0,status_.reference)) % s_.cards.size();
            const auto& card = s_.cards[index];
            constexpr PixelColor paper{225,237,232,255}, ink{25,44,56,255}, white{239,249,246,255};
            canvas.clear(paper);
            canvas.box(0,0,float(s_.width),171*k,{20,58,73,255});
            canvas.text(74*k,55*k,"REFERENCE LIBRARY    "+std::to_string(index+1)+" / "+std::to_string(s_.cards.size()),7*k,white);
            canvas.text(82*k,246*k,card.title,11*k,ink);
            canvas.text(86*k,388*k,card.identity,5*k,ink);
            canvas.text(86*k,500*k,"Room: "+card.room,6*k,ink);
            std::vector<const BlueprintControl*> controls;
            for (const auto& control : s_.controls)
                if (control.owner == card.identity && !control.rear) controls.push_back(&control);
            for (std::size_t j = 0; j < std::min<std::size_t>(card.details.size(),controls.empty() ? 12 : 4); ++j) {
                const auto& detail = card.details[j];
                canvas.text(86*k,float(628+91*j)*k,card.drawing.empty() ? detail : detail.substr(0,56),5*k,ink);
            }
            if (!controls.empty()) {
                const auto& base = *controls.front();
                const auto origin = base.panel_half[0] > 0. ? base.panel_center : base.center;
                double left = -base.panel_half[0], right = base.panel_half[0];
                double bottom = -base.panel_half[1], top = base.panel_half[1];
                for (const auto* control : controls) {
                    const auto center = minus(control->center,origin);
                    const double x = dot(center,base.right), y = dot(center,base.up);
                    left = std::min(left,x-control->half[0]); right = std::max(right,x+control->half[0]);
                    bottom = std::min(bottom,y-control->half[1]); top = std::max(top,y+control->half[1]);
                }
                const auto scale = std::min(1410./std::max(.01,right-left),345./std::max(.01,top-bottom))*k;
                const float x0 = 107*k, y0 = 1100*k;
                canvas.box(x0-20*k,y0-20*k,float((right-left)*scale)+40*k,float((top-bottom)*scale)+40*k,ink);
                for (std::size_t i = 0; i < controls.size(); ++i) {
                    const auto& control = *controls[i];
                    const auto center = minus(control.center,origin);
                    const float x = x0+float((dot(center,base.right)-left-control.half[0])*scale);
                    const float y = y0+float((top-dot(center,base.up)-control.half[1])*scale);
                    canvas.box(x,y,float(2*control.half[0]*scale),float(2*control.half[1]*scale),{93,146,164,255});
                    canvas.text(x+4*k,y+4*k,std::to_string(i+1),4*k,white);
                    if (i < 24) canvas.text(float(90+540*(i/8))*k,float(1510+49*(i%8))*k,
                                            std::to_string(i+1)+"  "+control.label.substr(0,24),4*k,ink);
                }
            }
            if (!card.drawing.empty()) {
                if (const auto drawing = drawings_.find(card.drawing); drawing != drawings_.end()) {
                    const auto& d = drawing->second;
                    canvas.picture(d.rgba.data(),d.w,d.h,1850*k,620*k,1840*k,1840*k*float(d.h)/float(d.w));
                }
            }
            canvas.text(86*k,1960*k,"MAP  /  REFERENCE  /  PREV  /  NEXT",5*k,ink);
        }
        const auto frame = canvas.frame();
        if (!frame) return false;
        if (pending_) nodus_tensor_destroy(pending_);   // the newest picture replaces one still waiting for its wire
        pending_ = frame;
        return true;
    }

    struct Drawing { std::vector<std::uint8_t> rgba; int w{}, h{}; };
    BlueprintDisplaySettings s_;
    BlueprintStatus status_{};
    std::vector<std::uint8_t> slide_;
    int slide_w_{}, slide_h_{};
    std::map<std::string,Drawing> drawings_;
    std::uint64_t pending_{};
    bool have_status_{}, changed_{}, drawings_loaded_{};
};
} // namespace
ITool* make_blueprint_display() { return new BlueprintDisplay; }
} // namespace studio::machines
