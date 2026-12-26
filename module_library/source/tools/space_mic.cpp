// space_mic: a microphone in open space. Each cable brings a source's own sound and its place; what this one hears of it
// is late by the distance over the speed of sound and weaker by one over the distance, and what it hears is the sum.
#include "open_space.h"

#include <cmath>
#include <mutex>
#include <numbers>

namespace {
using space::kPast;
constexpr int kSources = space::kMicSources, kOuts = 4, kTaps = 32;
class SpaceMic final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "space_mic"; }
    const char* name_cstr() const noexcept override { return "Microphone"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return kSources + kOuts; }
    ToolRowPort row_port(int32_t pin) const override {
        static constexpr const char* names[]{"from 1", "from 2", "from 3", "from 4", "heard 1", "heard 2", "heard 3", "heard 4"};
        if (pin < 0 || pin >= row_port_count()) return {};
        const bool in = pin < kSources;
        return {in ? ToolPortKind::Argument : ToolPortKind::Return, in ? 0.f : 1.f, float(pin % 4 + 1) / 5, names[pin], sizeof(space::Sound)};
    }
    bool serialize(OutputArchive& out) const override {
        std::lock_guard lock(mutex_);
        house::Writer w{out};
        return house::open_settings(w, space::kMicTag, 1) && w(set_).ok;
    }
    bool deserialize(InputArchive& in) override {
        std::lock_guard lock(mutex_);
        house::Reader r{in};
        space::MicState set;
        if (!house::open_settings(r, space::kMicTag, 1) || !r(set).ok || set.sources > kSources) return false;
        set_ = set;
        has_ = {};
        return true;
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        const auto* ports = context.row_ports;
        if (!ports || !ports->publish || !ports->consume || !ports->connected || !ports->can_publish) return;
        std::lock_guard lock(mutex_);
        for (std::uint32_t s = 0; s < set_.sources; ++s) {
            std::size_t got = 0;
            if (!has_[s]) has_[s] = ports->consume(ports->host, int(s), &now_[s], sizeof(space::Sound), &got) && got == sizeof(space::Sound);
        }
        for (std::uint32_t s = 0; s < set_.sources; ++s) if (!has_[s]) return;
        for (int o = kSources; o < kSources + kOuts; ++o) if (ports->connected(ports->host, o) && !ports->can_publish(ports->host, o, 1)) return;
        space::Sound heard;
        heard.at = now_[0].at;
        heard.place = set_.place;
        for (std::uint32_t s = 0; s < set_.sources; ++s) hear(now_[s], set_.past[s], heard);
        has_ = {};
        for (int o = kSources; o < kSources + kOuts; ++o) if (ports->connected(ports->host, o)) ports->publish(ports->host, o, &heard, sizeof(heard));
    }

private:
    mutable std::mutex mutex_;
    space::MicState set_;
    std::array<space::Sound, kSources> now_{};
    std::array<bool, kSources> has_{};

    void hear(const space::Sound& sound, std::array<float, kPast>& past, space::Sound& heard) const {
        const double x = sound.place[0] - set_.place[0], y = sound.place[1] - set_.place[1], far = std::max(.1, std::hypot(x, y));
        const double late = std::min(far / space::kSpeed * space::kRate + kTaps / 2, double(kPast - kTaps));   // the same half filter for all
        const int whole = int(late);
        std::array<double, kTaps> taps;
        for (int k = 0; k < kTaps; ++k) {      // a delay between two samples: a windowed sinc
            const double t = k - (kTaps / 2 - 1) - (late - whole), a = std::numbers::pi * t;
            taps[std::size_t(k)] = (std::abs(t) < 1e-9 ? 1 : std::sin(a) / a) * (.5 + .5 * std::cos(a / (kTaps / 2 + 1))) / far;
        }
        std::array<float, kPast + space::kHop> all;
        std::copy(past.begin(), past.end(), all.begin());
        std::copy(sound.samples.begin(), sound.samples.end(), all.begin() + kPast);
        for (int n = 0; n < space::kHop; ++n) {
            double v = 0;
            for (int k = 0; k < kTaps; ++k) if (const int from = kPast + n - whole - k + kTaps / 2 - 1; from >= 0 && from < kPast + space::kHop) v += taps[std::size_t(k)] * all[std::size_t(from)];
            heard.samples[std::size_t(n)] += float(v);
        }
        std::copy(all.end() - kPast, all.end(), past.begin());
    }
};
}  // namespace

HOUSE_ROW_PLUGIN(new SpaceMic())
