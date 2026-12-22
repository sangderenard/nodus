// The brake wear row (house/brake_wear.h).
#include "brake_wear.h"
#include "records_cabinet.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <limits>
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
    bool serialize(OutputArchive& out) const override {
        auto saved = s_;
        saved.pending.assign(records_.begin(),records_.end());
        saved.in_stroke = in_stroke_;
        saved.have_written = have_written_;
        saved.tool = tool_;
        saved.station = station_;
        saved.peak = peak_;
        saved.shortfall = shortfall_;
        saved.raw = raw_;
        saved.written = written_;
        saved.radius = radius_;
        saved.clock = clock_;
        return saved.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        BrakeWearSettings s;
        std::uint64_t n{};
        std::uint32_t magic{}, version{};
        if (!r(magic)(version).ok || magic != house::magic("BWER") || version < 1 || version > 5 ||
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
        s.version = version;
        if (version >= 2) {
            if (!r(s.thickness)(s.nose_radius)(s.elongation)(s.elongation_spread)(s.bends).ok ||
                !std::isfinite(s.thickness) || s.thickness < 0. || !std::isfinite(s.nose_radius) || s.nose_radius < 0. ||
                !std::isfinite(s.elongation) || s.elongation < 0. || !std::isfinite(s.elongation_spread) ||
                s.elongation_spread < 0. || s.elongation_spread >= 1.) return false;
            for (const auto& bend : s.bends)
                if (!std::isfinite(bend.x) || !std::isfinite(bend.y) || !std::isfinite(bend.radius) || bend.radius < 0.) return false;
        }
        if (version >= 3 && (!r(s.lot).ok || (!s.lot.empty() &&
            (!cabinet_token(s.lot) || s.lot.size() >= sizeof(CabinetRecord::lot))))) return false;
        if (version >= 4 && (!r(s.pending)(s.in_stroke)(s.have_written)(s.tool)(s.station)(s.peak)(s.shortfall)
                              (s.raw)(s.written)(s.radius)(s.clock).ok ||
            s.in_stroke > 1 || s.have_written > 1 || s.tool >= s.tools.size() || s.station > s.bends.size() ||
            !std::isfinite(s.peak) || !std::isfinite(s.shortfall) || !std::isfinite(s.raw) ||
            !std::isfinite(s.written) || !std::isfinite(s.radius) || !std::isfinite(s.clock))) return false;
        if (version >= 5) {
            if (!r(s.stock.material)(s.stock.form_key)(s.stock.grade)(s.stock.thickness)(s.stock.width)(s.stock.length)
                (s.stock.nominal_yield_mpa)(s.selected)(s.certificate_requested)(s.certificate_resolved)(s.certificate_sent)
                (s.certificate_accepted)(s.certified_thickness)(s.certified_elongation)(s.certified_yield_mpa).ok ||
                s.stock.material.empty()||s.stock.form_key.empty()||s.stock.grade.empty()||
                !positive(s.stock.thickness)||!positive(s.stock.width)||!positive(s.stock.length)||!positive(s.stock.nominal_yield_mpa)||
                s.stock.thickness!=s.thickness||s.selected.serial>std::uint64_t(std::numeric_limits<std::int64_t>::max())||
                (s.selected.serial&&!cabinet_token(cabinet_text(s.selected.lot)))||
                s.certificate_requested>1||s.certificate_resolved>1||s.certificate_sent>1||s.certificate_accepted>1||
                (s.certificate_sent&&!s.certificate_resolved)||(s.certificate_resolved&&!s.certificate_requested)||
                (s.certificate_requested&&!s.selected.serial)||(s.certificate_accepted&&(!s.certificate_resolved||
                !positive(s.certified_thickness)||!positive(s.certified_elongation)||!positive(s.certified_yield_mpa)))) return false;
        }
        s_ = std::move(s);
        // A query interrupted by a save can be requested again with its same physical serial.
        // Late duplicate answers are ignored once the certificate has resolved.
        if (s_.version>=5&&!s_.certificate_resolved) s_.certificate_requested=0;
        asked_ = false;
        certified_ = false;
        if (version>=5 && s_.certificate_accepted) {
            certified_=true;thickness_=s_.certified_thickness;elongation_=s_.certified_elongation;
        }
        in_stroke_ = s_.in_stroke;
        have_written_ = s_.have_written;
        tool_ = std::size_t(s_.tool);
        station_ = s_.station;
        peak_ = s_.peak;
        shortfall_ = s_.shortfall;
        raw_ = s_.raw;
        written_ = s_.written;
        radius_ = s_.radius;
        clock_ = s_.clock;
        records_.assign(s_.pending.begin(),s_.pending.end());
        s_.pending.clear();
        return true;
    }
    const char* name_cstr() const noexcept override { return "Brake wear"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return s_.version>=5 ? 6 : s_.lot.empty() ? 2 : 4; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Return, 1.f, .3f, "bend records", record_size()};
        if (pin == 2) return {ToolPortKind::Return, 1.f, .7f, "stock query", sizeof(CabinetQuery)};
        if (pin == 3) return {ToolPortKind::Argument, 0.f, .3f, "mill certificate", sizeof(CabinetAnswer)};
        if (pin == 4) return {ToolPortKind::Argument, 0.f, .9f, "selected blank", sizeof(SheetBlank)};
        if (pin == 5) return {ToolPortKind::Return, 1.f, .9f, "sheet certificate receipt", sizeof(SheetCertificateReceipt)};
        return {ToolPortKind::Argument, 0.f, .7f, "clock", sizeof(ClockSample)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        context.flow_taken = false;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};
        if (s_.version>=5) {
            certify_selected(ports);
            if (!s_.certificate_sent||!s_.certificate_accepted) return;
        } else if (!s_.lot.empty()) {
            if (!asked_ && ports.can_publish(ports.host,2,1)) {
                CabinetQuery q{};
                q.ticket = 1;
                q.kind = cabinet_stock;
                q.by = std::uint32_t(QueryBy::lot);
                q.limit = 1;
                cabinet_put(q.key,s_.lot);
                asked_ = ports.publish(ports.host,2,&q,sizeof(q)) != 0;
            }
            for (CabinetAnswer answer{}; ports.consume(ports.host,3,&answer,sizeof(answer),&used);) {
                if (used != sizeof(answer) || answer.ticket != 1) continue;
                if (answer.result != 0) {
                    if (!certified_) context.succeeded = false;
                    continue;
                }
                const auto& r = answer.record;
                const double t = r.stock.dimensions[std::size_t(StockDimension::thickness)];
                const double width = r.stock.dimensions[std::size_t(StockDimension::width)];
                const double length = r.stock.dimensions[std::size_t(StockDimension::length)];
                if (r.kind != cabinet_stock || r.family != std::uint32_t(StockFamily::metal) ||
                    cabinet_text(r.lot) != s_.lot || cabinet_text(r.version) != "sheet" ||
                    !(t > 0.) || !std::isfinite(t) || !(width > 0.) || !std::isfinite(width) ||
                    !(length > 0.) || !std::isfinite(length) ||
                    !(r.prop[2] > 0.) || !std::isfinite(r.prop[2])) { context.succeeded = false; continue; }
                thickness_ = t;
                elongation_ = r.prop[2] / 100.;
                certified_ = true;
            }
        }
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
            if (!in_stroke_ && fold > s_.rise) {
                in_stroke_ = true;
                peak_ = fold;
                tool_ = tool_in_use(context);
                shortfall_ = s_.shortfall_deg_per_wear * s_.tools[tool_].wear * pi / 180.;
                contact(context, s_.tools[tool_].wear);
            }
            else if (in_stroke_) {
                peak_ = std::max(peak_, fold);
                if (fold < s_.rise * .5) { stroke(peak_); in_stroke_ = false; peak_ = 0.; }
            }
            // The delivered bend is the pose: a worn tool bends the part (and shows the beam) less than commanded, by the
            // shortfall the tool carried into this stroke.
            if (in_stroke_) {
                written_ = sign * std::max(0., fold - shortfall_);
                *pos = written_;
                have_written_ = true;
            } else have_written_ = false;
        }
        // The axes keep moving while the certificate travels. Never issue an unverified good bend.
        if (!s_.lot.empty() && !certified_) return;
        while (!records_.empty() && ports.can_publish(ports.host, 0, 1)) {
            auto record = records_.front();
            record.thickness = certified_ ? thickness_ : s_.thickness;
            record.elongation = certified_ ? elongation_ : s_.elongation;
            if (record.thickness > 0.) {
                const double strain = record.thickness / (2. * record.inside_radius + record.thickness);
                const double low = s_.elongation * (1. - s_.elongation_spread);
                const double high = s_.elongation * (1. + s_.elongation_spread);
                record.crack_probability = high == low ? double(strain >= high) : std::clamp((strain-low)/(high-low),0.,1.);
                // The mill has already sampled the heat. Do not apply its spread twice.
                record.cracked = certified_ ? strain >= record.elongation :
                    double(cabinet_mix(record.stroke) >> 11) / 9007199254740992.0 < record.crack_probability;
                if (record.cracked) record.delivered_deg = 0.;
            }
            if (!ports.publish(ports.host, 0, &record, record_size())) break;
            records_.pop_front();
        }
    }

private:
    static bool positive(double value) {return std::isfinite(value)&&value>0.;}
    bool compatible(const CabinetRecord& record) const {
        const auto& dimensions=record.stock.dimensions;
        return record.kind==cabinet_stock&&record.family==std::uint32_t(StockFamily::metal)&&
            cabinet_text(record.lot)==cabinet_text(s_.selected.lot)&&cabinet_text(record.version)=="sheet"&&
            cabinet_text(record.model)==s_.stock.material&&cabinet_text(record.stock.form_key)==s_.stock.form_key&&
            cabinet_text(record.stock.grade)==s_.stock.grade&&
            dimensions[std::size_t(StockDimension::thickness)]==s_.stock.thickness&&
            dimensions[std::size_t(StockDimension::width)]==s_.stock.width&&
            dimensions[std::size_t(StockDimension::length)]==s_.stock.length&&
            positive(record.prop[0])&&positive(record.prop[2]);
    }
    void certify_selected(const ToolRowPortAccess& ports) {
        std::size_t used{};
        if (!in_stroke_&&records_.empty()&&(!s_.selected.serial||s_.certificate_sent)) {
            SheetBlank next{};
            if (ports.consume(ports.host,4,&next,sizeof(next),&used)&&used==sizeof(next)&&next.serial&&
                next.serial<=std::uint64_t(std::numeric_limits<std::int64_t>::max())&&cabinet_token(cabinet_text(next.lot))) {
                s_.selected=next;
                s_.certificate_requested=s_.certificate_resolved=s_.certificate_sent=s_.certificate_accepted=0;
                s_.certified_thickness=s_.certified_elongation=s_.certified_yield_mpa=0.;
                certified_=false;
            }
        }
        if (s_.selected.serial&&!s_.certificate_requested&&ports.can_publish(ports.host,2,1)) {
            CabinetQuery query{};
            query.ticket=std::int64_t(s_.selected.serial);query.kind=cabinet_stock;
            query.by=std::uint32_t(QueryBy::lot);query.limit=1;
            cabinet_put(query.key,cabinet_text(s_.selected.lot));
            s_.certificate_requested=ports.publish(ports.host,2,&query,sizeof(query))!=0;
        }
        for(CabinetAnswer answer{};ports.consume(ports.host,3,&answer,sizeof(answer),&used);) {
            if (used!=sizeof(answer)||!s_.certificate_requested||s_.certificate_resolved||
                answer.ticket!=std::int64_t(s_.selected.serial)) continue;
            s_.certificate_resolved=1;
            if (answer.result==0&&compatible(answer.record)) {
                s_.certificate_accepted=1;
                certified_=true;
                s_.certified_thickness=thickness_=answer.record.stock.dimensions[std::size_t(StockDimension::thickness)];
                s_.certified_elongation=elongation_=answer.record.prop[2]/100.;
                s_.certified_yield_mpa=answer.record.prop[0];
            }
        }
        if (s_.certificate_resolved&&!s_.certificate_sent&&ports.can_publish(ports.host,5,1)) {
            const SheetCertificateReceipt receipt{s_.selected,s_.certificate_accepted};
            s_.certificate_sent=ports.publish(ports.host,5,&receipt,sizeof(receipt))!=0;
        }
    }
    std::uint32_t record_size() const {
        return std::uint32_t(s_.version == 1 ? legacy_bend_record_size : s_.version == 2 ? v2_bend_record_size : sizeof(BendRecord));
    }

    void contact(const ToolStackContext& context, double wear) {
        radius_ = s_.nose_radius + wear;
        station_ = 0;
        const auto* x = lane_of(context, s_.pos_field.c_str(), 0);
        const auto* y = lane_of(context, s_.pos_field.c_str(), 1);
        if (x && y && std::isfinite(*x) && std::isfinite(*y) && !s_.bends.empty()) {
            const auto distance = [&](const BrakeBend& b) { return std::hypot(b.x - *x, b.y - *y); };
            const auto bend = std::min_element(s_.bends.begin(), s_.bends.end(),
                [&](const BrakeBend& a, const BrakeBend& b) { return distance(a) < distance(b); });
            radius_ = bend->radius + wear;
            station_ = std::uint64_t(bend - s_.bends.begin()) + 1;
        }
    }

    std::size_t tool_in_use(const ToolStackContext& context) const {
        if (const auto* chosen = lane_of(context, s_.tool_field.c_str(), 0); chosen && std::isfinite(*chosen) && *chosen >= 0.)
            return std::min<std::size_t>(std::size_t(*chosen), s_.tools.size() - 1);
        return 0;
    }
    void stroke(double peak_rad) {
        auto& t = s_.tools[tool_];
        const double commanded = peak_rad * 180. / pi;
        // The tool as it was for this bend (a die wears under the bend it forms, and shortens the bend by what it had worn
        // before): the shortfall is of the wear the tool carried into the stroke.
        const double delivered = std::max(0., commanded - s_.shortfall_deg_per_wear * t.wear);
        ++s_.strokes;
        ++t.strokes;
        // The authored Archard law's plastic load is linear in yield for this exact sheet geometry.
        const auto yield_ratio=s_.version>=5?s_.certified_yield_mpa/s_.stock.nominal_yield_mpa:1.;
        t.wear += s_.wear_per_stroke * yield_ratio * peak_rad / half_pi;
        BendRecord record{};
        record.stroke = s_.strokes;
        record.tool_stroke = t.strokes;
        std::memcpy(record.tool, t.name.data(), std::min(t.name.size(), sizeof(record.tool) - 1));
        record.wear = t.wear;
        record.commanded_deg = commanded;
        record.station = station_;
        record.inside_radius = radius_;
        record.delivered_deg = delivered;
        record.made = clock_;
        records_.push_back(record);
    }

    BrakeWearSettings s_;
    std::deque<BendRecord> records_;
    bool in_stroke_{}, have_written_{};
    bool asked_{}, certified_{};
    std::size_t tool_{};
    std::uint64_t station_{};
    double peak_{}, clock_{}, shortfall_{}, raw_{}, written_{}, radius_{}, thickness_{}, elongation_{};
};
} // namespace

ITool* make_brake_wear() { return new BrakeWearRow(); }
} // namespace studio::machines
