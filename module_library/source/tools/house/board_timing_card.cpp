// A board's timing card. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "board_timing_card.h"

#include "row_settings.h"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace studio::machines {
namespace {
class BoardTimingClock final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "board_timing_clock"; }
    const char* name_cstr() const noexcept override { return "Board timing clock"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Legacy external reference (BTCK v1), or a local fitted crystal (BTCK v2).
    bool serialize(OutputArchive& out) const override {
        return BoardTimingClockSettings{crystal_hz_}.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::uint32_t magic{}, version{};
        double hz{};
        if (!r(magic)(version).ok || magic != house::magic("BTCK") || (version != 1 && version != 2) ||
            (version == 2 && (!r(hz).ok || !std::isfinite(hz) || hz <= 0.))) return false;
        crystal_hz_=hz;
        fraction_=0.;
        return true;
    }
    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t) const override {
        return {ToolPortKind::Argument, 0.f, .5f, "room clock", static_cast<std::uint32_t>(sizeof(ClockSample))};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        auto* present = table_doubles(context, "sample_present");
        auto* clock = table_doubles(context, "clock_seconds");
        auto* opportunity = table_doubles(context, "opportunity_index");
        if (!present) return;
        *present = 0.;
        if (!clock || !opportunity) return;
        if (crystal_hz_ > 0.) {
            if (!(context.dt > 0.) || !std::isfinite(context.dt)) return;
            // Preserve the fractional cycle across turns, so quantizing the reference cannot lose time at every tick.
            const double cycles = context.dt*crystal_hz_ + fraction_;
            if (!std::isfinite(cycles)) return;
            const double whole = std::floor(cycles);
            fraction_=cycles-whole;
            *clock += whole/crystal_hz_;
            *opportunity=double(context.tick_id);
            *present=1.;
            return;
        }
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};
        for (ClockSample sample{}; ports.consume(ports.host, 0, &sample, sizeof(sample), &used);) {
            if (used != sizeof(sample)) continue;
            *clock = sample.seconds;
            *opportunity = sample.opportunity;
            *present = 1.;
            break;
        }
    }
private:
    double crystal_hz_{}, fraction_{};
};

class BoardTimingCard final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "board_timing_card"; }
    const char* name_cstr() const noexcept override { return "Board timing card"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: the step field's name (magic 'BTCD', version 1).
    bool serialize(OutputArchive& out) const override { return BoardTimingCardSettings{step_field_}.serialize(out); }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::string field;
        if (!house::open_settings(r, house::magic("BTCD"), 1) || !r(field).ok || field.empty() || field.size() > 256)
            return false;
        step_field_ = std::move(field);
        return true;
    }
    // A Break row: a turn it declines skips the rest of the board's table.
    ToolFlow flow_role() const override { return ToolFlow::Break; }
    void execute_stack(ToolStackContext& context) override {
        context.flow_taken = true;
        context.succeeded = true;
        const auto* present = table_doubles(context, "sample_present");
        const auto* run = table_doubles(context, "run");
        const auto* elapsed = table_doubles(context, "elapsed");
        if (!present || !run || !elapsed || *present == 0. || *run == 0.) return;
        std::uint64_t count{};
        const char* storage{};
        auto* dt = static_cast<double*>(context.object->field(context.object->host, step_field_.c_str(), &count, &storage));
        if (!dt || !storage || std::string_view(storage) != "float64") return;
        std::fill(dt, dt + count, *elapsed);
        context.flow_taken = false;
    }
private:
    std::string step_field_ = "dt";
};
}  // namespace

ITool* make_board_timing_clock() { return new BoardTimingClock(); }
ITool* make_board_timing_card() { return new BoardTimingCard(); }
}
