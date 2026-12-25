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
        state_.clear();
        sent_.clear();
        first_ = true;
        changed_ = false;
        pending_ = {};
        return true;
    }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 3; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument,0.f,.5f,"state",8};
        if (pin == 1) return {ToolPortKind::Return,1.f,.5f,"poses",8};
        if (pin == 2) return {ToolPortKind::Return,1.f,.7f,"camera_poses",8};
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
                    std::int64_t(v.size()*sizeof(std::int64_t))) {
                    state_ = std::move(v);
                    changed_ = true;
                }
            }
            nodus_tensor_destroy(handle);
        }
        if (changed_ && state_.size() >= 3) {
            // Appended items do not shift the authored indices. They can change the tray visibility appended to
            // this copy of the state, but do not invalidate the original pose list.
            const auto items = std::size_t(state_[0]);
            const auto actors = std::size_t(state_[1]), width = std::size_t(state_[2]);
            if (items >= s_.parts.size() && items <= (state_.size()-3)/6 &&
                actors <= state_.size() && width <= state_.size() &&
                (!width || actors <= state_.size()/width)) {
                const auto state_size = 3+6*items+actors+actors*width+1;
                if (state_size > state_.size()) { changed_ = false; return; }
                std::vector<PoseChange> changes;
                const auto installed_at = state_.begin()+std::ptrdiff_t(3+items);
                const auto installed_end = installed_at+std::ptrdiff_t(items);
                const auto bench = state_[state_size-1];
                const auto authored = s_.parts.size();
                const bool profiles = state_.size()-state_size >= 2*authored+1;
                const auto mounted = [&](std::size_t seat) -> std::int64_t {
                    if (seat>=authored) return 0;
                    const auto actual=state_[3+items+seat];
                    if (actual<=0 || std::size_t(actual)>items || state_[3+actual-1] || actual==bench) return 0;
                    return profiles ? state_[state_size+authored+seat] : std::size_t(actual)<=authored ? actual : 0;
                };
                const auto bench_profile=profiles ? state_[state_size+2*authored] :
                    bench>0 && std::size_t(bench)<=authored && !state_[3+bench-1] ? bench : 0;
                const auto at_bench = [&](std::size_t part) { return bench_profile==std::int64_t(part+1) &&
                    s_.has_workbench && part<authored && s_.parts[part].has_rest_origin; };
                const auto send_pose=[&](std::int32_t pose,bool absent,std::size_t placement) {
                    if (pose<0) return;
                    if (absent) changes.push_back({std::uint32_t(pose),pose_replace,pose_hidden()});
                    else if (at_bench(placement)) {
                        const auto& from=s_.parts[placement].rest_origin;
                        const std::array<double,3> delta{s_.workbench[0]-from[0],s_.workbench[1]-from[1],s_.workbench[2]-from[2]};
                        changes.push_back({std::uint32_t(pose),pose_multiply,pose_rigid({0.,1.,0.},0.,{},delta)});
                    }
                };
                for (std::size_t i = 0; i < s_.parts.size(); ++i) {
                    const auto& part = s_.parts[i];
                    const bool held = state_[3+i] != 0;
                    const auto actual=state_[3+items+i];
                    const bool installed=actual>0 && std::size_t(actual)<=items && !state_[3+actual-1] && actual!=bench;
                    const auto fitted = mounted(i);
                    const bool has_parent=part.parent>=0 && std::size_t(part.parent)<authored;
                    const auto placement=has_parent?std::size_t(part.parent):i;
                    const bool parent_held=has_parent && state_[3+placement]!=0;
                    bool absent=part.panel_cover ? !installed : held;
                    if (part.output_item) {
                        const bool ready = state_.size()-state_size > i ? state_[state_size+i] != 0 :
                            state_[3+2*items+i] && !held && bench != std::int64_t(i+1) &&
                            std::find(installed_at,installed_end,std::int64_t(i+1)) == installed_end;
                        absent = !ready && !at_bench(i);
                    }
                    if (part.variant_pose>=0 && part.variant_profile>=0 && part.variant_seat>=0) {
                        const bool own_seat=part.variant_seat==std::int64_t(i);
                        const bool revised=installed && mounted(std::size_t(part.variant_seat))==part.variant_profile+1;
                        send_pose(part.variant_pose,!revised || parent_held,placement);
                        // When a cover's own seat determines the variant, a foreign profile cannot display either
                        // workpiece. The inventory separately verifies the revision for a sound replacement.
                        if (own_seat && installed && fitted!=std::int64_t(i+1) && !revised)
                            absent=true;
                        absent=absent || revised;
                    }
                    send_pose(part.pose,absent || parent_held,placement);
                }
                if (first_ || changes != sent_) { sent_ = std::move(changes); pending_.fill(true); first_ = false; }
            }
            changed_ = false;
        }
        // One owned tensor per consumer. A delayed camera cannot stall the raster or
        // consume its snapshot. A newer state supersedes either pending snapshot.
        for (int pin : {1,2}) if (pending_[pin-1] && port.can_publish(port.host,pin,1)) {
            const auto tensor = pose_changes_tensor(sent_);
            if (tensor && port.publish(port.host,pin,&tensor,sizeof(tensor))) pending_[pin-1] = false;
            else if (tensor) nodus_tensor_destroy(tensor);
        }
    }
private:
    InventoryPosesSettings s_;
    std::vector<std::int64_t> state_;
    std::vector<PoseChange> sent_;
    bool first_{true}, changed_{};
    std::array<bool,2> pending_{};
};
} // namespace
ITool* make_inventory_poses() { return new InventoryPoses; }
} // namespace studio::machines
