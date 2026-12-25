// power_switch: a machine's rear rocker, a contact in series on its power board. The mains line comes in on the inlet's
// side of the contact; the latch below it (power_latch) has its supply from the other side. Closed, the latch sees the
// line's volts; open, it sees none and goes off as it does when the supply fails. No order goes to the latch.
//
//   power_switch | power_latch | flow_break (powered, expect 0) | flow_if (boot) | <the BIOS procedure> | flow_end | ...
//
// Volts here are line to common, as the mains outlet sends them. The common and the ground go past the switch to the
// board and are not broken by it (engine_toy cooling_parts.switch_circuit draws the three conductors).
//
// Row ports: 0 "line" in (float64 volts, the newest kept), 1 "paddle" in (int32: a packet moves the rocker to its other
// position), 2 "load" out (float64 volts past the contact, sent when they change).
//
// Settings, magic 'NPSW', version 1: closed (0 / 1) and the line's last volts, so a saved machine keeps its rocker where
// it was left.
#include "tool_api.h"

#include <cstdint>

namespace {

constexpr std::uint32_t kMagic = 0x5753504Eu;   // 'NPSW'
constexpr std::uint32_t kVersion = 1;

class PowerSwitch final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "power_switch"; }
    const char* name_cstr() const noexcept override { return "Power switch"; }
    ToolCaps caps() const override { return static_cast<ToolCaps>(0); }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 3; }
    ToolRowPort row_port(int32_t i) const override {
        switch (i) {
        case 0: return ToolRowPort{ToolPortKind::Argument, 0.0f, 0.3f, "line", sizeof(double)};
        case 1: return ToolRowPort{ToolPortKind::Argument, 0.0f, 0.7f, "paddle", sizeof(std::int32_t)};
        default: return ToolRowPort{ToolPortKind::Return, 1.0f, 0.5f, "load", sizeof(double)};
        }
    }

    bool serialize(OutputArchive& out) const override {
        return w(out, kMagic) && w(out, kVersion) && w(out, closed_) && w(out, line_);
    }
    bool deserialize(InputArchive& in) override {
        std::uint32_t magic = 0, version = 0, closed = 0;
        double line = 0;
        if (!r(in, magic) || !r(in, version) || magic != kMagic || version != kVersion || !r(in, closed) || closed > 1 ||
            !r(in, line))
            return false;
        closed_ = closed; line_ = line; sent_ = false;
        return true;
    }

    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        const ToolRowPortAccess* rp = ctx.row_ports;
        if (!rp) return;
        if (rp->consume) {
            double v = 0;
            std::int32_t press = 0;
            std::size_t n = 0;
            while (rp->consume(rp->host, 0, &v, sizeof(v), &n)) if (n == sizeof(v)) line_ = v;
            while (rp->consume(rp->host, 1, &press, sizeof(press), &n)) if (n == sizeof(press)) closed_ ^= 1u;
        }
        const double load = closed_ ? line_ : 0.0;
        if (rp->publish && (!sent_ || load != sent_volts_) && rp->publish(rp->host, 2, &load, sizeof(load))) {
            sent_volts_ = load;
            sent_ = true;
        }
    }

private:
    template <class T> static bool w(OutputArchive& out, const T& v) { return out.write(&v, sizeof(T)); }
    template <class T> static bool r(InputArchive& in, T& v) { return in.read(&v, sizeof(T)); }

    std::uint32_t closed_ = 1;
    double line_ = 0.0, sent_volts_ = 0.0;
    bool sent_ = false;
};

}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new PowerSwitch(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
