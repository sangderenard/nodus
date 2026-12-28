#pragma once
#include "pather_signals.h"
#include "inventory.h"
#include "row_settings.h"
#include "walk_world.h"
#include "freight_lift.h"
#include <algorithm>
#include <cstdio>
#include <limits>
#include <queue>
#include <set>
#include <stdexcept>
#include <functional>
#include <map>
#include <span>
#include <string_view>
#include <tuple>

namespace studio::navigation {
struct Room { std::string name; std::vector<Support> floor; };
struct Portal {
    int a{},b{};
    Vec threshold{};
    bool locked{};
    Vec start{},end{};
    double travel{};
    Vec at(int room) const { return travel>0 ? (room==a ? start : end) : threshold; }
    int other(int room) const { return room==a ? b : a; }
};
struct Button {
    int room{},door{};
    Vec approach{};
    enum Kind { lower, upper, car } kind{};
};
struct StairTread {
    int portal{};
    Support surface{};
};
struct ObjectFace {
    std::string identity,owner;
    int room{-1},pose{};
    Vec center{},normal{};
    double radius{};
};
struct MovingDoorLeaf {
    int portal{},ordinal{};
    Door motion;
    std::vector<Collider> colliders;
};
struct ObstacleSnapshot {
    std::vector<Collider> dynamic;
    std::set<int> replaced;
};
using PoseLookup=std::function<std::optional<Mat>(int)>;
struct Card {
    std::vector<Room> rooms;
    std::vector<Portal> doors;
    std::vector<Collider> solids;
    int spawn{};
    freight::Layout lift{};
    std::vector<Button> buttons;
    WeatherLadder ladder{};
    std::vector<StairTread> stair_treads;
    std::string object_archive;
    std::vector<ObjectFace> object_faces;
    std::vector<ObjectFace> named_objects;     // the house's object list; room -1 for one that is worked from no room
    std::vector<Collider> object_occluders;
    std::uint32_t door_opening_count{};
    std::vector<MovingDoorLeaf> moving_leaves;
    bool live_pose_backup{};
    bool player_journeys{};
    // The walker's existing opening fractions and the authored hinge/track
    // drive exactly the same physical collider transformation as walking.
    // The selected leaf will be opened by the follower before crossing;
    // its fully open pose must still obstruct the route through the room.
    std::vector<Collider> posed_leaves(std::span<const double> openings,int selected) const {
        std::vector<Collider> result;
        std::vector<Mat> poses;
        if(openings.size()!=door_opening_count)return result;
        for(const auto& leaf:moving_leaves) {
            auto door=leaf.motion;
            door.value=door.target=leaf.portal==selected?door.open:
                door.initial+(door.open-door.initial)*openings[leaf.ordinal];
            poses.resize(std::size_t(door.pose)+std::max(1,door.panels),identity);
            door.update(0.,poses);
            for(auto box:leaf.colliders) {
                box.update(poses[box.pose]);
                result.push_back(box);
            }
        }
        return result;
    }
    std::set<int> navigation_pose_ids() const {
        std::set<int> ids;
        for(const auto& box:solids)if(box.pose>0)ids.insert(box.pose);
        for(const auto& box:object_occluders)if(box.pose>0)ids.insert(box.pose);
        for(const auto& face:object_faces)if(face.pose>0)ids.insert(face.pose);
        return ids;
    }
    // Replace only moved non-door solids. The selected portal leaf is still
    // explicitly projected to its planned opening by the authored mechanism.
    ObstacleSnapshot live_obstacles(std::span<const double> openings,int selected,const PoseLookup& poses) const {
        ObstacleSnapshot result{posed_leaves(openings,selected),{}};
        if(!poses)return result;
        for(const auto& authored:solids) {
            if(authored.pose<=0)continue;
            const auto matrix=poses(authored.pose);
            if(!matrix)throw std::runtime_error("Missing actual navigation pose");
            if(*matrix==identity)continue;
            result.replaced.insert(authored.pose);
            const bool hidden=std::ranges::all_of(authored.axes,[&](const auto& axis){
                const auto moved=studio::direction(*matrix,axis);return dot(moved,moved)<1e-12;
            });
            if(!hidden){auto box=authored;box.update(*matrix);result.dynamic.push_back(box);}
        }
        return result;
    }
    // The world owns the actual tread surfaces. Associate them with the
    // authored floor-changing portal by its 3D flight centerline. A keyed
    // car is a different kind of opening and has no staircase footprint.
    void locate_stair_treads(const std::vector<Support>& surfaces) {
        stair_treads.clear();
        for (int id=0;id<int(doors.size());++id) {
            const auto& portal=doors[id];
            const auto dy=portal.end[1]-portal.start[1];
            if (portal.travel<=0. || std::abs(dy)<=WalkState::step_height ||
                std::hypot(portal.end[0]-portal.start[0],portal.end[2]-portal.start[2])<WalkState::radius ||
                std::ranges::any_of(buttons,[&](const Button& button){return button.door==id;})) continue;
            for (const auto& surface:surfaces) {
                if (surface.pose!=0) continue;
                const auto t=(surface.origin[1]-portal.start[1])/dy;
                if (!(t>0. && t<1.)) continue;
                const auto center=portal.start+(portal.end-portal.start)*t;
                if (surface.contains(center[0],center[2])) stair_treads.push_back({id,surface});
            }
        }
    }
    // Ordinary room routes may reach a landing but must not climb the
    // overlapping staircase. Only the explicit stair portal traverses it.
    bool on_stair(int room,double x,double z,double padding=0.) const {
        for (const auto& tread:stair_treads) {
            const auto& portal=doors[tread.portal];
            if (portal.a!=room && portal.b!=room) continue;
            for (double dx:{-padding,0.,padding})
                for (double dz:{-padding,0.,padding})
                    if (tread.surface.contains(x+dx,z+dz)) return true;
        }
        return false;
    }
    Vec point(int room,int id) const {
        if (id<int(doors.size())) return doors[id].at(room);
        return buttons.at(id-doors.size()).approach;
    }
    bool clear_opening_leg(const Vec& from,const Vec& to,std::span<const Collider> dynamic={},const std::set<int>& replaced={},
                           bool include_static=true) const {
        const auto steps=std::max(1,int(std::ceil(std::hypot(to[0]-from[0],to[2]-from[2])/(WalkState::radius*.25))));
        for (int i=0;i<=steps;++i) {
            const auto p=from+(to-from)*(double(i)/steps);
            const auto obstructed=[&](const Collider& box) {
                if (box.maximum[1]<=p[1]+1e-5 || box.minimum[1]>=p[1]+WalkActor::eye_height+WalkState::radius ||
                    !WalkState::overlaps(box,p[0],p[2])) return false;
                return !WalkState::step_support(box,p[1]);
            };
            if((include_static&&std::ranges::any_of(solids,[&](const Collider& box){return !replaced.contains(box.pose)&&obstructed(box);}))||
               std::ranges::any_of(dynamic,obstructed))return false;
        }
        return true;
    }
    // Where a walker stands to look at a face: out along it, nearest first, straight before it or a little to one side
    // where something is in the way (a chair), on a floor below it, the body clear and the face in view. `hidden` says whether something stands between: from, unit ray, reach, the face's own pose.
    using Hidden=std::function<bool(const Vec&,const Vec&,double,int)>;
    std::vector<Vec> standing_places(int room,const ObjectFace& face,double eye_height,const Hidden& hidden,
                                     std::span<const Collider> dynamic={},const std::set<int>& replaced={},
                                     bool player_target=false) const {
        std::vector<Vec> targets;
        Vec horizontal{face.normal[0],0.,face.normal[2]};
        const double normal_length=std::hypot(horizontal[0],horizontal[2]);
        if(normal_length<.2)return targets;
        std::size_t before=0;
        horizontal=horizontal*(1./normal_length);
        const Vec along{-horizontal[2],0.,horizontal[0]};
        for(double distance:{.65,.8,1.,1.25,1.5}) for(double aside:{0.,.3,-.3,.6,-.6}) {
            if(aside!=0. && std::abs(aside)>distance*.8)continue;
            if(aside==0.)before=targets.size();
            else if(targets.size()>before)break;     // the straight place, or the one nearer to it, is free
            auto candidate=face.center+horizontal*distance+along*aside;
            for(const auto& floor:rooms[room].floor) {
                if(floor.origin[1]>face.center[1]+.05 || face.center[1]-floor.origin[1]>2.5 ||
                   !floor.contains(candidate[0],candidate[2]) || on_stair(room,candidate[0],candidate[2],WalkState::radius*.5))
                    continue;
                candidate[1]=floor.origin[1];
                const auto blocked_by=[&](const Collider& box) {
                    return box.maximum[1]>candidate[1]+WalkState::step_height &&
                           box.minimum[1]<candidate[1]+WalkActor::eye_height+WalkState::radius &&
                           WalkState::overlaps(box,candidate[0],candidate[2]);
                };
                const bool blocked=std::ranges::any_of(solids,[&](const Collider& box) {
                    return !replaced.contains(box.pose)&&blocked_by(box);
                })||std::ranges::any_of(dynamic,blocked_by);
                const Vec final_eye=candidate+Vec{0.,eye_height,0.};
                const auto look=face.center-final_eye;
                const double reach=std::sqrt(dot(look,look));
                // A player must be able to reach an authored inventory grip.
                if(player_journeys && (player_target || object_archive.empty()) && face.pose>0 &&
                   reach>machines::InventoryPickupRay::max_reach)continue;
                if(blocked || reach<=.02 || hidden(final_eye,look*(1./reach),std::max(.02,reach-.02),face.pose))continue;
                targets.push_back(candidate);
            }
        }
        return targets;
    }
    Vec approach(int room,int id,std::span<const Collider> dynamic={},const std::set<int>& replaced={}) const {
        if (id>=int(doors.size())) return buttons.at(id-doors.size()).approach;
        const auto& portal=doors[id];
        if (portal.travel>0.) return portal.at(room);
        const auto center=portal.threshold;
        const auto other=portal.other(room);
        auto supported=[&](int place,const Vec& p) {
            return std::ranges::any_of(rooms[place].floor,[&](const Support& floor) {
                return std::abs(floor.origin[1]-p[1])<=WalkState::step_height && floor.contains(p[0],p[2]);
            });
        };
        // Use the authored room boundaries to approach the middle of an
        // ordinary opening along its normal, instead of grazing the jamb.
        for (const auto& floor:rooms[room].floor) {
            for (auto axis:{floor.u,floor.v}) {
                axis[1]=0.;
                const auto length=std::hypot(axis[0],axis[2]);
                if (length<=0.) continue;
                for (double sign:{-1.,1.}) {
                    const auto offset=axis*(sign*.6/length);
                    const auto approach=center+offset, beyond=center-offset;
                    if (!supported(room,approach) || supported(other,approach) ||
                        !supported(other,beyond) || supported(room,beyond)) continue;
                    const auto obstructed=[&](const Collider& box) {
                        return box.maximum[1]>approach[1]+WalkState::step_height &&
                               box.minimum[1]<approach[1]+WalkActor::eye_height+WalkState::radius &&
                               WalkState::overlaps(box,approach[0],approach[2]);
                    };
                    const bool blocked=std::ranges::any_of(solids,[&](const Collider& box){return !replaced.contains(box.pose)&&obstructed(box);})||std::ranges::any_of(dynamic,obstructed);
                    if (!blocked) return approach;
                }
            }
        }
        return center;
    }
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        const unsigned version=player_journeys?10:live_pose_backup?9:door_opening_count?7:object_archive.empty()?5:6;
        house::open_settings(w,house::magic("PATH"),version);
        w(spawn)(std::uint64_t(rooms.size()));
        for (const auto& r:rooms) w(r.name)(r.floor);
        w(doors)(solids)(lift)(buttons)(ladder)(stair_treads);
        if(version>=6) {
            w(object_archive)(object_occluders)(std::uint64_t(object_faces.size()));
            for(const auto& face:object_faces)
                w(face.identity)(face.owner)(face.room)(face.pose)(face.center)(face.normal)(face.radius);
        }
        if(version>=9) {
            w(std::uint64_t(named_objects.size()));
            for(const auto& object:named_objects)w(object.identity)(object.room)(object.center)(object.normal);
        }
        if(version>=7) {
            w(door_opening_count)(std::uint64_t(moving_leaves.size()));
            for(const auto& leaf:moving_leaves) {
                const auto& door=leaf.motion;
                w(leaf.portal)(leaf.ordinal)(door.pose)(door.panels)(door.axis)(door.hinge)(door.initial)(door.open)(door.track)(leaf.colliders);
            }
        }
        return w.ok && (version<10 || w(live_pose_backup)(player_journeys).ok);
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint64_t count{};
        std::uint32_t magic{},version{};
        if (!r(magic)(version).ok || magic!=house::magic("PATH") || version<3 || version>10 || !r(spawn)(count).ok ||
            !count || count>4096 || spawn<0 || spawn>=int(count)) return false;
        rooms.resize(size_t(count));
        for (auto& room:rooms) if (!r(room.name)(room.floor).ok || room.name.empty()) return false;
        if (!r(doors)(solids)(lift)(buttons).ok) return false;
        if (version>=4 && !r(ladder).ok) return false;
        stair_treads.clear();
        if (version>=5 && !r(stair_treads).ok) return false;
        if(version>=6) {
            std::uint64_t faces{};
            if(!r(object_archive)(object_occluders)(faces).ok ||
               (version<10 && object_archive.empty()&&(version==6||faces||!object_occluders.empty())) || faces>100000)return false;
            object_faces.resize(static_cast<std::size_t>(faces));
            for(auto& face:object_faces) {
                if(!r(face.identity)(face.owner)(face.room)(face.pose)(face.center)(face.normal)(face.radius).ok ||
                   face.identity.empty() || face.identity.size()>=128 || face.owner.empty() || face.room<0 ||
                   face.room>=int(count) || face.pose<0 || !(face.radius>0.) || !std::isfinite(face.radius) ||
                   !std::ranges::all_of(face.center,[](double v){return std::isfinite(v);}) ||
                   !std::ranges::all_of(face.normal,[](double v){return std::isfinite(v);}) ||
                   std::abs(dot(face.normal,face.normal)-1.)>1e-5)return false;
            }
        }
        named_objects.clear();
        if(version>=9) {
            std::uint64_t objects{};
            if(!r(objects).ok || objects>100000)return false;
            named_objects.resize(static_cast<std::size_t>(objects));
            for(auto& object:named_objects)
                if(!r(object.identity)(object.room)(object.center)(object.normal).ok || object.identity.empty() ||
                   object.identity.size()>=128 || object.room<-1 || object.room>=int(count) ||
                   !std::ranges::all_of(object.center,[](double v){return std::isfinite(v);}) ||
                   std::abs(dot(object.normal,object.normal)-1.)>1e-5 || std::abs(object.normal[1])>1e-6)return false;
        }
        door_opening_count=0;moving_leaves.clear();
        if(version>=7) {
            std::uint64_t leaves{};
            if(!r(door_opening_count)(leaves).ok||(version==7&&!door_opening_count)||door_opening_count>65536||leaves>door_opening_count)return false;
            moving_leaves.resize(static_cast<std::size_t>(leaves));
            for(auto& leaf:moving_leaves) {
                auto& door=leaf.motion;
                if(!r(leaf.portal)(leaf.ordinal)(door.pose)(door.panels)(door.axis)(door.hinge)(door.initial)(door.open)(door.track)(leaf.colliders).ok ||
                   leaf.portal<0||leaf.portal>=int(doors.size())||leaf.ordinal<0||leaf.ordinal>=int(door_opening_count)||door.pose<=0||
                   door.pose>1000000||door.panels<0||door.panels>1024||!std::isfinite(door.initial)||!std::isfinite(door.open))return false;
                if(!std::ranges::all_of(door.axis,[](double v){return std::isfinite(v);}) ||
                   !std::ranges::all_of(door.hinge,[](double v){return std::isfinite(v);}))return false;
                if(!door.track.empty() && (door.panels<1||door.initial<0.||door.initial>1.||door.open<0.||door.open>1.||
                   std::ranges::any_of(door.track,[&](const auto& frame){return frame.size()<=std::size_t(door.panels); })))return false;
                for(const auto& box:leaf.colliders)if(box.pose<door.pose||box.pose>=door.pose+std::max(1,door.panels))return false;
            }
        }
        live_pose_backup=version>=8;
        player_journeys=false;
        if (version>=10 && !r(live_pose_backup)(player_journeys).ok) return false;
        // Version 10 already carries the complete physical faces, but its
        // named destination records store only identity, room and geometry.
        // Restore a grip's own pose from the matching authored record. A
        // text map needs no panorama archive or camera to own these faces.
        if(version==10 && (!object_faces.empty() || !object_occluders.empty())) {
            if(!player_journeys)return false;
            std::map<std::string_view,const ObjectFace*> faces;
            for(const auto& face:object_faces)
                if(!faces.emplace(face.identity,&face).second)return false;
            for(auto& object:named_objects) {
                const auto it=faces.find(object.identity);
                if(it==faces.end())continue;
                const auto& face=*it->second;
                if(face.room!=object.room || face.center!=object.center || face.normal!=object.normal) {
                    // A separately authored photo target may share a face's name.
                    if(!object_archive.empty())continue;
                    return false;
                }
                object=face;
            }
        }
        for (const auto& tread:stair_treads)
            if (tread.portal<0 || tread.portal>=int(doors.size())) return false;
        for (const auto& b:buttons) if (b.room<0 || b.room>=int(count) || b.door<0 ||
            b.door>=int(doors.size()) || (doors[b.door].a!=b.room && doors[b.door].b!=b.room)) return false;
        for (const auto& d:doors)
            if (d.a<0 || d.b<0 || d.a>=int(count) || d.b>=int(count) || d.a==d.b) return false;
        return true;
    }
};

// One frontier per active search. No search drives the graph or moves the walker.
// Cells sample the very same supports and body clearance as Walk / Collide.
class RoomSearch {
    double pitch=WalkState::radius/2.;
    static constexpr double inf=std::numeric_limits<double>::infinity();
    using Item=std::pair<double,int>;
    std::priority_queue<Item,std::vector<Item>,std::greater<Item>> frontier_;
    std::vector<double> floor_,cost_,step_,ceiling_;
    std::vector<int> ends_;
    std::vector<int> predecessor_;
    std::vector<Vec> locations_;
    std::vector<Collider> dynamic_;
    std::set<int> replaced_poses_;
    std::vector<double> offsets_;
    int width_{},height_{},cursor_{},source_{};
    double x0_{},z0_{};
    int phase_{};
    bool actor_start_{};
    bool object_end_{};
    size_t settled_{};
    double x(int cell) const { return x0_+(cell%width_+.5)*pitch; }
    double z(int cell) const { return z0_+(cell/width_+.5)*pitch; }
    bool clear(int a,int b) const {
        return std::isfinite(floor_[b]) && std::abs(floor_[a]-floor_[b])<=WalkState::step_height;
    }
    bool straight(int a,int b) const {
        const int ax=a%width_, az=a/width_, bx=b%width_, bz=b/width_;
        const int nx=std::abs(bx-ax), nz=std::abs(bz-az);
        const int dx=bx>=ax?1:-1, dz=bz>=az?width_:-width_;
        int ix=0, iz=0, cell=a;
        while (ix<nx || iz<nz) {
            const auto x_cross=(1+2*ix)*std::int64_t(nz);
            const auto z_cross=(1+2*iz)*std::int64_t(nx);
            int next=cell;
            if (x_cross==z_cross) {
                if (!clear(cell,cell+dx) || !clear(cell,cell+dz)) return false;
                next+=dx+dz; ++ix; ++iz;
            } else if (x_cross<z_cross) { next+=dx; ++ix; }
            else { next+=dz; ++iz; }
            if (!clear(cell,next) || std::abs(floor_[a]-floor_[next])>WalkState::step_height) return false;
            cell=next;
        }
        return true;
    }
    // An exact place's cell: the nearest standable one no farther than the body's radius and one step up or down.
    void settle(size_t i) {
        const auto p=locations_[i];
        const int reach=int(std::ceil(WalkState::radius/pitch))+1;
        const int i0=int(std::floor((p[0]-x0_)/pitch)), j0=int(std::floor((p[2]-z0_)/pitch));
        for (int j=std::max(0,j0-reach);j<=std::min(height_-1,j0+reach);++j)
            for (int k=std::max(0,i0-reach);k<=std::min(width_-1,i0+reach);++k) {
                const int c=j*width_+k;
                if (!std::isfinite(floor_[c])) continue;
                const double planar=std::hypot(x(c)-p[0],z(c)-p[2]);
                const double d=std::hypot(planar,floor_[c]-p[1]);
                if (planar<=WalkState::radius && std::abs(floor_[c]-p[1])<=WalkState::step_height && d<offsets_[i]) {
                    offsets_[i]=d;
                    ends_[i]=c;
                }
            }
    }
public:
    int room=-1;
    std::vector<int> portals;
    double cell() const { return pitch; }
    int width() const { return width_; }
    int height() const { return height_; }
    double x0() const { return x0_; }
    double z0() const { return z0_; }
    // The floor under each cell, infinite where a walker cannot stand.
    std::span<const double> floors() const { return floor_; }
    void begin(const Card& card,int r,std::vector<int> ids,int first,double cell=WalkState::radius/2.) {
        *this=RoomSearch{};
        pitch=cell;
        room=r; portals=std::move(ids);
        for (int id : portals) locations_.push_back(card.point(room,id));
        source_=first;
        double hiX=-inf,hiZ=-inf;
        x0_=z0_=inf;
        for (const auto& s:card.rooms[r].floor)
            for (auto pt:{s.origin,s.origin+s.u,s.origin+s.v,s.origin+s.u+s.v}) {
                x0_=std::min(x0_,pt[0]); z0_=std::min(z0_,pt[2]);
                hiX=std::max(hiX,pt[0]); hiZ=std::max(hiZ,pt[2]);
            }
        if (hiX>x0_ && hiZ>z0_) {
            if ((hiX-x0_)/pitch>65536 || (hiZ-z0_)/pitch>65536) throw std::runtime_error("Invalid room extent");
            width_=int(std::ceil((hiX-x0_)/pitch)); height_=int(std::ceil((hiZ-z0_)/pitch));
            if (size_t(width_)*height_>4000000) throw std::runtime_error("Room exceeds PATHER grid capacity");
        }
        floor_.assign(size_t(width_)*height_,inf);
        step_.assign(floor_.size(),-inf);
        ceiling_.assign(floor_.size(),inf);
        offsets_.assign(portals.size(),inf);
        ends_.assign(portals.size(),-1);
    }
    // Search from an observed actor's feet to an existing destination.
    // Both endpoints are sampled against the same room grid as the cached
    // portal distances. The actor's position is never edited by the search.
    void begin_from(const Card& card,int r,const Vec& feet,int destination,std::vector<Collider> dynamic={},std::set<int> replaced={}) {
        begin(card,r,{destination},0);
        dynamic_=std::move(dynamic);
        replaced_poses_=std::move(replaced);
        actor_start_=true;
        locations_[0]=card.approach(r,destination,dynamic_,replaced_poses_);
        locations_.insert(locations_.begin(),feet);
        ends_.assign(2,-1);
        offsets_.assign(2,inf);
    }
    void begin_to(const Card& card,int r,const Vec& feet,std::vector<Vec> destinations,
                  std::vector<Collider> dynamic={},std::set<int> replaced={},double cell=WalkState::radius/2.) {
        begin(card,r,{},0,cell);
        dynamic_=std::move(dynamic);
        replaced_poses_=std::move(replaced);
        actor_start_=object_end_=true;
        locations_={feet};
        locations_.insert(locations_.end(),destinations.begin(),destinations.end());
        ends_.assign(locations_.size(),-1);
        offsets_.assign(locations_.size(),inf);
    }
    void begin_to(const Card& card,int r,const Vec& feet,const Vec& destination,std::vector<Collider> dynamic={}) {
        begin_to(card,r,feet,std::vector<Vec>{destination},std::move(dynamic));
    }
    void start(int src) {
        source_=src;
        frontier_={};
        cost_.assign(floor_.size(),inf);
        predecessor_.assign(floor_.size(),-1);
        if (ends_[src]>=0) {
            cost_[ends_[src]]=offsets_[src];
            frontier_.push({offsets_[src],ends_[src]});
        }
        phase_=3;
    }
    int source() const { return source_; }
    double metres(int i) const { return ends_[i]<0 ? inf : cost_[ends_[i]]+offsets_[i]; }
    // The first of them that can be walked to: they are given in the order they are wanted.
    int first_destination() const {
        for(int i=1;i<int(ends_.size());++i)if(std::isfinite(metres(i)))return i;
        return 1;
    }
    std::span<const Collider> dynamic_obstacles() const {return dynamic_;}
    const std::set<int>& replaced_poses() const {return replaced_poses_;}
    std::vector<Vec> path(int destination) const {
        std::vector<Vec> points;
        if (destination<0 || destination>=int(ends_.size()) || cost_.empty() ||
            !std::isfinite(metres(destination))) return points;
        std::vector<int> chain;
        for (int cell=ends_[destination]; cell>=0; cell=predecessor_[cell]) chain.push_back(cell);
        std::reverse(chain.begin(),chain.end());
        for (std::size_t i=0;i<chain.size();) {
            const int cell=chain[i];
            points.push_back({x(cell),floor_[cell],z(cell)});
            if (i+1==chain.size()) break;
            // Every cell crossed by a shortcut must have the same support
            // and clearance checks as the original search.
            std::size_t end=i+1;
            while (end+1<chain.size() && straight(cell,chain[end+1])) ++end;
            i=end;
        }
        return points;
    }
    bool step(const Card& card,int budget) {
        const int size=int(floor_.size());
        while (budget-->0) {
            if (phase_==0) {
                if (cursor_==size) { cursor_=0; ++phase_; continue; }
                const int c=cursor_++;
                if (card.on_stair(room,x(c),z(c),pitch*.5)) continue;
                for (const auto& s:card.rooms[room].floor)
                    if (s.contains(x(c),z(c))) { floor_[c]=s.origin[1]; break; }
            } else if (phase_==1) {
                if (cursor_==int(card.solids.size()+dynamic_.size())) { cursor_=0; ++phase_; continue; }
                const auto index=std::size_t(cursor_++);
                const auto& b=index<card.solids.size()?card.solids[index]:dynamic_[index-card.solids.size()];
                if(index<card.solids.size()&&replaced_poses_.contains(b.pose))continue;
                const double pad=WalkState::radius*b.radius_scale;
                const int x1=std::max(0,int(std::floor((b.minimum[0]-pad-x0_)/pitch)));
                const int z1=std::max(0,int(std::floor((b.minimum[2]-pad-z0_)/pitch)));
                const int x2=std::min(width_,int(std::ceil((b.maximum[0]+pad-x0_)/pitch)));
                const int z2=std::min(height_,int(std::ceil((b.maximum[2]+pad-z0_)/pitch)));
                if (x2<=x1 || z2<=z1) continue;
                for (int j=z1;j<z2;++j) for (int i=x1;i<x2;++i) {
                    // WalkWorld tests the actor centre against the padded box.
                    // Marking an entire intersecting cell closes narrow doorways.
                    const auto cell=j*width_+i;
                    const auto y=floor_[cell];
                    if (y>=b.maximum[1]-1e-5 || !WalkState::overlaps(b,x(cell),z(cell))) continue;
                    if (WalkState::step_support(b,y)) step_[cell]=std::max(step_[cell],b.maximum[1]);
                    else ceiling_[cell]=std::min(ceiling_[cell],b.minimum[1]);
                }
            } else if (phase_==2) {
                if (cursor_==size) {
                    if (object_end_ && settled_<locations_.size()) settle(settled_++);
                    else start(source_);
                    continue;
                }
                const int c=cursor_++;
                floor_[c]=std::max(floor_[c],step_[c]);
                if (floor_[c]+WalkActor::eye_height+WalkState::radius>ceiling_[c]+1e-5) floor_[c]=inf;
                if (!std::isfinite(floor_[c]) || object_end_) continue;
                for (size_t i=0;i<locations_.size();++i) {
                    const auto p=locations_[i];
                    const double planar=std::hypot(x(c)-p[0],z(c)-p[2]);
                    // A named stair or lift portal may join different storeys.
                    const double d=std::hypot(planar,floor_[c]-p[1]);
                    const bool exact=actor_start_ && i==0;
                    const double limit=exact ? WalkState::radius : 1.;
                    if (planar<=limit && (!exact ||
                        std::abs(floor_[c]-p[1])<=WalkState::step_height) && d<offsets_[i]) {
                        offsets_[i]=d;
                        ends_[i]=c;
                    }
                }
            } else {
                if (frontier_.empty()) return true;
                const auto [distance,c]=frontier_.top(); frontier_.pop();
                if (distance>cost_[c]) continue;
                for (int dz=-1;dz<=1;++dz) for (int dx=-1;dx<=1;++dx) {
                    if (!(dx || dz) || c%width_+dx<0 || c%width_+dx>=width_) continue;
                    const int n=c+dx+dz*width_;
                    if (n<0 || n>=size || !clear(c,n)) continue;
                    if (dx && dz && (!clear(c,c+dx) || !clear(c,c+dz*width_))) continue;
                    const double next=distance+std::hypot(pitch*(dx && dz?std::sqrt(2.):1.),floor_[n]-floor_[c]);
                    if (next<cost_[n]) {
                        cost_[n]=next;
                        predecessor_[n]=c;
                        frontier_.push({next,n});
                    }
                }
            }
        }
        return false;
    }
};

class Routes {
    using Key=std::tuple<int,int,int>;
    static Key key(int r,int a,int b) { return {r,std::min(a,b),std::max(a,b)}; }
    std::map<Key,double> distances_;
    std::vector<std::vector<int>> portals_,points_;
    Position player_{};
    bool player_seen_{};
    // Incoming and outgoing paths need not have the same cost. A call
    // station is a real walkable waypoint on one side of an opening.
    // Return the first point to walk to, or -1 for an unavailable exit.
    int waypoint(int room,int out,const Position& actor) const {
        for (int i=0;i<int(card.buttons.size());++i) {
            const auto& b=card.buttons[i];
            if (b.room!=room || b.door!=out) continue;
            if (!actor.keyed || !actor.live) return -1;
            const bool ready=actor.open && ((b.kind==Button::lower && actor.bottom) ||
                                              (b.kind==Button::upper && actor.top));
            return ready ? out : int(card.doors.size())+i;
        }
        return out;
    }
    int waypoint(int room,int out) const { return waypoint(room,out,player_); }
    double leg(int room,int in,int out) const {
        const auto distance=[&](int a,int b) {
            if (a==b) return 0.;
            const auto it=distances_.find(key(room,a,b));
            return it==distances_.end()?std::numeric_limits<double>::infinity():it->second;
        };
        const int via=waypoint(room,out);
        return via<0 ? std::numeric_limits<double>::infinity() : distance(in,via)+distance(via,out);
    }
    std::vector<int> visits_;
    std::vector<int> order_;
    RoomSearch idle_,priority_;
    int current_{},remaining_{};
    bool attached(int r,int d) const {
        return r>=0 && r<int(portals_.size()) && std::ranges::find(portals_[r],d)!=portals_[r].end();
    }
    void finish(const RoomSearch& work) {
        const int src=work.portals[work.source()];
        for (int i=0;i<int(work.portals.size());++i) if (i!=work.source()) {
            const int to=work.portals[i];
            if (distances_.emplace(key(work.room,src,to),work.metres(i)).second) --remaining_;
        }
    }
    static std::string label(std::string s) {
        for (auto& c:s) if (c=='_') c=' '; else if (c>='a' && c<='z') c-=32;
        return s;
    }
public:
    Card card;
    int remaining() const { return remaining_; }
    int room() const { return current_; }
    Decisions decisions() const {
        if (!player_seen_) return {};
        return decisions_at(current_,player_);
    }
    Decisions decisions_at(int room,const Position& actor={}) const {
        Decisions page{};
        if(room<0 || room>=int(card.rooms.size()))return page;
        page.room=room;
        std::snprintf(page.name,sizeof(page.name),"%s",card.rooms[room].name.c_str());
        for (const int portal:portals_[room]) {
            if (page.count==static_cast<int>(page.exits.size())) break;
            auto& exit=page.exits[page.count++];
            exit.portal=portal;
            exit.destination=card.doors[portal].other(room);
            exit.available=waypoint(room,portal,actor)>=0;
            std::snprintf(exit.name,sizeof(exit.name),"%s",card.rooms[exit.destination].name.c_str());
        }
        return page;
    }
    void install(Card c) {
        *this=Routes{};
        card=std::move(c);
        current_=card.spawn;
        portals_.resize(card.rooms.size()); visits_.resize(card.rooms.size());
        for (int i=0;i<int(card.doors.size());++i) {
            auto& d=card.doors[i];
            if (d.locked) continue;
            portals_[d.a].push_back(i); portals_[d.b].push_back(i);
        }
        points_=portals_;
        for (size_t i=0;i<card.buttons.size();++i)
            points_[card.buttons[i].room].push_back(int(card.doors.size()+i));
        for (const auto& p:points_) remaining_+=int(p.size())*(int(p.size())-1)/2;
        for (int d:portals_[current_]) order_.push_back(card.doors[d].other(current_));
        for (int i=0;i<int(card.rooms.size());++i) order_.push_back(i);
    }
    // The same authored room resolution is available to a recorded pose without moving this
    // route's live player. A missing supporting room is explicit, not the previous room.
    int room_at(Position p,int current) const {
        auto on=[&](int r) {
            if (card.lift.enabled() && p.aboard) return card.rooms[r].name=="freight_car";
            for (const auto& s:card.rooms[r].floor)
                if (std::abs(p.y-p.height-s.origin[1])<=WalkState::step_height && s.contains(p.x,p.z)) return true;
            return false;
        };
        if (current>=0 && current<int(card.rooms.size()) && on(current)) return current;
        int next=-1; double best=std::numeric_limits<double>::infinity();
        if (current>=0 && current<int(portals_.size())) for (auto id:portals_[current]) {
            const auto& door=card.doors[id];
            int to=door.other(current);
            const auto anchor=door.at(to);
            double dist=std::hypot(p.x-anchor[0],p.z-anchor[2]);
            if (dist<best && on(to)) { next=to; best=dist; }
        }
        if (next<0) for (int i=0;i<int(card.rooms.size());++i) if (on(i)) { next=i; break; }
        return next;
    }
    bool observe(Position p) {
        const bool changed=card.ladder.nearby({p.x,p.y,p.z})!=card.ladder.nearby({player_.x,player_.y,player_.z}) ||
            p.keyed!=player_.keyed || p.live!=player_.live || p.aboard!=player_.aboard ||
            p.bottom!=player_.bottom || p.top!=player_.top || p.open!=player_.open ||
            p.lift_motion!=player_.lift_motion || (p.aboard && p.lift_height!=player_.lift_height);
        player_=p;
        player_seen_=true;
        const int next=room_at(p,current_);
        if (next<0 || next==current_) return changed;
        current_=next; ++visits_[next];
        return true;
    }
    // Use the existing room/portal graph. Each leg is checked separately
    // against the same live snapshot, with failed exits excluded on retry.
    std::vector<int> route_to(int room,int goal,const Position& actor,const std::set<std::pair<int,int>>& blocked) const {
        if (room<0 || room>=int(portals_.size()) || goal<0 || goal>=int(portals_.size()) || room==goal) return {};
        std::vector<int> incoming(portals_.size(),-1);
        std::queue<int> next;
        next.push(room);
        incoming[room]=-2;
        while (!next.empty() && incoming[goal]==-1) {
            const auto at=next.front();
            next.pop();
            for (const int exit:portals_[at]) {
                const auto to=card.doors[exit].other(at);
                if (incoming[to]!=-1 || blocked.contains({at,exit}) || waypoint(at,exit,actor)!=exit) continue;
                incoming[to]=exit;
                next.push(to);
            }
        }
        if (incoming[goal]==-1) return {};
        std::vector<int> path;
        for (int at=goal;at!=room;) {
            const auto exit=incoming[at];
            path.push_back(exit);
            at=card.doors[exit].other(at);
        }
        std::ranges::reverse(path);
        return path;
    }
    JourneyHeader begin_journey(JourneyRequest q, RoomSearch& search,std::vector<Collider> dynamic={},std::set<int> replaced={}) const {
        if(!player_seen_)return JourneyHeader{q.ticket,q.room,q.portal};
        return begin_actor_journey(q,search,player_,current_,std::move(dynamic),std::move(replaced));
    }
    JourneyHeader begin_actor_journey(JourneyRequest q,RoomSearch& search,const Position& actor,int room,
                                      std::vector<Collider> dynamic={},std::set<int> replaced={}) const {
        JourneyHeader result{q.ticket,q.room,q.portal};
        if (q.room!=room || room_at(actor,room)!=room || !attached(q.room,q.portal)) return result;
        const int via=waypoint(q.room,q.portal,actor);
        if (via<0) return result;
        result.destination_room=card.doors[q.portal].other(q.room);
        result.action=via==q.portal ? JourneyAction::approach_portal : JourneyAction::approach_button;
        result.threshold=via==q.portal ? card.doors[q.portal].at(q.room) : card.point(q.room,via);
        result.departure_eye={actor.x,actor.y,actor.z};
        search.begin_from(card,q.room,{actor.x,actor.y-actor.height,actor.z},via,std::move(dynamic),std::move(replaced));
        return result;
    }
    JourneyHeader begin_object_journey(const ObjectJourneyRequest& q,RoomSearch& search,const Vec& source_eye,
                                       const PoseLookup& pose_at,std::vector<Collider> dynamic={},bool retry=false,
                                       std::set<int> replaced_poses={},const PoseLookup& live_pose_at={}) const {
        JourneyHeader result{q.ticket,q.room,-1};
        if(!player_seen_ || q.room!=current_ || q.room<0 || q.room>=int(card.rooms.size()) ||
           q.side>ObjectSide::opposite || !std::ranges::all_of(q.direction,[](double x){return std::isfinite(x);}) ||
           std::abs(dot(q.direction,q.direction)-1.)>1e-5)return result;
        const Vec departure{player_.x,player_.y,player_.z};
        if(!retry&&dot(departure-source_eye,departure-source_eye)>.02*.02)return result;
        const Vec eye=source_eye;
        // The archived placement matrices are the native evidence for the
        // click. A missing transform cannot be replaced by a guessed face.
        struct PosedBox {Collider box;Mat pose;};
        std::vector<PosedBox> boxes;
        boxes.reserve(card.object_occluders.size());
        std::set<int> live_leaves;
        for(const auto& box:dynamic)if(box.pose>0)live_leaves.insert(box.pose);
        for(const auto& authored:card.object_occluders) {
            const auto matrix=pose_at(authored.pose);
            if(!matrix)return result;
            // A collapsed item has no physical volume. A moved item replaces
            // its bind-pose collider; already sampled live doors take precedence.
            const bool hidden=std::ranges::all_of(authored.axes,[&](const Vec& axis) {
                const auto moved=studio::direction(*matrix,axis);return dot(moved,moved)<1e-12;
            });
            if(hidden) {if(!live_pose_at&&authored.pose>0&&!live_leaves.contains(authored.pose))replaced_poses.insert(authored.pose);continue;}
            auto box=authored;
            box.update(*matrix);
            boxes.push_back({box,*matrix});
            if(!live_pose_at&&authored.pose>0&&*matrix!=identity&&!live_leaves.contains(authored.pose)) {
                replaced_poses.insert(authored.pose);
                dynamic.push_back(box);
            }
        }
        const auto obstruction=[&](const Vec& from,const Vec& ray,double reach,int target_pose) {
            for(const auto& item:boxes)
                if((target_pose==0 || item.box.pose!=target_pose) && item.box.ray_hit(item.pose,from,ray,reach))return true;
            return false;
        };
        const auto posed_face=[&](const ObjectFace& face,const PoseLookup& poses)->std::optional<ObjectFace> {
            const auto matrix=poses(face.pose);
            if(!matrix)return {};
            auto posed=face;
            const auto normal=studio::direction(*matrix,face.normal);
            if(dot(normal,normal)<1e-12)return {};
            posed.normal=studio::unit(normal);
            posed.center=studio::point(*matrix,face.center);
            return posed;
        };
        std::optional<ObjectFace> selected;
        const ObjectFace* authored_target=nullptr;
        double nearest=std::numeric_limits<double>::infinity();
        for(const auto& face:card.object_faces) {
            if(face.room!=q.room)continue;
            const auto posed=posed_face(face,pose_at);
            if(!posed)continue;
            const double facing=dot(q.direction,posed->normal);
            if(facing>=-.12)continue;
            const Vec offset=posed->center-eye;
            const double hit=dot(offset,posed->normal)/facing;
            if(hit<.02 || hit>=nearest || !std::isfinite(hit))continue;
            const Vec miss=offset-q.direction*hit;
            if(dot(miss,miss)>face.radius*face.radius || obstruction(eye,q.direction,std::max(.02,hit-.02),face.pose))continue;
            selected=*posed;authored_target=&face;
            nearest=hit;
        }
        if(q.side==ObjectSide::opposite) {
            if(!selected)return result;
            std::optional<ObjectFace> other;
            const ObjectFace* other_target=nullptr;
            double nearest_side=std::numeric_limits<double>::infinity();
            for(const auto& face:card.object_faces) {
                if(face.room!=q.room || face.owner!=selected->owner)continue;
                const auto posed=posed_face(face,pose_at);
                if(!posed||dot(posed->normal,selected->normal)>-.85)continue;
                const auto delta=posed->center-selected->center;
                const auto planar=delta-selected->normal*dot(delta,selected->normal);
                const auto score=dot(planar,planar);
                if(score<nearest_side){other=*posed;nearest_side=score;other_target=&face;}
            }
            if(!other)return result;
            selected=other;authored_target=other_target;
        }
        // A custom click may be on an ordinary room floor or a solid face
        // without a machine-part identity. Resolve the actual visible hit,
        // rather than requiring a pre-authored pickup/control face.
        bool floor_target=false;
        if(!selected) {
            constexpr double reach=100.;
            double distance=reach;
            const PosedBox* hit_box=nullptr;
            for(const auto& item:boxes)if(const auto hit=item.box.ray_hit(item.pose,eye,q.direction,distance)) {
                distance=*hit;hit_box=&item;
            }
            for(const auto& floor:card.rooms[q.room].floor) {
                if(q.direction[1]>=-1e-8)continue;
                const double hit=(floor.origin[1]-eye[1])/q.direction[1];
                if(hit<.02||hit>=distance)continue;
                const auto position=eye+q.direction*hit;
                if(!floor.contains(position[0],position[2]))continue;
                selected=ObjectFace{"Room floor","",q.room,0,position,{0.,1.,0.},0.};
                distance=hit;floor_target=true;
            }
            if(!floor_target&&hit_box) {
                const auto hit=eye+q.direction*distance;
                const auto offset=hit-studio::point(hit_box->pose,hit_box->box.center);
                double nearest_plane=std::numeric_limits<double>::infinity();
                Vec normal{},bind_normal{},bind_point=hit_box->box.center;
                for(int axis=0;axis<3;++axis) {
                    const auto along=studio::direction(hit_box->pose,hit_box->box.axes[axis]);
                    const auto length=std::sqrt(dot(along,along));
                    if(length<1e-8)continue;
                    const auto local=dot(offset,along)/length;
                    bind_point=bind_point+hit_box->box.axes[axis]*(local/length);
                    const auto error=std::abs(std::abs(local)-hit_box->box.radius[axis]*length);
                    if(error<nearest_plane){nearest_plane=error;normal=along*((local<0.?-1.:1.)/length);bind_normal=hit_box->box.axes[axis]*(local<0.?-1.:1.);}
                }
                if(dot(normal,q.direction)>0.){normal=normal*(-1.);bind_normal=bind_normal*(-1.);}
                auto target=hit;
                if(live_pose_at) {
                    const auto current=live_pose_at(hit_box->box.pose);
                    if(!current)return result;
                    normal=studio::direction(*current,bind_normal);
                    if(dot(normal,normal)<1e-12)return result;
                    normal=studio::unit(normal);
                    target=studio::point(*current,bind_point);
                }
                if(std::hypot(normal[0],normal[2])<.2) {
                    const auto from=live_pose_at?departure:eye;
                    normal={from[0]-target[0],0.,from[2]-target[2]};
                    if(dot(normal,normal)<1e-8)return result;
                    normal=studio::unit(normal);
                }
                selected=ObjectFace{"Room surface","",q.room,hit_box->box.pose,target,normal,0.};
            }
        }
        if(!selected)return result;
        if(live_pose_at&&authored_target) {
            selected=posed_face(*authored_target,live_pose_at);
            if(!selected)return result;
        }
        if(floor_target) {
            if(card.on_stair(q.room,selected->center[0],selected->center[2],WalkState::radius*.5))return result;
            result.action=JourneyAction::approach_object;result.destination_room=q.room;
            result.departure_eye=departure;
            const auto heading=selected->center-Vec{departure[0],selected->center[1],departure[2]};
            result.threshold=selected->center+Vec{0.,player_.height,0.};
            if(dot(heading,heading)>.01)result.threshold=result.threshold+studio::unit(heading);
            std::snprintf(result.object,sizeof(result.object),"%s",selected->identity.c_str());
            search.begin_to(card,q.room,{player_.x,player_.y-player_.height,player_.z},std::vector<Vec>{selected->center},std::move(dynamic),std::move(replaced_poses));
            return result;
        }
        const auto live_obstruction=[&](const Vec& from,const Vec& ray,double reach,int target_pose) {
            if(!live_pose_at)return obstruction(from,ray,reach,target_pose);
            for(const auto& box:card.object_occluders) {
                if(target_pose!=0&&box.pose==target_pose)continue;
                const auto current=live_pose_at(box.pose);
                if(!current)return true;
                const bool hidden=std::ranges::all_of(box.axes,[&](const Vec& axis){
                    const auto moved=studio::direction(*current,axis);return dot(moved,moved)<1e-12;
                });
                if(!hidden&&box.ray_hit(*current,from,ray,reach))return true;
            }
            return false;
        };
        return approach_face(result,*selected,departure,search,live_obstruction,std::move(dynamic),std::move(replaced_poses),player_.height);
    }
    // To a machine of the object list, in the room the player is in, where things stand now.
    JourneyHeader begin_named_journey(const ObjectJourneyRequest& q,RoomSearch& search,const PoseLookup& pose_at,
                                      std::vector<Collider> dynamic={},std::set<int> replaced_poses={}) const {
        JourneyHeader result{q.ticket,q.room,-1};
        if(!player_seen_ || q.room!=current_)return result;
        return begin_named_actor_journey(q,search,player_,pose_at,std::move(dynamic),std::move(replaced_poses));
    }
    JourneyHeader begin_named_actor_journey(const ObjectJourneyRequest& q,RoomSearch& search,const Position& actor,
                                            const PoseLookup& pose_at,std::vector<Collider> dynamic={},std::set<int> replaced_poses={}) const {
        JourneyHeader result{q.ticket,q.room,-1};
        if (q.object<0 || std::size_t(q.object)>=card.named_objects.size() || room_at(actor,q.room)!=q.room) return result;
        const auto& face=card.named_objects[std::size_t(q.object)];
        if(face.room!=q.room)return result;
        const auto obstruction=[&](const Vec& from,const Vec& ray,double reach,int own) {
            for(const auto& box:card.object_occluders) {
                if(card.player_journeys && own>0 && box.pose==own)continue;
                const auto pose=pose_at?pose_at(box.pose):std::optional<Mat>{identity};
                if(!pose)return true;
                const bool hidden=std::ranges::all_of(box.axes,[&](const Vec& axis){
                    const auto moved=studio::direction(*pose,axis);return dot(moved,moved)<1e-12;
                });
                if(!hidden&&box.ray_hit(*pose,from,ray,reach))return true;
            }
            return false;
        };
        return approach_face(result,face,{actor.x,actor.y,actor.z},search,obstruction,std::move(dynamic),std::move(replaced_poses),actor.height,card.player_journeys);
    }
    // Where to stand to face it: before it, on this room's floor, with nothing in the way of standing or of seeing it.
    template<class Obstruction>
    JourneyHeader approach_face(JourneyHeader result,const ObjectFace& face,const Vec& departure,RoomSearch& search,
                                const Obstruction& live_obstruction,std::vector<Collider> dynamic,std::set<int> replaced_poses,
                                double height,bool player_target=false) const {
        const auto* selected=&face;
        auto targets=card.standing_places(result.room,face,height,live_obstruction,dynamic,replaced_poses,player_target);
        if(targets.empty())return result;
        result.action=JourneyAction::approach_object;
        result.destination_room=result.room;
        result.threshold=selected->center;
        result.departure_eye=departure;
        std::snprintf(result.object,sizeof(result.object),"%s",selected->identity.c_str());
        search.begin_to(card,result.room,{departure[0],departure[1]-height,departure[2]},std::move(targets),std::move(dynamic),std::move(replaced_poses));
        return result;
    }
    std::vector<Vec> complete_journey(const JourneyHeader& plan,const RoomSearch& search) const {
        return complete_actor_journey(plan,search,current_);
    }
    std::vector<Vec> complete_actor_journey(const JourneyHeader& plan,const RoomSearch& search,int room) const {
        if (plan.action==JourneyAction::blocked || room!=plan.room) return {};
        const bool requested_place=plan.action==JourneyAction::approach_object || plan.action==JourneyAction::approach_node;
        auto points=search.path(requested_place?search.first_destination():1);
        if (points.empty() || plan.action==JourneyAction::approach_button || requested_place) return points;
        const auto& portal=card.doors[plan.portal];
        const auto exit=portal.at(plan.destination_room);
        const auto dynamic=search.dynamic_obstacles();
        const auto& replaced=search.replaced_poses();
        const bool stair_flight=portal.travel>0.&&std::ranges::any_of(card.stair_treads,[&](const StairTread& tread){return tread.portal==plan.portal;});
        // The authored stair flight already defines the vertical path. Check
        // any moved obstacles on the actual crossing leg as the walker will
        // travel it, without reclassifying the authored tread/support geometry.
        if(stair_flight&&!card.clear_opening_leg(points.back(),exit,dynamic,replaced,false))return {};
        const auto approach=card.approach(plan.room,plan.portal,dynamic,replaced);
        const auto direction=portal.travel>0. ? exit-portal.at(plan.room) :
            (std::hypot(approach[0]-exit[0],approach[2]-exit[2])>.1 ? exit-approach : exit-points.back());
        const auto heading=std::atan2(direction[2],direction[0]);
        // Walk through the opening to a supported point inside the next
        // room. This is an ordinary target for collision-aware walking.
        for (double radius:{.45,.60,.8,1.}) {
            for (int angle=0;angle<32;++angle) {
                const int offset=angle%2 ? (angle+1)/2 : -angle/2;
                const double theta=heading+offset*2.*std::acos(-1.)/32.;
                Vec target=exit+Vec{radius*std::cos(theta),0.,radius*std::sin(theta)};
                if (card.on_stair(plan.destination_room,target[0],target[2],WalkState::radius*.5)) continue;
                const bool old_room=std::ranges::any_of(card.rooms[plan.room].floor,[&](const Support& floor) {
                    return std::abs(floor.origin[1]-target[1])<=WalkState::step_height &&
                           floor.contains(target[0],target[2]);
                });
                if (old_room) continue;
                for (const auto& floor:card.rooms[plan.destination_room].floor) {
                    if (std::abs(floor.origin[1]-exit[1])>WalkState::step_height ||
                        !floor.contains(target[0],target[2])) continue;
                    target[1]=floor.origin[1];
                    const auto obstructed=[&](const Collider& box) {
                        return box.maximum[1]>target[1]+WalkState::step_height &&
                               box.minimum[1]<target[1]+WalkActor::eye_height+WalkState::radius &&
                               WalkState::overlaps(box,target[0],target[2]);
                    };
                    const bool blocked=std::ranges::any_of(card.solids,[&](const Collider& box){return !replaced.contains(box.pose)&&obstructed(box);})||std::ranges::any_of(dynamic,obstructed);
                    if (!blocked) {
                        const bool aligned=portal.travel<=0. && std::hypot(approach[0]-exit[0],approach[2]-exit[2])>.1 &&
                            std::hypot(approach[0]-points.back()[0],approach[2]-points.back()[2])<.2;
                        // Endpoint clearance does not establish a traversable
                        // opening. Check the actual connecting legs against the
                        // same body margins as Walk / Collide.
                        if (portal.travel<=0. && (!card.clear_opening_leg(aligned?approach:points.back(),exit,dynamic,replaced) ||
                            !card.clear_opening_leg(exit,target,dynamic,replaced) || (aligned && !card.clear_opening_leg(points.back(),approach,dynamic,replaced)))) continue;
                        if(stair_flight&&!card.clear_opening_leg(exit,target,dynamic,replaced,false))continue;
                        if (aligned)
                            points.push_back(approach);
                        points.push_back(exit);
                        points.push_back(target);
                        return points;
                    }
                }
            }
        }
        return {};
    }
    // A live request owns this turn. The background frontier stays intact.
    bool service(Query q,Answer& a,int budget=4096) {
        a={q.ticket,-1.};
        if (!attached(q.room,q.entry) || !attached(q.room,q.exit)) return true;
        if (q.entry==q.exit) { a.metres=0.; return true; }
        // One search from the station supplies both halves of a directed trip.
        const int via=waypoint(q.room,q.exit);
        if (via<0) return true;
        if (!distances_.contains(key(q.room,q.entry,via)) ||
            (via!=q.exit && !distances_.contains(key(q.room,via,q.exit)))) {
            const auto& ports=points_[q.room];
            const int src=int(std::ranges::find(ports,via)-ports.begin());
            if (priority_.room!=q.room || priority_.source()!=src) priority_.begin(card,q.room,ports,src);
            if (!priority_.step(card,budget)) return false;
            finish(priority_);
            priority_={};
        }
        const double cost=leg(q.room,q.entry,q.exit);
        if (std::isfinite(cost)) a.metres=cost;
        return true;
    }
    void idle(int budget=4096) {
        if (!remaining_) return;
        if (idle_.room<0) {
            for (int r:order_) {
                const auto& p=points_[r];
                for (int i=0;i<int(p.size()) && idle_.room<0;++i)
                    for (int j=i+1;j<int(p.size());++j)
                        if (!distances_.contains(key(r,p[i],p[j]))) { idle_.begin(card,r,p,i); break; }
                if (idle_.room>=0) break;
            }
        }
        if (idle_.room<0 || !idle_.step(card,budget)) return;
        finish(idle_);
        const auto& p=idle_.portals;
        for (int i=0;i<int(p.size());++i) for (int j=i+1;j<int(p.size());++j)
            if (!distances_.contains(key(idle_.room,p[i],p[j]))) { idle_.start(i); return; }
        idle_={};
    }
    int reachable() const {
        return int(std::ranges::count_if(distances_,[](const auto& e){return std::isfinite(e.second);}));
    }
    // Solve separately for each first doorway. Never turn back through the
    // starting room. Equal alternatives on different signs are intentional.
    bool current_is_car() const { return card.lift.enabled() && card.rooms[current_].name=="freight_car"; }
    Signs signs() const {
        Signs out{};
        for (int first:portals_[current_]) {
            if (out.count==int(out.panels.size())) break;
            auto& sign=out.panels[out.count++];
            sign.threshold=card.doors[first].at(current_);
            const int next=card.doors[first].other(current_);
            const auto name=label(card.rooms[next].name);
            const auto& here=card.rooms[current_].name;
            const auto& there=card.rooms[next].name;
            const auto entrance=[](const std::string& place) { return place=="front_path" || place=="rear_path"; };
            const bool into_house=entrance(here) && (there=="entry_gallery" || there=="vestibule");
            const bool out_of_house=entrance(there) && (here=="entry_gallery" || here=="vestibule");
            const char* prefix=into_house?"ENTER  ":out_of_house || portals_[current_].size()==1?"EXIT  ":
                               portals_[next].size()==1?"ENTER  ":"";
            std::snprintf(sign.heading,sizeof(sign.heading),"%s%s",prefix,name.c_str());
            bool denied=false;
            for (const auto& button:card.buttons) if (button.door==first && button.room==current_) {
                denied=!player_.keyed || !player_.live;
                if (denied) std::snprintf(sign.heading,sizeof(sign.heading),"%s",player_.live?"LIFT KEY REQUIRED":"LIFT OFFLINE");
            }
            if (current_is_car()) continue;
            if (denied || portals_[current_].size()==1) continue;
            using Item=std::tuple<double,int,int>;
            std::priority_queue<Item,std::vector<Item>,std::greater<Item>> q;
            q.emplace(card.doors[first].travel,next,first);
            std::set<std::pair<int,int>> seen;
            std::map<int,double> destinations;
            while (!q.empty()) {
                auto [d,r,in]=q.top(); q.pop();
                if (!seen.emplace(r,in).second) continue;
                if (r!=next) destinations.emplace(r,d);
                for (int leave:portals_[r]) {
                    if (leave==in) continue;
                    const auto to=card.doors[leave].other(r);
                    const double metres=leg(r,in,leave);
                    if (to!=current_ && std::isfinite(metres))
                        q.emplace(d+metres+card.doors[leave].travel,to,leave);
                }
            }
            std::vector<std::pair<double,int>> rank;
            for (auto [r,d]:destinations) rank.emplace_back(d/(1.+.35*std::log1p(visits_[r])),r);
            std::sort(rank.begin(),rank.end());
            for (size_t i=0;i<std::min(rank.size(),sign.onward.size());++i) {
                auto& line=sign.onward[i];
                const int r=rank[i].second;
                std::snprintf(line.name,sizeof(line.name),"%s",label(card.rooms[r].name).c_str());
                line.metres=float(destinations.at(r));
            }
        }
        if (card.lift.enabled()) {
            const auto& lift=card.lift;
            const auto& room=card.rooms[current_].name;
            auto label_at=[&](Vec target,const char* label) {
                if (out.count>=int(out.panels.size())) return;
                auto& panel=out.panels[out.count++];
                panel.threshold=target;
                panel.threshold[1]-=1.73;
                std::snprintf(panel.heading,sizeof(panel.heading),"%s",label);
            };
            const auto action=[&](bool upper,bool car) {
                if (!player_.keyed) return "LIFT KEY REQUIRED";
                if (!player_.live) return "LIFT OFFLINE";
                if (player_.lift_motion) return "E   STOP LIFT";
                if (car) return player_.top || (!player_.bottom && player_.lift_height>lift.travel*.5) ?
                    "E   RIDE DOWN" : "E   RIDE UP";
                return upper ? (player_.top?"E   SEND DOWN":"E   CALL LIFT UP"):
                               (player_.bottom?"E   SEND UP":"E   CALL LIFT DOWN");
            };
            if (current_is_car()) {
                out={};
                auto panel=lift.panel; panel[1]+=player_.lift_height;
                label_at(panel,action(false,true));
                if (player_.open) label_at(lift.base+Vec{0,player_.lift_height+1.75,1.8},
                                              player_.top?"EXIT  PRIVATE GARDEN":"EXIT  FREIGHT HALL");
            } else if (room=="freight_hall") {
                if (!player_.keyed) label_at(lift.key,"E   TAKE LIFT KEY");
                else label_at(lift.lower,action(false,false));
            } else if (room=="private_garden") label_at(lift.upper,action(true,false));
        }
        const int ladder=card.ladder.nearby({player_.x,player_.y,player_.z});
        if (ladder && out.count<int(out.panels.size())) {
            auto& sign=out.panels[out.count++];
            sign.threshold=ladder>0?card.ladder.bottom:card.ladder.top;
            sign.threshold[1]-=1.73;
            std::snprintf(sign.heading,sizeof(sign.heading),"%s",ladder>0?"E   CLIMB TO ROOF":"E   CLIMB DOWN");
        }
        return out;
    }
};
} // namespace studio::navigation
