// The standard timing card standing alone as a gate. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell
// header opens here.
#include "timing_gates.h"

#include "machine_signals.h"
#include "tool_api.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <vector>

namespace studio::machines {
namespace {
struct Turn { double due{}, give_back{}, run{}; };

class Gate {
public:
    explicit Gate(TimingCardLayout layout) : layout_(std::move(layout)), slots_(layout_.initial) {
        if (!layout_.law || layout_.clock < 0 || layout_.opportunity < 0 || layout_.run < 0 || layout_.frequency < 0 ||
            layout_.divisor < 0 || layout_.due < 0 || layout_.give_back < 0)
            throw std::runtime_error("The timing gate's law has no gate columns");
        for (const auto slot : layout_.buffer_slot) buffers_.push_back(&slots_.at(std::size_t(slot)));
    }
    bool evaluate(double seconds, double opportunity) {
        slots_[layout_.clock] = seconds;
        slots_[layout_.opportunity] = opportunity;
        const int32_t extent{};
        layout_.law(buffers_.data(),&extent);
        for (const auto& [state,next] : layout_.retained) slots_[std::size_t(state)] = slots_[std::size_t(next)];
        ++offers;
        const bool run = slots_[layout_.run] != 0.;
        grants += run;
        return run;
    }
    Turn turn() const { return {slots_[layout_.due],slots_[layout_.give_back],slots_[layout_.run]}; }
    double& frequency() { return slots_[layout_.frequency]; }
    double& divisor() { return slots_[layout_.divisor]; }
    GateStatus status() { return {frequency(),divisor(),grants,offers}; }
    std::uint64_t grants{}, offers{};
private:
    TimingCardLayout layout_;
    std::vector<double> slots_;
    std::vector<void*> buffers_;
};

template<class T> bool take(const ToolRowPortAccess& ports, int pin, T& value) {
    std::size_t bytes{};
    return ports.consume(ports.host,pin,&value,sizeof(value),&bytes) && bytes == sizeof(value);
}

class GateRow final : public ITool {
public:
    enum Kind { room_card, desk_timer, render_card };
    GateRow(const char* id, Kind kind, TimingCardLayout layout, double frequency)
        : id_(id), kind_(kind), gate_(std::move(layout)) {
        if (frequency > 0.) gate_.frequency() = frequency;
    }
    const char* id_cstr() const noexcept override { return id_; }
    const char* name_cstr() const noexcept override { return id_; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return kind_ == room_card ? 4 : kind_ == desk_timer ? 3 : 2; }
    ToolRowPort row_port(int32_t pin) const override {
        const auto at = .22f+.18f*pin;
        if (kind_ == render_card)
            return pin == 0 ? ToolRowPort{ToolPortKind::Argument,0.f,at,"request",sizeof(FrameRequest)}
                            : ToolRowPort{ToolPortKind::Return,1.f,at,"frame",sizeof(FrameRequest)};
        if (pin == 0) return {ToolPortKind::Argument,0.f,at,"room_realtime",sizeof(ClockSample)};
        if (pin == 1) return kind_ == room_card ? ToolRowPort{ToolPortKind::Return,1.f,at,"turn",sizeof(Turn)}
                                           : ToolRowPort{ToolPortKind::Return,1.f,at,"turn",1};
        if (kind_ == room_card && pin == 2) return {ToolPortKind::Argument,0.f,at,"knob",sizeof(GateKnob)};
        return {ToolPortKind::Return,1.f,at,"status",sizeof(GateStatus)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        try {
            bool changed = !published_;
            if (kind_ == render_card) {
                for (FrameRequest request; take(ports,0,request);) {
                    // A merged request keeps any redraw it absorbed and the newest sequence.
                    if (held_) request[2] = std::max(request[2],(*held_)[2]);
                    held_ = request;
                }
                if (!held_ || !ports.can_publish(ports.host,1,1)) return;
                using Clock = std::chrono::steady_clock;
                const auto seconds = std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
                if (!gate_.evaluate(seconds,double(context.tick_id))) return;
                ports.publish(ports.host,1,&*held_,sizeof(FrameRequest));
                held_.reset();
                return;
            }
            if (kind_ == room_card)
                for (GateKnob knob; take(ports,2,knob);) {
                    if (knob.frequency > 0.) gate_.frequency() = knob.frequency;
                    gate_.divisor() = std::clamp(gate_.divisor()+knob.divisor_steps,1.,1024.);
                    changed = true;
                }
            if (kind_ == room_card) {
                for (ClockSample sample; ports.can_publish(ports.host,1,1) && take(ports,0,sample);) {
                    gate_.evaluate(sample.seconds,sample.opportunity);
                    const auto turn = gate_.turn();
                    ports.publish(ports.host,1,&turn,sizeof(turn));
                    changed = true;
                }
            } else {
                for (ClockSample sample; take(ports,0,sample);) {
                    pending_ += gate_.evaluate(sample.seconds,sample.opportunity);
                    changed = true;
                }
                // A granted turn goes on the timer's wire to the machine it paces.
                const std::uint8_t pulse = 1;
                while (pending_ && ports.can_publish(ports.host,1,1) && ports.publish(ports.host,1,&pulse,sizeof(pulse)))
                    --pending_;
            }
            const int status_pin = kind_ == room_card ? 3 : 2;
            if (changed && ports.can_publish(ports.host,status_pin,1)) {
                const auto status = gate_.status();
                published_ = ports.publish(ports.host,status_pin,&status,sizeof(status)) != 0;
            }
        } catch (...) {
            context.succeeded = false;
        }
    }
private:
    const char* id_;
    Kind kind_;
    Gate gate_;
    std::optional<FrameRequest> held_;
    std::uint64_t pending_{};
    bool published_{};
};
} // namespace

ITool* make_room_timing_card(const char* id, TimingCardLayout layout) { return new GateRow(id,GateRow::room_card,std::move(layout),0.); }
ITool* make_desk_timer(const char* id, TimingCardLayout layout, double frequency) {
    return new GateRow(id,GateRow::desk_timer,std::move(layout),frequency);
}
ITool* make_render_timing_card(const char* id, TimingCardLayout layout) { return new GateRow(id,GateRow::render_card,std::move(layout),0.); }
} // namespace studio::machines
