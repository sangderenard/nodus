// power_latch: a power board's latch (owner, 2026-12-18: "latch circuit options on the default power board, and any
// prep on setup into a latched bios procedure that runs any time the machine is turned on from being off").
//
// It reads its board's supply and front switch, latches the machine on or off by its options, and writes its table's
// fields `powered` (1 on, 0 off) and `boot` (1 on the one turn after the machine came on from off, else 0). The rows
// below it are the board's own flow rows reading those fields, so nothing else is needed:
//
//   power_latch | flow_break (powered, expect 0) | flow_if (boot) | <the BIOS procedure> | flow_end | <work rows>
//
// Off, the turn ends at the break and the board does no work. The turn it comes on the BIOS procedure runs, once; every
// later turn skips it. The table's class declares `powered` and `boot` (int64); a table without them only gets the port.
//
// Row ports: 0 "supply" in (float64 volts, the newest kept), 1 "switch" in (int32: any packet is a press),
// 2 "power_good" out (int32 1 / 0, sent when it changes).
//
// Settings (serialize / deserialize), magic 'NPWL', version 1: mode, on volts, off volts, good turns, and the latch's
// own state (latched, was on at loss, good count, last supply), so a saved machine comes back as it was.
//   mode 0 auto        on while the supply is good, off when it fails
//        1 push-on     a press latches it on while the supply is good; a press or a supply failure latches it off
//        2 restore     as push-on, but a machine that was on when the supply failed comes back on when it returns
//        3 always-on   on regardless of the supply
//   on volts / off volts  the supply is good at or above `on`, failed below `off` (hysteresis between)
//   good turns   turns the supply must stay good before the latch closes (the power-good delay)
#include "tool_api.h"

#include <cstdint>
#include <cstring>

namespace {

constexpr std::uint32_t kMagic = 0x4C57504Eu;   // 'NPWL'
constexpr std::uint32_t kVersion = 1;

class PowerLatch final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "power_latch"; }
    const char* name_cstr() const noexcept override { return "Power latch"; }
    ToolCaps caps() const override { return static_cast<ToolCaps>(0); }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 3; }
    ToolRowPort row_port(int32_t i) const override {
        switch (i) {
        case 0: return ToolRowPort{ToolPortKind::Argument, 0.0f, 0.3f, "supply", sizeof(double)};
        case 1: return ToolRowPort{ToolPortKind::Argument, 0.0f, 0.7f, "switch", sizeof(std::int32_t)};
        default: return ToolRowPort{ToolPortKind::Return, 1.0f, 0.5f, "power_good", sizeof(std::int32_t)};
        }
    }

    bool serialize(OutputArchive& out) const override {
        return w(out, kMagic) && w(out, kVersion) && w(out, mode_) && w(out, on_volts_) && w(out, off_volts_) &&
               w(out, good_turns_) && w(out, latched_) && w(out, was_on_) && w(out, good_count_) && w(out, supply_);
    }
    bool deserialize(InputArchive& in) override {
        std::uint32_t magic = 0, version = 0, mode = 0, good_turns = 0, latched = 0, was_on = 0, good_count = 0;
        double on = 0, off = 0, supply = 0;
        if (!r(in, magic) || !r(in, version) || magic != kMagic || version != kVersion || !r(in, mode) || mode > 3 ||
            !r(in, on) || !r(in, off) || off > on || !r(in, good_turns) || !r(in, latched) || !r(in, was_on) ||
            !r(in, good_count) || !r(in, supply))
            return false;
        mode_ = mode; on_volts_ = on; off_volts_ = off; good_turns_ = good_turns;
        latched_ = latched; was_on_ = was_on; good_count_ = good_count; supply_ = supply;
        good_ = supply_ >= on_volts_ || (supply_ >= off_volts_ && latched_ != 0);
        return true;
    }

    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        bool pressed = false;
        if (const ToolRowPortAccess* rp = ctx.row_ports; rp && rp->consume) {
            double v = 0;
            std::size_t n = 0;
            while (rp->consume(rp->host, 0, &v, sizeof(v), &n)) if (n == sizeof(v)) supply_ = v;
            std::int32_t press = 0;
            while (rp->consume(rp->host, 1, &press, sizeof(press), &n)) if (n == sizeof(press)) pressed = !pressed;
        }
        // The supply: good at or above `on`, failed below `off`, as it was between them.
        const bool was_good = good_;
        if (supply_ >= on_volts_) good_ = true;
        else if (supply_ < off_volts_) good_ = false;
        good_count_ = good_ ? (good_count_ < 0xFFFFFFFFu ? good_count_ + 1 : good_count_) : 0;
        const bool ready = good_ && good_count_ >= good_turns_;
        const bool on_before = latched_ != 0;
        switch (mode_) {
        case 0: latched_ = ready ? 1 : 0; break;
        case 1:
            if (!good_) latched_ = 0;
            else if (pressed) latched_ = latched_ ? 0 : (ready ? 1 : 0);
            break;
        case 2:
            if (!good_) { if (was_good && latched_) was_on_ = 1; latched_ = 0; }
            else if (pressed) { latched_ = latched_ ? 0 : (ready ? 1 : 0); was_on_ = 0; }
            else if (was_on_ && ready) { latched_ = 1; was_on_ = 0; }
            break;
        default: latched_ = 1; break;
        }
        const bool on = latched_ != 0;
        const std::int64_t powered = on ? 1 : 0, boot = on && !on_before ? 1 : 0;
        if (ctx.object && ctx.object->field) {
            write_field(*ctx.object, "powered", powered);
            write_field(*ctx.object, "boot", boot);
        }
        if (const ToolRowPortAccess* rp = ctx.row_ports; rp && rp->publish && (on != sent_on_ || !sent_)) {
            const std::int32_t good = on ? 1 : 0;
            if (rp->publish(rp->host, 2, &good, sizeof(good))) { sent_on_ = on; sent_ = true; }
        }
    }

private:
    template <class T> static bool w(OutputArchive& out, const T& v) { return out.write(&v, sizeof(T)); }
    template <class T> static bool r(InputArchive& in, T& v) { return in.read(&v, sizeof(T)); }
    static void write_field(const ToolTableObject& o, const char* name, std::int64_t v) {
        std::uint64_t count = 0;
        const char* storage = nullptr;
        void* p = o.field(o.host, name, &count, &storage);
        if (p && count && storage && !std::strcmp(storage, "int64")) *static_cast<std::int64_t*>(p) = v;
    }

    std::uint32_t mode_ = 0;
    double on_volts_ = 100.0, off_volts_ = 90.0;
    std::uint32_t good_turns_ = 1;
    std::uint32_t latched_ = 0, was_on_ = 0, good_count_ = 0;
    double supply_ = 0.0;
    bool good_ = false, sent_ = false, sent_on_ = false;
};

}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new PowerLatch(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
