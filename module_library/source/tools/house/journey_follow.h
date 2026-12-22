#pragma once
#include "pather_signals.h"
#include "walk_world.h"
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
    void start(JourneyHeader plan,std::vector<Vec> points) {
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
    std::optional<JourneyResult> tick(WalkWorld& world,WalkActor& actor,double dt) {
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
                const auto approach_distance=std::min(2.6,door.width+2.*WalkState::radius+.15);
                if (std::hypot(actor.position[0]-door.threshold[0],actor.position[2]-door.threshold[2])>approach_distance) continue;
                if (door.locked) return finish(false);
                if (std::abs(door.value-door.open)>.02) {
                    world.apply(actor,{WalkOperation::stop});
                    if (door.target!=door.open) {
                        const auto eye=world.eye(actor);
                        const auto offset=door.threshold+Vec{0.,WalkActor::eye_height*.67,0.}-eye;
                        const auto distance=std::sqrt(dot(offset,offset));
                        if (distance<=0. || world.use(eye,offset*(1./distance),2.8,-1)!=&door)
                            return finish(false);
                    }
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
            world.apply(actor,{WalkOperation::stop});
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
                if(std::abs(turn)>limit+.02 || std::abs(tilt)>limit+.02) {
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
        const auto speed=std::clamp(distance/.2,.08,1.);
        world.apply(actor,{WalkOperation::walk,{dt,speed,0.,0.}});
        return {};
    }
};
}
