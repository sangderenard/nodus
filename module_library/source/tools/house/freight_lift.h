#pragma once
#include "walk_world.h"
#include <algorithm>
#include <cmath>
#include <numbers>

namespace studio::freight {
enum Command { none, up, down, stop, lock };
struct Request { int command{}; bool occupied{},keyed{}; };
struct State {
    double height{},leaves{},gate{},pressure{},motor{},flow{};
    int direction{};
    bool locked{},bottom{},top{};
};
struct Layout {
    int car{},gate{},west{},east{};
    Vec lower{},upper{},key{},panel{};
    Vec base{};
    double travel{};
    bool enabled() const { return car>0; }
    bool deck(double x,double z) const {
        return std::abs(x-base[0])<=1.2 && std::abs(z-base[2])<=1.8;
    }
    bool aboard(const WalkActor& actor,const State& s) const {
        return deck(actor.position[0],actor.position[2]) &&
            std::abs(actor.position[1]-actor.height()-base[1]-s.height)<.24;
    }
    Vec car_panel(const State& s) const { return panel+Vec{0,s.height,0}; }
};
inline bool aim(Vec target,Vec eye,Vec direction,double reach) {
    const auto v=target-eye;
    const double depth=dot(v,direction);
    const auto miss=v-direction*depth;
    return depth>0 && depth<=std::min(1.85,reach+.035) && dot(miss,miss)<=.22*.22;
}
inline int press(const Layout& l,const State& s,Vec eye,Vec dir,double reach,bool aboard) {
    if (!l.enabled()) return none;
    if (aboard && aim(l.car_panel(s),eye,dir,reach)) {
        if (s.direction) return stop;
        return s.top || (!s.bottom && s.height>l.travel*.5) ? down : up;
    }
    if (!aboard && aim(l.lower,eye,dir,reach)) return s.direction ? stop : s.bottom ? up : down;
    if (!aboard && aim(l.upper,eye,dir,reach)) return s.direction ? stop : s.top ? down : up;
    return none;
}
// A landing edge bars entry to the shaft whenever the car is absent. In the garden the shut doors are floor, so the
// opening there is barred on all four sides from the moment the bow iron parts them until the car has arrived.
// Guards are walk contacts. They never enter the triangle or lighting lists.
inline constexpr size_t guard_count=9;
inline void fit_guards(WalkWorld& w,const Layout& l,const State& s) {
    const auto first=w.colliders.size()-guard_count;
    const auto barrier=[&](size_t index,Vec lo,Vec hi,bool open=false) {
        auto& b=w.colliders.at(first+index);
        b.surface=open;
        b.walk_support=false;
        // An open guard lies flat a metre under its landing: standing, it would still be a ceiling to a step up
        // (WalkWorld::horizontal), and the shut doors are a step of 2 cm.
        if (open) hi[1]=lo[1]-=1.;
        b.minimum=l.base+lo;
        b.maximum=l.base+hi;
        b.center=(b.minimum+b.maximum)*.5;
        b.radius=(b.maximum-b.minimum)*.5;
        b.axes={Vec{1,0,0},Vec{0,1,0},Vec{0,0,1}};
    };
    const bool bottom=s.bottom && s.gate>=1., top=s.top && s.gate>=1.;
    barrier(0,{-1.3,0,1.80},{1.3,2.15,1.84},bottom);
    const bool shut=s.leaves<=0.;
    barrier(1,{-1.3,l.travel,1.80},{1.3,l.travel+2.15,1.84},top || shut);
    barrier(6,{-1.3,l.travel,-2.05},{1.3,l.travel+2.15,-2.01},shut);
    barrier(7,{-1.30,l.travel,-2.05},{-1.26,l.travel+2.15,1.84},shut);
    barrier(8,{1.26,l.travel,-2.05},{1.30,l.travel+2.15,1.84},shut);
    // The cage moves between the two fixed landing barriers.
    const double y=s.height;
    barrier(2,{-1.24,y,-1.84},{-1.20,y+2.15,1.84});
    barrier(3,{1.20,y,-1.84},{1.24,y+2.15,1.84});
    barrier(4,{-1.2,y,-1.84},{1.2,y+2.15,-1.80});
    barrier(5,{-1.2,y,1.80},{1.2,y+2.15,1.84},bottom || top);
}
inline void apply(WalkWorld& w,const Layout& l,const State& before,const State& after) {
    if (!l.enabled()) return;
    if (l.aboard(w,before)) w.position[1]+=after.height-before.height;
    auto& car=w.poses.at(l.car);
    car=identity;
    car[13]=float(after.height);
    w.poses.at(l.gate)=car;
    w.poses.at(l.gate)[13]+=float(after.gate*2.05);
    for (int side:{-1,1}) {
        const auto hinge=l.base+Vec{side*1.30,l.travel,-.05};
        w.poses.at(side<0?l.west:l.east)=rigid({0,0,1},-side*after.leaves*std::numbers::pi/2,hinge,hinge);
    }
    for (auto& b:w.colliders)
        if (b.pose==l.car || b.pose==l.gate || b.pose==l.west || b.pose==l.east) b.update(w.poses[b.pose]);
    fit_guards(w,l,after);
    ++w.motion_revision;
}
} // namespace studio::freight
