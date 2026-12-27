#pragma once
#include "fps_route.h"
#include "path_spline.h"

namespace studio::navigation {
// One request keeps one snapshot. Even when the search spans graph ticks,
// door leaves and moved obstacles are resolved as they stood at admission.
class FpsPather {
    FpsDestination request_;
    Position start_,at_;
    int start_room_,room_;
    std::vector<double> doors_;
    std::map<int,Mat> poses_;
    std::set<std::pair<int,int>> blocked_;
    std::vector<int> portals_;
    std::vector<FpsRouteLeg> legs_;
    RoomSearch search_;
    std::optional<JourneyHeader> leg_;

    std::vector<FpsRouteLeg> blocked() const {
        return {{JourneyHeader{request_.ticket,start_room_,-1},{}}};
    }

    std::vector<Vec> spline(const Routes& routes,const JourneyHeader& plan) const {
        auto points=routes.complete_actor_journey(plan,search_,room_);
        if (points.size()<3) return points;
        const auto raw=search_.path(plan.action==JourneyAction::approach_portal?1:search_.first_destination());
        const auto y=points.front()[1];
        if (raw.size()<3 || std::ranges::any_of(raw,[&](const Vec& p){return p[1]!=y;})) return points;
        paths::Line flat;
        for (const auto& point:raw) flat.push_back({point[0],point[2]});
        const paths::Clearance clearance(search_);
        auto curve=paths::natural(clearance,flat);
        curve.front()=flat.front();
        curve.back()=flat.back();
        if (clearance.blocked(curve)) return points;
        std::vector<Vec> combined;
        for (const auto& p:curve) combined.push_back({p.x,y,p.z});
        // The crossing and landing are already checked by the pather, including the
        // door swing and stairs. Keep those points and their vertical coordinates.
        combined.insert(combined.end(),points.begin()+raw.size(),points.end());
        return combined;
    }

public:
    FpsPather(const Routes& routes,FpsDestination request,Position at,std::vector<double> doors,std::map<int,Mat> poses)
        :request_(request),start_(at),at_(at),start_room_(routes.room_at(at,-1)),room_(start_room_),
         doors_(std::move(doors)),poses_(std::move(poses)) {}

    std::optional<std::vector<FpsRouteLeg>> step(const Routes& routes) {
        const auto& card=routes.card;
        if (!request_.ticket || start_room_<0 || request_.room<0 || request_.room>=int(card.rooms.size()) ||
            request_.object<-1 || (request_.object>=0 && (request_.object>=int(card.named_objects.size()) ||
            card.named_objects[request_.object].room!=request_.room))) return blocked();
        if (!leg_) {
            if (legs_.empty()) {
                portals_=routes.route_to(room_,request_.room,at_,blocked_);
                if (room_!=request_.room && portals_.empty()) return blocked();
            }
            const int portal=legs_.size()<portals_.size()?portals_[legs_.size()]:-1;
            PoseLookup pose;
            if (card.live_pose_backup) pose=[this](int id)->std::optional<Mat> {
                if (!id) return identity;
                const auto found=poses_.find(id);
                if (found==poses_.end()) return {};
                return found->second;
            };
            auto obstacles=card.live_obstacles(doors_,portal,pose);
            if (portal>=0) {
                leg_=routes.begin_actor_journey({request_.ticket,room_,portal},search_,at_,room_,
                                                std::move(obstacles.dynamic),std::move(obstacles.replaced));
            } else if (request_.object>=0) {
                ObjectJourneyRequest object{};
                object.ticket=request_.ticket; object.room=room_; object.object=request_.object;
                leg_=routes.begin_named_actor_journey(object,search_,at_,pose,
                    std::move(obstacles.dynamic),std::move(obstacles.replaced));
            } else {
                std::vector<Vec> nodes;
                for (const auto& floor:card.rooms[room_].floor)
                    nodes.push_back(floor.origin+(floor.u+floor.v)*.5);
                if (nodes.empty()) return blocked();
                auto& plan=leg_.emplace(JourneyHeader{request_.ticket,room_,-1,room_,JourneyAction::approach_node});
                plan.departure_eye={at_.x,at_.y,at_.z};
                search_.begin_to(card,room_,{at_.x,at_.y-at_.height,at_.z},std::move(nodes),
                                 std::move(obstacles.dynamic),std::move(obstacles.replaced));
            }
        }
        const auto plan=*leg_;
        const bool walking=plan.action==JourneyAction::approach_portal || plan.action==JourneyAction::approach_object ||
                           plan.action==JourneyAction::approach_node;
        if (walking && !search_.step(card,4096)) return {};
        auto points=walking?spline(routes,plan):std::vector<Vec>{};
        leg_.reset();
        search_={};
        if (points.empty()) {
            if (plan.portal<0 || !blocked_.emplace(room_,plan.portal).second) return blocked();
            legs_.clear();
            room_=start_room_;
            at_=start_;
            return {};
        }
        const auto last=points.back();
        legs_.push_back({plan,std::move(points)});
        if (plan.portal<0) return std::move(legs_);
        room_=plan.destination_room;
        at_.x=last[0]; at_.y=last[1]+at_.height; at_.z=last[2];
        return {};
    }
};
}
