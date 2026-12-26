// space_source: something that sounds at a place in open space: a voice (syllables of a buzz through two moving
// resonances) or a shaker (bursts of noise). One packet of 128 samples each sixtieth of a second, by the clock.
#include "open_space.h"

#include <chrono>
#include <cmath>
#include <mutex>
#include <numbers>

namespace {
using State = space::SourceState;
class SpaceSource final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "space_source"; }
    const char* name_cstr() const noexcept override { return "Sound source"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 8; }
    ToolRowPort row_port(int32_t pin) const override {
        static constexpr const char* names[]{"to 1", "to 2", "to 3", "to 4", "to 5", "to 6", "to 7", "to 8"};
        return pin < 0 || pin >= 8 ? ToolRowPort{} : ToolRowPort{ToolPortKind::Return, 1.f, float(pin + 1) / 9, names[pin], sizeof(space::Sound)};
    }
    bool serialize(OutputArchive& out) const override {
        std::lock_guard lock(mutex_);
        house::Writer w{out};
        return house::open_settings(w, space::kSourceTag, 1) && w(s_).ok;
    }
    bool deserialize(InputArchive& in) override {
        std::lock_guard lock(mutex_);
        house::Reader r{in};
        State read;
        if (!house::open_settings(r, space::kSourceTag, 1) || !r(read).ok) return false;
        s_ = read;
        due_us_ = 0;
        return true;
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        const auto* ports = context.row_ports;
        if (!ports || !ports->publish || !ports->connected || !ports->can_publish) return;
        std::lock_guard lock(mutex_);
        const double now = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now().time_since_epoch()).count();
        if (due_us_ <= 0) due_us_ = now;
        if (now < due_us_) return;
        for (int pin = 0; pin < 8; ++pin) if (ports->connected(ports->host, pin) && !ports->can_publish(ports->host, pin, 1)) return;
        due_us_ = std::max(due_us_ + s_.set.period_us, now - 4 * s_.set.period_us);
        space::Sound sound;
        sound.at = s_.at;
        sound.place = s_.set.place;
        for (auto& v : sound.samples) v = float(next());
        s_.at += space::kHop;
        for (int pin = 0; pin < 8; ++pin) if (ports->connected(ports->host, pin)) ports->publish(ports->host, pin, &sound, sizeof(sound));
    }

private:
    mutable std::mutex mutex_;
    State s_;
    double due_us_ = 0;

    double chance() {
        auto& x = s_.random;
        if (!x) x = s_.set.seed * 0x9E3779B97F4A7C15ull | 1;
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        return double(x >> 11) * 0x1p-53;
    }
    double next() {
        constexpr double step = 1 / space::kRate;
        auto& s = s_;
        if ((s.left -= step) <= 0) {      // the next syllable or the next pause
            s.sounding = !s.sounding;
            s.left = (s.sounding ? .06 : .03) - std::log1p(-chance()) * (s.set.kind == space::voice ? .55 : .35) / s.set.rate;
            s.target = s.sounding ? .4 + .6 * chance() : 0;
            s.low_to = 280 + 600 * chance();
            s.high_to = 900 + 1700 * chance();
        }
        s.loud += (s.target - s.loud) * .012;
        if (s.set.kind == space::shaker) {
            const double n = 2 * chance() - 1, out = n - .6 * s.last;
            s.last = n;
            return s.loud * out * .5;
        }
        s.low += (s.low_to - s.low) * .003;
        s.high += (s.high_to - s.high) * .003;
        s.bend += (.16 * (2 * chance() - 1) - s.bend) * .002;
        const double f = s.set.pitch * (1 + 4 * s.bend);
        s.phase = std::fmod(s.phase + f * step, 1.);
        double out = 0;
        for (int h = 1; h * f < 3400; ++h) {
            const double a = (h * f - s.low) / 170, b = (h * f - s.high) / 260;
            out += (.12 + std::exp(-a * a) + .6 * std::exp(-b * b)) / std::sqrt(double(h)) * std::sin(2 * std::numbers::pi * h * s.phase);
        }
        return s.loud * out * .35;
    }
};
}  // namespace

HOUSE_ROW_PLUGIN(new SpaceSource())
