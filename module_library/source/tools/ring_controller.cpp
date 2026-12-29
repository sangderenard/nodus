// ring_controller: a rack's IBM ring controller (owner, 2026-12-18). It is the rack's own row, after its machines and
// before its stack pack, on an addressed rack table: a request a machine puts on the ring, addressed to it, comes down
// the rack and is delivered here. It takes the request off the stack and hands it to its canvas's hook port
// (include/canvas_hook.h), so the canvas, with its own operators, sets what the machine asked for: a cable's contract,
// a port's empty setting, a table's loopback. Nothing reaches into another row.
//
// A request naming table -1 means this rack: the controller writes the rack's table in before handing it on.
// Requests are NHK1 U8 tensors; anything else on top of the stack is left as it is. Results come back on "results";
// a refused request is reported on stderr.
//
// Ports: 0 "hooks" (Return: requests, to the hook port), 1 "results" (Argument: the hook port's results).
// Saved state "RCT1": u32 magic, u32 version, i32 the rack's table. V2 adds the u64 return station:
// requests retain their scope and hook results are addressed back to the station around the closed ring.
#include "tool_api.h"
#include "value_types.h"
#include "canvas_hook.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <cstdio>
#include <deque>

namespace {

constexpr uint32_t kMagic = 0x31544352u;   // "RCT1"
constexpr int32_t kHooksPort = 0, kResultsPort = 1;
constexpr size_t kModuleOffset = 24;       // RequestHead::module

class RingControllerTool final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "ring_controller"; }
    const char* name_cstr() const noexcept override { return "Ring controller"; }
    ToolCaps caps() const override { return static_cast<ToolCaps>(0); }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {
        for (uint64_t t : outbox_) nodus_tensor_destroy(t);
        outbox_.clear();
        if (reply_) nodus_tensor_destroy(reply_);
        reply_ = 0;
    }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}

    bool serialize(OutputArchive& out) const override {
        const uint32_t head[2] = {kMagic, station_ ? 2u : 1u};
        return out.write(head, sizeof(head)) && out.write(&rack_, sizeof(rack_)) &&
               (!station_ || out.write(&station_, sizeof(station_)));
    }
    bool deserialize(InputArchive& in) override {
        uint32_t head[2] = {};
        int32_t rack = -1;
        uint64_t station = 0;
        if (!in.read(head, sizeof(head)) || head[0] != kMagic || (head[1] != 1 && head[1] != 2) ||
            !in.read(&rack, sizeof(rack)) || (head[1] == 2 && !in.read(&station, sizeof(station))))
            return false;
        rack_ = rack;
        station_ = station;
        return true;
    }

    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t idx) const override {
        if (idx == kHooksPort) return ToolRowPort{ToolPortKind::Return, 1.0f, 0.3f, "hooks", 8};
        if (idx == kResultsPort) return ToolRowPort{ToolPortKind::Argument, 0.0f, 0.7f, "results", 8};
        return ToolRowPort{};
    }

    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        const ToolRowPortAccess* rp = ctx.row_ports;
        if (!rp || !rp->consume || !rp->publish) return;
        while (!reply_) {
            uint64_t handle = 0;
            size_t got = 0;
            if (!rp->consume(rp->host, kResultsPort, &handle, sizeof(handle), &got) || got != sizeof(handle)) break;
            if (station_) {
                reply_ = handle;
                break;
            }
            nodus::canvas_hook::Result r{};
            if (handle && nodus_tensor_read(handle, 0, &r, sizeof(r)) == static_cast<int64_t>(sizeof(r)) &&
                r.magic == nodus::canvas_hook::kResultMagic && r.status != 1)
                std::fprintf(stderr, "[ring controller] the canvas refused a request (op %u)\n", r.op);
            if (handle) nodus_tensor_destroy(handle);
        }
        // The request delivered here: an NHK1 tensor on top of the stack.
        if (RawStackFrame* frame = ctx.stack.raw) {
            nodus::tensors::AbstractTensorHandle top{};
            if (raw_stack_peek_abstract_tensor(*frame, top) && is_request(top.id)) {
                raw_stack_pop_abstract_tensor(*frame, top);
                int32_t module = -1;
                nodus_tensor_read(top.id, kModuleOffset, &module, sizeof(module));
                if (module == -1 && !station_) nodus_tensor_write(top.id, kModuleOffset, &rack_, sizeof(rack_));
                outbox_.push_back(top.id);
            }
            if (reply_ && raw_stack_push_abstract_tensor(*frame, {reply_})) {
                const auto address = ValueTypeRegistry::global().builtin(VT_ROW_ADDRESS);
                if (raw_stack_push_known_type(*frame, &station_, address, sizeof(station_))) {
                    reply_ = 0;
                } else {
                    nodus::tensors::AbstractTensorHandle back{};
                    raw_stack_pop_abstract_tensor(*frame, back);
                }
            }
        }
        while (!outbox_.empty() && rp->publish(rp->host, kHooksPort, &outbox_.front(), sizeof(uint64_t)))
            outbox_.pop_front();
    }

private:
    static bool is_request(uint64_t id) {
        NodusTensorDesc d{};
        uint32_t magic = 0;
        return id && nodus_tensor_describe(id, &d) == NODUS_OK && d.dtype == NODUS_DTYPE_U8 && d.rank == 1 &&
               d.shape[0] >= sizeof(nodus::canvas_hook::RequestHead) &&
               nodus_tensor_read(id, 0, &magic, sizeof(magic)) == static_cast<int64_t>(sizeof(magic)) &&
               magic == nodus::canvas_hook::kRequestMagic;
    }

    int32_t rack_ = -1;
    uint64_t station_ = 0;
    uint64_t reply_ = 0;
    std::deque<uint64_t> outbox_;   // requests the hook port has not taken yet
};

}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new RingControllerTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
