// The brake wear row (house/brake_wear.h).
#include "brake_wear.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <string_view>
#include <utility>

namespace studio::machines {
namespace {
constexpr double half_pi = 1.5707963267948966;
constexpr double pi = 3.14159265358979323846;

// The double in lane `lane` of a table field: a float64 field, or a byte field holding doubles (the motion card's `pos`
// is uint8 x 40: five axes of eight bytes). Null when the field is neither or too short.
double* lane_of(const ToolStackContext& context, const char* name, std::uint64_t lane) {
    if (!context.object || !context.object->field) return nullptr;
    std::uint64_t have{};
    const char* storage{};
    auto* data = context.object->field(context.object->host, name, &have, &storage);
    if (!data || !storage) return nullptr;
    const std::string_view kind(storage);
    const std::uint64_t doubles = kind == "float64" ? have : kind == "uint8" ? have / 8 : 0;
    return lane < doubles ? reinterpret_cast<double*>(static_cast<char*>(data) + lane * 8) : nullptr;
}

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
        have_written_ = false;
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

        if (auto* pos = lane_of(context, s_.pos_field.c_str(), s_.fold_lane); pos && std::isfinite(*pos)) {
            // The lane as the motion chip left it, unless it still holds what this row put there last turn (a card that is
            // not moving does not rewrite its axes).
            const bool ours = have_written_ && *pos == written_;
            const double sign = (ours ? raw_ : *pos) < 0. ? -1. : 1.;
            const double fold = std::fabs(ours ? raw_ : *pos);
            raw_ = ours ? raw_ : *pos;
            if (!in_stroke_ && fold > s_.rise) { in_stroke_ = true; peak_ = fold; shortfall_ = shortfall_rad(context); }
            else if (in_stroke_) {
                peak_ = std::max(peak_, fold);
                if (fold < s_.rise * .5) { stroke(context, peak_); in_stroke_ = false; peak_ = 0.; }
            }
            // The delivered bend is the pose: a worn tool bends the part (and shows the beam) less than commanded, by the
            // shortfall the tool carried into this stroke.
            if (in_stroke_) {
                written_ = sign * std::max(0., fold - shortfall_);
                *pos = written_;
                have_written_ = true;
            } else have_written_ = false;
        }
        while (!records_.empty() && ports.can_publish(ports.host, 0, 1) && ports.publish(ports.host, 0, &records_.front(), sizeof(BendRecord)))
            records_.pop_front();
        while (records_.size() > 256) records_.pop_front();   // a record nobody takes is not kept past a backlog
    }

private:
    std::size_t tool_in_use(const ToolStackContext& context) const {
        if (const auto* chosen = lane_of(context, s_.tool_field.c_str(), 0); chosen && std::isfinite(*chosen) && *chosen >= 0.)
            return std::min<std::size_t>(std::size_t(*chosen), s_.tools.size() - 1);
        return 0;
    }
    // The shortfall (radians) the tool in use carries into a stroke starting now.
    double shortfall_rad(const ToolStackContext& context) const {
        return s_.shortfall_deg_per_wear * s_.tools[tool_in_use(context)].wear * pi / 180.;
    }
    void stroke(const ToolStackContext& context, double peak_rad) {
        auto& t = s_.tools[tool_in_use(context)];
        const double commanded = peak_rad * 180. / pi;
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
    bool in_stroke_{}, have_written_{};
    double peak_{}, clock_{}, shortfall_{}, raw_{}, written_{};
};
} // namespace

ITool* make_brake_wear() { return new BrakeWearRow(); }
} // namespace studio::machines
