// The brake wear row (house/brake_wear.h).
#include "brake_wear.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <utility>

namespace studio::machines {
namespace {
constexpr double half_pi = 1.5707963267948966;

class BrakeWearRow final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "brake_wear"; }
    // Settings and state: BrakeWearSettings (magic 'BWER', version 1).
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        BrakeWearSettings s;
        std::uint64_t n{};
        if (!house::open_settings(r, house::magic("BWER"), 1) ||
            !r(s.pos_field)(s.tool_field)(s.fold_lane)(s.rise)(s.wear_per_stroke)(s.shortfall_deg_per_wear)(s.strokes)(n).ok ||
            n < 1 || n > 64 || s.fold_lane > 63 || !std::isfinite(s.rise) || s.rise <= 0. || !std::isfinite(s.wear_per_stroke) ||
            s.wear_per_stroke < 0. || !std::isfinite(s.shortfall_deg_per_wear) || s.shortfall_deg_per_wear < 0.)
            return false;
        s.tools.clear();
        for (std::uint64_t i = 0; i < n; ++i) {
            BrakeTool t;
            if (!r(t.name)(t.strokes)(t.wear).ok || t.name.empty() || t.name.size() >= sizeof(BendRecord::tool) || !std::isfinite(t.wear) ||
                t.wear < 0.)
                return false;
            s.tools.push_back(std::move(t));
        }
        s_ = std::move(s);
        in_stroke_ = false;
        peak_ = 0.;
        records_.clear();
        return true;
    }
    const char* name_cstr() const noexcept override { return "Brake wear"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Return, 1.f, .3f, "bend records", sizeof(BendRecord)};
        return {ToolPortKind::Argument, 0.f, .7f, "clock", sizeof(ClockSample)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        context.flow_taken = false;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};
        for (ClockSample sample{}; ports.consume(ports.host, 1, &sample, sizeof(sample), &used);)
            if (used == sizeof(sample) && std::isfinite(sample.seconds)) clock_ = sample.seconds;
        if (const auto* seconds = table_doubles(context, "clock_seconds"); seconds && std::isfinite(*seconds)) clock_ = *seconds;

        if (const auto* pos = table_doubles(context, s_.pos_field.c_str(), s_.fold_lane + 1); pos && std::isfinite(pos[s_.fold_lane])) {
            const double fold = std::fabs(pos[s_.fold_lane]);
            if (!in_stroke_ && fold > s_.rise) { in_stroke_ = true; peak_ = fold; }
            else if (in_stroke_) {
                peak_ = std::max(peak_, fold);
                if (fold < s_.rise * .5) { stroke(context, peak_); in_stroke_ = false; peak_ = 0.; }
            }
        }
        while (!records_.empty() && ports.can_publish(ports.host, 0, 1) && ports.publish(ports.host, 0, &records_.front(), sizeof(BendRecord)))
            records_.pop_front();
        while (records_.size() > 256) records_.pop_front();   // a record nobody takes is not kept past a backlog
    }

private:
    void stroke(const ToolStackContext& context, double peak_rad) {
        std::size_t tool = 0;
        if (const auto* chosen = table_doubles(context, s_.tool_field.c_str()); chosen && std::isfinite(*chosen) && *chosen >= 0.)
            tool = std::min<std::size_t>(std::size_t(*chosen), s_.tools.size() - 1);
        auto& t = s_.tools[tool];
        const double commanded = peak_rad * 180. / 3.14159265358979323846;
        // The tool as it was for this bend (a die wears under the bend it forms, and shortens the bend by what it had worn
        // before): the shortfall is of the wear the tool carried into the stroke.
        const double delivered = std::max(0., commanded - s_.shortfall_deg_per_wear * t.wear);
        ++s_.strokes;
        ++t.strokes;
        t.wear += s_.wear_per_stroke * peak_rad / half_pi;
        BendRecord record{};
        record.stroke = s_.strokes;
        record.tool_stroke = t.strokes;
        std::memcpy(record.tool, t.name.data(), std::min(t.name.size(), sizeof(record.tool) - 1));
        record.wear = t.wear;
        record.commanded_deg = commanded;
        record.delivered_deg = delivered;
        record.made = clock_;
        records_.push_back(record);
    }

    BrakeWearSettings s_;
    std::deque<BendRecord> records_;
    bool in_stroke_{};
    double peak_{}, clock_{};
};
} // namespace

ITool* make_brake_wear() { return new BrakeWearRow(); }
} // namespace studio::machines
