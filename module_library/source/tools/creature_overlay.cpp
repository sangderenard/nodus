// creature_overlay: what there is to read, laid over the treadmill boxes' picture (house/creature_boxes.h). No window, no shell.
#include "house/creature_controls.h"
#include "house/pixel_canvas.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>

namespace studio::machines {
namespace {
constexpr PixelColor bright{235, 242, 237}, gold{250, 199, 102}, soft{178, 214, 209}, dim{140, 178, 176}, ruled{64, 97, 97}, faint{115, 107, 77}, strip{8, 20, 23}, stripe{11, 28, 29}, shut{26, 51, 54};
template<class... T> std::string say(const char* form, T... x) { char b[300]; std::snprintf(b, sizeof(b), form, x...); return b; }
std::string spaced(std::string s) { std::ranges::replace(s, '-', ' '); return s; }

class CreatureOverlay final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "creature_overlay"; }
    const char* name_cstr() const noexcept override { return "Creature trainer readings"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        CreatureScreenSettings next;
        if (!next.deserialize(in)) return false;
        try { all_ = CreatureBodies::read(next.bodies, false); }
        catch (const std::exception& e) { std::fprintf(stderr, "[creature overlay] %s\n", e.what()); return false; }
        s_ = std::move(next);
        by_card_.clear();
        seat_ = 0;
        canvas_ = PixelCanvas(int(s_.width), int(s_.height));
        return true;
    }
    int32_t row_port_count() const override { return 7; }
    ToolRowPort row_port(int32_t pin) const override {
        constexpr const char* names[] = {"boxes", "panes", "told", "picture", "turned", "knobs", "pointer"};
        if (pin < 0 || pin > 6) return {};
        return pin == 3 ? ToolRowPort{ToolPortKind::Return, 1.f, .5f, names[3], sizeof(std::uint64_t)} : ToolRowPort{ToolPortKind::Argument, 0.f, .14f * float(pin > 3 ? pin : pin + 1), names[pin], sizeof(std::uint64_t)};
    }
    void execute_stack(ToolStackContext& ctx) override {
        if (!ctx.row_ports || !s_.valid()) { ctx.succeeded = false; return; }
        const auto& ports = *ctx.row_ports;
        while (const auto t = creature_next(ports, 2)) {
            const auto line = creature_numbers(t, s_.told);
            if (line.empty()) continue;
            auto& now = card();
            now.steps = line[creature_told::steps];
            const double* told = line.data() + creature_told::first;
            const double goal = line[creature_told::goal], who = line[creature_told::who];
            if (!(goal >= 0. && goal < double(now.losses.size()) && who >= 0. && who < double(all_.bodies.size())) || told[1] < .5 || !std::isfinite(told[2])) continue;
            auto& of = now.losses[std::size_t(goal)];
            of.push_back(told[2]);
            if (of.size() > 20000) of.erase(of.begin(), of.begin() + 10000);
            now.capped += (told[10] - now.capped) * .1;
            now.last = all_.bodies[std::size_t(who)].name + " " + all_.goals[std::size_t(goal)];
        }
        // Another card is turned to: what it has to show comes after this.
        while (const auto t = creature_next(ports, 4)) if (const auto v = creature_numbers(t, 49); !v.empty() && v[0] >= 0. && v[0] <= 48.) { seat_ = int(v[0]); filled_.assign(v.begin() + 1, v.end()); }
        while (const auto t = creature_next(ports, 5)) if (auto v = creature_numbers(t, creature_knob::numbers); !v.empty()) knobs_ = std::move(v);
        while (const auto t = creature_next(ports, 6)) if (auto v = creature_numbers(t, creature_pointer::numbers); !v.empty()) pointer_ = std::move(v);
        if (!ports.can_publish(ports.host, 3, 1)) return;
        while (const auto t = creature_next(ports, 1)) if (auto v = creature_numbers(t, s_.panes() * s_.pane()); !v.empty()) panes_ = std::move(v);
        const auto boxes = creature_next(ports, 0);
        if (!boxes) return;
        NodusTensorDesc d{};
        const auto w = std::size_t(s_.boxes_width()), h = std::size_t(s_.boxes_height());
        under_.resize(w * h * 4);
        const bool whole = nodus_tensor_describe(boxes, &d) == NODUS_OK && d.dtype == NODUS_DTYPE_U8 && std::uint64_t(d.total_bytes) == under_.size() && nodus_tensor_read(boxes, 0, under_.data(), std::int64_t(under_.size())) == std::int64_t(under_.size());
        nodus_tensor_destroy(boxes);
        if (!whole) return;
        canvas_.clear(strip);
        for (std::size_t y = 0; y < h; ++y) std::memcpy(&canvas_.rgba[((y + s_.bar) * s_.width) * 4], &under_[y * w * 4], w * 4);
        panes();
        side();
        top();
        foot();
        creature_send(ports, 3, canvas_.frame());
    }

private:
    struct Shown { std::vector<std::vector<double>> losses; std::string last; double steps{}, capped{}; };
    // Every card keeps its own curves, whichever is turned to.
    Shown& card() { auto& c = by_card_[seat_]; if (c.losses.empty()) c.losses.resize(all_.goals.size()); return c; }
    // The text as it fits into `room`: what is too long ends in two points.
    void text(float x, float y, std::string t, float size, PixelColor c, float room) {
        if (PixelCanvas::text_width(t) * size > room) { while (!t.empty() && PixelCanvas::text_width(t + "..") * size > room) t.pop_back(); t += ".."; }
        canvas_.text(x, y, t, size, c);
    }
    std::string worth(int goal, double m) const {      // trainer/herd/school.h's marks
        return goal == 4 ? say("%.3f away from the example", m) : goal == 0 ? say("pain %.2f", m) : goal == 3 ? say("%.2f body heights covered", m) : say("hips at %.0f%% of standing height at the end", 100 * m);
    }
    void panes() {
        const float wide = float(s_.boxes_width()) / float(s_.columns), tall = float(s_.boxes_height()) / float(s_.rows), bar = float(s_.bar);
        for (std::uint32_t k = 1; k < s_.rows; ++k) canvas_.box(0, bar + float(k) * tall - 1.5f, float(s_.boxes_width()), 3, strip);
        for (std::uint32_t k = 1; k < s_.columns; ++k) canvas_.box(float(k) * wide - 1.5f, bar, 3, float(s_.boxes_height()), strip);
        for (std::size_t k = 0; k < s_.panes(); ++k) {
            const float x = float(k % s_.columns) * wide + 14, top = bar + float(k / s_.columns) * tall, room = wide - 28;
            const double* p = panes_.empty() ? nullptr : &panes_[k * std::size_t(s_.pane())];
            const int goal = p ? int(p[creature_pane::goal]) : -1, identity = p ? int(p[creature_pane::identity]) : -1;
            if (!p || p[0] < 0. || p[0] >= double(all_.bodies.size()) || goal < 0 || goal >= int(all_.goals.size())) { text(x, top + 12, "waiting for a try", 1.4f, dim, room); continue; }
            text(x, top + 10, all_.bodies[std::size_t(p[0])].name, 1.9f, bright, room);
            text(x, top + 30, all_.goals[std::size_t(goal)] + (p[creature_pane::example] > .5 ? "   dark: the example" : ""), 1.35f, gold, room);
            text(x, top + 46, worth(goal, p[creature_pane::mark]), 1.2f, soft, room);
            text(x, top + 60, say("try %.0f, loss %.3f", p[creature_pane::turn] + 1, p[creature_pane::loss]), 1.1f, dim, room);
            if (identity >= 0 && identity < int(all_.identities.size())) text(x, top + tall - 36, "token: " + spaced(all_.identities[std::size_t(identity)]), 1.1f, soft, room);
            const auto gates = std::size_t(s_.gates());
            for (std::size_t g = 0; g < gates; ++g) {
                const float much = float(std::clamp(p[creature_pane::said + g], 0., 1.)), at = x + (float(g) + (g + 1 == gates ? .6f : 0.f)) * 20;
                canvas_.box(at, top + tall - 20, 16, 10, shut);
                canvas_.box(at, top + tall - 20, 16 * much, 10, {std::uint8_t(31 + 219 * much), std::uint8_t(56 + 143 * much), std::uint8_t(56 + 46 * much)});
            }
        }
    }
    static double mean(const std::vector<double>& c, std::size_t from, std::size_t to) { double t = 0.; for (auto i = from; i < to; ++i) t += c[i]; return t / double(std::max<std::size_t>(1, to - from)); }
    void side() {
        if (s_.side < 80) return;
        const auto& losses = card().losses;
        const float left = float(s_.boxes_width()), each = float(s_.height - s_.bar - s_.foot) / float(s_.goals), x = left + 16, wide = float(s_.side) - 32;
        for (std::uint32_t i = 0; i < s_.goals; ++i) {
            const std::size_t goal = s_.order_of_goals >> (4 * i) & 15u;
            if (goal >= losses.size()) continue;
            const auto& c = losses[goal];
            const float y = float(s_.bar) + float(i) * each, y0 = y + 62, tall = each - 76;
            if (i % 2) canvas_.box(left, y, float(s_.side), each, stripe);
            if (!knobs_.empty() && knobs_[creature_knob::only] == double(i + 1)) { canvas_.box(left, y, 4, each, gold); text(x + 118, y + 12, "only this one", 1.15f, bright, wide - 118); }
            text(x, y + 10, all_.goals[goal], 1.45f, gold, wide);
            text(x, y + 30, c.empty() ? std::string("no try finished yet") : say("loss %.3f", mean(c, c.size() > 10 ? c.size() - 10 : 0, c.size())) + (c.size() < 20 ? say(c.size() == 1 ? " over %zu try" : " over %zu tries", c.size()) : ", last ten"), 1.15f, soft, wide);
            if (c.size() >= 20) text(x, y + 43, say("%.3f, first ten of %zu", mean(c, 0, 10), c.size()), 1.15f, dim, wide);
            canvas_.box(x, y0 + tall, wide, 1, ruled);
            if (c.size() < 2 || tall < 12) continue;
            const double most = std::max(1e-9, *std::ranges::max_element(c));
            const auto across = [&](std::size_t j) { return x + wide * float(double(j) / double(c.size() - 1)); };
            const auto up = [&](double v) { return y0 + tall * float(1. - v / most); };
            for (std::size_t j = 1; j < c.size(); ++j) canvas_.line(across(j - 1), up(c[j - 1]), across(j), up(c[j]), faint);
            double even = c[0];
            for (std::size_t j = 1; j < c.size(); ++j) {
                const double was = even;
                even += (c[j] - even) * std::max(.15, 1. / double(j + 1));
                for (float k : {0.f, 1.f}) canvas_.line(across(j - 1), up(was) + k, across(j), up(even) + k, gold);
            }
        }
    }
    // The ring as it is seen from above, 24 bays with a seat either side of each, and the card that is turned to. Gives how much room it took.
    float carousel() {
        if (s_.cards.empty()) return 0.f;
        const float tall = float(s_.bar), r = .5f * tall - 5, cx = float(s_.width) - 12 - r, cy = .5f * tall, words = 210;
        for (int seat = 1; seat <= 48; ++seat) {
            const double turn = 2. * 3.14159265358979 * (double((seat - 1) / 2) + (seat % 2 ? .28 : .72)) / 24. - .5 * 3.14159265358979;
            const bool on = seat == seat_, in = filled_.size() == 48 && filled_[std::size_t(seat - 1)] > .5;
            const float c = float(std::cos(turn)), s = float(std::sin(turn)), from = on ? .45f * r : .66f * r;
            canvas_.line(cx + from * c, cy + from * s, cx + r * c, cy + r * s, on ? gold : in ? bright : ruled);
        }
        const std::string name = seat_ >= 1 && seat_ <= 48 ? s_.cards[std::size_t(seat_ - 1)] : "";
        const float x = cx - r - 12 - words;
        text(x, 12, seat_ ? say("Card %d", seat_) : std::string("No card"), 1.5f, gold, words);
        text(x, 33, name.empty() ? std::string("empty seat") : name, 1.15f, soft, words);
        return 2 * r + 24 + words;
    }
    void top() {
        const float room = float(s_.width) - 36 - carousel();
        const auto& now = card();
        const bool bred = std::ranges::find(s_.breeds, std::uint32_t(seat_)) != s_.breeds.end();
        text(18, 9, say(bred ? "The herd of graphs has had %.0f births" : "The network has changed %.0f times", now.steps), 1.5f, bright, room);
        text(18, 29, say(bred ? "Small graphs for all %zu bodies, bred and not trained. Four run the same try; the best has a child, which takes the worst one's place."
                              : "One network for all %zu bodies. It learns from every try the moment it is done, by real gradients back through the whole of it.", all_.bodies.size()), 1.1f, soft, room);
        text(18, 44, now.last.empty() ? std::string("Waiting for the first try") : (bred ? "Last try: " + now.last : "Last learned from: " + now.last + say(".   Gradient capped on %.0f%% of ticks", 100 * now.capped)), 1.1f, dim, room);
    }

    // The front panel: what each knob stands at, what the pointer is over, and the pointer.
    void key(int place, const std::string& t, bool lit) {
        const auto b = CreatureControls::box(s_, place);
        canvas_.box(b.x, b.y, b.w, b.h, over_ == place ? soft : ruled);
        canvas_.box(b.x + 1.5f, b.y + 1.5f, b.w - 3, b.h - 3, lit ? PixelColor{96, 74, 28} : stripe);
        text(b.x + .5f * (b.w - 1.5f * PixelCanvas::text_width(t)), b.y + .5f * b.h - 6, t, 1.5f, lit ? gold : bright, b.w);
    }
    void value(int from, int to, const std::string& name, const std::string& t) {
        const auto a = CreatureControls::box(s_, from), b = CreatureControls::box(s_, to);
        const float x = a.x + a.w + 8, room = b.x - x - 8;
        text(x, a.y + 2, name, 1.05f, dim, room);
        text(x, a.y + 15, t, 1.4f, bright, room);
    }
    void foot() {
        if (s_.foot < 32 || knobs_.empty()) return;
        namespace k = creature_knob;
        using C = CreatureControls;
        const bool on = knobs_[k::power] > .5, learns = knobs_[k::training] > .5, held = !pointer_.empty() && pointer_[creature_pointer::held] > .5;
        over_ = held ? C::at(s_, pointer_[creature_pointer::x], pointer_[creature_pointer::y]) : int(C::none);
        const int seat = int(knobs_[k::seat]), only = int(knobs_[k::only]);
        key(C::power, on ? "Power on" : "Power off", on);
        key(C::training, learns ? "New tries on" : "New tries off", learns);
        key(C::fewer, "-", false); key(C::more, "+", false);
        value(C::fewer, C::more, "Tries at once", say("%.0f of %.0f", knobs_[k::hands], knobs_[k::most_hands]));
        key(C::slower, "-", false); key(C::faster, "+", false);
        value(C::slower, C::faster, "Learning rate", say("%.0e", knobs_[k::rate]));
        key(C::card_back, "<", false); key(C::card_on, ">", false);
        value(C::card_back, C::card_on, say("Network card in seat %d", seat), seat >= 1 && seat <= int(s_.cards.size()) ? s_.cards[std::size_t(seat - 1)] : std::string("none"));
        key(C::all_goals, only ? "Practise all goals" : "Practising all goals", !only);
        if (!on) { const float w = 430, x = .5f * (float(s_.boxes_width()) - w), y = float(s_.bar) + .5f * float(s_.boxes_height()) - 30; canvas_.box(x, y, w, 60, strip); text(x + 24, y + 22, "The power is off. Press Power, or P.", 1.7f, gold, w - 40); }
        if (held) {
            const float x = float(pointer_[creature_pointer::x]), y = float(pointer_[creature_pointer::y]);
            for (int j = 0; j < 15; ++j) canvas_.box(x, y + float(j), 1 + .66f * float(j), 1, j < 14 ? bright : strip);
        } else text(.5f * float(s_.boxes_width()) - 190, float(s_.height - s_.foot) - 16, "Click the picture to use the mouse on it. Esc lets go of it.", 1.15f, gold, 600);
    }

    CreatureScreenSettings s_;
    CreatureBodies all_;
    std::vector<double> knobs_, pointer_;
    int over_{CreatureControls::none};
    PixelCanvas canvas_;
    std::vector<std::uint8_t> under_;
    std::vector<double> panes_;
    std::map<int, Shown> by_card_;          // by seat; 0 without a carousel
    std::vector<double> filled_;
    int seat_{};
};
}  // namespace
}  // namespace studio::machines

HOUSE_ROW_PLUGIN(new studio::machines::CreatureOverlay())
