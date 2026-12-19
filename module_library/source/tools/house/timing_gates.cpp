// The standard timing card standing alone as a gate. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell
// header opens here.
#include "timing_gates.h"

#include "machine_signals.h"
#include "row_settings.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>

namespace studio::machines {
namespace {
enum class Kind { room, desk, render };

template<class T> bool take(const ToolRowPortAccess& ports, int pin, T& value) {
    std::size_t bytes{};
    return ports.consume(ports.host,pin,&value,sizeof(value),&bytes) && bytes == sizeof(value);
}

// A row with no settings beyond its own magic.
class GateRow : public ITool {
public:
    GateRow(const char* id, const char* name, std::uint32_t tag) : id_(id), name_(name), tag_(tag) {}
    const char* id_cstr() const noexcept override { return id_; }
    const char* name_cstr() const noexcept override { return name_; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w,tag_,1) && save(w);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        return house::open_settings(r,tag_,1) && load(r);
    }
protected:
    virtual bool save(house::Writer&) const { return true; }
    virtual bool load(house::Reader&) { return true; }
private:
    const char* id_;
    const char* name_;
    std::uint32_t tag_;
};

class GateIn final : public GateRow {
public:
    GateIn(Kind kind, const char* id, const char* name, std::uint32_t tag) : GateRow(id,name,tag), kind_(kind) {}
    void set_frequency(double frequency) { frequency_ = frequency; }
    int32_t row_port_count() const override { return kind_ == Kind::room ? 2 : kind_ == Kind::desk ? 1 : 0; }
    ToolRowPort row_port(int32_t pin) const override {
        const auto at = .22f+.18f*pin;
        if (pin == 0) return {ToolPortKind::Argument,0.f,at,"room_realtime",sizeof(ClockSample)};
        return {ToolPortKind::Argument,0.f,at,"knob",sizeof(GateKnob)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        auto* clock = table_doubles(context,"clock_seconds");
        auto* opportunity = table_doubles(context,"opportunity_index");
        auto* present = table_doubles(context,"sample_present");
        if (!clock || !opportunity) return;
        if (kind_ == Kind::render) {
            // The row's own measure of wall time: the gate's reading is the wall clock's seconds and this tick.
            using Clock = std::chrono::steady_clock;
            *clock = std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
            *opportunity = double(context.tick_id);
            return;
        }
        auto* frequency = table_doubles(context,"frequency_hz");
        auto* divisor = table_doubles(context,"gate_divisor");
        if (!started_) {
            if (kind_ == Kind::desk && frequency_ > 0. && frequency) *frequency = frequency_;
            started_ = true;
        }
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        if (kind_ == Kind::room)
            for (GateKnob knob; take(ports,1,knob);) {
                if (knob.frequency > 0. && frequency) *frequency = knob.frequency;
                if (divisor) *divisor = std::clamp(*divisor+knob.divisor_steps,1.,1024.);
            }
        if (present) *present = 0.;
        for (ClockSample sample; take(ports,0,sample);) {
            *clock = sample.seconds;
            *opportunity = sample.opportunity;
            if (present) *present = 1.;
            break;
        }
    }
    bool serialize(OutputArchive& out) const override {
        return kind_ == Kind::desk ? DeskTimerInSettings{frequency_}.serialize(out) : GateRow::serialize(out);
    }
protected:
    bool save(house::Writer&) const override { return true; }
    bool load(house::Reader& r) override {
        if (kind_ != Kind::desk) return true;
        double frequency{};
        if (!r(frequency).ok || !(frequency >= 0.) || !std::isfinite(frequency)) return false;
        frequency_ = frequency;
        return true;
    }
private:
    Kind kind_;
    double frequency_{};
    bool started_{};
};

class GateOut final : public GateRow {
public:
    GateOut(Kind kind, const char* id, const char* name, std::uint32_t tag) : GateRow(id,name,tag), kind_(kind) {}
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t pin) const override {
        const auto at = .22f+.18f*pin;
        if (kind_ == Kind::render)
            return pin == 0 ? ToolRowPort{ToolPortKind::Argument,0.f,at,"request",sizeof(FrameRequest)}
                            : ToolRowPort{ToolPortKind::Return,1.f,at,"frame",sizeof(FrameRequest)};
        if (pin == 0) return kind_ == Kind::room ? ToolRowPort{ToolPortKind::Return,1.f,at,"turn",sizeof(Turn)}
                                                 : ToolRowPort{ToolPortKind::Return,1.f,at,"turn",1};
        return {ToolPortKind::Return,1.f,at,"status",sizeof(GateStatus)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        auto* present = table_doubles(context,"sample_present");
        const auto* run = table_doubles(context,"run");
        if (kind_ == Kind::render) return render(context,ports,present,run);
        const bool offered = present && run && *present != 0.;
        const auto* due = table_doubles(context,"due");
        const auto* give_back = table_doubles(context,"give_back");
        const auto* frequency = table_doubles(context,"frequency_hz");
        const auto* divisor = table_doubles(context,"gate_divisor");
        if (offered) {
            ++offers_;
            grants_ += *run != 0.;
            if (kind_ == Kind::room) {
                const Turn turn{due ? *due : 0.,give_back ? *give_back : 0.,*run};
                if (ports.can_publish(ports.host,0,1)) ports.publish(ports.host,0,&turn,sizeof(turn));
            } else pending_ += *run != 0.;
        }
        // A granted turn goes on the timer's wire to the machine it paces.
        const std::uint8_t pulse = 1;
        while (pending_ && ports.can_publish(ports.host,0,1) && ports.publish(ports.host,0,&pulse,sizeof(pulse)))
            --pending_;
        const GateStatus status{frequency ? *frequency : 0.,divisor ? *divisor : 0.,grants_,offers_};
        if (frequency && divisor && (!published_ || status.frequency != last_.frequency ||
                status.divisor != last_.divisor || status.grants != last_.grants || status.offers != last_.offers) &&
            ports.can_publish(ports.host,1,1)) {
            published_ = ports.publish(ports.host,1,&status,sizeof(status)) != 0;
            last_ = status;
        }
    }
private:
    void render(ToolStackContext&, const ToolRowPortAccess& ports, double* present, const double* run) {
        // The turn the law ran on the held request: a grant passes it on.
        const bool armed = present && *present != 0.;
        if (armed && held_ && run && *run != 0. && ports.can_publish(ports.host,1,1)) {
            ports.publish(ports.host,1,&*held_,sizeof(FrameRequest));
            held_.reset();
        }
        if (present) *present = 0.;
        for (FrameRequest request; take(ports,0,request);) {
            // A merged request keeps any redraw it absorbed and the newest sequence.
            if (held_) request[2] = std::max(request[2],(*held_)[2]);
            held_ = request;
        }
        if (present && held_ && ports.can_publish(ports.host,1,1)) *present = 1.;
    }
    Kind kind_;
    std::optional<FrameRequest> held_;
    std::uint64_t pending_{}, grants_{}, offers_{};
    GateStatus last_{};
    bool published_{};
};
} // namespace

ITool* make_room_timing_in() { return new GateIn(Kind::room,"room_timing_in","Room timing card (clock in)",house::magic("RTMI")); }
ITool* make_room_timing_card() { return new GateOut(Kind::room,"room_timing_card","Room timing card",house::magic("RTMC")); }
ITool* make_desk_timer_in() { return new GateIn(Kind::desk,"desk_timer_in","Desk timer (clock in)",house::magic("DTMI")); }
ITool* make_desk_timer() { return new GateOut(Kind::desk,"desk_timer","Desk timer",house::magic("DTMC")); }
ITool* make_render_timing_in() { return new GateIn(Kind::render,"render_timing_in","Render timing card (clock in)",house::magic("RFMI")); }
ITool* make_render_timing_card() { return new GateOut(Kind::render,"render_timing_card","Render timing card",house::magic("RFMC")); }
} // namespace studio::machines
