// The Avatar Projector. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "avatar_projector.h"
#include "walk_signals.h"
#include "house_map.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include "row_settings.h"
#include "tool_api.h"

#include <cmath>
#include <algorithm>
#include <cstring>
#include <limits>

namespace studio::machines {
namespace {
class AvatarProjector final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "avatar_projector"; }
    const char* name_cstr() const noexcept override { return "Avatar Projector"; }
    void initialize(const ToolInitContext&) override {}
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
        if (!r(tag)(version).ok || tag!=house::magic("HAVP") || version<1 || version>4)return false;
        if(version>=2 && (!r(next.poses).ok || (version<4 && next.poses.empty()) || next.poses.size()>4096 ||
            std::ranges::any_of(next.poses,[](int pose){return pose<0;})))return false;
        if(version>=3 && (!r(next.guest_poses).ok || (version<4 && next.guest_poses.empty()) ||
            (!next.poses.empty() && (next.guest_poses.size()%next.poses.size() || next.guest_poses.size()/next.poses.size()>256)) ||
            (next.poses.empty() && !next.guest_poses.empty())))return false;
        if(version>=4) {
            if(!r(next.articulated_poses)(next.mesh_first)(next.mesh_vertices).ok)return false;
            if(next.articulated_poses.size()>4096 ||
               std::ranges::any_of(next.articulated_poses,[](int pose){return pose<1;}))return false;
            if(next.articulated_poses.empty() && next.mesh_vertices==0)return false;
        }
        auto ids=next.poses;
        for(std::size_t i=0;i<next.guest_poses.size();++i) {
            const auto guest=next.guest_poses[i];
            if (guest<0 || bool(guest)!=bool(next.poses[i%next.poses.size()])) return false;
            ids.push_back(guest);
        }
        std::ranges::sort(ids);
        if(std::adjacent_find(ids.begin(),ids.end(),[](int a,int b){return a>0 && a==b;})!=ids.end())return false;
        settings_=std::move(next);
        sent_.assign(settings_.poses.size()+settings_.guest_poses.size(),{});
        for(auto& matrix:sent_)matrix.fill(std::numeric_limits<double>::quiet_NaN());
        map_pending_.clear();map_cursor_=0;
        phys_sent_.assign(settings_.articulated_poses.size(),{});
        for(auto& matrix:phys_sent_)matrix.fill(std::numeric_limits<double>::quiet_NaN());
        phys_pending_.clear();phys_cursor_=0;
        mesh_revision_=0;
        if(pending_mesh_){nodus_tensor_destroy(pending_mesh_);pending_mesh_=0;}
        feedback_pending_=false;
        return true;
    }
    int32_t row_port_count() const override {
        if (settings_.has_physics_loop()) return 9;
        return settings_.poses.empty()?2:4;
    }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument,0.f,.5f,"pose",8*sizeof(double)};
        if (pin == 2) return {ToolPortKind::Argument,0.f,.75f,"occupants",sizeof(std::uint64_t)};
        if (pin == 3) return {ToolPortKind::Return,1.f,.75f,"occupant poses",sizeof(WalkEdit)};
        if (pin == 4) return {ToolPortKind::Argument,0.f,.25f,"physics poses",sizeof(std::uint64_t)};
        if (pin == 5) return {ToolPortKind::Argument,0.f,.35f,"physics mesh",sizeof(std::uint64_t)};
        if (pin == 6) return {ToolPortKind::Return,1.f,.25f,"physics edits",sizeof(WalkEdit)};
        if (pin == 7) return {ToolPortKind::Return,1.f,.35f,"mesh out",sizeof(std::uint64_t)};
        if (pin == 8) return {ToolPortKind::Return,1.f,.85f,"physics feedback",sizeof(std::uint64_t)};
        return {ToolPortKind::Return,1.f,.5f,"avatar pose",sizeof(WalkEdit)};
    }
    void shutdown() override {
        if(pending_mesh_){nodus_tensor_destroy(pending_mesh_);pending_mesh_=0;}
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
            last_receipt_ = receipt;
            feedback_pending_ = true;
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
        if (settings_.has_physics_loop()) project_physics_loop(ports);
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
        // follows that slot's accepted feet. A guest is still a visible occupant.
        constexpr auto flags = map_console::frozen | map_console::muted | map_console::banned |
                               map_console::unconscious | map_console::guest;
        constexpr auto hidden = map_console::banned | map_console::unconscious;
        const auto slots=settings_.poses.size(), variants=settings_.guest_poses.size()/slots;
        std::vector<double> identity(static_cast<std::size_t>(identity_bytes));
        const auto publish_pose=[&](std::size_t index, int pose, bool show, const auto& entry) {
            if (!pose) return;
            WalkEdit edit{WalkEdit::pose,pose,0,{0.,0.,0.,0., 0.,0.,0.,0., 0.,0.,0.,0., 0.,0.,0.,1.}};
            if(show) {
                edit.values[0]=edit.values[5]=edit.values[10]=1.;
                std::copy_n(entry.begin()+2,3,edit.values.begin()+12);
            }
            if(edit.values!=sent_[index])map_pending_.emplace_back(index,edit);
        };
        for(std::size_t slot=0;slot<slots;++slot) {
            if(!settings_.poses[slot])continue;
            std::array<double,s::slot_values> entry{};
            if(nodus_tensor_read(tensor,(s::header+slot*stride)*sizeof(double),entry.data(),sizeof(entry))!=sizeof(entry))return;
            const bool visible=slot<std::size_t(count) && std::ranges::all_of(entry,[](double x){return std::isfinite(x);}) &&
                entry[0]>=0. && entry[0]<=flags && entry[0]==std::floor(entry[0]) &&
                !(std::int64_t(entry[0]) & hidden) && entry[1]>=0.;
            const bool guest=visible && (std::int64_t(entry[0]) & map_console::guest) && variants;
            auto chosen=variants;
            if(guest) {
                const auto offset=(s::header+slot*stride+s::slot_values)*sizeof(double);
                if(nodus_tensor_read(tensor,offset,identity.data(),identity.size()*sizeof(double))!=
                    std::int64_t(identity.size()*sizeof(double)))return;
                // The portal already minted the guest identity. Derive the
                // body from that identity on this native projector, independent
                // of observer, slot, reconnect and roster order.
                std::uint64_t hash=14695981039346656037ull;
                bool valid=identity.front()>0.;
                for(double byte:identity) {
                    if(!std::isfinite(byte) || byte<0. || byte>255. || byte!=std::floor(byte)) {
                        valid=false;
                        break;
                    }
                    if(!byte)break;
                    hash=(hash^std::uint64_t(byte))*1099511628211ull;
                }
                if(valid)chosen=hash%variants;
            }
            publish_pose(slot,settings_.poses[slot],visible&&!guest,entry);
            for(std::size_t variant=0;variant<variants;++variant) {
                const auto index=variant*slots+slot;
                publish_pose(slots+index,settings_.guest_poses[index],variant==chosen,entry);
            }
        }
    }

    void project_physics_loop(const ToolRowPortAccess& ports) {
        // 1. Articulated poses from physics handler (pin 4 -> pin 6 WalkEdit queue)
        if (!settings_.articulated_poses.empty()) {
            if (phys_cursor_ == phys_pending_.size()) {
                phys_pending_.clear(); phys_cursor_ = 0;
                std::uint64_t latest{};
                std::size_t used{};
                for (std::uint64_t handle{}; ports.consume(ports.host, 4, &handle, sizeof(handle), &used);) {
                    if (used != sizeof(handle) || !handle) continue;
                    if (latest) nodus_tensor_destroy(latest);
                    latest = handle;
                }
                if (latest) {
                    read_physics_poses(latest);
                    nodus_tensor_destroy(latest);
                }
            }
            for (; phys_cursor_ < phys_pending_.size() && ports.can_publish(ports.host, 6, 1); ++phys_cursor_) {
                const auto& item = phys_pending_[phys_cursor_];
                if (!ports.publish(ports.host, 6, &item.second, sizeof(WalkEdit))) break;
                phys_sent_[item.first] = item.second.values;
            }
        }

        // 2. Live skinned / deformable mesh from physics handler (pin 5 -> pin 7 phong_raster port 28)
        {
            std::uint64_t latest{};
            std::size_t used{};
            for (std::uint64_t handle{}; ports.consume(ports.host, 5, &handle, sizeof(handle), &used);) {
                if (used != sizeof(handle) || !handle) continue;
                if (latest) nodus_tensor_destroy(latest);
                latest = handle;
            }
            if (latest) {
                const auto packed = prepare_mesh_packet(latest);
                if (packed) {
                    if (pending_mesh_) nodus_tensor_destroy(pending_mesh_);
                    pending_mesh_ = packed;
                }
                nodus_tensor_destroy(latest);
            }
            if (pending_mesh_ && ports.can_publish(ports.host, 7, 1)) {
                if (ports.publish(ports.host, 7, &pending_mesh_, sizeof(pending_mesh_))) pending_mesh_ = 0;
            }
        }

        // 3. Closed-loop walker receipt feedback to physics handler (pin 8)
        if (feedback_pending_ && ports.can_publish(ports.host, 8, 1)) {
            const std::uint64_t shape[1]{8};
            auto handle = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
            if (handle) {
                const auto bytes = std::int64_t(last_receipt_.size() * sizeof(double));
                if (nodus_tensor_write(handle, 0, last_receipt_.data(), bytes) == bytes &&
                    ports.publish(ports.host, 8, &handle, sizeof(handle))) {
                    feedback_pending_ = false;
                } else {
                    nodus_tensor_destroy(handle);
                }
            }
        }
    }

    void read_physics_poses(std::uint64_t tensor) {
        NodusTensorDesc desc{};
        if (nodus_tensor_describe(tensor, &desc) != NODUS_OK || desc.dtype != NODUS_DTYPE_F64) return;
        std::uint64_t count = 1;
        for (std::uint32_t k = 0; k < desc.rank; ++k) count *= desc.shape[k];
        const auto need = settings_.articulated_poses.size() * 16;
        if (count < need) return;
        std::vector<double> values(need);
        const auto bytes = std::int64_t(need * sizeof(double));
        if (nodus_tensor_read(tensor, 0, values.data(), bytes) != bytes) return;
        for (std::size_t i = 0; i < settings_.articulated_poses.size(); ++i) {
            std::array<double, 16> m{};
            std::copy_n(values.begin() + std::ptrdiff_t(i * 16), 16, m.begin());
            if (!std::ranges::all_of(m, [](double v) { return std::isfinite(v); })) continue;
            if (m != phys_sent_[i]) phys_pending_.emplace_back(i, WalkEdit{WalkEdit::pose, settings_.articulated_poses[i], 0, m});
        }
    }

    std::uint64_t prepare_mesh_packet(std::uint64_t handle) {
        NodusTensorDesc desc{};
        if (nodus_tensor_describe(handle, &desc) != NODUS_OK) return 0;
        // Case A: already a valid phong_raster MeshUpdate U8 packet (<u32 first, u32 verts, u64 rev> + float32[verts,6])
        if (desc.dtype == NODUS_DTYPE_U8 && desc.rank == 1 && desc.total_bytes >= 16) {
            std::uint32_t first{}, verts{};
            if (nodus_tensor_read(handle, 0, &first, 4) != 4 || nodus_tensor_read(handle, 4, &verts, 4) != 4) return 0;
            if (desc.total_bytes != 16 + std::uint64_t(verts) * 6 * sizeof(float)) return 0;
            std::vector<std::uint8_t> raw(static_cast<std::size_t>(desc.total_bytes));
            if (nodus_tensor_read(handle, 0, raw.data(), std::int64_t(raw.size())) != std::int64_t(raw.size())) return 0;
            const std::uint64_t shape[1]{raw.size()};
            auto out = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
            if (!out) return 0;
            if (nodus_tensor_write(out, 0, raw.data(), std::int64_t(raw.size())) != std::int64_t(raw.size())) {
                nodus_tensor_destroy(out);
                return 0;
            }
            return out;
        }
        // Case B: F64 [mesh_vertices, 6] (or flat mesh_vertices*6) from a DT/law chip -> pack into MeshUpdate
        if (desc.dtype == NODUS_DTYPE_F64 && settings_.mesh_vertices > 0) {
            std::uint64_t count = 1;
            for (std::uint32_t k = 0; k < desc.rank; ++k) count *= desc.shape[k];
            const std::uint64_t need = std::uint64_t(settings_.mesh_vertices) * 6;
            if (count != need) return 0;
            std::vector<double> src(static_cast<std::size_t>(need));
            const auto sbytes = std::int64_t(src.size() * sizeof(double));
            if (nodus_tensor_read(handle, 0, src.data(), sbytes) != sbytes) return 0;
            if (!std::ranges::all_of(src, [](double v) { return std::isfinite(v); })) return 0;
            const std::uint64_t rev = (std::uint64_t(1) << 62) | (++mesh_revision_);
            std::vector<std::uint8_t> pkt(16 + src.size() * sizeof(float));
            std::memcpy(pkt.data(), &settings_.mesh_first, 4);
            std::memcpy(pkt.data() + 4, &settings_.mesh_vertices, 4);
            std::memcpy(pkt.data() + 8, &rev, 8);
            auto* dst = reinterpret_cast<float*>(pkt.data() + 16);
            for (std::size_t i = 0; i < src.size(); ++i) dst[i] = float(src[i]);
            const std::uint64_t shape[1]{pkt.size()};
            auto out = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
            if (!out) return 0;
            if (nodus_tensor_write(out, 0, pkt.data(), std::int64_t(pkt.size())) != std::int64_t(pkt.size())) {
                nodus_tensor_destroy(out);
                return 0;
            }
            return out;
        }
        return 0;
    }

    WalkEdit edit_{};
    bool pending_{};
    AvatarProjectorSettings settings_;
    std::vector<std::array<double,16>> sent_;
    std::vector<std::pair<std::size_t,WalkEdit>> map_pending_;
    std::size_t map_cursor_{};
    std::vector<std::array<double,16>> phys_sent_;
    std::vector<std::pair<std::size_t,WalkEdit>> phys_pending_;
    std::size_t phys_cursor_{};
    std::uint64_t mesh_revision_{};
    std::uint64_t pending_mesh_{};
    std::array<double,8> last_receipt_{};
    bool feedback_pending_{};
};
} // namespace

ITool* make_avatar_projector() { return new AvatarProjector(); }
} // namespace studio::machines
