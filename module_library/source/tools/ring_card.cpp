// ring_card: a machine's IBM ring card (owner, 2026-12-18). It is a row of the machine's own ring board, just before
// its stack pack. What the machine wants its outer canvas to set (a canvas hook request, include/canvas_hook.h)
// arrives on "requests"; the card puts one request a tick on the stack, addressed to its rack's ring controller. The
// machine's stack goes out through its ring to the rack, and down the rack to the controller, which hands it to the
// rack's canvas. One a tick, because the address on top is what the controller answers to.
//
// Ports: 0 "requests" (NHK1 U8 tensors). A v2 station also delivers addressed NHR1 on port 1 "replies".
// Saved state "RCD1": u32 magic, u32 version, u64 the ring controller's address. The rack sets it.
#include "tool_api.h"
#include "value_types.h"
#include "canvas_hook.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <deque>

namespace {

constexpr uint32_t kMagic = 0x31444352u;   // "RCD1"
constexpr int32_t kRequestsPort = 0;

class RingCardTool final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "ring_card"; }
    const char* name_cstr() const noexcept override { return "Ring card"; }
    ToolCaps caps() const override { return static_cast<ToolCaps>(0); }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {
        for (uint64_t t : waiting_) nodus_tensor_destroy(t);
        waiting_.clear();
        if (reply_) nodus_tensor_destroy(reply_);
        reply_ = 0;
    }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}

    bool serialize(OutputArchive& out) const override {
        const uint32_t head[2] = {kMagic, receive_ ? 2u : 1u};
        return out.write(head, sizeof(head)) && out.write(&controller_, sizeof(controller_));
    }
    bool deserialize(InputArchive& in) override {
        uint32_t head[2] = {};
        uint64_t address = 0;
        if (!in.read(head, sizeof(head)) || head[0] != kMagic || (head[1] != 1 && head[1] != 2) ||
            !in.read(&address, sizeof(address)))
            return false;
        controller_ = address;
        receive_ = head[1] == 2;
        return true;
    }

    int32_t row_port_count() const override { return receive_ ? 2 : 1; }
    ToolRowPort row_port(int32_t idx) const override {
        if (idx == kRequestsPort) return ToolRowPort{ToolPortKind::Argument, 0.0f, 0.5f, "requests", 8};
        if (idx == 1 && receive_) return ToolRowPort{ToolPortKind::Return, 1.0f, 0.5f, "replies", 8};
        return ToolRowPort{};
    }

    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        const ToolRowPortAccess* rp = ctx.row_ports;
        if (rp && rp->consume)
            for (;;) {
                uint64_t handle = 0;
                size_t got = 0;
                if (!rp->consume(rp->host, kRequestsPort, &handle, sizeof(handle), &got) || got != sizeof(handle)) break;
                if (handle) waiting_.push_back(handle);
            }
        RawStackFrame* frame = ctx.stack.raw;
        if (receive_ && frame && !reply_) {
            nodus::tensors::AbstractTensorHandle top{};
            uint32_t magic = 0;
            if (raw_stack_peek_abstract_tensor(*frame, top) &&
                nodus_tensor_read(top.id, 0, &magic, sizeof(magic)) == sizeof(magic) &&
                magic == nodus::canvas_hook::kResultMagic && raw_stack_pop_abstract_tensor(*frame, top))
                reply_ = top.id;
        }
        if (reply_ && rp && rp->publish && rp->publish(rp->host, 1, &reply_, sizeof(reply_))) reply_ = 0;
        if (!frame || waiting_.empty() || !controller_) return;
        if (!raw_stack_push_abstract_tensor(*frame, {waiting_.front()})) return;
        const ValueTypeId address = ValueTypeRegistry::global().builtin(VT_ROW_ADDRESS);
        if (!raw_stack_push_known_type(*frame, &controller_, address, sizeof(controller_))) {
            nodus::tensors::AbstractTensorHandle back{};
            raw_stack_pop_abstract_tensor(*frame, back);
            return;
        }
        waiting_.pop_front();
    }

private:
    uint64_t controller_ = 0;
    uint64_t reply_ = 0;
    bool receive_ = false;
    std::deque<uint64_t> waiting_;
};

}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new RingCardTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
