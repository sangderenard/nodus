// A card asker. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "card_asker.h"

#include "row_settings.h"
#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <deque>
#include <optional>
#include <vector>

namespace studio::machines {
namespace {

class CardAsker final : public ITool {
public:
    CardAsker() : results_(std::size_t(outputs_)) {}
    const char* id_cstr() const noexcept override { return "card_asker"; }
    const char* name_cstr() const noexcept override { return "Card asker"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: the card's input and output counts (magic 'HCAK', version 1).
    bool serialize(OutputArchive& out) const override {
        return CardAskerSettings{inputs_, outputs_}.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        int inputs{}, outputs{};
        constexpr int cap = int(CardAsk::capacity);
        if (!house::open_settings(r, house::magic("HCAK"), 1) || !r(inputs)(outputs).ok ||
            inputs < 0 || inputs > cap || outputs < 0 || outputs > cap)
            return false;
        inputs_ = inputs;
        outputs_ = outputs;
        waiting_.clear();
        on_card_.reset();
        results_.assign(std::size_t(outputs_), {});
        return true;
    }
    int32_t row_port_count() const override { return 3 + inputs_ + outputs_; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument, 0.f, .1f, "ask", sizeof(CardAsk)};
        if (pin == 1) return {ToolPortKind::Return, 1.f, .1f, "answer", sizeof(CardAnswer)};
        if (pin == 2 + inputs_ + outputs_) return {ToolPortKind::Argument, 0.f, .95f, "card power", sizeof(std::int32_t)};
        const bool out = pin - 2 < inputs_;
        return {out ? ToolPortKind::Return : ToolPortKind::Argument, out ? 1.f : 0.f, .2f + .02f * float(pin),
                out ? "card input" : "card result", sizeof(std::uint64_t)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};
        for (CardAsk ask{}; ports.consume(ports.host, 0, &ask, sizeof(ask), &used);)
            if (used == sizeof(ask)) waiting_.push_back(ask);
        // The card's power good line, where it has one. A question the card was given and could not answer before it went
        // off is put again when it is back.
        for (std::int32_t good{}; ports.consume(ports.host, 2 + inputs_ + outputs_, &good, sizeof(good), &used);) {
            if (used != sizeof(good)) continue;
            powered_ = good != 0;
            if (!powered_ && on_card_) { waiting_.push_front(*on_card_); on_card_.reset(); }
        }
        for (int r = 0; r < outputs_; ++r)
            for (std::uint64_t packet{}; ports.consume(ports.host, 2 + inputs_ + r, &packet, sizeof(packet), &used);) {
                if (used != sizeof(packet) || !packet) continue;
                double value{};
                const bool read = nodus_tensor_read(packet, 0, &value, sizeof(value)) == int64_t(sizeof(value));
                nodus_tensor_destroy(packet);
                if (read && on_card_) results_[std::size_t(r)].push_back(value);
            }
        if (on_card_ && outputs_ && std::ranges::all_of(results_, [](const auto& q) { return !q.empty(); })) {
            CardAnswer answer{on_card_->ticket, {}};
            for (int r = 0; r < outputs_; ++r) {
                answer.values[std::size_t(r)] = results_[std::size_t(r)].front();
                results_[std::size_t(r)].pop_front();
            }
            if (ports.can_publish(ports.host, 1, 1) && ports.publish(ports.host, 1, &answer, sizeof(answer)))
                on_card_.reset();
        }
        if (!on_card_ && powered_ && !waiting_.empty()) {
            const auto ask = waiting_.front();
            for (int i = 0; i < inputs_; ++i) {
                const std::uint64_t shape[1]{1};
                const auto packet = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
                const double v = ask.values[std::size_t(i)];
                if (!packet || nodus_tensor_write(packet, 0, &v, sizeof(v)) != int64_t(sizeof(v)) ||
                    !ports.publish(ports.host, 2 + i, &packet, sizeof(packet))) {
                    if (packet) nodus_tensor_destroy(packet);
                    return;   // the cable is full: the question waits for the next turn
                }
            }
            waiting_.pop_front();
            on_card_ = ask;
            for (auto& q : results_) q.clear();
        }
    }

private:
    int inputs_{1}, outputs_{1};
    std::deque<CardAsk> waiting_;
    std::optional<CardAsk> on_card_;
    bool powered_{true};
    std::vector<std::deque<double>> results_;
};

} // namespace

ITool* make_card_asker() { return new CardAsker(); }

} // namespace studio::machines
