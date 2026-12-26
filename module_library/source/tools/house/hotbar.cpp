// The hotbar over the head's picture (hotbar.h). Machine code: compiled with STUDIO_MACHINE_ROW.
#include "hotbar.h"
#include "pixel_canvas.h"
#include "pixel_frame.h"

#include "tool_api.h"

namespace studio::machines {
namespace {

class Hotbar final : public ITool {
public:
    enum Pin { in_picture, in_slots, in_link, out_picture, out_watched, pins };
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
        static constexpr const char* names[pins]{"picture", "slots", "link up", "picture out", "slots watched"};
        static constexpr std::uint32_t sizes[pins]{8, sizeof(HotbarSlots), 4, 8, 8};
        if (pin < 0 || pin >= pins) return {};
        const bool out = pin >= out_picture;
        return {out ? ToolPortKind::Return : ToolPortKind::Argument, out ? 1.f : 0.f, .2f + .3f * float(out ? pin - out_picture : pin), names[pin], sizes[pin]};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        const auto take = [&](int pin, auto& v) { std::size_t n = 0; return ports.consume(ports.host, pin, &v, sizeof(v), &n) && n == sizeof(v); };
        const auto can = [&](int pin) { return ports.can_publish(ports.host, pin, 1) != 0; };
        for (std::int32_t up = 0; take(in_link, up);) { ask_ = up != 0; if (!up) { known_ = false; strip_ = {}; } }
        if (ask_ && can(out_watched) && ports.publish(ports.host, out_watched, &s_.actor, sizeof(s_.actor))) ask_ = false;
        for (HotbarSlots s; take(in_slots, s);)
            if (s.actor == s_.actor && (!known_ || !(s == slots_))) { slots_ = s; known_ = true; strip_ = {}; }
        for (std::uint64_t picture = 0; can(out_picture) && take(in_picture, picture);) {
            if (known_) draw_over(picture);
            if (!ports.publish(ports.host, out_picture, &picture, sizeof(picture))) nodus_tensor_destroy(picture);
        }
    }

private:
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
        const float letters = std::max(1.f, std::round(2 * s)), small = std::max(1.f, std::round(s));   // whole, so no letter loses a line
        PixelCanvas c(int(cell) * cells + int(gap), int(head + tall + gap));
        const PixelColor dark{14, 22, 27, 255}, plain{29, 42, 50, 255}, gold{230, 186, 115, 255}, pale{214, 226, 224, 255};
        c.clear(dark);
        const auto item = [&](std::int64_t i) -> std::size_t { return i > 0 && std::uint64_t(i) <= s_.names.size() ? std::size_t(i - 1) : s_.names.size(); };
        const auto chosen = slots_.selected > 0 && slots_.selected <= cells ? slots_.shown[std::size_t(slots_.selected - 1)] : 0;
        if (chosen) {
            const auto i = item(chosen);
            std::string name = i < s_.names.size() ? s_.names[i] : "Part";
            while (name.size() > 1 && PixelCanvas::text_width(name) * letters > float(c.width) - 8) name.pop_back();
            c.text((float(c.width) - PixelCanvas::text_width(name) * letters) / 2, 5 * s, name, letters, pale);
        }
        for (int k = 0; k < cells; ++k) {
            const float x = float(k) * cell, w = cell - gap;
            if (k + 1 == slots_.selected) c.box(x, head - gap, cell + gap, tall + 2 * gap, gold);
            c.box(x + gap, head, w, tall, plain);
            if (const auto i = item(slots_.shown[std::size_t(k)]); i < s_.names.size() && s_.picture[i] >= 0) {
                const auto* from = &s_.rgba[std::size_t(s_.picture[i]) * s_.picture_bytes()];
                PixelCanvas p(int(std::min(w, tall * float(s_.width) / float(s_.height))), int(tall));
                p.picture(from, int(s_.width), int(s_.height), 0, 0, float(p.width), float(p.height));
                const int px = int(x + gap + (w - float(p.width)) / 2), py = int(head);
                for (int y = 0; y < p.height; ++y) for (int xx = 0; xx < p.width; ++xx) {
                    const auto* v = &p.rgba[(std::size_t(y) * std::size_t(p.width) + std::size_t(xx)) * 4];
                    const auto mix = [&](int n, std::uint8_t under) { return std::uint8_t((v[n] * v[3] + under * (255 - v[3])) / 255); };
                    if (v[3]) c.plot(px + xx, py + y, {mix(0, plain.r), mix(1, plain.g), mix(2, plain.b), 255});
                }
            } else if (slots_.shown[std::size_t(k)]) {
                c.text(x + gap + (w - PixelCanvas::text_width("Part") * small) / 2, head + tall / 2, "Part", small, pale);
            }
            const auto ink = k + 1 == slots_.selected ? gold : pale;
            const float left = std::floor(x + gap + 4 * s), over = std::floor(head + 4 * s);
            c.text(left, over, std::to_string((k + 1) % 10), letters, ink);
            if (k == 7) c.box(left, over + 4 * letters, letters, 2 * letters, ink);   // stb_easy_font leaves this stroke out of its 8
        }
        return c;
    }

    HotbarSettings s_;
    HotbarSlots slots_{};
    PixelCanvas strip_;                               // as drawn last; empty when it must be drawn again
    int wide_{}, high_{};
    bool ask_{}, known_{};
};

}  // namespace

ITool* make_hotbar() { return new Hotbar(); }

}  // namespace studio::machines
