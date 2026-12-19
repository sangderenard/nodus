// stack_out: the multi-port output. Owner, 2026-12-19: "clone row followed by a multi port output"; "geometry should
// just have direct edges from port to port for cables connected to it".
//
// Each run it takes `ports` AbstractTensors off the stack and sends each out on its own row port: the top of the stack
// on out0, the next on out1, and so on. A row port's cable is an ordinary edge or, to a row on another canvas, a direct
// wire, so each value goes straight to its reader. The tensor is the cable's once sent; one a port cannot send (no
// cable there, or its cable full) is destroyed, so nothing leaks. A stack holding fewer than `ports` tensors sends
// nothing and leaves the stack as it was.
#include "tool_api.h"
#include "value_types.h"
#include "stack_fan_settings.h"
#include "common/tensors/abstraction/abstract_tensor_handle.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <cstdint>
#include <vector>

namespace {

constexpr const char* kPortNames[StackOutSettings::kMaxPorts] = {
    "out0", "out1", "out2", "out3", "out4", "out5", "out6", "out7",
    "out8", "out9", "out10", "out11", "out12", "out13", "out14", "out15"};

class StackOutTool final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "stack_out"; }
    const char* name_cstr() const noexcept override { return "Stack out"; }
    ToolCaps caps() const override { return static_cast<ToolCaps>(0); }
    void initialize(const ToolInitContext& ctx) override {
        if (ctx.serialized_path && ctx.serialized_path[0] != '\0') {
            FileInputArchive in(ctx.serialized_path);
            if (in.ok()) deserialize(in);
        }
    }
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        StackOutSettings s;
        if (!s.deserialize(in)) return false;
        settings_ = s;
        return true;
    }
    ToolTensorRole tensor_role() const override { return ToolTensorRole::Owner; }   // it sends what it pops, or destroys it
    int32_t port_count() const override { return 1; }
    ToolPortSpec port_spec(int32_t idx) const override {
        if (idx == 0) return ToolPortSpec{ToolPortKind::Argument, static_cast<int32_t>(settings_.ports)};
        return ToolPortSpec{};
    }
    int32_t row_port_count() const override { return static_cast<int32_t>(settings_.ports); }
    ToolRowPort row_port(int32_t p) const override {
        const float y = (static_cast<float>(p) + .5f) / static_cast<float>(settings_.ports);
        return {ToolPortKind::Return, 1.f, y, p >= 0 && p < int32_t(StackOutSettings::kMaxPorts) ? kPortNames[p] : "",
                sizeof(std::uint64_t)};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        if (!ctx.stack.raw) return;
        RawStackFrame& frame = *ctx.stack.raw;
        std::vector<nodus::tensors::AbstractTensorHandle> taken;
        taken.reserve(settings_.ports);
        for (nodus::tensors::AbstractTensorHandle h{}; taken.size() < settings_.ports && raw_stack_pop_abstract_tensor(frame, h);)
            taken.push_back(h);
        if (taken.size() < settings_.ports) {   // not a full set: put them back, in order, and send nothing
            for (auto it = taken.rbegin(); it != taken.rend(); ++it) raw_stack_push_abstract_tensor(frame, *it);
            return;
        }
        const auto* ports = ctx.row_ports;
        for (std::uint32_t p = 0; p < settings_.ports; ++p) {
            std::uint64_t id = taken[p].id;
            if (!ports || !ports->publish(ports->host, static_cast<int32_t>(p), &id, sizeof(id))) nodus_tensor_destroy(id);
        }
    }

private:
    StackOutSettings settings_;
};

}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new StackOutTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
