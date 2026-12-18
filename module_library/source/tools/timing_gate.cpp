// timing_gate: a timing card, Nodus's timing gate (include/ring_clock.h, docs/TIME_AND_DT.md). The first row of the
// table it times, with the Break flow role: when it is taken, the table's turn ends at it and the rows below do no work
// this tick. It never changes the tick, its dt, or the scheduler's order.
//
//   ribbon  timing contracts (TCK1) from the machine's timing mezzanine. The contract's skip count becomes the table's
//           own Nodus skip count, set through the canvas hook port with table -1 (this table): Nodus then runs the
//           table once every skip count + 1 ticks. paused holds the table at this gate: only this row runs, so the
//           next contract still reaches it (a Nodus pause would stop this row too).
//   clock   the card's frequency gate, for a system that keeps its own clock: that system's own time, in its seconds.
//           With frequency_hz > 0 and a clock connected, the table runs once per period of the system's own clock;
//           a slower clock means the table runs less often, at the same step, never a larger one.
//   hooks / results  the canvas hook port the skip count goes through.
// With no contract and no clock the gate is open: the table runs as its own settings say.
//
// Saved state "TGT1" v1: u32 magic, u32 version, the contract, f64 the last period, u32 has a contract, u32 has a clock.
#include "tool_api.h"
#include "value_types.h"
#include "ring_clock.h"
#include "canvas_hook.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <cmath>
#include <cstdio>
#include <deque>

namespace {

constexpr uint32_t kMagic = 0x31544754u;   // "TGT1"
constexpr int32_t kRibbonPort = 0, kHooksPort = 1, kResultsPort = 2, kClockPort = 3;
using nodus::ring_clock::Contract;
namespace hook = nodus::canvas_hook;

class TimingGateTool final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "timing_gate"; }
    const char* name_cstr() const noexcept override { return "Timing gate"; }
    ToolCaps caps() const override { return static_cast<ToolCaps>(0); }
    ToolFlow flow_role() const override { return ToolFlow::Break; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {
        for (uint64_t t : outbox_) nodus_tensor_destroy(t);
        outbox_.clear();
    }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}

    bool serialize(OutputArchive& out) const override {
        const uint32_t head[2] = {kMagic, 1};
        const uint32_t flags[2] = {has_ ? 1u : 0u, has_clock_ ? 1u : 0u};
        return out.write(head, sizeof(head)) && out.write(&contract_, sizeof(contract_)) &&
               out.write(&last_period_, sizeof(last_period_)) && out.write(flags, sizeof(flags));
    }
    bool deserialize(InputArchive& in) override {
        uint32_t head[2] = {}, flags[2] = {};
        Contract c{};
        double last = 0.0;
        if (!in.read(head, sizeof(head)) || head[0] != kMagic || head[1] != 1 || !in.read(&c, sizeof(c)) ||
            !in.read(&last, sizeof(last)) || !in.read(flags, sizeof(flags)))
            return false;
        contract_ = c;
        last_period_ = last;
        has_ = flags[0] != 0;
        has_clock_ = flags[1] != 0;
        return true;
    }

    int32_t row_port_count() const override { return 4; }
    ToolRowPort row_port(int32_t idx) const override {
        switch (idx) {
        case kRibbonPort: return ToolRowPort{ToolPortKind::Argument, 0.0f, 0.2f, "ribbon", sizeof(Contract)};
        case kHooksPort: return ToolRowPort{ToolPortKind::Return, 1.0f, 0.4f, "hooks", 8};
        case kResultsPort: return ToolRowPort{ToolPortKind::Argument, 0.0f, 0.6f, "results", 8};
        case kClockPort: return ToolRowPort{ToolPortKind::Argument, 0.0f, 0.8f, "clock", sizeof(double)};
        default: return ToolRowPort{};
        }
    }

    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        ctx.flow_taken = false;
        const ToolRowPortAccess* rp = ctx.row_ports;
        if (rp && rp->consume) {
            for (;;) {
                uint64_t handle = 0;
                size_t got = 0;
                if (!rp->consume(rp->host, kResultsPort, &handle, sizeof(handle), &got) || got != sizeof(handle)) break;
                hook::Result r{};
                if (handle && nodus_tensor_read(handle, 0, &r, sizeof(r)) == static_cast<int64_t>(sizeof(r)) &&
                    r.magic == hook::kResultMagic && r.status != 1)
                    std::fprintf(stderr, "[timing gate] the canvas refused a setting (op %u)\n", r.op);
                if (handle) nodus_tensor_destroy(handle);
            }
            for (;;) {
                Contract c{};
                size_t got = 0;
                if (!rp->consume(rp->host, kRibbonPort, &c, sizeof(c), &got) || got != sizeof(c)) break;
                if (c.magic != nodus::ring_clock::kContractMagic || c.version != nodus::ring_clock::kVersion) continue;
                take(c);
            }
            for (;;) {
                double seconds = 0.0;
                size_t got = 0;
                if (!rp->consume(rp->host, kClockPort, &seconds, sizeof(seconds), &got) || got != sizeof(seconds)) break;
                clock_ = seconds;
                has_clock_ = true;
            }
        }
        if (rp && rp->publish)
            while (!outbox_.empty() && rp->publish(rp->host, kHooksPort, &outbox_.front(), sizeof(uint64_t)))
                outbox_.pop_front();
        if (has_ && contract_.paused) {
            ctx.flow_taken = true;   // held here: the rows below do no work
            return;
        }
        if (!has_ || contract_.frequency_hz <= 0.0 || !has_clock_) return;   // no frequency gate
        const double period = std::floor(clock_ * contract_.frequency_hz);
        if (resync_ || period < last_period_) {   // a new phase, or the system's clock went back: start from now
            last_period_ = period;
            resync_ = false;
            ctx.flow_taken = true;
            return;
        }
        if (period > last_period_) {
            last_period_ = period;
            return;   // a new period of the system's own clock: the table runs
        }
        ctx.flow_taken = true;
    }

private:
    void take(const Contract& c) {
        if (!has_ || c.skip_count != contract_.skip_count) queue(hook::Op::SetSkipCount, c.skip_count < 0 ? 0 : c.skip_count);
        if (!has_ || c.frequency_hz != contract_.frequency_hz || c.synchronize) resync_ = true;
        contract_ = c;
        has_ = true;
    }
    void queue(hook::Op op, int32_t a) {
        const auto bytes = hook::request(op, ++tag_, -1, -1, a, 0, "", nullptr, 0);
        const uint64_t shape[1] = {bytes.size()};
        const uint64_t t = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
        if (!t) return;
        if (nodus_tensor_write(t, 0, bytes.data(), bytes.size()) != static_cast<int64_t>(bytes.size())) {
            nodus_tensor_destroy(t);
            return;
        }
        outbox_.push_back(t);
    }

    Contract contract_{};
    bool has_ = false, has_clock_ = false, resync_ = false;
    double clock_ = 0.0, last_period_ = 0.0;
    uint64_t tag_ = 0;
    std::deque<uint64_t> outbox_;
};

}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new TimingGateTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
