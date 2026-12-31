// A tone generator's sample clock. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "tone_sample_clock.h"
#include "board_timing_card.h"
#include "row_settings.h"

#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace studio::machines {
namespace {
class ToneSampleClock final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "tone_sample_clock"; }
    const char* name_cstr() const noexcept override { return "Tone sample clock"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: the block period and the number of block wires (magic 'HTSC', version 1).
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HTSC"), 1) && ToneSampleClockSettings{period_, outputs_}.write(w).ok;
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        double period{};
        std::int32_t outputs{};
        if (!house::open_settings(r, house::magic("HTSC"), 1) || !r(period)(outputs).ok ||
            !(period > 0.) || !std::isfinite(period) || outputs < 1 || outputs > 64)
            return false;
        period_ = period;
        outputs_ = outputs;
        held_.assign(static_cast<std::size_t>(outputs), 0);
        next_ = 0;
        return true;
    }
    int32_t row_port_count() const override { return 1 + 2 * outputs_; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0)
            return {ToolPortKind::Argument, 0.f, .5f, "room clock", static_cast<std::uint32_t>(sizeof(ClockSample))};
        const bool blank = pin > outputs_;
        const float at = static_cast<float>(blank ? pin - outputs_ : pin) / static_cast<float>(outputs_ + 1);
        if (blank) return {ToolPortKind::Argument, 0.f, at, "blank", static_cast<std::uint32_t>(sizeof(std::uint64_t))};
        return {ToolPortKind::Return, 1.f, at, "block", static_cast<std::uint32_t>(sizeof(std::uint64_t))};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports || !(period_ > 0.)) return;
        held_.resize(static_cast<std::size_t>(outputs_), 0);
        const auto& ports = *context.row_ports;
        std::size_t used{};
        for (ClockSample sample{}; ports.consume(ports.host, 0, &sample, sizeof(sample), &used);) {
            if (used < sizeof(sample.seconds) || !std::isfinite(sample.seconds)) continue;   // a system clock's reading is its seconds alone
            if (have_last_) owed_ += std::max(0., sample.seconds - last_);
            last_ = sample.seconds;
            have_last_ = true;
        }
        owed_ = std::min(owed_, late_blocks * period_);
        while (owed_ >= period_) {
            for (; next_ < outputs_; ++next_) {
                auto& block = held_[static_cast<std::size_t>(next_)];
                // Plugging a cable into a jack disconnects this crystal's silent normal.
                // The other open jacks still need their clocks.
                if (ports.connected && !ports.connected(ports.host, 1 + next_)) {
                    if (block) nodus_tensor_destroy(block);
                    block = 0;
                    continue;
                }
                // The silent block for this wire: the one in hand, else the mint's next blank.
                if (!block) {
                    if (!ports.consume(ports.host, 1 + outputs_ + next_, &block, sizeof(block), &used)) return;
                    if (used != sizeof(block)) { block = 0; return; }
                }
                if (!block) return;
                if (!ports.can_publish(ports.host, 1 + next_, 1)) return;
                if (!ports.publish(ports.host, 1 + next_, &block, sizeof(block))) return;
                block = 0;
            }
            next_ = 0;
            owed_ -= period_;
        }
    }
private:
    static constexpr double late_blocks = 8.;   // time a rest or a full wire cost beyond these is gone, not played faster later
    double period_ = 1.;
    std::int32_t outputs_ = 1;
    std::vector<std::uint64_t> held_ = std::vector<std::uint64_t>(1, 0);
    double last_{}, owed_{};
    bool have_last_{};
    std::int32_t next_{};
};
}  // namespace

ITool* make_tone_sample_clock() { return new ToneSampleClock(); }
}
