// The Avatar Projector. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "avatar_projector.h"
#include "walk_signals.h"
#include "house_map.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include "row_settings.h"
#include "tool_api.h"

#include <cmath>
#include <algorithm>
#include <limits>

namespace studio::machines {
namespace {
class AvatarProjector final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "avatar_projector"; }
    const char* name_cstr() const noexcept override { return "Avatar Projector"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // A resident-only version-1 projector retains its original ports.
    bool serialize(OutputArchive& out) const override {
        return settings_.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::uint32_t tag{},version{};
        AvatarProjectorSettings next;
        if (!r(tag)(version).ok || tag!=house::magic("HAVP") || (version!=1 && version!=2))return false;
        if(version==2 && (!r(next.poses).ok || next.poses.empty() || next.poses.size()>4096 ||
            std::ranges::any_of(next.poses,[](int pose){return pose<0;})))return false;
        auto ids=next.poses;
        std::ranges::sort(ids);
        if(std::adjacent_find(ids.begin(),ids.end(),[](int a,int b){return a>0 && a==b;})!=ids.end())return false;
        settings_=std::move(next);
        sent_.assign(settings_.poses.size(),{});
        for(auto& matrix:sent_)matrix.fill(std::numeric_limits<double>::quiet_NaN());
        map_pending_.clear();map_cursor_=0;
        return true;
    }
    int32_t row_port_count() const override { return settings_.poses.empty()?2:4; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument,0.f,.5f,"pose",8*sizeof(double)};
        if (pin == 2) return {ToolPortKind::Argument,0.f,.75f,"occupants",sizeof(std::uint64_t)};
        if (pin == 3) return {ToolPortKind::Return,1.f,.75f,"occupant poses",sizeof(WalkEdit)};
        return {ToolPortKind::Return,1.f,.5f,"avatar pose",sizeof(WalkEdit)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::array<double,8> receipt{};
        std::size_t size{};
        bool fresh = false;
        while (ports.consume(ports.host,0,receipt.data(),sizeof(receipt),&size)) {
            if (size != sizeof(receipt)) { context.succeeded = false; return; }
            if (receipt[1] == -3.) continue;   // the Resident is absent: no pose to show
            // The authored body's front is +Z: heading and stance in its instance transform.
            constexpr double eye_height = 1.65;
            const double c = std::sin(receipt[6]), s = -std::cos(receipt[6]);
            edit_ = {WalkEdit::pose,-1,0,{c,0,s,0, 0,receipt[7]/eye_height,0,0, -s,0,c,0,
                                             receipt[3],receipt[4],receipt[5],1}};
            fresh = true;
        }
        pending_ = pending_ || fresh;
        if (pending_ && ports.can_publish(ports.host,1,1) &&
            ports.publish(ports.host,1,&edit_,sizeof(edit_))) pending_ = false;
        if (!settings_.poses.empty()) project_occupants(ports);
    }
private:
    void project_occupants(const ToolRowPortAccess& ports) {
        if (map_cursor_==map_pending_.size()) {
            map_pending_.clear();map_cursor_=0;
            std::uint64_t tensor{};
            std::size_t used{};
            if(ports.consume(ports.host,2,&tensor,sizeof(tensor),&used) && used==sizeof(tensor)) {
                read_occupants(tensor);
                nodus_tensor_destroy(tensor);
            }
        }
        for(;map_cursor_<map_pending_.size() && ports.can_publish(ports.host,3,1);++map_cursor_) {
            const auto& pending=map_pending_[map_cursor_];
            if(!ports.publish(ports.host,3,&pending.second,sizeof(WalkEdit)))break;
            sent_[pending.first]=pending.second.values;
        }
    }

    void read_occupants(std::uint64_t tensor) {
        namespace s=map_state;
        NodusTensorDesc desc{};
        std::array<double,s::header> header{};
        if(!tensor || nodus_tensor_describe(tensor,&desc)!=NODUS_OK || desc.dtype!=NODUS_DTYPE_F64 || desc.rank!=1 ||
            desc.total_bytes<sizeof(header) || nodus_tensor_read(tensor,0,header.data(),sizeof(header))!=sizeof(header))return;
        const double capacity=header[s::capacity], count=header[s::count], identity_bytes=header[s::identity_bytes];
        if(capacity!=double(settings_.poses.size()) || !std::isfinite(count) || count<0. || count>capacity ||
            count!=std::floor(count) || !std::isfinite(identity_bytes) || identity_bytes<2. || identity_bytes>4096. ||
            identity_bytes!=std::floor(identity_bytes))return;
        const auto stride=s::slot_values+std::size_t(identity_bytes);
        if(desc.total_bytes!=(s::header+settings_.poses.size()*stride)*sizeof(double))return;
        // The register owns occupant identities and slots. Each visible body
        // follows that slot's accepted feet. Empty or banned slots are hidden.
        for(std::size_t slot=0;slot<settings_.poses.size();++slot) {
            if(!settings_.poses[slot])continue;
            std::array<double,s::slot_values> entry{};
            if(nodus_tensor_read(tensor,(s::header+slot*stride)*sizeof(double),entry.data(),sizeof(entry))!=sizeof(entry))return;
            const bool visible=slot<std::size_t(count) && std::ranges::all_of(entry,[](double x){return std::isfinite(x);}) &&
                entry[0]>=0. && entry[0]<=7. && entry[0]==std::floor(entry[0]) &&
                !(std::int64_t(entry[0]) & map_console::banned) && entry[1]>=0.;
            WalkEdit edit{WalkEdit::pose,settings_.poses[slot],0,{0.,0.,0.,0., 0.,0.,0.,0., 0.,0.,0.,0., 0.,0.,0.,1.}};
            if(visible) {
                edit.values[0]=edit.values[5]=edit.values[10]=1.;
                std::copy_n(entry.begin()+2,3,edit.values.begin()+12);
            }
            if(edit.values!=sent_[slot])map_pending_.emplace_back(slot,edit);
        }
    }

    WalkEdit edit_{};
    bool pending_{};
    AvatarProjectorSettings settings_;
    std::vector<std::array<double,16>> sent_;
    std::vector<std::pair<std::size_t,WalkEdit>> map_pending_;
    std::size_t map_cursor_{};
};
} // namespace

ITool* make_avatar_projector() { return new AvatarProjector(); }
} // namespace studio::machines
