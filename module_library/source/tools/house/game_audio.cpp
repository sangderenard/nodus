// The game's speakers and its audio out machine. Machine code: compiled with STUDIO_MACHINE_ROW.
#include "game_audio.h"
#include "row_settings.h"

#include "common/tensors/abstraction/tensor_abi.h"
#include "tool_api.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace studio::machines {
namespace {
constexpr double half_pi = 1.5707963267948966;

// Reads a source block: F64 or F32, rank 1. Empty when it is neither.
std::vector<float> read_signal(std::uint64_t handle) {
    NodusTensorDesc d{};
    if (!handle || nodus_tensor_describe(handle, &d) != NODUS_OK || d.rank != 1 || !d.shape[0]) return {};
    std::vector<float> out(static_cast<std::size_t>(d.shape[0]));
    if (d.dtype == NODUS_DTYPE_F32) {
        if (nodus_tensor_read(handle, 0, out.data(), out.size() * sizeof(float)) != std::int64_t(out.size() * sizeof(float))) out.clear();
    } else if (d.dtype == NODUS_DTYPE_F64) {
        std::vector<double> wide(out.size());
        if (nodus_tensor_read(handle, 0, wide.data(), wide.size() * sizeof(double)) != std::int64_t(wide.size() * sizeof(double))) wide.clear();
        if (wide.empty()) out.clear();
        for (std::size_t i = 0; i < wide.size(); ++i) out[i] = static_cast<float>(wide[i]);
    } else out.clear();
    return out;
}
// Reads a stereo block F32 [frames, 2].
std::vector<float> read_stereo(std::uint64_t handle) {
    NodusTensorDesc d{};
    if (!handle || nodus_tensor_describe(handle, &d) != NODUS_OK || d.rank != 2 || d.dtype != NODUS_DTYPE_F32 ||
        !d.shape[0] || d.shape[1] != 2) return {};
    std::vector<float> out(static_cast<std::size_t>(d.shape[0] * 2));
    if (nodus_tensor_read(handle, 0, out.data(), out.size() * sizeof(float)) != std::int64_t(out.size() * sizeof(float))) out.clear();
    return out;
}
std::uint64_t make_stereo(const std::vector<float>& samples) {
    const std::uint64_t shape[2] = {samples.size() / 2, 2};
    const auto handle = nodus_tensor_create(NODUS_DTYPE_F32, 2, shape);
    if (!handle) return 0;
    if (nodus_tensor_write(handle, 0, samples.data(), samples.size() * sizeof(float)) != std::int64_t(samples.size() * sizeof(float))) {
        nodus_tensor_destroy(handle);
        return 0;
    }
    return handle;
}

class GameSpeaker final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "game_speaker"; }
    const char* name_cstr() const noexcept override { return "Game speaker"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        GameSpeakerSettings s;
        if (!house::open_settings(r, house::magic("HSPK"), 1) || !r(s.gain)(s.pan).ok || !std::isfinite(s.gain) ||
            !std::isfinite(s.pan) || s.gain < 0. || s.pan < -1. || s.pan > 1.)
            return false;
        settings_ = s;
        return true;
    }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument, 0.f, .5f, "signal", 8};
        return {ToolPortKind::Return, 1.f, .5f, "sound", 8};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        const double angle = (settings_.pan + 1.) * half_pi * .5;   // 0 (left) .. pi/2 (right)
        const float left = static_cast<float>(settings_.gain * std::cos(angle)), right = static_cast<float>(settings_.gain * std::sin(angle));
        std::size_t used{};
        for (std::uint64_t block{}; ports.consume(ports.host, 0, &block, sizeof(block), &used);) {
            if (used != sizeof(block) || !block) continue;
            const auto signal = read_signal(block);
            nodus_tensor_destroy(block);
            if (signal.empty() || !ports.can_publish(ports.host, 1, 1)) continue;   // a block the wire cannot take is dropped
            std::vector<float> sound(signal.size() * 2);
            for (std::size_t i = 0; i < signal.size(); ++i) {
                sound[2 * i] = signal[i] * left;
                sound[2 * i + 1] = signal[i] * right;
            }
            auto made = make_stereo(sound);
            if (!made) continue;
            if (!ports.publish(ports.host, 1, &made, sizeof(made))) nodus_tensor_destroy(made);
        }
    }
private:
    GameSpeakerSettings settings_;
};

class GameAudioOut final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "game_audio_out"; }
    const char* name_cstr() const noexcept override { return "Game audio out"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return GameAudioOutSettings{speakers_}.serialize(out); }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::int32_t speakers{};
        if (!house::open_settings(r, house::magic("HAOT"), 1) || !r(speakers).ok || speakers < 1 || speakers > 256) return false;
        speakers_ = speakers;
        return true;
    }
    int32_t row_port_count() const override { return speakers_ + 1; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == speakers_) return {ToolPortKind::Return, 1.f, .5f, "shell audio", 8};
        static thread_local std::string names[1];
        names[0] = "speaker " + std::to_string(pin);
        return {ToolPortKind::Argument, 0.f, (static_cast<float>(pin) + 1.f) / static_cast<float>(speakers_ + 1), names[0].c_str(), 8};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::vector<float> mix;
        std::size_t used{};
        for (int pin = 0; pin < speakers_; ++pin) {
            std::uint64_t block{};
            if (!ports.consume(ports.host, pin, &block, sizeof(block), &used) || used != sizeof(block) || !block) continue;
            const auto sound = read_stereo(block);
            nodus_tensor_destroy(block);
            if (sound.size() > mix.size()) mix.resize(sound.size(), 0.f);
            for (std::size_t i = 0; i < sound.size(); ++i) mix[i] += sound[i];
        }
        if (mix.empty()) return;
        for (auto& s : mix) s = std::clamp(s, -1.f, 1.f);
        if (!ports.can_publish(ports.host, speakers_, 1)) return;   // dropped: the shell's queue stays as short as it is
        auto made = make_stereo(mix);
        if (!made) return;
        if (!ports.publish(ports.host, speakers_, &made, sizeof(made))) nodus_tensor_destroy(made);
    }
private:
    std::int32_t speakers_{1};
};
}  // namespace

ITool* make_game_speaker() { return new GameSpeaker(); }
ITool* make_game_audio_out() { return new GameAudioOut(); }
}  // namespace studio::machines
