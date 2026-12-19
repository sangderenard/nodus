// The pond's fountain. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "pond_fountain.h"
#include "board_timing_card.h"

#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

namespace studio::machines {
namespace {

class PondFountain final : public ITool {
public:
    PondFountain(std::string id, PondSetup setup) : id_(std::move(id)), setup_(setup) {
        s_.liters = setup_.initial;
        int pin = 5;
        for (std::size_t k = 0; k < setup_.laws.size(); ++k) {
            first_pin_[k] = -1;
            if (!setup_.laws[k].carded) continue;
            first_pin_[k] = pin;
            pin += setup_.laws[k].columns + 1;
        }
        pins_ = pin;
    }
    const char* id_cstr() const noexcept override { return id_.c_str(); }
    const char* name_cstr() const noexcept override { return "Pond fountain"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return pins_; }
    ToolRowPort row_port(int32_t pin) const override {
        const float y = (float(pin) + .5f) / float(pins_);
        switch (pin) {
        case 0: return {ToolPortKind::Argument, 0.f, y, "room clock", std::uint32_t(sizeof(ClockSample))};
        case 1: return {ToolPortKind::Argument, 0.f, y, "orders", std::uint32_t(sizeof(PondOrder))};
        case 2: return {ToolPortKind::Return, 1.f, y, "state", std::uint32_t(sizeof(PondState))};
        case 3: return {ToolPortKind::Return, 1.f, y, "level", std::uint32_t(sizeof(PondLevel))};
        case 4: return {ToolPortKind::Argument, 0.f, y, "draws", std::uint32_t(sizeof(double))};
        default: break;
        }
        for (std::size_t k = 0; k < setup_.laws.size(); ++k) {
            const int first = first_pin_[k];
            if (first < 0 || pin < first || pin > first + setup_.laws[k].columns) continue;
            const bool answer = pin == first + setup_.laws[k].columns;
            return {answer ? ToolPortKind::Argument : ToolPortKind::Return, answer ? 0.f : 1.f, y,
                    answer ? "card answer" : "card input", std::uint32_t(sizeof(std::uint64_t))};
        }
        return {ToolPortKind::Argument, 0.f, y, "unused", 8};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        bool changed = false;
        std::size_t used{};
        for (PondOrder order{}; ports.consume(ports.host, 1, &order, sizeof(order), &used);)
            if (used == sizeof(order)) {
                obey(order);
                s_.answered = std::max(s_.answered, order.ticket);
                changed = true;
            }
        // What the ground under the pond took or returned.
        for (double draw{}; ports.consume(ports.host, 4, &draw, sizeof(draw), &used);)
            if (used == sizeof(draw) && std::isfinite(draw)) {
                s_.liters = std::clamp(s_.liters + draw, 0., setup_.capacity);
                drawn_ += draw;
                changed = level_due_ = true;
            }
        // The cards' answers, in the order they were asked.
        for (std::size_t k = 0; k < setup_.laws.size(); ++k) {
            if (first_pin_[k] < 0) continue;
            const int pin = first_pin_[k] + setup_.laws[k].columns;
            for (std::uint64_t packet{}; ports.consume(ports.host, pin, &packet, sizeof(packet), &used);) {
                if (used != sizeof(packet) || !packet) continue;
                double value{};
                const bool read = nodus_tensor_read(packet, 0, &value, sizeof(value)) == int64_t(sizeof(value));
                nodus_tensor_destroy(packet);
                if (read && std::isfinite(value)) received_[k].push_back(value);
            }
        }
        for (ClockSample sample{}; ports.consume(ports.host, 0, &sample, sizeof(sample), &used);) {
            if (used != sizeof(sample) || !std::isfinite(sample.seconds)) continue;
            if (have_clock_) pending_ += std::max(0., sample.seconds - last_clock_);
            last_clock_ = sample.seconds;
            have_clock_ = true;
        }
        if (pending_ >= .125) {
            step(std::exchange(pending_, 0.));
            changed = true;
        }
        // The questions of this step to the fitted cards.
        for (auto& question : questions_) {
            const auto& [stage, values] = question;
            const int first = first_pin_[std::size_t(stage)];
            for (int i = 0; i < setup_.laws[std::size_t(stage)].columns; ++i) {
                if (!ports.can_publish(ports.host, first + i, 1)) continue;
                const std::uint64_t shape[1]{1};
                const auto packet = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
                const double v = values[std::size_t(i)];
                if (!packet || nodus_tensor_write(packet, 0, &v, sizeof(v)) != int64_t(sizeof(v)) ||
                    !ports.publish(ports.host, first + i, &packet, sizeof(packet)))
                    if (packet) nodus_tensor_destroy(packet);
            }
        }
        questions_.clear();
        if (changed) {
            pending_state_ = true;
            outbox_ = s_;
            s_.save_due = false;
        }
        if (changed) level_due_ = true;
        if (level_due_ && ports.can_publish(ports.host, 3, 1)) {
            const PondLevel level{s_.liters, drawn_};
            if (ports.publish(ports.host, 3, &level, sizeof(level))) level_due_ = false;
        }
        if (pending_state_ && ports.can_publish(ports.host, 2, 1)) {
            ports.publish(ports.host, 2, &outbox_, sizeof(outbox_));
            pending_state_ = false;
        }
    }
private:
    void obey(const PondOrder& order) {
        const auto& v = order.value;
        switch (order.kind) {
        case PondOrder::restore:
            if (std::isfinite(v[0])) s_.liters = std::clamp(v[0], 0., setup_.capacity);
            s_.supply = v[1] != 0.;
            if (std::isfinite(v[2])) s_.phase = v[2];
            s_.float_contact = coil_ = v[3] != 0.;
            break;
        case PondOrder::supply:
            s_.supply = v[0] != 0.;
            s_.save_due = true;
            break;
        case PondOrder::tone:
            tone_mode_ = int(v[0]);
            tone_hz_ = v[1];
            break;
        case PondOrder::fitted:
            if (order.stage >= 0 && std::size_t(order.stage) < fitted_.size()) {
                fitted_[std::size_t(order.stage)] = v[0] != 0.;
                received_[std::size_t(order.stage)].clear();
                answers_[std::size_t(order.stage)].clear();
            }
            break;
        case PondOrder::draw:
            if (std::isfinite(v[0])) s_.liters = std::clamp(s_.liters + v[0], 0., setup_.capacity);
            break;
        case PondOrder::level:
            if (std::isfinite(v[0])) s_.liters = std::clamp(v[0], 0., setup_.capacity);
            break;
        default:
            break;
        }
    }
    // A stage's value: its card's answer to the same question last step, when a card is fitted and has answered;
    // otherwise its compiled law. A fitted card is asked every time.
    double evaluate(std::size_t stage, std::span<const double> values) {
        const auto& law = setup_.laws[stage];
        const auto use = uses_[stage]++;
        if (law.carded && fitted_[stage]) {
            std::array<double,4> question{};
            for (std::size_t i = 0; i < values.size() && i < 4; ++i) question[i] = values[i];
            questions_.emplace_back(int(stage), question);
            if (stage == 0) s_.asked = question;
            if (use < answers_[stage].size()) {
                s_.card_used[stage] = true;
                if (stage == 0) {
                    s_.answered_aperture = answers_[stage][use];
                    s_.answered_question = last_asked_;
                }
                return answers_[stage][use];
            }
        }
        s_.card_used[stage] = false;
        double inputs[4]{}, result{};
        for (std::size_t i = 0; i < values.size(); ++i) inputs[law.inputs[i]] = values[i];
        law.call(inputs, &result);
        return result;
    }
    // An eighth of a second or more of the fountain: the shell's step, moved here unchanged.
    void step(double elapsed) {
        auto& p = s_;
        last_asked_ = p.asked;
        // Last step's questions were answered in order: this step's uses read those answers.
        for (std::size_t k = 0; k < answers_.size(); ++k) {
            if (!received_[k].empty()) answers_[k].assign(received_[k].begin(), received_[k].end());
            received_[k].clear();
            uses_[k] = 0;
        }
        p.clock += elapsed;
        const bool waiting = tone_mode_ == 1;
        const auto rate = tone_mode_ == 2 ? std::clamp(tone_hz_ / 880., .125, 3.) : .46;
        if (!waiting) p.phase = std::fmod(p.phase + 2. * std::numbers::pi * rate * elapsed, 2. * std::numbers::pi);
        p.gate = waiting ? 0. : .60 + .38 * std::sin(p.phase);
        p.aperture = std::clamp(evaluate(0, std::array{p.gate, setup_.angle}), 0., 1.);
        p.flow = p.supply ? std::clamp(evaluate(1, std::array{250000., p.aperture, setup_.length}), 0., 1.) : 0.;
        if (setup_.float_switch) {
            p.float_contact = evaluate(3, std::array{p.liters, setup_.fill_low, setup_.fill_high,
                                                     double(p.float_contact)}) > .5;
            // The fill valve's coil follows the contact the float sent it last step.
            const bool fill = setup_.fill_wired && coil_;
            coil_ = p.float_contact;
            p.fill_flow = p.supply && fill ?
                std::clamp(evaluate(1, std::array{250000., .40, setup_.fill_length}), 0., .5) : 0.;
        }
        p.liters = std::clamp(evaluate(2, std::array{p.liters, p.flow + p.fill_flow, elapsed, setup_.capacity}), 0.,
                              setup_.capacity);
        save_elapsed_ += elapsed;
        if (save_elapsed_ >= 5.) {
            save_elapsed_ = 0.;
            p.save_due = true;
        }
    }

    std::string id_;
    PondSetup setup_;
    PondState s_, outbox_;
    std::array<int,4> first_pin_{};
    int pins_{5};
    double drawn_{};
    bool level_due_{true};
    std::array<bool,4> fitted_{};
    std::array<std::vector<double>,4> received_, answers_;
    std::array<std::size_t,4> uses_{};
    std::vector<std::pair<int,std::array<double,4>>> questions_;
    std::array<double,4> last_asked_{};
    int tone_mode_{};
    double tone_hz_{}, last_clock_{}, pending_{}, save_elapsed_{};
    bool have_clock_{}, coil_{}, pending_state_{};
};

}

ITool* make_pond_fountain(std::string id, PondSetup setup) { return new PondFountain(std::move(id), setup); }

}
