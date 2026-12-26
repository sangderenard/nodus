// space_frame: the last 512 samples of three microphones, pushed as one 3 x 512 tensor each time all three have sent. The
// number of its first sample goes out beside it, for whoever puts the frames together again.
#include "open_space.h"
#include "value_types.h"
#include "common/tensors/abstraction/abstract_tensor_handle.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <mutex>

namespace {
constexpr int kMics = 3;
class SpaceFrame final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "space_frame"; }
    const char* name_cstr() const noexcept override { return "Sound frame"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t port_count() const override { return 1; }
    ToolPortSpec port_spec(int32_t idx) const override { return idx == 0 ? ToolPortSpec{ToolPortKind::Return, 1} : ToolPortSpec{}; }
    int32_t row_port_count() const override { return 2 * kMics; }
    ToolRowPort row_port(int32_t pin) const override {
        static constexpr const char* names[]{"mic 1", "mic 2", "mic 3", "when 1", "when 2", "when 3"};
        if (pin < 0 || pin >= row_port_count()) return {};
        const bool in = pin < kMics;
        return {in ? ToolPortKind::Argument : ToolPortKind::Return, in ? 0.f : 1.f, float(pin % kMics + 1) / 4, names[pin], std::uint32_t(in ? sizeof(space::Sound) : 8)};
    }
    bool serialize(OutputArchive& out) const override {
        std::lock_guard lock(mutex_);
        house::Writer w{out};
        return house::open_settings(w, house::magic("SPFR"), 1) && w(past_).ok;
    }
    bool deserialize(InputArchive& in) override {
        std::lock_guard lock(mutex_);
        house::Reader r{in};
        Past past;
        if (!house::open_settings(r, house::magic("SPFR"), 1) || !r(past).ok) return false;
        past_ = past;
        return true;
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = false;
        const auto* ports = context.row_ports;
        if (!ports || !ports->publish || !ports->consume || !context.stack.raw) return;
        std::lock_guard lock(mutex_);
        std::uint64_t at = 0;
        for (int m = 0; m < kMics; ++m) {         // the table waits for all three
            space::Sound s;
            std::size_t got = 0;
            if (!ports->consume(ports->host, m, &s, sizeof(s), &got) || got != sizeof(s)) return;
            auto& past = past_[std::size_t(m)];
            std::copy(past.begin() + space::kHop, past.end(), past.begin());
            std::copy(s.samples.begin(), s.samples.end(), past.end() - space::kHop);
            at = s.at;
        }
        const std::uint64_t shape[2]{kMics, space::kFrame}, first = at + space::kHop - space::kFrame, t = nodus_tensor_create(NODUS_DTYPE_F32, 2, shape);
        if (!t) return;
        if (nodus_tensor_write(t, 0, past_.data(), sizeof(past_)) != std::int64_t(sizeof(past_)) || !raw_stack_push_abstract_tensor(*context.stack.raw, {t})) {
            nodus_tensor_destroy(t);
            return;
        }
        for (int m = 0; m < kMics; ++m) ports->publish(ports->host, kMics + m, &first, sizeof(first));
        context.succeeded = true;
    }

private:
    using Past = std::array<std::array<float, space::kFrame>, kMics>;
    mutable std::mutex mutex_;
    Past past_{};
};
}  // namespace

HOUSE_ROW_PLUGIN(new SpaceFrame())
