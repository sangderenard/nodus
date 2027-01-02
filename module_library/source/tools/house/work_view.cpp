// The head's work view (work_view.h). It stands between the shell's ports and the wires to the house: closed, everything
// passes through; open, its picture takes the camera's place, and only the selected control's gesture goes to the house.
// Machine code: compiled with STUDIO_MACHINE_ROW.
#include "machine_signals.h"
#include "nodus_shell_contract.h"
#include "pixel_canvas.h"
#include "pixel_frame.h"
#include "work_view.h"
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <sstream>

#include "tool_api.h"

#include <chrono>
#include <deque>
#include <map>

namespace studio::machines {
namespace {

class WorkView final : public ITool {
    using Clock = std::chrono::steady_clock;
public:
    enum Pin { in_input, in_info, in_wheel, in_picture, in_pointer, in_aim, out_input, out_info, out_wheel, out_picture, out_pointer, out_ask, in_print, in_readout, out_control, in_patch, in_pose, pins };
    ~WorkView() override { shut(); if (frame_) nodus_tensor_destroy(frame_); }
    const char* id_cstr() const noexcept override { return "work_view"; }
    const char* name_cstr() const noexcept override { return "Work view"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override { return s_.deserialize(in); }
    int32_t row_port_count() const override { return pins; }
    ToolRowPort row_port(int32_t pin) const override {
        static constexpr const char* names[pins]{"input", "display info", "wheel", "picture", "pointer", "control aim", "input to house",
                                                 "info to house", "wheel to house", "picture out", "pointer out", "asked from", "prints", "live readout", "photo controls", "pose patches", "equipment pose"};
        static constexpr int sizes[pins]{sizeof(NodusShellInputV2), sizeof(NodusShellDisplayInfo), 8, 8, sizeof(NodusShellPointer), sizeof(InventoryPickupRay),
                                         sizeof(NodusShellInputV2), sizeof(NodusShellDisplayInfo), 8, 8, sizeof(NodusShellPointer), sizeof(PhotoAsk), sizeof(PhotoWorkPrint), 8, sizeof(PhotoControlUse), sizeof(PhotoPatch), sizeof(PhotoVisualState)};
        if (pin < 0 || pin >= pins) return {};
        const bool out = (pin >= out_input && pin <= out_ask) || pin == out_control;
        return {out ? ToolPortKind::Return : ToolPortKind::Argument, out ? 1.f : 0.f,
                .08f + .12f * float(out ? pin - out_input : pin >= in_print ? 6 + pin - in_print : pin),
                names[pin], std::uint32_t(sizes[pin])};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        port_ = context.row_ports;
        // What passes through waits in its own queue while the other side is full.
        NodusShellDisplayInfo info{};
        while (can(out_info) && take(in_info, info)) {
            if (int(info.width) != width_ || int(info.height) != height_) { width_ = int(info.width); height_ = int(info.height); fit_ = dirty_ = true; }
            put(out_info, info);
        }
        InventoryPickupRay ray{};
        while (take(in_aim, ray)) { aim_ = ray; seen_ = true; ++looks_; }
        NodusShellInputV2 input{};
        while (can(out_input) && take(in_input, input)) {
            if (held(input, key_v) && !held(before_, key_v)) { if (open_) shut(); else open(); }
            else if (open_) hand(input);
            before_ = input;
            if (!open_) {
                // The work view owns V through release. Sending the close
                // press (or a held repeat) also toggles the camera finder.
                input.devices.keys[key_v/64] &= ~(std::uint64_t{1} << (key_v%64));
                put(out_input, input);
            }
        }
        double turned = 0;
        while ((open_ || can(out_wheel)) && take(in_wheel, turned)) { if (open_) zoom(turned); else put(out_wheel, turned); }
        NodusShellPointer dot{};
        while (can(out_pointer) && take(in_pointer, dot)) put(out_pointer, open_ ? NodusShellPointer{} : dot);
        for (PhotoWorkPrint print{}; take(in_print, print);) receive(print);
        for (PhotoPatch patch{}; take(in_patch, patch);) receive_patch(patch);
        for (PhotoVisualState pose{}; take(in_pose, pose);) {
            pose.layer.back()=0;
            if (!pose.layer[0]) continue;
            const auto at=keys_.find(pose.layer.data());
            if (at==keys_.end() || at->second!=pose.key) {
                if (std::getenv("NODUS_HOUSE_PHOTO_TRACE"))
                    std::fprintf(stderr,"[V return] %s key %d\n",pose.layer.data(),pose.key);
                keys_.insert_or_assign(pose.layer.data(),pose.key);
                dirty_=true;
            }
        }
        std::uint64_t handle = 0;
        if (s_.readout) {
            std::uint64_t latest = 0;
            while (take(in_readout, handle)) {
                if (latest) nodus_tensor_destroy(latest);
                latest = handle;
            }
            if (latest) {
                if (open_) read_display(latest);
                nodus_tensor_destroy(latest);
            }
        }
        while ((open_ || can(out_picture)) && take(in_picture, handle)) { if (open_) nodus_tensor_destroy(handle); else put(out_picture, handle); }
        if (asking_ && put(out_ask, ask_)) { asking_ = false; ++owed_; }
        if (!open_) return;
        if (let_go_) {
            NodusShellInputV2 still{};
            still.devices.mouse_captured = 1;
            if (put(out_input, still)) let_go_ = false;
        }
        use();
        if (frame_ && put(out_picture, frame_)) frame_ = 0;
        if (!frame_ && (dirty_ || fit_)) { frame_ = compose(); if (frame_ && put(out_picture, frame_)) frame_ = 0; }
    }

private:
    static constexpr int key_v = 25;                  // USB usage, as the other keys (machine_signals.h)
    static constexpr int bar = 34;
    static constexpr double settled = .004;           // radians off the control's middle that is on it
    struct Mark { const WorkControl* control; WorkBox at; };
    struct Sheet {
        PhotoPrint print;
        int width{}, height{};
        std::vector<std::uint8_t> rgba;               // as photographed
        double top{};
        std::vector<Mark> marks;
        std::optional<WorkBox> readout;
    };
    struct Placement { double x, y, w, h; };
    struct Patch { int x{}, y{}, width{}, height{}; std::vector<std::uint8_t> rgba; };
    using Layers = std::map<std::pair<std::string, int>, Patch>;

    template<class T> bool take(int pin, T& v) { std::size_t n = 0; return port_->consume(port_->host, pin, &v, sizeof(v), &n) && n == sizeof(v); }
    template<class T> bool put(int pin, const T& v) { return can(pin) && port_->publish(port_->host, pin, &v, sizeof(v)) != 0; }
    bool can(int pin) const { return port_->can_publish(port_->host, pin, 1) != 0; }
    static bool held(const NodusShellInputV2& i, int code) { return ((i.devices.keys[code >> 6] >> (code & 63)) & 1u) != 0; }
    void say(std::string text) { if (text != note_) { note_ = std::move(text); dirty_ = true; } }

    void open() {
        open_ = dirty_ = true;
        let_go_ = true;                               // whatever was held down
        x_ = width_ / 2.; y_ = height_ / 2.;
        if (!seen_) { say("The house has not said where you stand yet"); return; }
        ask_ = {aim_.eye, aim_.direction};
        asking_ = true;
        say("Looking for pictures of what is in front of you...");
    }
    void shut() {
        open_ = asking_ = panning_ = primary_ = false;
        sheets_.clear();
        target_ = nullptr;
        hover_ = nullptr;
        pan_x_ = pan_y_ = tall_ = drag_x_ = drag_y_ = 0;
        scale_ = 1.;
        stage_ = 0;
        display_.clear();
        patches_.clear();
    }
    void receive_patch(PhotoPatch& patch) {
        if (!patch.image) return;
        patch.photo.back()=patch.side.back()=patch.layer.back()=0;
        NodusTensorDesc d{};
        if (open_ && !asking_ && patch.photo[0] && patch.layer[0] &&
            nodus_tensor_describe(patch.image,&d)==NODUS_OK && d.dtype==NODUS_DTYPE_U8 && d.rank==3 &&
            d.shape[2]==3 && d.shape[0]<=photo_largest && d.shape[1]<=photo_largest) {
            std::vector<std::uint8_t> rgb(std::size_t(d.total_bytes));
            if (nodus_tensor_read(patch.image,0,rgb.data(),rgb.size())==std::int64_t(rgb.size())) {
                Patch image{patch.x,patch.y,int(d.shape[1]),int(d.shape[0]),{}};
                image.rgba.resize(rgb.size()/3*4,255);
                for (std::size_t i=0;i<rgb.size()/3;++i) std::copy_n(&rgb[3*i],3,&image.rgba[4*i]);
                patches_[photo_file_name(patch.photo.data(),patch.side.data())].insert_or_assign(
                    std::pair{std::string(patch.layer.data()),patch.key},std::move(image));
                dirty_=true;
            }
        }
        nodus_tensor_destroy(patch.image);
    }
    void read_display(std::uint64_t image) {
        NodusTensorDesc d{};
        if (nodus_tensor_describe(image, &d) != NODUS_OK || d.dtype != NODUS_DTYPE_U8 ||
            d.rank != 3 || d.shape[2] != 4 || !d.shape[0] || !d.shape[1] || d.shape[0] > 4096 || d.shape[1] > 4096) return;
        display_.resize(std::size_t(d.total_bytes));
        if (nodus_tensor_read(image, 0, display_.data(), display_.size()) != std::int64_t(display_.size())) {
            display_.clear();
            return;
        }
        display_w_ = int(d.shape[1]);
        display_h_ = int(d.shape[0]);
        dirty_ = true;
    }
    void receive(const PhotoWorkPrint& bundle) {
        const auto& print = bundle.photo;
        const bool wanted = open_ && !asking_ && owed_ == 1;   // not what was asked for before it was shut and opened again
        if (!print.image) {
            if (owed_) --owed_;
            if (wanted) say(sheets_.empty() ? "Nothing in front of you has been photographed. Stand before a rack, closer than 2.5 m." : "Drag to pan. Wheel to zoom. Use controls on the photo.");
            return;
        }
        NodusTensorDesc d{};
        if (wanted && nodus_tensor_describe(print.image, &d) == NODUS_OK && d.dtype == NODUS_DTYPE_U8 && d.rank == 3 && d.shape[2] == 3) {
            std::vector<std::uint8_t> rgb(std::size_t(d.total_bytes));
            if (nodus_tensor_read(print.image, 0, rgb.data(), rgb.size()) == std::int64_t(rgb.size())) {
                Sheet s;
                s.print = print;
                s.height = int(d.shape[0]); s.width = int(d.shape[1]);
                s.rgba.resize(rgb.size() / 3 * 4);
                for (std::size_t i = 0, n = rgb.size() / 3; i < n; ++i) { std::copy_n(&rgb[i * 3], 3, &s.rgba[i * 4]); s.rgba[i * 4 + 3] = 255; }
                if (bundle.control_map) {
                    NodusTensorDesc map{};
                    if (nodus_tensor_describe(bundle.control_map, &map) == NODUS_OK && map.total_bytes <= 64 * 1024) {
                        std::string text(std::size_t(map.total_bytes), '\0');
                        if (nodus_tensor_read(bundle.control_map, 0, text.data(), text.size()) == std::int64_t(text.size())) {
                            std::istringstream records(text);
                            std::string version;
                            if (records >> version && version == "v1") {
                                std::string identity;
                                for (WorkBox box{}; records >> std::quoted(identity) >> box.x >> box.y >> box.w >> box.h;) {
                                    const auto control = std::ranges::find(s_.controls, identity, &WorkControl::identity);
                                    if (control != s_.controls.end() && box.x >= 0. && box.x <= 1. && box.y >= 0. && box.y <= 1. &&
                                        box.w > 0. && box.w <= 1. && box.h > 0. && box.h <= 1.) s.marks.push_back({&*control, box});
                                }
                            }
                        }
                    }
                } else {
                    for (const auto& c : s_.controls) if (const auto at = work_box(print, s.width, s.height, c)) s.marks.push_back({&c, *at});
                }
                if (s_.readout) s.readout = work_box(print, s.width, s.height, *s_.readout);
                sheets_.push_back(std::move(s));
                fit_ = true;
            }
        }
        nodus_tensor_destroy(print.image);
        if (bundle.control_map) nodus_tensor_destroy(bundle.control_map);
    }
    Placement placement(const Sheet& s) const {
        const double w = base_width_ * scale_;
        return {(width_ - w) / 2. + pan_x_, bar + s.top * scale_ + pan_y_, w, w * s.height / s.width};
    }
    void clamp_pan() {
        const auto horizontal = std::max(0., (base_width_ * scale_ - width_) / 2.);
        pan_x_ = std::clamp(pan_x_, -horizontal, horizontal);
        pan_y_ = std::clamp(pan_y_, std::min(0., height_ - bar - tall_ * scale_), 0.);
    }
    void zoom(double steps) {
        if (target_ || !std::isfinite(steps) || steps == 0.) return;
        const auto next = std::clamp(scale_ * std::pow(1.2, std::clamp(steps, -10., 10.)), .5, 8.);
        const auto ratio = next / scale_;
        pan_x_ = x_ - width_ / 2. - (x_ - width_ / 2. - pan_x_) * ratio;
        pan_y_ = y_ - bar - (y_ - bar - pan_y_) * ratio;
        scale_ = next;
        clamp_pan();
        dirty_ = true;
        point();
    }
    // The control under the pointer: the smallest whose box holds it, a small one having a little room around it.
    void point() {
        const Mark* now = nullptr;
        double least = 1e30, nearest = 1e30;
        if (y_ >= bar)
            for (const auto& s : sheets_) {
                const auto [left, top, w, h] = placement(s);
                const double px = x_ - left, py = y_ - top;
                if (px < 0. || py < 0. || px >= w || py >= h) continue;
                for (const auto& m : s.marks) {
                    const double hw = std::max(9., m.at.w * w), hh = std::max(9., m.at.h * h);
                    const double dx = px - m.at.x * w, dy = py - m.at.y * h;
                    if (std::abs(dx) > hw || std::abs(dy) > hh) continue;
                    const double area = hw * hh, distance = dx*dx + dy*dy;
                    if (area < least || (area == least && distance < nearest)) {
                        least = area; nearest = distance; now = &m;
                    }
                }
            }
        if (now != hover_) { hover_ = now; dirty_ = true; }
    }
    void hand(const NodusShellInputV2& input) {
        const auto south = [](const auto& pad) {
            return pad.present != 0. && pad.buttons >= 1. && pad.buttons < 4294967296. &&
                   (std::uint32_t(pad.buttons) & (1u << signals::pad_button_south));
        };
        const auto& pad = input.devices.pads[0];
        const bool pad_held = south(pad);
        const bool press = input.mouse_presses[0] || (pad_held && !south(before_.devices.pads[0]));
        primary_ = input.devices.mouse_captured == nodus::shell::captured_with_primary || pad_held;
        // A fast drag can start and finish between samples. Its press and
        // motion still belong to the photo when the pointer began off a control.
        const bool pan = panning_ || (press && !target_ && !hover_);
        panning_ = pan && primary_;
        const auto stick = [](double axis) { return std::abs(axis) < .15 ? 0. : std::clamp(axis, -1., 1.) * 12.; };
        const auto dx = input.devices.mouse_dx + (pad.present ? stick(pad.right_x) : 0.);
        const auto dy = input.devices.mouse_dy + (pad.present ? stick(pad.right_y) : 0.);
        if (std::isfinite(dx) && std::isfinite(dy) && (dx != 0 || dy != 0)) {
            if (target_ && target_->drag) {
                drag_x_ = std::clamp(drag_x_ + dx, -768., 768.);
                drag_y_ = std::clamp(drag_y_ + dy, -768., 768.);
            } else if (pan) {
                pan_x_ += dx;
                pan_y_ += dy;
                clamp_pan();
            } else {
                x_ = std::clamp(x_ + dx, 0., double(width_ - 1));
                y_ = std::clamp(y_ + dy, 0., double(height_ - 1));
            }
            dirty_ = true;
            point();
        }
        if (!press || target_ || pan || !hover_) return;
        target_ = hover_->control;
        stage_ = 0; asked_ = 0;
        drag_x_ = drag_y_ = 0.;
        began_ = Clock::now();
        say("Turning to " + target_->label);
    }
    // Use the same held gesture that the Automator receives from the head in 3D.
    void use() {
        if (!target_ || let_go_ || !can(out_input)) return;
        if (!target_->identity.empty() && port_->connected && port_->connected(port_->host, out_control)) {
            PhotoControlUse message;
            if (target_->identity.size() >= message.identity.size()) { target_ = nullptr; return; }
            std::copy(target_->identity.begin(), target_->identity.end(), message.identity.begin());
            const bool holding = target_->drag && primary_;
            const auto motion = std::abs(drag_y_) >= std::abs(drag_x_) ? -drag_y_ : drag_x_;
            message.steps = target_->drag ? std::int32_t(motion / 6.) : 0;
            if (!message.steps && holding) return;
            if (message.steps || !stage_) {
                if (!can(out_control) || !put(out_control, message)) return;
                stage_ = 1;
                drag_x_ = drag_y_ = 0.;
            }
            if (!holding) { say(target_->label); target_ = nullptr; }
            return;
        }
        NodusShellInputV2 out{};
        out.devices.mouse_captured = 1;
        constexpr auto use_key = std::uint64_t(1) << (signals::key_e & 63);
        if (stage_ == 1) {
            const bool dragging = target_->drag && primary_;
            if (dragging) out.devices.keys[signals::key_e >> 6] |= use_key;
            if (target_->drag) { out.devices.mouse_dx = drag_x_; out.devices.mouse_dy = drag_y_; }
            if (!put(out_input, out)) return;
            drag_x_ = drag_y_ = 0.;
            if (!dragging) { say(target_->label); target_ = nullptr; }
            return;
        }
        const auto off = turn_to(aim_.eye, aim_.direction, target_->center);
        if (std::abs(off[0]) < settled && std::abs(off[1]) < settled) {
            out.devices.keys[signals::key_e >> 6] |= use_key;
            if (put(out_input, out)) stage_ = 1;
            return;
        }
        if (std::chrono::duration<double>(Clock::now() - began_).count() > 3) { say("Could not turn to " + target_->label); target_ = nullptr; return; }
        if (asked_ == looks_ + 1) return;             // the last turn has not shown yet
        out.devices.mouse_dx = off[0] / s_.sensitivity;
        out.devices.mouse_dy = off[1] / s_.sensitivity;
        if (put(out_input, out)) asked_ = looks_ + 1;
    }

    std::uint64_t compose() {
        const int w = std::clamp(width_, 320, 3840), h = std::clamp(height_, 240, 2160);
        if (fit_) {
            base_width_ = std::min(w - 24, 1100);
            if (sheets_.size() == 1) {
                const auto& s = sheets_.front();
                base_width_ = std::min(base_width_, double(h - bar) * s.width / s.height);
            }
            tall_ = 0;
            for (auto& s : sheets_) {
                s.top = tall_;
                tall_ += base_width_ * s.height / s.width + 6.;
            }
            fit_ = false;
            clamp_pan();
            hover_ = nullptr;
            point();
        }
        PixelCanvas c(w, h);
        c.clear({11, 16, 19, 255});
        for (const auto& s : sheets_) {
            const auto [left, top, sw, sh] = placement(s);
            c.picture(s.rgba.data(), s.width, s.height, float(left), float(top), float(sw), float(sh));
            if (const auto layers=patches_.find(photo_file_name(s.print.name.data(),s.print.side.data())); layers!=patches_.end())
                for (const auto& [name, key] : keys_) {
                    const auto at=layers->second.find({name,key});
                    if (at==layers->second.end()) continue;
                    const auto& p=at->second;
                    c.picture(p.rgba.data(),p.width,p.height,float(left+p.x*sw/s.width),float(top+p.y*sh/s.height),
                              float(p.width*sw/s.width),float(p.height*sh/s.height));
                }
            if (s.readout && !display_.empty()) {
                const auto [x, y, half_w, half_h] = *s.readout;
                c.picture(display_.data(), display_w_, display_h_, float(left + (x - half_w) * sw),
                          float(top + (y - half_h) * sh), float(2. * half_w * sw), float(2. * half_h * sh), true);
            }
        }
        const PixelColor gold{230, 186, 115, 255}, pale{214, 226, 224, 255}, dark{16, 22, 27, 255};
        for (const auto& s : sheets_)
            for (const auto& m : s.marks) {
                if (&m != hover_) continue;
                const auto [left, top, sw, sh] = placement(s);
                const float x = float(left + m.at.x * sw), y = float(top + m.at.y * sh),
                            hw = std::max(9.f, float(m.at.w * sw)), hh = std::max(9.f, float(m.at.h * sh));
                for (const float t : {0.f, 1.f}) {
                    c.line(x - hw - t, y - hh - t, x + hw + t, y - hh - t, gold); c.line(x - hw - t, y + hh + t, x + hw + t, y + hh + t, gold);
                    c.line(x - hw - t, y - hh - t, x - hw - t, y + hh + t, gold); c.line(x + hw + t, y - hh - t, x + hw + t, y + hh + t, gold);
                }
                const float tw = PixelCanvas::text_width(m.control->label) * 2, tx = std::clamp(x - tw / 2, 6.f, std::max(6.f, float(w) - tw - 6)), ty = std::max(float(bar) + 4, y - hh - 28);
                c.box(tx - 6, ty - 4, tw + 12, 24, dark);
                c.text(tx, ty, m.control->label, 2, pale);
            }
        c.box(0, 0, float(w), float(bar), dark);
        c.text(10, 9, note_, 2, pale);
        c.text(float(w) - PixelCanvas::text_width("V closes") * 2 - 10, 9, "V closes", 2, gold);
        for (int i = 0; i < 16; ++i) c.line(float(x_), float(y_) + float(i), float(x_) + float(std::min(i, 16 - i) * 2 / 3 + i / 4), float(y_) + float(i), i < 14 ? pale : dark);
        dirty_ = false;
        return c.frame();
    }

    WorkViewSettings s_;
    std::map<std::string,Layers> patches_;
    std::map<std::string,int> keys_;
    const ToolRowPortAccess* port_{};
    bool open_{}, dirty_{}, fit_{}, seen_{}, asking_{}, let_go_{}, panning_{}, primary_{};
    int width_{1280}, height_{720}, owed_{}, stage_{};
    double x_{}, y_{}, pan_x_{}, pan_y_{}, tall_{}, scale_{1.}, base_width_{1100.}, drag_x_{}, drag_y_{};
    InventoryPickupRay aim_{};
    std::uint64_t looks_{}, asked_{}, frame_{};
    PhotoAsk ask_{};
    NodusShellInputV2 before_{};
    std::deque<Sheet> sheets_;                        // a mark's address stays good while others are added
    std::vector<std::uint8_t> display_;
    int display_w_{}, display_h_{};
    const Mark* hover_{};
    const WorkControl* target_{};
    Clock::time_point began_{};
    std::string note_;
};

}  // namespace

ITool* make_work_view() { return new WorkView(); }

}  // namespace studio::machines
