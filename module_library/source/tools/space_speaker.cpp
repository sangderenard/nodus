// space_speaker: frames of 512 samples, each 128 on from the last, added where they lie over one another: the sound again.
#include "open_space.h"
#include "value_types.h"
#include "common/tensors/abstraction/abstract_tensor_handle.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <mutex>

namespace {
class SpaceSpeaker final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "space_speaker"; }
    const char* name_cstr() const noexcept override { return "Speaker"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 3; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument, 0.f, .3f, "frame", 8};
        if (pin == 1) return {ToolPortKind::Argument, 0.f, .7f, "when", 8};
        return pin == 2 ? ToolRowPort{ToolPortKind::Return, 1.f, .5f, "sound", sizeof(space::Sound)} : ToolRowPort{};
    }
    bool serialize(OutputArchive& out) const override {
        std::lock_guard lock(mutex_);
        house::Writer w{out};
        return house::open_settings(w, house::magic("SPSP"), 1) && w(next_)(sum_).ok;
    }
    bool deserialize(InputArchive& in) override {
        std::lock_guard lock(mutex_);
        house::Reader r{in};
        return house::open_settings(r, house::magic("SPSP"), 1) && r(next_)(sum_).ok;
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = false;
        const auto* ports = context.row_ports;
        if (!ports || !ports->publish || !ports->consume) return;
        std::lock_guard lock(mutex_);
        std::uint64_t t = 0, at = 0;
        std::size_t got = 0;
        if (!ports->consume(ports->host, 0, &t, sizeof(t), &got) || !ports->consume(ports->host, 1, &at, sizeof(at), &got)) return;   // the table waits for both
        std::array<float, space::kFrame> frame{};
        const bool read = nodus_tensor_read(t, 0, frame.data(), sizeof(frame)) == std::int64_t(sizeof(frame));
        nodus_tensor_destroy(t);
        if (!read) return;
        if (at != next_) sum_ = {};
        next_ = at + space::kHop;
        for (std::size_t k = 0; k < sum_.size(); ++k) sum_[k] += frame[k];
        space::Sound sound;
        sound.at = at;
        std::copy(sum_.begin(), sum_.begin() + space::kHop, sound.samples.begin());
        std::copy(sum_.begin() + space::kHop, sum_.end(), sum_.begin());
        std::fill(sum_.end() - space::kHop, sum_.end(), 0.f);
        ports->publish(ports->host, 2, &sound, sizeof(sound));
        context.succeeded = true;
    }

private:
    mutable std::mutex mutex_;
    std::uint64_t next_ = 0;
    std::array<float, space::kFrame> sum_{};
};
}  // namespace

HOUSE_ROW_PLUGIN(new SpaceSpeaker())
