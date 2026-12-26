// space_listener: hears what the demixing made of three sources beside what the sources really were at the first
// microphone, and says how far each one stands above everything else (open_space.h Score), every two seconds over the
// last five. Set with a folder it also keeps the sound there: the microphone, and what came out for each source.
#include "open_space.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <mutex>

namespace {
constexpr int kSources = 3, kPins = 2 * kSources + 1;       // made 1..3, true 1..3, the microphone
constexpr std::uint64_t kKept = 65536, kSpan = std::uint64_t(5 * space::kRate) / space::kHop * space::kHop;
double now_ms() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
class SpaceListener final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "space_listener"; }
    const char* name_cstr() const noexcept override { return "Listener"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return kPins; }
    ToolRowPort row_port(int32_t pin) const override {
        static constexpr const char* names[]{"made 1", "made 2", "made 3", "true 1", "true 2", "true 3", "mic"};
        return pin < 0 || pin >= kPins ? ToolRowPort{} : ToolRowPort{ToolPortKind::Argument, 0.f, float(pin + 1) / 8, names[pin], sizeof(space::Sound)};
    }
    bool serialize(OutputArchive& out) const override {
        std::lock_guard lock(mutex_);
        house::Writer w{out};
        return house::open_settings(w, space::kListenerTag, 1) && w(folder_)(heard_)(scores_).ok;
    }
    bool deserialize(InputArchive& in) override {
        std::lock_guard lock(mutex_);
        house::Reader r{in};
        if (!house::open_settings(r, space::kListenerTag, 1) || !r(folder_)(heard_)(scores_).ok) return false;
        for (auto& c : channels_) c = {};
        first_ = ~0ull;
        return true;
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        const auto* ports = context.row_ports;
        if (!ports || !ports->consume) return;
        std::lock_guard lock(mutex_);
        for (int pin = 0; pin < kPins; ++pin) {
            space::Sound s;
            for (std::size_t got = 0; ports->consume(ports->host, pin, &s, sizeof(s), &got) && got == sizeof(s);) take(channels_[std::size_t(pin)], s, pin);
        }
        std::uint64_t end = ~0ull;
        for (const auto& c : channels_) end = std::min(end, c.end);
        if (!end) return;
        if (first_ == ~0ull) { first_ = scored_ = end; return; }
        if (end < scored_ + 2 * kSpan / 5 || end < first_ + kSpan) return;
        scored_ = end;
        score(end);
        if (!folder_.empty()) keep(end);
    }

private:
    struct Channel { std::vector<float> samples; std::vector<double> came; std::uint64_t end = 0; };
    mutable std::mutex mutex_;
    std::string folder_;
    space::Heard heard_;
    std::vector<space::Score> scores_;
    std::array<Channel, kPins> channels_;
    std::array<std::vector<float>, kSources + 1> tape_;
    std::uint64_t first_ = ~0ull, scored_ = 0, taped_ = 0;

    void take(Channel& c, const space::Sound& s, int pin) {
        if (c.samples.empty()) { c.samples.resize(kKept); c.came.resize(kKept / space::kHop); }
        if (pin < kSources) {
            ++heard_.packets;
            if (c.end && s.at != c.end) ++heard_.gaps;
        }
        for (int n = 0; n < space::kHop; ++n) c.samples[(s.at + std::uint64_t(n)) % kKept] = s.samples[std::size_t(n)];
        c.came[s.at / space::kHop % c.came.size()] = now_ms();
        c.end = s.at + space::kHop;
    }
    // How far `is` stands above the rest of `in`, whatever its loudness.
    double above(int in, int is, std::uint64_t end) const {
        double ab = 0, aa = 0, bb = 0;
        for (std::uint64_t n = end - kSpan; n < end; ++n) {
            const double a = channels_[std::size_t(in)].samples[n % kKept], b = channels_[std::size_t(is)].samples[n % kKept];
            ab += a * b; aa += a * a; bb += b * b;
        }
        const double part = bb > 0 ? ab * ab / bb : 0;
        return 10 * std::log10((part + 1e-12) / (aa - part + 1e-12));
    }
    void score(std::uint64_t end) {
        space::Score s;
        s.seconds = double(end) / space::kRate;
        std::array<std::array<double, kSources>, kSources> made{};
        for (int k = 0; k < kSources; ++k) {
            s.before[std::size_t(k)] = float(above(kPins - 1, kSources + k, end));
            for (int o = 0; o < kSources; ++o) made[std::size_t(o)][std::size_t(k)] = above(o, kSources + k, end);
        }
        std::array<std::uint32_t, kSources> order{0, 1, 2};
        double best = -1e18;
        do {
            double sum = 0;
            for (std::size_t k = 0; k < kSources; ++k) sum += made[order[k]][k];
            if (sum > best) { best = sum; s.output = order; }
        } while (std::next_permutation(order.begin(), order.end()));
        for (std::size_t k = 0; k < kSources; ++k) s.after[k] = float(made[s.output[k]][k]);
        scores_.push_back(s);
        double late = 0;
        for (std::uint64_t n = end - kSpan; n < end; n += space::kHop) {
            const auto slot = n / space::kHop % (kKept / space::kHop);
            for (std::size_t o = 0; o < kSources; ++o) late += channels_[o].came[slot] - channels_[kPins - 1].came[slot];
        }
        heard_.late_ms = late / double(kSources * kSpan / space::kHop);
    }
    void keep(std::uint64_t end) {
        if (!taped_) taped_ = end - kSpan;
        for (std::size_t c = 0; c <= kSources; ++c) {
            const auto& from = channels_[c == kSources ? kPins - 1 : scores_.back().output[c]].samples;
            for (auto n = taped_; n < end; ++n) tape_[c].push_back(from[n % kKept]);
            if (tape_[c].size() < std::size_t(15 * space::kRate)) continue;     // a copy that runs a moment writes nothing
            write(folder_ + (c == kSources ? "/microphone.wav" : "/source " + std::to_string(c + 1) + ".wav"), tape_[c]);
        }
        taped_ = end;
        for (auto& t : tape_) if (t.size() > std::size_t(300 * space::kRate)) t.erase(t.begin(), t.begin() + std::ptrdiff_t(60 * space::kRate));
    }
    static void write(const std::string& path, const std::vector<float>& samples) {
        float top = 1e-6f;
        for (const float v : samples) top = std::max(top, std::abs(v));
        std::vector<std::int16_t> pcm(samples.size());
        for (std::size_t n = 0; n < pcm.size(); ++n) pcm[n] = std::int16_t(samples[n] / top * 30000);
        const std::uint32_t bytes = std::uint32_t(pcm.size() * 2), rate = std::uint32_t(space::kRate);
        const std::uint32_t head[11]{0x46464952, 36 + bytes, 0x45564157, 0x20746D66, 16, 0x00010001, rate, rate * 2, 0x00100002, 0x61746164, bytes};
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(head), sizeof(head));
        out.write(reinterpret_cast<const char*>(pcm.data()), std::streamsize(bytes));
    }
};
}  // namespace

HOUSE_ROW_PLUGIN(new SpaceListener())
