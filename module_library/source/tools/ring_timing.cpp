// ring_timing: a machine's timing mezzanine, over its IBM ring card (include/ring_clock.h). It is the first chip of the
// machine's ring board, so what the clock delivered to this machine is on top of the stack when it runs:
//   - a tick contract (TCK1): kept; the machine's clock runs from it;
//   - a canvas hook request (NHK1): handed to this machine's canvas hook port, so the clock sets things deep inside
//     the machine through its one ring connection.
// Every tick it is given, once it holds a contract, it advances the machine's clock by the tick's dt at the contract's
// rate and sends a sample down "ribbon" to the machine's timing cards. Until a contract arrives the clock is quiet:
// nothing goes down the ribbon.
//
// Ports: 0 "ribbon" (Return: ring_clock::Sample), 1 "hooks" (Return: requests to the hook port), 2 "results"
// (Argument: the hook port's results).
// Saved state "RTM1" v1: u32 magic, u32 version, u32 has a contract, the contract, f64 the clock's seconds.
#include "tool_api.h"
#include "value_types.h"
#include "ring_clock.h"
#include "canvas_hook.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <cstdio>
#include <deque>

namespace {

constexpr uint32_t kMagic = 0x314D5452u;   // "RTM1"
constexpr int32_t kRibbonPort = 0, kHooksPort = 1, kResultsPort = 2;
using nodus::ring_clock::Contract;
using nodus::ring_clock::Sample;

class RingTimingTool final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "ring_timing"; }
    const char* name_cstr() const noexcept override { return "Ring timing"; }
    ToolCaps caps() const override { return static_cast<ToolCaps>(0); }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {
        for (uint64_t t : outbox_) nodus_tensor_destroy(t);
        outbox_.clear();
    }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}

    bool serialize(OutputArchive& out) const override {
        const uint32_t head[3] = {kMagic, 1, has_ ? 1u : 0u};
        return out.write(head, sizeof(head)) && out.write(&contract_, sizeof(contract_)) &&
               out.write(&seconds_, sizeof(seconds_));
    }
    bool deserialize(InputArchive& in) override {
        uint32_t head[3] = {};
        Contract c{};
        double s = 0.0;
        if (!in.read(head, sizeof(head)) || head[0] != kMagic || head[1] != 1 || !in.read(&c, sizeof(c)) ||
            !in.read(&s, sizeof(s)))
            return false;
        has_ = head[2] != 0;
        contract_ = c;
        seconds_ = s;
        return true;
    }

    int32_t row_port_count() const override { return 3; }
    ToolRowPort row_port(int32_t idx) const override {
        switch (idx) {
        case kRibbonPort: return ToolRowPort{ToolPortKind::Return, 1.0f, 0.3f, "ribbon", sizeof(Sample)};
        case kHooksPort: return ToolRowPort{ToolPortKind::Return, 1.0f, 0.7f, "hooks", 8};
        case kResultsPort: return ToolRowPort{ToolPortKind::Argument, 0.0f, 0.7f, "results", 8};
        default: return ToolRowPort{};
        }
    }

    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        const ToolRowPortAccess* rp = ctx.row_ports;
        if (rp && rp->consume)
            for (;;) {
                uint64_t handle = 0;
                size_t got = 0;
                if (!rp->consume(rp->host, kResultsPort, &handle, sizeof(handle), &got) || got != sizeof(handle)) break;
                nodus::canvas_hook::Result r{};
                if (handle && nodus_tensor_read(handle, 0, &r, sizeof(r)) == static_cast<int64_t>(sizeof(r)) &&
                    r.magic == nodus::canvas_hook::kResultMagic && r.status != 1)
                    std::fprintf(stderr, "[ring timing] the machine's canvas refused a request (op %u)\n", r.op);
                if (handle) nodus_tensor_destroy(handle);
            }
        // What the clock delivered to this machine.
        if (RawStackFrame* frame = ctx.stack.raw) {
            nodus::tensors::AbstractTensorHandle top{};
            uint32_t magic = 0;
            if (raw_stack_peek_abstract_tensor(*frame, top) && (magic = magic_of(top.id)) != 0) {
                raw_stack_pop_abstract_tensor(*frame, top);
                if (magic == nodus::ring_clock::kContractMagic) {
                    Contract c{};
                    if (nodus_tensor_read(top.id, 0, &c, sizeof(c)) == static_cast<int64_t>(sizeof(c))) {
                        contract_ = c;
                        has_ = true;
                        if (c.synchronize != 0.0) {
                            seconds_ = c.seconds;
                            sync_pulse_ = true;
                        }
                    }
                    nodus_tensor_destroy(top.id);
                } else {
                    outbox_.push_back(top.id);   // a hook request, for this machine's canvas
                }
            }
        }
        if (rp && rp->publish)
            while (!outbox_.empty() && rp->publish(rp->host, kHooksPort, &outbox_.front(), sizeof(uint64_t)))
                outbox_.pop_front();
        if (!has_) return;   // a quiet clock
        seconds_ += ctx.dt * contract_.rate;
        const Sample s{seconds_, contract_.rate, contract_.frequency_hz, contract_.gate_divisor, contract_.enabled,
                       sync_pulse_ ? 1.0 : 0.0};
        sync_pulse_ = false;
        if (rp && rp->publish) rp->publish(rp->host, kRibbonPort, &s, sizeof(s));
    }

private:
    // TCK1 or NHK1 for a whole U8 tensor of that kind; 0 for anything else.
    static uint32_t magic_of(uint64_t id) {
        NodusTensorDesc d{};
        uint32_t magic = 0;
        if (!id || nodus_tensor_describe(id, &d) != NODUS_OK || d.dtype != NODUS_DTYPE_U8 || d.rank != 1 ||
            nodus_tensor_read(id, 0, &magic, sizeof(magic)) != static_cast<int64_t>(sizeof(magic)))
            return 0;
        if (magic == nodus::ring_clock::kContractMagic && d.shape[0] == sizeof(Contract)) return magic;
        if (magic == nodus::canvas_hook::kRequestMagic && d.shape[0] >= sizeof(nodus::canvas_hook::RequestHead)) return magic;
        return 0;
    }

    bool has_ = false, sync_pulse_ = false;
    Contract contract_{};
    double seconds_ = 0.0;
    std::deque<uint64_t> outbox_;
};

}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new RingTimingTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
