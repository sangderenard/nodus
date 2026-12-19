// A board's controls and the house's control desk. Machine code: compiled with STUDIO_MACHINE_ROW.
#include "board_controls.h"

#include "row_settings.h"
#include "tool_api.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <span>
#include <string_view>
#include <vector>

namespace studio::machines {
namespace {

class BoardControls final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "board_controls"; }
    const char* name_cstr() const noexcept override { return "Board controls"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // No settings (magic 'HBCT', version 1).
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HBCT"), 1);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        return house::open_settings(r, house::magic("HBCT"), 1);
    }
    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t) const override {
        return {ToolPortKind::Argument, 0.f, .5f, "controls", sizeof(BoardControl)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        context.flow_taken = false;   // the controls never hold the chip
        if (!context.row_ports || !context.object) return;
        const auto& ports = *context.row_ports;
        const auto& table = *context.object;
        const auto field = [&](const char* name) -> std::span<double> {
            std::uint64_t count{};
            const char* storage{};
            auto* values = static_cast<double*>(table.field(table.host, name, &count, &storage));
            return values && storage && std::string_view(storage) == "float64" ?
                std::span<double>(values, std::size_t(count)) : std::span<double>{};
        };
        // Last turn's pulses end.
        for (const auto& [name, index] : pulsed_) if (auto f = field(name.c_str()); index < f.size()) f[index] = 0.;
        pulsed_.clear();
        std::size_t used{};
        for (BoardControl c{}; ports.consume(ports.host, 0, &c, sizeof(c), &used);) {
            if (used != sizeof(c)) continue;
            c.field.back() = 0;
            auto f = field(c.field.data());
            if (f.empty() || !std::isfinite(c.value)) continue;
            if (c.op == BoardControl::fill) { std::ranges::fill(f, c.value); continue; }
            if (c.index < 0 || std::size_t(c.index) >= f.size()) continue;
            auto& v = f[std::size_t(c.index)];
            switch (c.op) {
            case BoardControl::set: v = c.value; break;
            case BoardControl::add: v = std::clamp(v + c.value, c.lo, c.hi); break;
            case BoardControl::cycle: v = c.hi > 0. ? std::fmod(v + c.value + c.hi, c.hi) : v; break;
            case BoardControl::pulse: v = c.value; pulsed_.emplace_back(c.field.data(), std::size_t(c.index)); break;
            default: break;
            }
        }
    }

private:
    std::vector<std::pair<std::string, std::size_t>> pulsed_;
};

class ControlDesk final : public ITool {
public:
    ControlDesk() : waiting_(std::size_t(boards_)) {}
    const char* id_cstr() const noexcept override { return "control_desk"; }
    const char* name_cstr() const noexcept override { return "Control desk"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: the number of boards (magic 'HCDK', version 1).
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HCDK"), 1) && w(boards_).ok;
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        int boards{};
        if (!house::open_settings(r, house::magic("HCDK"), 1) || !r(boards).ok || boards < 1 || boards > 256) return false;
        boards_ = boards;
        waiting_.assign(std::size_t(boards_), {});
        return true;
    }
    int32_t row_port_count() const override { return 1 + boards_; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument, 0.f, .1f, "orders", sizeof(BoardControlOrder)};
        return {ToolPortKind::Return, 1.f, .1f + .01f * float(pin), "board", sizeof(BoardControl)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};
        for (BoardControlOrder o{}; ports.consume(ports.host, 0, &o, sizeof(o), &used);)
            if (used == sizeof(o) && o.board >= 0 && o.board < boards_) waiting_[std::size_t(o.board)].push_back(o.control);
        for (int b = 0; b < boards_; ++b)
            for (auto& q = waiting_[std::size_t(b)]; !q.empty() && ports.can_publish(ports.host, 1 + b, 1) &&
                 ports.publish(ports.host, 1 + b, &q.front(), sizeof(BoardControl));) q.pop_front();
    }

private:
    int boards_{1};
    std::vector<std::deque<BoardControl>> waiting_;
};

} // namespace

ITool* make_board_controls() { return new BoardControls(); }
ITool* make_control_desk() { return new ControlDesk(); }

namespace {
class WorkGate final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "work_gate"; }
    const char* name_cstr() const noexcept override { return "Work request"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // No settings (magic 'HWGT', version 1).
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HWGT"), 1);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        return house::open_settings(r, house::magic("HWGT"), 1);
    }
    ToolFlow flow_role() const override { return ToolFlow::Break; }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t pin) const override {
        return pin == 0 ? ToolRowPort{ToolPortKind::Argument, 0.f, .5f, "request", sizeof(std::int32_t)}
                        : ToolRowPort{ToolPortKind::Return, 1.f, .5f, "evaluations", sizeof(std::uint64_t)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        bool requested = false;
        if (context.row_ports) {
            const auto& ports = *context.row_ports;
            std::size_t used{};
            for (std::int32_t r{}; ports.consume(ports.host, 0, &r, sizeof(r), &used);) requested |= used == sizeof(r);
            if (requested) {
                ++evaluations_;
                ports.publish(ports.host, 1, &evaluations_, sizeof(evaluations_));
            }
        }
        context.flow_taken = !requested;
    }
private:
    std::uint64_t evaluations_{};
};
} // namespace

ITool* make_work_gate() { return new WorkGate(); }

} // namespace studio::machines
