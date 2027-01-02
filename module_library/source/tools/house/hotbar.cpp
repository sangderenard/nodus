// The hotbar over the head's picture (hotbar.h). Machine code: compiled with STUDIO_MACHINE_ROW.
#include "hotbar.h"
#include "item_tile.h"
#include "photo_order.h"
#include "pixel_canvas.h"
#include "pixel_frame.h"

#include "tool_api.h"

namespace studio::machines {
namespace {

class Hotbar final : public ITool {
public:
    enum Pin { in_picture, in_slots, in_link, out_picture, out_watched, in_camera, pins };
    const char* id_cstr() const noexcept override { return "hotbar"; }
    const char* name_cstr() const noexcept override { return "Hotbar"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override { strip_ = {}; return s_.deserialize(in); }
    int32_t row_port_count() const override { return pins; }
    ToolRowPort row_port(int32_t pin) const override {
        static constexpr const char* names[pins]{"picture", "slots", "link up", "picture out", "slots watched", "camera menu"};
        static constexpr std::uint32_t sizes[pins]{8, sizeof(HotbarSlots), 4, 8, 8, sizeof(PlayerCameraMenu)};
        if (pin < 0 || pin >= pins) return {};
        const bool out = pin == out_picture || pin == out_watched;
        return {out ? ToolPortKind::Return : ToolPortKind::Argument, out ? 1.f : 0.f,
                pin == in_camera ? .95f : .2f + .3f * float(out ? pin - out_picture : pin), names[pin], sizes[pin]};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        const auto take = [&](int pin, auto& v) { std::size_t n = 0; return ports.consume(ports.host, pin, &v, sizeof(v), &n) && n == sizeof(v); };
        const auto can = [&](int pin) { return ports.can_publish(ports.host, pin, 1) != 0; };
        for (std::int32_t up = 0; take(in_link, up);) { ask_ = up != 0; if (!up) { known_ = false; strip_ = {}; camera_ = {}; } }
        if (ask_ && can(out_watched) && ports.publish(ports.host, out_watched, &s_.actor, sizeof(s_.actor))) ask_ = false;
        for (HotbarSlots s; take(in_slots, s);)
            if (s.actor == s_.actor && (!known_ || !(s == slots_))) { slots_ = s; known_ = true; strip_ = {}; }
        for (PlayerCameraMenu menu; take(in_camera, menu);) camera_ = menu;
        for (std::uint64_t picture = 0; can(out_picture) && take(in_picture, picture);) {
            if (known_) draw_over(picture);
            if (camera_.open || camera_.busy) draw_camera(picture);
            if (!ports.publish(ports.host, out_picture, &picture, sizeof(picture))) nodus_tensor_destroy(picture);
        }
    }

private:
    void draw_camera(std::uint64_t picture) const {
        if (!pixel_frame_valid(picture)) return;
        NodusTensorDesc d{};
        nodus_tensor_describe(picture, &d);
        const int w = int(d.shape[1]), h = int(d.shape[0]);
        if (w < 330 || h < 125) return;
        const PixelColor dark{14, 22, 27, 255}, gold{230, 186, 115, 255}, pale{214, 226, 224, 255};
        PixelCanvas menu(304, camera_.open ? 102 : 32);
        menu.clear(dark);
        menu.text(12, 9, camera_.busy ? "Camera exposure in progress" : camera_.studio_phong ? "Studio Phong" : "Spectral camera", 2.f, gold);
        if (camera_.open) {
            menu.text(12, 32, camera_.studio_phong ? "-  Standard  768" : "-  Standard  768 / 45 s", 2.f, camera_.quality == 1 ? gold : pale);
            menu.text(12, 50, camera_.studio_phong ? "=  Detail   1024" : "=  Detail   1024 / 90 s", 2.f, camera_.quality == 2 ? gold : pale);
            menu.text(12, 67, "/  Switch renderer", 2.f, pale);
            menu.text(12, 84, "F7 close   Click to expose", 2.f, pale);
        }
        for (int y = 0; y < menu.height; ++y) {
            const auto offset = (std::uint64_t(y + 12) * w + w - menu.width - 12) * 4;
            nodus_tensor_write(picture, offset, &menu.rgba[std::size_t(y * menu.width) * 4], std::size_t(menu.width) * 4);
        }
    }
    void draw_over(std::uint64_t picture) {
        if (!pixel_frame_valid(picture)) return;
        NodusTensorDesc d{};
        nodus_tensor_describe(picture, &d);
        const int w = int(d.shape[1]), h = int(d.shape[0]);
        if (strip_.rgba.empty() || w != wide_ || h != high_) { wide_ = w; high_ = h; strip_ = compose(); }
        if (strip_.width > w || strip_.height > h) return;   // too small a picture for it
        const std::size_t row = std::size_t(strip_.width) * 4;
        const std::uint64_t left = std::uint64_t(w - strip_.width) / 2, top = std::uint64_t(std::max(0, h - strip_.height - h / 90));
        for (int y = 0; y < strip_.height; ++y)
            nodus_tensor_write(picture, ((top + std::uint64_t(y)) * std::uint64_t(w) + left) * 4, &strip_.rgba[std::size_t(y) * row], row);
    }
    PixelCanvas compose() const {
        constexpr int cells = int(std::tuple_size_v<decltype(HotbarSlots::shown)>);
        const float s = std::min(float(high_) / 720.f, float(wide_) / 900.f), cell = std::floor(84 * s), tall = std::floor(66 * s), head = std::floor(24 * s), gap = std::max(1.f, std::floor(2 * s));
        const float letters = std::max(1.f, std::round(2 * s));   // whole, so no letter loses a line
        PixelCanvas c(int(cell) * cells + int(gap), int(head + tall + gap));
        const PixelColor dark{14, 22, 27, 255}, plain{29, 42, 50, 255}, gold{230, 186, 115, 255}, pale{214, 226, 224, 255};
        c.clear(dark);
        const auto item = [&](std::int64_t i) -> std::size_t { return i > 0 && std::uint64_t(i) <= s_.names.size() ? std::size_t(i - 1) : s_.names.size(); };
        const auto chosen = slots_.selected > 0 && slots_.selected <= cells ? slots_.shown[std::size_t(slots_.selected - 1)] : 0;
        if (chosen) {
            const auto i = item(hotbar_profile(chosen));
            std::string name = i < s_.names.size() ? s_.names[i] : "Part";
            while (name.size() > 1 && PixelCanvas::text_width(name) * letters > float(c.width) - 8) name.pop_back();
            c.text((float(c.width) - PixelCanvas::text_width(name) * letters) / 2, 5 * s, name, letters, pale);
        }
        for (int k = 0; k < cells; ++k) {
            const float x = float(k) * cell, w = cell - gap;
            if (k + 1 == slots_.selected) c.box(x, head - gap, cell + gap, tall + 2 * gap, gold);
            c.box(x + gap, head, w, tall, plain);
            const auto entry = slots_.shown[std::size_t(k)];
            item_picture(c, s_, hotbar_profile(entry), x + gap, head, w, tall, plain);
            const auto ink = k + 1 == slots_.selected ? gold : pale;
            const float left = std::floor(x + gap + 4 * s), over = std::floor(head + 4 * s);
            c.text(left, over, std::to_string((k + 1) % 10), letters, ink);
            const auto count = hotbar_stock_label(entry);
            if (!count.empty()) c.text(x + w - 4 * s - PixelCanvas::text_width(count) * letters, over, count, letters, pale);
            if (k == 7) c.box(left, over + 4 * letters, letters, 2 * letters, ink);   // stb_easy_font leaves this stroke out of its 8
        }
        return c;
    }

    HotbarSettings s_;
    HotbarSlots slots_{};
    PlayerCameraMenu camera_{};
    PixelCanvas strip_;                               // as drawn last; empty when it must be drawn again
    int wide_{}, high_{};
    bool ask_{}, known_{};
};

}  // namespace

ITool* make_hotbar() { return new Hotbar(); }

}  // namespace studio::machines
