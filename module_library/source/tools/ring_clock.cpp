// ring_clock: the master clock's chip on the IBM ring (include/ring_clock.h, docs/TIME_AND_DT.md). What the clock
// dispenses arrives on "contracts": a U8 tensor, the destination machine's address (u64, its row on its rack) then the
// payload, a timing contract (TCK1) or a canvas hook request (NHK1). Only a change is sent: a payload the same as the last one sent to
// that machine is dropped. One a tick goes on the stack, the payload under its address, so it goes down the ring and
// is delivered to that machine. A machine on another rack is reached through RING OUT.
//
// Ports: 0 "contracts" (Argument: U8 tensors). No saved state: what was last sent is learned again.
#include "tool_api.h"
#include "value_types.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <cstring>
#include <tuple>
#include <deque>
#include <map>
#include <vector>

namespace {

constexpr int32_t kContractsPort = 0;

class RingClockTool final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "ring_clock"; }
    const char* name_cstr() const noexcept override { return "Ring clock"; }
    ToolCaps caps() const override { return static_cast<ToolCaps>(0); }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}

    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t idx) const override {
        if (idx == kContractsPort) return ToolRowPort{ToolPortKind::Argument, 0.0f, 0.5f, "contracts", 8};
        return ToolRowPort{};
    }

    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        if (const ToolRowPortAccess* rp = ctx.row_ports; rp && rp->consume)
            for (;;) {
                uint64_t handle = 0;
                size_t got = 0;
                if (!rp->consume(rp->host, kContractsPort, &handle, sizeof(handle), &got) || got != sizeof(handle)) break;
                take(handle);
            }
        RawStackFrame* frame = ctx.stack.raw;
        if (!frame || waiting_.empty()) return;
        const auto& [address, payload] = waiting_.front();
        const uint64_t shape[1] = {payload.size()};
        const uint64_t t = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
        if (!t) return;
        const ValueTypeId row_address = ValueTypeRegistry::global().builtin(VT_ROW_ADDRESS);
        if (nodus_tensor_write(t, 0, payload.data(), payload.size()) != static_cast<int64_t>(payload.size()) ||
            !raw_stack_push_abstract_tensor(*frame, {t})) {
            nodus_tensor_destroy(t);
            return;
        }
        if (!raw_stack_push_known_type(*frame, &address, row_address, sizeof(address))) {
            nodus::tensors::AbstractTensorHandle back{};
            raw_stack_pop_abstract_tensor(*frame, back);
            nodus_tensor_destroy(t);
            return;
        }
        waiting_.pop_front();
    }

private:
    // One dispensed item: kept unless it is the same as the last one sent to that machine with the same magic (and,
    // for a hook request, the same operation on the same table and contact).
    void take(uint64_t handle) {
        NodusTensorDesc d{};
        std::vector<uint8_t> bytes;
        if (handle && nodus_tensor_describe(handle, &d) == NODUS_OK && d.dtype == NODUS_DTYPE_U8 && d.rank == 1 &&
            d.shape[0] > 12) {
            bytes.resize(static_cast<size_t>(d.shape[0]));
            if (nodus_tensor_read(handle, 0, bytes.data(), bytes.size()) != static_cast<int64_t>(bytes.size())) bytes.clear();
        }
        if (handle) nodus_tensor_destroy(handle);
        if (bytes.size() <= 12) return;
        uint64_t address = 0;
        std::memcpy(&address, bytes.data(), sizeof(address));
        std::vector<uint8_t> payload(bytes.begin() + 8, bytes.end());
        Key key{address, 0, 0, 0, 0};
        std::memcpy(&key.magic, payload.data(), sizeof(uint32_t));
        if (payload.size() >= 48 && key.magic == 0x314B484Eu) {   // NHK1: op, module, a
            std::memcpy(&key.op, payload.data() + 8, 4);
            std::memcpy(&key.module, payload.data() + 24, 4);
            std::memcpy(&key.a, payload.data() + 32, 4);
        }
        auto& last = sent_[key];
        if (last == payload) return;
        last = payload;
        waiting_.emplace_back(address, std::move(payload));
    }

    struct Key {
        uint64_t address;
        uint32_t magic, op;
        int32_t module, a;
        bool operator<(const Key& o) const {
            return std::tie(address, magic, op, module, a) < std::tie(o.address, o.magic, o.op, o.module, o.a);
        }
    };
    std::map<Key, std::vector<uint8_t>> sent_;
    std::deque<std::pair<uint64_t, std::vector<uint8_t>>> waiting_;
};

}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new RingClockTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
