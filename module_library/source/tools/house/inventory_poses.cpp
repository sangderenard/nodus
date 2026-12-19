// The inventory's part poses (house/inventory_poses.h). Machine code.
#include "inventory_poses.h"

#include "pose_change.h"
#include "row_settings.h"
#include "tool_api.h"

#include <algorithm>

namespace studio::machines {
namespace {
class InventoryPoses final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "inventory_poses"; }
    const char* name_cstr() const noexcept override { return "Inventory part poses"; }
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        InventoryPosesSettings next;
        if (!next.deserialize(in)) return false;
        s_ = std::move(next);
        sent_.clear();
        first_ = true;
        return true;
    }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument,0.f,.5f,"state",8};
        if (pin == 1) return {ToolPortKind::Return,1.f,.5f,"poses",8};
        return {};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& port = *context.row_ports;
        std::size_t bytes{};
        for (std::uint64_t handle{}; port.consume(port.host,0,&handle,sizeof(handle),&bytes);) {
            if (bytes != sizeof(handle) || !handle) continue;
            NodusTensorDesc desc{};
            if (nodus_tensor_describe(handle,&desc) == NODUS_OK && desc.dtype == NODUS_DTYPE_I64 && desc.rank == 1 && desc.shape[0] >= 3) {
                std::vector<std::int64_t> v(std::size_t(desc.shape[0]));
                if (nodus_tensor_read(handle,0,v.data(),std::int64_t(v.size()*sizeof(std::int64_t))) ==
                    std::int64_t(v.size()*sizeof(std::int64_t)))
                    state_ = std::move(v);
            }
            nodus_tensor_destroy(handle);
            changed_ = true;
        }
        if (changed_ && state_.size() >= 3) {
            // held_by then installed, one value each per item, after the three counts.
            const auto items = std::size_t(state_[0]);
            if (items == s_.parts.size() && state_.size() >= 3+2*items) {
                std::vector<PoseChange> hidden;
                for (std::size_t i = 0; i < items; ++i) {
                    const auto& part = s_.parts[i];
                    const bool held = state_[3+i] != 0, installed = state_[3+items+i] != 0;
                    if (part.pose >= 0 && (part.panel_cover ? !installed : held))
                        hidden.push_back({std::uint32_t(part.pose),pose_replace,pose_hidden()});
                }
                if (first_ || hidden != sent_) { sent_ = std::move(hidden); pending_changes_ = true; first_ = false; }
            }
            changed_ = false;
        }
        if (pending_changes_ && port.can_publish(port.host,1,1)) {
            const auto tensor = pose_changes_tensor(sent_);
            if (tensor && port.publish(port.host,1,&tensor,sizeof(tensor))) pending_changes_ = false;
            else if (tensor) nodus_tensor_destroy(tensor);
        }
    }
private:
    InventoryPosesSettings s_;
    std::vector<std::int64_t> state_;
    std::vector<PoseChange> sent_;
    bool first_{true}, changed_{}, pending_changes_{};
};
} // namespace
ITool* make_inventory_poses() { return new InventoryPoses; }
} // namespace studio::machines
