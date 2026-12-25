// The head's work view (work_view.h). It stands between the shell's ports and the wires to the house: closed, everything
// passes through; open, the shell's input is this row's, its picture takes the camera's place, and the house is sent only
// the turn and the use of a clicked control. Machine code: compiled with STUDIO_MACHINE_ROW.
#include "machine_signals.h"
#include "nodus_shell_contract.h"
#include "pixel_canvas.h"
#include "pixel_frame.h"
#include "work_view.h"

#include "tool_api.h"

#include <chrono>
#include <deque>

namespace studio::machines {
namespace {

class WorkView final : public ITool {
    using Clock = std::chrono::steady_clock;
public:
    enum Pin { in_input, in_info, in_wheel, in_picture, in_pointer, in_aim, out_input, out_info, out_wheel, out_picture, out_pointer, out_ask, in_print, pins };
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
                                                 "info to house", "wheel to house", "picture out", "pointer out", "asked from", "prints"};
        static constexpr int sizes[pins]{sizeof(NodusShellInputV2), sizeof(NodusShellDisplayInfo), 8, 8, sizeof(NodusShellPointer), sizeof(InventoryPickupRay),
                                         sizeof(NodusShellInputV2), sizeof(NodusShellDisplayInfo), 8, 8, sizeof(NodusShellPointer), sizeof(PhotoAsk), sizeof(PhotoPrint)};
        if (pin < 0 || pin >= pins) return {};
        const bool out = pin >= out_input && pin <= out_ask;
        return {out ? ToolPortKind::Return : ToolPortKind::Argument, out ? 1.f : 0.f, .08f + .13f * float(out ? pin - out_input : pin == in_print ? 6 : pin), names[pin], std::uint32_t(sizes[pin])};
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
            if (!open_) put(out_input, input);
        }
        double turned = 0;
        while ((open_ || can(out_wheel)) && take(in_wheel, turned)) { if (open_) scroll(-turned * 120); else put(out_wheel, turned); }
        NodusShellPointer dot{};
        while (can(out_pointer) && take(in_pointer, dot)) put(out_pointer, open_ ? NodusShellPointer{} : dot);
        for (PhotoPrint print{}; take(in_print, print);) receive(print);
        std::uint64_t handle = 0;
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
        PixelCanvas shown;                            // at the size it has here
        double top{};
        std::vector<Mark> marks;
    };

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
    void shut() { open_ = false; asking_ = false; sheets_.clear(); target_ = nullptr; hover_ = nullptr; scroll_ = tall_ = 0; stage_ = 0; }
    void receive(const PhotoPrint& print) {
        const bool wanted = open_ && !asking_ && owed_ == 1;   // not what was asked for before it was shut and opened again
        if (!print.image) {
            if (owed_) --owed_;
            if (wanted) say(sheets_.empty() ? "Nothing in front of you has been photographed. Stand before a rack, closer than 2.5 m." : "Wheel scrolls; click a control to use it");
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
                for (const auto& c : s_.controls) if (const auto at = work_box(print, s.width, s.height, c)) s.marks.push_back({&c, *at});
                sheets_.push_back(std::move(s));
                fit_ = true;
            }
        }
        nodus_tensor_destroy(print.image);
    }
    void scroll(double by) {
        const double to = std::clamp(scroll_ + by, 0., std::max(0., tall_ - (height_ - bar)));
        if (to != scroll_) { scroll_ = to; dirty_ = true; point(); }
    }
    // The control under the pointer: the smallest whose box holds it, a small one having a little room around it.
    void point() {
        const Mark* now = nullptr;
        double least = 1e30;
        if (y_ >= bar)
            for (const auto& s : sheets_) {
                const double w = s.shown.width, h = s.shown.height, px = x_ - (width_ - w) / 2, py = y_ - bar + scroll_ - s.top;
                for (const auto& m : s.marks) {
                    const double hw = std::max(9., m.at.w * w), hh = std::max(9., m.at.h * h);
                    if (std::abs(px - m.at.x * w) <= hw && std::abs(py - m.at.y * h) <= hh && hw * hh < least) { least = hw * hh; now = &m; }
                }
            }
        if (now != hover_) { hover_ = now; dirty_ = true; }
    }
    void hand(const NodusShellInputV2& input) {
        if (input.devices.mouse_dx != 0 || input.devices.mouse_dy != 0) {
            x_ = std::clamp(x_ + input.devices.mouse_dx, 0., double(width_ - 1));
            y_ = std::clamp(y_ + input.devices.mouse_dy, 0., double(height_ - 1));
            dirty_ = true;
            point();
        }
        if (input.mouse_presses[0] && hover_ && !target_) {
            target_ = hover_->control;
            stage_ = 0; asked_ = 0;
            began_ = Clock::now();
            say("Turning to " + target_->label);
        }
    }
    // Turn until the house says the player looks at it, then the use key, down and up.
    void use() {
        if (!target_ || let_go_ || !can(out_input)) return;
        NodusShellInputV2 out{};
        out.devices.mouse_captured = 1;
        if (stage_ == 1) { put(out_input, out); say("Used " + target_->label); target_ = nullptr; return; }
        const auto off = turn_to(aim_.eye, aim_.direction, target_->center);
        if (std::abs(off[0]) < settled && std::abs(off[1]) < settled) {
            out.devices.keys[signals::key_e >> 6] |= std::uint64_t(1) << (signals::key_e & 63);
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
            tall_ = 0;
            for (auto& s : sheets_) {
                const int sw = std::min(w - 24, 1100), sh = std::max(1, int(std::lround(double(sw) * s.height / s.width)));
                if (s.shown.width != sw) { s.shown = PixelCanvas(sw, sh); s.shown.picture(s.rgba.data(), s.width, s.height, 0, 0, float(sw), float(sh)); }
                s.top = tall_;
                tall_ += sh + 6;
            }
            fit_ = false;
            scroll_ = std::clamp(scroll_, 0., std::max(0., tall_ - (h - bar)));
            hover_ = nullptr;
            point();
        }
        PixelCanvas c(w, h);
        c.clear({11, 16, 19, 255});
        for (const auto& s : sheets_) {
            const int left = (w - s.shown.width) / 2, top = bar + int(std::lround(s.top - scroll_));
            for (int y = std::max(0, bar - top); y < s.shown.height && top + y < h; ++y)
                std::copy_n(&s.shown.rgba[std::size_t(y) * std::size_t(s.shown.width) * 4], std::size_t(s.shown.width) * 4, &c.rgba[(std::size_t(top + y) * std::size_t(w) + std::size_t(left)) * 4]);
        }
        const PixelColor gold{230, 186, 115, 255}, pale{214, 226, 224, 255}, dark{16, 22, 27, 255};
        for (const auto& s : sheets_)
            for (const auto& m : s.marks) {
                if (&m != hover_) continue;
                const float sw = float(s.shown.width), sh = float(s.shown.height), x = float(w - s.shown.width) / 2 + float(m.at.x) * sw, y = float(bar + s.top - scroll_) + float(m.at.y) * sh,
                            hw = std::max(9.f, float(m.at.w) * sw), hh = std::max(9.f, float(m.at.h) * sh);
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
        if (tall_ > h - bar) {
            const float room = float(h - bar), size = std::max(24.f, room * room / float(tall_));
            c.box(float(w) - 7, float(bar) + (room - size) * float(scroll_ / (tall_ - room)), 5, size, gold);
        }
        for (int i = 0; i < 16; ++i) c.line(float(x_), float(y_) + float(i), float(x_) + float(std::min(i, 16 - i) * 2 / 3 + i / 4), float(y_) + float(i), i < 14 ? pale : dark);
        dirty_ = false;
        return c.frame();
    }

    WorkViewSettings s_;
    const ToolRowPortAccess* port_{};
    bool open_{}, dirty_{}, fit_{}, seen_{}, asking_{}, let_go_{};
    int width_{1280}, height_{720}, owed_{}, stage_{};
    double x_{}, y_{}, scroll_{}, tall_{};
    InventoryPickupRay aim_{};
    std::uint64_t looks_{}, asked_{}, frame_{};
    PhotoAsk ask_{};
    NodusShellInputV2 before_{};
    std::deque<Sheet> sheets_;                        // a mark's address stays good while others are added
    const Mark* hover_{};
    const WorkControl* target_{};
    Clock::time_point began_{};
    std::string note_;
};

}  // namespace

ITool* make_work_view() { return new WorkView(); }

}  // namespace studio::machines
