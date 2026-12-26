// tensor_hold: keeps one f32 tensor, saved with the canvas. What arrives on "next" replaces it.
//
//   once        the kept tensor, one packet for each time it was set (and one when it is loaded): for the table that
//               works out the next one, so that no change is worked out from a tensor already replaced
//   read 1..24  the kept tensor as it is now, whenever every one of these cables has room: packet n is the same on all
//
// The value is the row's own, so a saved copy of a running graph goes on from it; the packet that was going round is not
// saved, and "once" sends it again when the row is loaded.
#include "tensor_held.h"

#include <iterator>
#include <mutex>

namespace {
constexpr int kReads = 24;
class TensorHold final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "tensor_hold"; }
    const char* name_cstr() const noexcept override { return "Tensor hold"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 2 + kReads; }
    ToolRowPort row_port(int32_t pin) const override {
        static constexpr const char* names[]{"next", "once", "read 1", "read 2", "read 3", "read 4", "read 5", "read 6", "read 7", "read 8", "read 9",
                                             "read 10", "read 11", "read 12", "read 13", "read 14", "read 15", "read 16", "read 17", "read 18",
                                             "read 19", "read 20", "read 21", "read 22", "read 23", "read 24"};
        static_assert(std::size(names) == 2 + kReads);
        if (pin < 0 || pin >= row_port_count()) return {};
        return {pin ? ToolPortKind::Return : ToolPortKind::Argument, pin ? 1.f : 0.f, (float(pin) + 1) / float(3 + kReads), names[pin], 8};
    }
    bool serialize(OutputArchive& out) const override {
        std::lock_guard lock(mutex_);
        house::Writer w{out};
        auto held = held_;
        return house::open_settings(w, house::magic("THLD"), 1) && held.pass(w);
    }
    bool deserialize(InputArchive& in) override {
        std::lock_guard lock(mutex_);
        house::Reader r{in};
        HeldTensor read;
        if (!house::open_settings(r, house::magic("THLD"), 1) || !read.pass(r)) return false;
        held_ = std::move(read);
        owed_ = true;
        return true;
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        const auto* ports = context.row_ports;
        if (!ports || !ports->publish || !ports->consume || !ports->can_publish) return;
        std::lock_guard lock(mutex_);
        std::uint64_t t = 0;
        std::size_t got = 0;
        while (ports->consume(ports->host, 0, &t, sizeof(t), &got) && got == sizeof(t)) {
            if (held_.take(t)) owed_ = true; else context.succeeded = false;
            nodus_tensor_destroy(t);
        }
        if (owed_ && joined(*ports, 1) && ports->can_publish(ports->host, 1, 1) && send(*ports, 1)) owed_ = false;
        bool room = true;
        for (int pin = 2; pin < 2 + kReads && room; ++pin) room = !joined(*ports, pin) || ports->can_publish(ports->host, pin, 1);
        if (!room) return;
        for (int pin = 2; pin < 2 + kReads; ++pin) if (joined(*ports, pin)) send(*ports, pin);
    }

private:
    mutable std::mutex mutex_;
    HeldTensor held_;
    bool owed_ = false;

    static bool joined(const ToolRowPortAccess& ports, int pin) { return ports.connected && ports.connected(ports.host, pin); }
    bool send(const ToolRowPortAccess& ports, int pin) const {
        const std::uint64_t t = held_.copy();
        if (!t) return false;
        if (ports.publish(ports.host, pin, &t, sizeof(t))) return true;
        nodus_tensor_destroy(t);
        return false;
    }
};
}  // namespace

HOUSE_ROW_PLUGIN(new TensorHold())
