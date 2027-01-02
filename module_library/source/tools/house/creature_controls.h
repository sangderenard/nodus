#pragma once
// The day care's front panel: the strip along the foot of its picture, and the goals down its side. creature_panel reads the keyboard and the mouse and
// says what is asked for; creature_overlay draws it, in the window's canvas. Both take where a knob is from here, and where the pointer is: each has the
// same records of the same mouse and goes from the middle of the picture when the window takes hold of it, so they agree without a word between them.
//
//   creature_panel    in 0 input (NodusShellInputV2), 1 line (volts past the power switch); out 2 paddle (int32, a press of the switch), 3 knobs
//
// What the knobs stand at is in the table's fields, so they can be kept (house/board_fields.h). The switch itself is the supply's own row, power_switch:
// this panel only presses it, and shows the volts that come back.
#include "house/creature_boxes.h"
#include "nodus_shell_contract.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <span>

namespace studio::machines {

// A line of knobs, as the boards (fields_in) and the overlay have it.
namespace creature_knob { enum : std::uint32_t { training, hands, rate, only, seat, power, most_hands, numbers }; }
// Where the pointer is on the picture, and whether the window has hold of the mouse.
struct CreaturePointer {
    double x{}, y{};
    bool held{};
    void take(const NodusShellInputV2& in, const CreatureScreenSettings& s) {
        const bool now = in.devices.mouse_captured > .5;
        if (now && !held) { x = .5 * s.width; y = .5 * s.height; }
        held = now;
        if (held) { move(x, in.devices.mouse_dx, s.width); move(y, in.devices.mouse_dy, s.height); }
    }
private:
    static void move(double& at, double by, std::uint32_t most) { if (std::isfinite(by)) at = std::clamp(at + by, 0., double(most) - 1.); }
};

struct CreatureControls {
    struct Box { float x{}, y{}, w{}, h{}; bool has(double px, double py) const { return px >= x && px < x + w && py >= y && py < y + h; } };
    enum Place : int { none = -1, power, training, fewer, more, slower, faster, card_back, card_on, all_goals, goal };     // goal + n: the n-th from the top
    static constexpr std::array<double, 7> rates{1e-5, 3e-5, 1e-4, 3e-4, 1e-3, 3e-3, 1e-2};

    static Box box(const CreatureScreenSettings& s, int place) {
        const float top = float(s.height - s.foot) + 8, tall = float(s.foot) - 16, key_wide = 30;
        switch (place) {
        case power: return {14, top, 112, tall};
        case training: return {138, top, 142, tall};
        case fewer: return {300, top, key_wide, tall};
        case more: return {300 + 176, top, key_wide, tall};
        case slower: return {526, top, key_wide, tall};
        case faster: return {526 + 176, top, key_wide, tall};
        case card_back: return {752, top, key_wide, tall};
        case card_on: return {752 + 260, top, key_wide, tall};
        default: break;
        }
        const float left = float(s.boxes_width());
        if (place == all_goals) return {left + 12, top, float(s.side) - 24, tall};
        const float each = float(s.height - s.bar - s.foot) / float(s.goals);
        return {left, float(s.bar) + float(place - goal) * each, float(s.side), each};
    }
    static int at(const CreatureScreenSettings& s, double x, double y) {
        for (int p = power; p < goal + int(s.goals); ++p) if (box(s, p).has(x, y)) return p;
        return none;
    }
};

class CreaturePanel final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "creature_panel"; }
    const char* name_cstr() const noexcept override { return "Creature day care's front panel"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override { told_ = false; }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        CreatureScreenSettings next;
        if (!next.deserialize(in) || next.foot < 32 || next.width < 1340) return false;
        s_ = std::move(next);
        return true;
    }
    int32_t row_port_count() const override { return 4; }
    ToolRowPort row_port(int32_t pin) const override {
        switch (pin) {
        case 0: return {ToolPortKind::Argument, 0.f, .3f, "input", sizeof(NodusShellInputV2)};
        case 1: return {ToolPortKind::Argument, 0.f, .7f, "line", sizeof(double)};
        case 2: return {ToolPortKind::Return, 1.f, .25f, "paddle", sizeof(std::int32_t)};
        case 3: return {ToolPortKind::Return, 1.f, .5f, "knobs", sizeof(std::uint64_t)};
        default: return {};
        }
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = false;
        if (!ctx.row_ports || !s_.valid()) return;
        const auto& ports = *ctx.row_ports;
        double* const knob[] = {one(ctx, "panel_training"), one(ctx, "panel_hands"), one(ctx, "panel_rate"), one(ctx, "panel_only"), one(ctx, "panel_seat")};
        auto* changes = one(ctx, "panel_changes");
        if (!changes || std::ranges::any_of(knob, [](auto* p) { return !p; })) return;
        ctx.succeeded = true;
        double volts{}; std::size_t got{};
        while (ports.consume(ports.host, 1, &volts, sizeof(volts), &got)) if (got == sizeof(volts)) { told_ = told_ && (volts >= 85.) == powered_; powered_ = volts >= 85.; }
        NodusShellInputV2 in{};
        while (ports.consume(ports.host, 0, &in, sizeof(in), &got)) {
            if (got != sizeof(in)) continue;
            pointer_.take(in, s_);
            const auto before = std::array{*knob[0], *knob[1], *knob[2], *knob[3], *knob[4]};
            if (pointer_.held && in.mouse_presses[0]) { const int place = CreatureControls::at(s_, pointer_.x, pointer_.y); for (std::uint64_t k = 0; k < std::min<std::uint64_t>(in.mouse_presses[0], 4); ++k) press(place, knob); }
            constexpr std::pair<int, int> keys[] = {{19, CreatureControls::power}, {15, CreatureControls::training}, {81, CreatureControls::fewer}, {82, CreatureControls::more}, {47, CreatureControls::slower},
                {48, CreatureControls::faster}, {80, CreatureControls::card_back}, {79, CreatureControls::card_on}, {39, CreatureControls::all_goals}};     // P L down up [ ] left right 0
            for (const auto& [key, place] : keys) if (down(in, key)) press(place, knob);
            for (int k = 0; k < int(s_.goals); ++k) if (down(in, 30 + k)) press(CreatureControls::goal + k, knob);                                         // 1 and on
            std::copy(std::begin(in.devices.keys), std::end(in.devices.keys), keys_);
            if (before != std::array{*knob[0], *knob[1], *knob[2], *knob[3], *knob[4]}) { *changes += 1.; told_ = false; }
        }
        for (const std::int32_t one_press = 1; presses_ && ports.publish(ports.host, 2, &one_press, sizeof(one_press));) --presses_;
        if (!told_) told_ = say(ports, 3, {*knob[0], *knob[1], *knob[2], *knob[3], *knob[4], double(powered_), most_hands});
    }

private:
    static constexpr double most_hands = 12.;
    static double* one(const ToolStackContext& ctx, const char* name) {
        std::uint64_t count{}; const char* storage{};
        auto* data = ctx.object ? ctx.object->field(ctx.object->host, name, &count, &storage) : nullptr;
        return data && count == 1 && storage && !std::strcmp(storage, "float64") ? static_cast<double*>(data) : nullptr;
    }
    bool down(const NodusShellInputV2& in, int key) const { const auto bit = std::uint64_t(1) << (key & 63); return in.devices.keys[key >> 6] & bit && !(keys_[key >> 6] & bit); }
    void press(int place, double* const* knob) {
        using C = CreatureControls;
        switch (place) {
        case C::none: return;
        case C::power: presses_ = std::min(presses_ + 1, 4); return;
        case C::training: *knob[0] = *knob[0] > .5 ? 0. : 1.; return;
        case C::fewer: case C::more: *knob[1] = std::clamp(std::floor(*knob[1]) + (place == C::more ? 1. : -1.), 1., most_hands); return;
        case C::slower: case C::faster: {
            std::size_t k = 0;
            for (std::size_t i = 1; i < C::rates.size(); ++i) if (std::fabs(std::log(C::rates[i] / std::max(1e-12, *knob[2]))) < std::fabs(std::log(C::rates[k] / std::max(1e-12, *knob[2])))) k = i;
            *knob[2] = C::rates[place == C::faster ? std::min(k + 1, C::rates.size() - 1) : k ? k - 1 : 0];
            return;
        }
        case C::card_back: case C::card_on: {
            int seat = int(*knob[4]);                                                       // round the ring to the next seat with a card in it
            for (int k = 0; k < 48; ++k) { seat = (seat - 1 + (place == C::card_on ? 1 : 47)) % 48 + 1; if (!s_.cards.empty() && !s_.cards[std::size_t(seat - 1)].empty()) { *knob[4] = seat; return; } }
            return;
        }
        case C::all_goals: *knob[3] = 0.; return;
        default: { const double n = place - C::goal + 1; if (n <= double(s_.goals)) *knob[3] = *knob[3] == n ? 0. : n; }
        }
    }
    static bool say(const ToolRowPortAccess& ports, int pin, std::initializer_list<double> line) {
        if (!ports.can_publish(ports.host, pin, 1)) return false;
        const std::uint64_t shape[1] = {line.size()};
        const auto made = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
        if (!made) return false;
        nodus_tensor_write(made, 0, line.begin(), std::int64_t(line.size() * 8));
        if (ports.publish(ports.host, pin, &made, sizeof(made))) return true;
        nodus_tensor_destroy(made);
        return false;
    }

    CreatureScreenSettings s_;
    std::uint64_t keys_[8]{};
    CreaturePointer pointer_;
    int presses_{};
    bool powered_{}, told_{};
};

}  // namespace studio::machines
