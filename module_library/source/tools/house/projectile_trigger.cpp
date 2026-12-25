#include "projectile_signals.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <string_view>

namespace studio::machines {
namespace {
std::string_view key(const std::array<char,32>& text) {
    const auto end=std::find(text.begin(),text.end(),'\0');
    if (end==text.end()) return {};
    return {text.data(),std::size_t(end-text.begin())};
}

bool finite(const ShotVector& values) {
    return std::all_of(values.begin(),values.end(),[](double v){return std::isfinite(v);});
}

class ProjectileTrigger final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "projectile_trigger"; }
    const char* name_cstr() const noexcept override { return "Projectile trigger"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override {
        return settings_.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        ProjectileTriggerSettings s;
        if (!house::open_settings(r,house::magic("HPRJ"),1) || !r(s.cartridges)(s.next_shot).ok ||
            s.cartridges.empty() || !s.next_shot) return false;
        for (const auto& c:s.cartridges) {
            if (key(c.calibre).empty() ||
                !std::isfinite(c.mass_kg) || c.mass_kg<=0. ||
                !std::isfinite(c.diameter_m) || c.diameter_m<=0. ||
                !std::isfinite(c.length_m) || c.length_m<=0. ||
                !std::isfinite(c.muzzle_m_s) || c.muzzle_m_s<=0. ||
                !std::isfinite(c.hardness_pa) || c.hardness_pa<=0. ||
                !std::isfinite(c.yaw_rad)) return false;
        }
        settings_=std::move(s);
        pending_.reset();
        pending_actor_.reset();
        return true;
    }
    int32_t row_port_count() const override { return 4; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin==0) return {ToolPortKind::Argument,0.f,.5f,"shot_request",sizeof(ShotRequest)};
        if (pin==1) return {ToolPortKind::Return,1.f,.5f,"shot_launch",sizeof(ShotLaunch)};
        if (pin==2) return {ToolPortKind::Argument,0.f,.8f,"actor shot request",sizeof(ActorShotRequest)};
        return {ToolPortKind::Return,1.f,.8f,"actor shot launch",sizeof(ActorShotLaunch)};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded=true;
        if (!ctx.row_ports) return;
        const auto& p=*ctx.row_ports;
        // Read only when the ordered launch FIFO has room. An accepted or
        // refused request produces exactly one launch record with its ticket.
        while (!pending_actor_ && p.can_publish(p.host,1,1)) {
            if (!pending_) {
                ShotRequest request{};
                std::size_t bytes{};
                if (!p.consume(p.host,0,&request,sizeof(request),&bytes)) break;
                if (bytes!=sizeof(request)) { ctx.succeeded=false; return; }
                pending_=admit(request);
            }
            if (!p.publish(p.host,1,&*pending_,sizeof(ShotLaunch))) return;
            if (pending_->status==ShotLaunch::Status::accepted) ++settings_.next_shot;
            pending_.reset();
        }
        while (!pending_ && p.can_publish(p.host,3,1)) {
            if (!pending_actor_) {
                ActorShotRequest request{};
                std::size_t bytes{};
                if (!p.consume(p.host,2,&request,sizeof(request),&bytes)) break;
                if (bytes!=sizeof(request)) { ctx.succeeded=false; return; }
                pending_actor_=ActorShotLaunch{admit(request.request),request.actor,request.item};
            }
            if (!p.publish(p.host,3,&*pending_actor_,sizeof(ActorShotLaunch))) return;
            if (pending_actor_->launch.status==ShotLaunch::Status::accepted) ++settings_.next_shot;
            pending_actor_.reset();
        }
    }
private:
    ShotLaunch admit(const ShotRequest& r) const {
        ShotLaunch out{};
        out.state.ticket=r.ticket;
        const auto name=key(r.calibre);
        const double norm=std::hypot(r.direction[0],r.direction[1],r.direction[2]);
        if (!r.ticket || name.empty() || !finite(r.eye) || !finite(r.direction) ||
            std::abs(norm*norm-1.)>1e-5 || !settings_.next_shot ||
            settings_.next_shot==std::numeric_limits<std::uint64_t>::max()) return out;
        const auto cartridge=std::find_if(settings_.cartridges.begin(),settings_.cartridges.end(),
                                           [&](const auto& c){return key(c.calibre)==name;});
        if (cartridge==settings_.cartridges.end()) {
            out.status=ShotLaunch::Status::unknown_calibre;
            return out;
        }
        const auto& c=*cartridge;
        auto& s=out.state;
        s.shot=settings_.next_shot;
        s.calibre=c.calibre;
        s.position=s.origin=r.eye;
        for (std::size_t i=0;i<3;++i) s.velocity[i]=c.muzzle_m_s*r.direction[i]/norm;
        s.mass_kg=c.mass_kg;
        s.diameter_m=c.diameter_m;
        s.length_m=c.length_m;
        s.hardness_pa=c.hardness_pa;
        s.yaw_rad=c.yaw_rad;
        out.status=ShotLaunch::Status::accepted;
        return out;
    }
    ProjectileTriggerSettings settings_;
    std::optional<ShotLaunch> pending_;
    std::optional<ActorShotLaunch> pending_actor_;
};
} // namespace
ITool* make_projectile_trigger() { return new ProjectileTrigger(); }
} // namespace studio::machines
