// A tone generator's sample clock. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "tone_sample_clock.h"
#include "board_timing_card.h"

#include "tool_api.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace studio::machines {
namespace {
class ToneSampleClock final : public ITool {
public:
    ToneSampleClock(std::string id, double period, std::uint64_t block, int outputs)
        : id_(std::move(id)), period_(period), block_(block), outputs_(outputs) {}
    const char* id_cstr() const noexcept override { return id_.c_str(); }
    const char* name_cstr() const noexcept override { return "Tone sample clock"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 1 + outputs_; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0)
            return {ToolPortKind::Argument, 0.f, .5f, "room clock", static_cast<std::uint32_t>(sizeof(ClockSample))};
        const float at = static_cast<float>(pin) / static_cast<float>(outputs_ + 1);
        return {ToolPortKind::Return, 1.f, at, "block", static_cast<std::uint32_t>(sizeof(block_))};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports || !(period_ > 0.)) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};
        for (ClockSample sample{}; ports.consume(ports.host, 0, &sample, sizeof(sample), &used);) {
            if (used != sizeof(sample) || !std::isfinite(sample.seconds)) continue;
            if (have_last_) owed_ += std::max(0., sample.seconds - last_);
            last_ = sample.seconds;
            have_last_ = true;
        }
        while (owed_ >= period_) {
            for (; next_ < outputs_; ++next_) {
                if (!ports.can_publish(ports.host, 1 + next_, 1)) return;
                ports.publish(ports.host, 1 + next_, &block_, sizeof(block_));
            }
            next_ = 0;
            owed_ -= period_;
        }
    }
private:
    std::string id_;
    double period_;
    std::uint64_t block_;
    int outputs_;
    double last_{}, owed_{};
    bool have_last_{};
    int next_{};
};
}  // namespace

ITool* make_tone_sample_clock(std::string id, double block_period_s, std::uint64_t block, int outputs) {
    return new ToneSampleClock(std::move(id), block_period_s, block, outputs);
}
}
