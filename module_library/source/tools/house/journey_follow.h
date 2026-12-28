#pragma once
#include "pather_signals.h"
#include "walk_world.h"
#include <numbers>
#include <optional>

namespace studio::navigation {
// The path is retained until finished or blocked. All movement uses the
// same collision and vertical-law machinery as direct player controls.
class JourneyFollower {
    JourneyHeader plan_{};
    std::vector<Vec> points_;
    std::size_t next_{};
    double closest_{}, stalled_{};
    bool active_{};
    bool smooth_{};
    // Check the actual geometry throughout the opening, rather than only
    // the closed and open poses. Sample at a fraction of body clearance and
    // expand by the sampling interval so the spaces between samples count.
    static bool clear_swing(const WalkWorld& world,const WalkActor& actor,const Door& door) {
        if(door.pose<0)return true;
        constexpr double spacing=WalkState::radius*.1;
        const int panels=std::max(1,door.panels);
        std::vector<const Collider*> leaves;
        for(const auto& box:world.colliders)
            if(box.pose>=door.pose&&box.pose<door.pose+panels)leaves.push_back(&box);
        if(leaves.empty())return true;
        double travel=std::abs(door.open-door.value);
        if(door.track.empty()) {
            double radius=door.width;
            for(const auto* box:leaves) {
                const auto offset=box->center-door.hinge;
                radius=std::max(radius,std::sqrt(dot(offset,offset))+box->radius[0]+box->radius[1]+box->radius[2]);
            }
            travel*=radius*std::numbers::pi/180.;
        } else {
            double spacing_bound=0.;
            for(std::size_t i=1;i<door.track.size();++i)
                for(std::size_t n=0;n<door.track[i].size();++n) {
                    const auto& a=door.track[i-1][n];const auto& b=door.track[i][n];
                    spacing_bound=std::max(spacing_bound,std::hypot(b[0]-a[0],b[1]-a[1]));
                }
            travel*=2.*spacing_bound*(door.track.size()-1);
        }
        const int samples=std::max(1,int(std::ceil(travel/spacing)));
        std::vector<Mat> poses(panels,identity);
        const double foot=actor.position[1]-actor.height();
        auto moving=door;moving.pose=0;
        for(int i=0;i<=samples;++i) {
            moving.value=moving.target=std::lerp(door.value,door.open,double(i)/samples);
            moving.update(0.,poses);
            for(const auto* leaf:leaves) {
                auto box=*leaf;
                const auto index=box.pose-door.pose;
                box.update(poses[index]);
                box.radius_scale+=spacing/WalkState::radius;
                if(box.maximum[1]>foot+1e-5&&box.minimum[1]<actor.position[1]+WalkState::radius&&
                   WalkState::overlaps(box,actor.position[0],actor.position[2]))return false;
            }
        }
        return true;
    }
public:
    bool active() const { return active_; }
    std::optional<JourneyResult> cancel(WalkWorld& world,std::uint64_t ticket) {
        return cancel(world,world,ticket);
    }
    std::optional<JourneyResult> cancel(WalkWorld& world,WalkActor& actor,std::uint64_t ticket) {
        if (!active_ || plan_.ticket!=ticket) return {};
        world.apply(actor,{WalkOperation::stop});
        active_=false;
        points_.clear();
        return JourneyResult{plan_.ticket,plan_.room,plan_.portal,0,JourneyAction::cancelled,world.eye(actor)};
    }
    void start(JourneyHeader plan,std::vector<Vec> points,bool smooth=false) {
        smooth_=smooth;
        plan_=plan;
        points_=std::move(points);
        next_=0;
        closest_=std::numeric_limits<double>::infinity();
        stalled_=0.;
        active_=true;
    }
    std::optional<JourneyResult> tick(WalkWorld& world,double dt) {
        return tick(world,world,dt);
    }
    std::optional<JourneyResult> tick(WalkWorld& world,WalkActor& actor,double dt,bool precise_aim=false) {
        if (!active_) return {};
        auto finish=[&](bool reached) {
            world.apply(actor,{WalkOperation::stop});
            active_=false;
            points_.clear();
            const int arrival=reached && plan_.action==JourneyAction::approach_portal ? plan_.destination_room : plan_.room;
            return JourneyResult{plan_.ticket,plan_.room,plan_.portal,reached?1u:0u,plan_.action,world.eye(actor),arrival};
        };
        if (plan_.action==JourneyAction::blocked || points_.empty()) return finish(false);
        if (dt<=0.) return {};
        dt=std::min(dt,.1);
        // A closed physical door at the selected portal must open by the
        // normal use operation before the walker approaches its leaf.
        if (plan_.action==JourneyAction::approach_portal) {
            for (const auto& door:world.doors) {
                if (door.cabinet_height>0. || std::hypot(door.threshold[0]-plan_.threshold[0],
                    door.threshold[2]-plan_.threshold[2])>.12 ||
                    std::abs(door.threshold[1]-plan_.threshold[1])>.3) continue;
                // Stop outside the swept leaf, including body clearance.
                // The ordinary use reach bounds the interaction distance.
                // Start opening at the ordinary interaction reach, while
                // there is still room to stand outside the whole sweep.
                // Waiting until the actor is within one leaf-width can put
                // the actor inside the sweep before opening is attempted.
                constexpr double approach_distance=2.8;
                if (std::hypot(actor.position[0]-door.threshold[0],actor.position[2]-door.threshold[2])>approach_distance) continue;
                if (door.locked) return finish(false);
                if (std::abs(door.value-door.open)>.02) {
                    if (door.target!=door.open) {
                        if(!clear_swing(world,actor,door))continue;
                        const auto eye=world.eye(actor);
                        const auto offset=door.threshold+Vec{0.,WalkActor::eye_height*.67,0.}-eye;
                        const auto distance=std::sqrt(dot(offset,offset));
                        if (distance<=0. || world.use(eye,offset*(1./distance),2.8,-1,&door)!=&door)
                            continue; // approach another reachable point, without toggling a different control
                    }
                    world.apply(actor,{WalkOperation::stop});
                    stalled_+=dt;
                    if (stalled_>10.) return finish(false);
                    return {};
                }
            }
        }
        double distance=0.;
        while (next_<points_.size()) {
            const auto& point=points_[next_];
            distance=std::hypot(point[0]-actor.position[0],point[2]-actor.position[2]);
            if (distance>.075 || std::abs(point[1]-(actor.position[1]-actor.height()))>.24) break;
            ++next_;
            if (!smooth_) world.apply(actor,{WalkOperation::stop});
            closest_=std::numeric_limits<double>::infinity();
            stalled_=0.;
        }
        if (next_==points_.size()) {
            if(plan_.action==JourneyAction::approach_object) {
                const auto offset=plan_.threshold-world.eye(actor);
                const auto yaw=std::atan2(offset[2],offset[0]);
                const auto pitch=std::clamp(std::atan2(offset[1],std::hypot(offset[0],offset[2])),-1.35,1.35);
                const auto turn=std::remainder(yaw-actor.yaw,2.*std::acos(-1.));
                const auto tilt=pitch-actor.pitch;
                const auto limit=2.5*dt;
                const auto sensitivity=world.sensitivity>0.?world.sensitivity:1.;
                world.apply(actor,{WalkOperation::stop});
                world.apply(actor,{WalkOperation::look,{std::clamp(turn,-limit,limit)/sensitivity,
                                                         -std::clamp(tilt,-limit,limit)/sensitivity}});
                // A final fraction of a turn is enough to miss a fastener.
                // Complete it at the normal turn rate before acknowledging.
                const auto tolerance=precise_aim ? 0. : .02;
                if(std::abs(turn)>limit+tolerance || std::abs(tilt)>limit+tolerance) {
                    world.apply(actor,{WalkOperation::walk,{dt,0.,0.,0.}});
                    return {};
                }
            }
            return finish(true);
        }
        const auto& point=points_[next_];
        if (distance<=.075) {
            // The horizontal waypoint is reached but the requested landing
            // height is not. Let the vertical law settle without spinning.
            world.apply(actor,{WalkOperation::stop});
            world.apply(actor,{WalkOperation::walk,{dt,0.,0.,0.}});
            stalled_+=dt;
            if (stalled_>4.) return finish(false);
            return {};
        }
        const auto yaw=std::atan2(point[2]-actor.position[2],point[0]-actor.position[0]);
        const auto sensitivity=world.sensitivity>0.?world.sensitivity:1.;
        // Turn at a bounded rate on the same scheduled turns as walking.
        // Hold position while making a large turn at a corner.
        constexpr double radians_per_second=2.5;
        const auto turn=std::remainder(yaw-actor.yaw,2.*std::acos(-1.));
        const auto limit=radians_per_second*dt;
        const auto yaw_step=std::clamp(turn,-limit,limit);
        const auto pitch_step=std::clamp(actor.pitch,-limit,limit);
        world.apply(actor,{WalkOperation::look,{yaw_step/sensitivity,pitch_step/sensitivity}});
        if (std::abs(turn-yaw_step)>.12) {
            world.apply(actor,{WalkOperation::stop});
            world.apply(actor,{WalkOperation::walk,{dt,0.,0.,0.}});
            return {};
        }
        if (distance+.005<closest_) { closest_=distance; stalled_=0.; }
        else stalled_+=dt;
        if (stalled_>4.) return finish(false);
        // Reduce the ordered speed at each cell to prevent cutting grid
        // corners into colliders. The walker's acceleration remains active.
        const auto remaining=distance+(smooth_ && next_+1<points_.size() ?
            std::hypot(points_[next_+1][0]-point[0],points_[next_+1][2]-point[2]):0.);
        const auto speed=std::clamp(remaining/.2,.08,1.);
        world.apply(actor,{WalkOperation::walk,{dt,speed,0.,0.}});
        return {};
    }
};
}
