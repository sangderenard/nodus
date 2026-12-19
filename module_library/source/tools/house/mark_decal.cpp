// The mark decal row (house/mark_decal.h).
#include "mark_decal.h"

#include "pixel_canvas.h"
#include "pixel_frame.h"
#include "qr_code.h"

#include <algorithm>
#include <cstring>
#include <deque>
#include <string>
#include <string_view>
#include <vector>

namespace studio::machines {
namespace {
template <std::size_t N> std::string text_of(const char (&text)[N]) {
    std::size_t n = 0;
    while (n < N && text[n]) ++n;
    return std::string(text, n);
}
std::vector<std::string> split(const std::string& text, char sep) {
    std::vector<std::string> out;
    std::size_t at = 0;
    for (;;) {
        const auto next = text.find(sep, at);
        out.push_back(text.substr(at, next == std::string::npos ? next : next - at));
        if (next == std::string::npos) return out;
        at = next + 1;
    }
}
// A string in lines of at most `width` characters.
std::vector<std::string> wrap(const std::string& text, std::size_t width) {
    std::vector<std::string> lines;
    for (std::size_t at = 0; at < text.size(); at += width) lines.push_back(text.substr(at, width));
    if (lines.empty()) lines.emplace_back();
    return lines;
}
constexpr float glyph_w = 6.f, line_h = 10.f;   // stb_easy_font's advance and line height at scale 1

class MarkDecalRow final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "mark_decal"; }
    // Settings: MarkDecalSettings (magic 'MDEC', version 1).
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        MarkDecalSettings s;
        if (!house::open_settings(r, house::magic("MDEC"), 1) || !r(s.scale)(s.width).ok || s.scale < 1 || s.scale > 8 || s.width < 64 || s.width > 2048)
            return false;
        s_ = s;
        clear();
        return true;
    }
    const char* name_cstr() const noexcept override { return "Mark decal"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override { clear(); }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    ~MarkDecalRow() override { clear(); }
    int32_t row_port_count() const override { return 3; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument, 0.f, .3f, "marks", sizeof(FabricatorMark)};
        if (pin == 1) return {ToolPortKind::Return, 1.f, .3f, "decals", sizeof(DecalHeader)};
        return {ToolPortKind::Return, 1.f, .6f, "decal pictures", sizeof(std::uint64_t)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        context.flow_taken = false;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};
        for (FabricatorMark mark{}; ports.consume(ports.host, 0, &mark, sizeof(mark), &used);) {
            if (used != sizeof(mark) || pending_.size() >= 64) continue;
            mark.strategy[sizeof(mark.strategy) - 1] = 0;
            mark.code[sizeof(mark.code) - 1] = 0;
            mark.object[sizeof(mark.object) - 1] = 0;
            auto canvas = draw(text_of(mark.strategy), text_of(mark.code));
            if (canvas.width < 1) continue;                       // a machine that does not mark
            const auto handle = canvas.frame();
            if (!handle) continue;
            DecalHeader header{};
            header.ticket = mark.ticket;
            header.serial = mark.serial;
            header.made = mark.made;
            std::memcpy(header.strategy, mark.strategy, sizeof(header.strategy));
            std::memcpy(header.code, mark.code, sizeof(header.code));
            std::memcpy(header.object, mark.object, sizeof(header.object));
            header.width = canvas.width;
            header.height = canvas.height;
            pending_.push_back({header, handle});
        }
        // A description and its picture leave together, or neither does.
        while (!pending_.empty() && ports.can_publish(ports.host, 1, 1) && ports.can_publish(ports.host, 2, 1)) {
            auto& next = pending_.front();
            if (!ports.publish(ports.host, 1, &next.header, sizeof(next.header))) break;
            if (!ports.publish(ports.host, 2, &next.picture, sizeof(next.picture))) nodus_tensor_destroy(next.picture);
            pending_.pop_front();
        }
    }

private:
    struct Pending { DecalHeader header; std::uint64_t picture{}; };
    void clear() {
        for (const auto& p : pending_) if (p.picture) nodus_tensor_destroy(p.picture);
        pending_.clear();
    }
    // The mark of `code` in the method `strategy`: a transparent picture (width 0: no mark).
    PixelCanvas draw(const std::string& strategy, const std::string& code) const {
        const int k = s_.scale;
        const int margin = 4 * k;
        const int chars = std::max(8, (s_.width - 2 * margin) / int(glyph_w * float(k)));
        const auto fields = split(code, ':');   // make, model, version, L<lot>, B<batch>, SN<serial>
        const auto text = [&](PixelCanvas& c, float x, float y, const std::string& s, PixelColor ink) { c.text(x, y, s, float(k), ink); };
        const auto height_of = [&](std::size_t lines, int extra) { return int(float(lines) * line_h * float(k)) + 2 * margin + extra; };
        const auto blank = [&](int w, int h) { return PixelCanvas(w, h); };
        if (strategy == "fiber-laser-etch") {
            // The logo (an S in a ring of strokes) above the code, etched pale on the metal.
            const auto lines = wrap(code, std::size_t(chars));
            const int logo = 12 * k;
            PixelCanvas c = blank(s_.width, height_of(lines.size(), logo + margin));
            const PixelColor etch{214, 214, 220, 255};
            c.disc(float(margin + logo / 2), float(margin + logo / 2), logo / 2, etch);
            c.disc(float(margin + logo / 2), float(margin + logo / 2), std::max(1, logo / 2 - k), {0, 0, 0, 0});
            text(c, float(margin + logo / 2 - 3 * k), float(margin + logo / 2 - 4 * k), "S", etch);
            text(c, float(margin + logo + 2 * k), float(margin + logo / 2 - 4 * k), "STUDIO", etch);
            for (std::size_t i = 0; i < lines.size(); ++i) text(c, float(margin), float(margin + logo + margin) + float(i) * line_h * float(k), lines[i], etch);
            return c;
        }
        if (strategy == "silkscreen-legend") {
            const auto lines = wrap(code, std::size_t(chars));
            PixelCanvas c = blank(s_.width, height_of(lines.size(), 0));
            const PixelColor ink{245, 245, 235, 255};
            c.box(0, 0, float(c.width), float(k), ink);
            c.box(0, float(c.height - k), float(c.width), float(k), ink);
            c.box(0, 0, float(k), float(c.height), ink);
            c.box(float(c.width - k), 0, float(k), float(c.height), ink);
            for (std::size_t i = 0; i < lines.size(); ++i) text(c, float(margin), float(margin) + float(i) * line_h * float(k), lines[i], ink);
            return c;
        }
        if (strategy == "top-marking") {
            // A chip's top: the maker and model, the lot and batch, the serial: short lines.
            std::vector<std::string> lines;
            if (fields.size() == 6) lines = {fields[0] + " " + fields[1], fields[2] + " " + fields[3], fields[4] + " " + fields[5]};
            else lines = wrap(code, std::size_t(chars));
            std::vector<std::string> wrapped;
            for (const auto& l : lines) for (const auto& w : wrap(l, std::size_t(chars))) wrapped.push_back(w);
            PixelCanvas c = blank(s_.width, height_of(wrapped.size(), 0));
            for (std::size_t i = 0; i < wrapped.size(); ++i) text(c, float(margin), float(margin) + float(i) * line_h * float(k), wrapped[i], {200, 200, 196, 255});
            return c;
        }
        if (strategy == "embossed-lettering" || strategy == "stamped-engine-number") {
            const bool stamped = strategy == "stamped-engine-number";
            std::string body = code;
            if (stamped && fields.size() == 6) body = fields[1] + " " + fields[5];   // the model and the engine's number
            const auto lines = wrap(body, std::size_t(chars));
            PixelCanvas c = blank(s_.width, height_of(lines.size(), 2 * k));
            // Raised: a light edge up-left and a dark edge down-right; struck in: the other way about.
            const PixelColor lit{236, 236, 232, 255}, dim{52, 52, 56, 255}, body_ink{150, 150, 152, 255};
            for (std::size_t i = 0; i < lines.size(); ++i) {
                const float y = float(margin) + float(i) * line_h * float(k);
                text(c, float(margin - k), y - float(k), lines[i], stamped ? dim : lit);
                text(c, float(margin + k), y + float(k), lines[i], stamped ? lit : dim);
                text(c, float(margin), y, lines[i], body_ink);
            }
            return c;
        }
        if (strategy == "jacket-legend-and-sleeves") {
            // The legend printed along the jacket, twice, between a sleeve at each end bearing the serial.
            const std::string serial = fields.size() == 6 ? fields[5] : code.substr(0, std::min<std::size_t>(code.size(), 12));
            const int sleeve = int(glyph_w * float(k) * float(serial.size())) + 2 * margin;
            PixelCanvas c = blank(std::max(s_.width, 2 * sleeve + 64 * k), height_of(2, 0));
            const PixelColor band{236, 200, 40, 255}, ink{20, 20, 20, 255}, jacket{240, 240, 240, 255};
            const auto legend = fields.size() == 6 ? fields[0] + " " + fields[1] + " " + fields[2] + " " + fields[3] : code;
            c.box(0, 0, float(sleeve), float(c.height), band);
            c.box(float(c.width - sleeve), 0, float(sleeve), float(c.height), band);
            text(c, float(margin), float(c.height) * .5f - 4.f * float(k), serial, ink);
            text(c, float(c.width - sleeve + margin), float(c.height) * .5f - 4.f * float(k), serial, ink);
            const int room = std::max(1, (c.width - 2 * sleeve - 2 * margin) / int(glyph_w * float(k)));
            text(c, float(sleeve + margin), float(margin), legend.substr(0, std::size_t(room)), jacket);
            text(c, float(sleeve + margin), float(margin) + line_h * float(k), legend.substr(0, std::size_t(room)), jacket);
            return c;
        }
        if (strategy == "branded-mark") {
            // The brand iron: a ring, the maker, and the code beneath, burnt brown.
            const auto lines = wrap(code, std::size_t(chars));
            const int ring = 14 * k;
            PixelCanvas c = blank(s_.width, height_of(lines.size(), ring + margin));
            const PixelColor burnt{74, 42, 22, 255};
            c.disc(float(margin + ring / 2), float(margin + ring / 2), ring / 2, burnt);
            c.disc(float(margin + ring / 2), float(margin + ring / 2), std::max(1, ring / 2 - 2 * k), {0, 0, 0, 0});
            text(c, float(margin + ring / 2 - 3 * k), float(margin + ring / 2 - 4 * k), "S", burnt);
            text(c, float(margin + ring + 2 * k), float(margin + ring / 2 - 4 * k), "STUDIO", burnt);
            for (std::size_t i = 0; i < lines.size(); ++i) text(c, float(margin), float(margin + ring + margin) + float(i) * line_h * float(k), lines[i], burnt);
            return c;
        }
        if (strategy == "rating-plate-qr") {
            // The plate: the QR Code of the unit code on the left, the unit's fields in lines beside it.
            const auto qr = qr_encode(code);
            const int cell = std::max(1, k);
            const int qr_px = qr.size ? (qr.size + 8) * cell : 0;
            std::vector<std::string> lines{"RATING PLATE"};
            static constexpr const char* names[6]{"MAKE ", "MODEL ", "VERSION ", "LOT ", "BATCH ", "SERIAL "};
            if (fields.size() == 6)
                for (int i = 0; i < 6; ++i) lines.push_back(names[i] + (i >= 3 ? fields[std::size_t(i)].substr(i == 5 ? 2 : 1) : fields[std::size_t(i)]));
            else lines.push_back(code);
            const int text_chars = std::max(8, (s_.width - qr_px - 3 * margin) / int(glyph_w * float(k)));
            std::vector<std::string> wrapped;
            for (const auto& l : lines) for (const auto& w : wrap(l, std::size_t(text_chars))) wrapped.push_back(w);
            PixelCanvas c = blank(std::max(s_.width, qr_px + 3 * margin + 8 * int(glyph_w * float(k))), std::max(height_of(wrapped.size(), 0), qr_px + 2 * margin));
            c.clear({196, 198, 202, 255});
            c.box(0, 0, float(c.width), float(k), {40, 40, 44, 255});
            c.box(0, float(c.height - k), float(c.width), float(k), {40, 40, 44, 255});
            c.box(0, 0, float(k), float(c.height), {40, 40, 44, 255});
            c.box(float(c.width - k), 0, float(k), float(c.height), {40, 40, 44, 255});
            if (qr.size) {
                c.box(float(margin), float(margin), float(qr_px), float(qr_px), {255, 255, 255, 255});   // the quiet zone
                for (int y = 0; y < qr.size; ++y)
                    for (int x = 0; x < qr.size; ++x)
                        if (qr.at(x, y)) c.box(float(margin + (x + 4) * cell), float(margin + (y + 4) * cell), float(cell), float(cell), {0, 0, 0, 255});
            }
            for (std::size_t i = 0; i < wrapped.size(); ++i)
                text(c, float(margin * 2 + qr_px), float(margin) + float(i) * line_h * float(k), wrapped[i], {30, 30, 34, 255});
            return c;
        }
        if (strategy == "vendor-label") {
            const auto lines = wrap(code, std::size_t(chars));
            PixelCanvas c = blank(s_.width, height_of(lines.size() + 1, 0));
            c.clear({250, 250, 246, 255});
            c.box(0, 0, float(c.width), float(2 * k), {30, 90, 170, 255});
            text(c, float(margin), float(margin + 2 * k), "VENDOR", {30, 90, 170, 255});
            for (std::size_t i = 0; i < lines.size(); ++i)
                text(c, float(margin), float(margin + 2 * k) + float(i + 1) * line_h * float(k), lines[i], {20, 20, 20, 255});
            return c;
        }
        return {};
    }

    MarkDecalSettings s_;
    std::deque<Pending> pending_;
};
} // namespace

ITool* make_mark_decal() { return new MarkDecalRow(); }
} // namespace studio::machines
