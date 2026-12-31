#pragma once
#include "pather.h"
#include "map_region.h"

namespace studio::navigation::paths {
// Use the same oriented collider surfaces for named map placements and
// anonymous floor surveying. The collider's local +Z is its front.
template<class Visit> inline void upright_sides(const Collider& box,Visit visit) {
    for(int k=0;k<3;++k)for(const double sign:{-1.,1.}) {
        const double length=std::sqrt(dot(box.axes[k],box.axes[k]));
        if(length<1e-9)continue;
        const auto normal=box.axes[k]*(sign/length);
        if(std::hypot(normal[0],normal[2])<.9)continue;
        visit(k,sign,box.center+box.axes[k]*(sign*box.radius[k]),normal);
    }
}

// The faces a visitor could ask to stand at: every side the map names, and every upright side of any solid over 12 cm.
inline std::vector<ObjectFace> faces_of(const Card& card,int room) {
    std::vector<ObjectFace> all;
    for(const auto& face:card.object_faces)if(face.room==room)all.push_back(face);
    std::set<std::tuple<int,int,int,int>> had;
    for(const auto& box:card.object_occluders) {
        double longest=0.;
        for(int k=0;k<3;++k)longest=std::max(longest,box.maximum[k]-box.minimum[k]);
        if(longest<=.12)continue;
        upright_sides(box,[&](int,double,const Vec& center,const Vec& normal){
            const auto before=center+normal*.8;
            if(!std::ranges::any_of(card.rooms[room].floor,[&](const Support& f){return f.contains(before[0],before[2])&&center[1]>=f.origin[1]-.05&&center[1]<=f.origin[1]+2.5;}))return;
            const int turn=(int(std::lround(std::atan2(normal[2],normal[0])/(std::acos(-1.)/4.)))+8)%8;
            if(had.insert({int(std::lround(before[0]/.3)),int(std::lround(center[1])),int(std::lround(before[2]/.3)),turn}).second)
                all.push_back({"Room surface","",room,box.pose,center,normal,0.});
        });
    }
    return all;
}

// The standing job and the playable map qualify a face with the same
// sight line and clearance. Static boxes all share pose 0, so they can
// never be excluded merely because an object is fixed.
inline std::vector<Vec> standing_at(const Card& card,int room,const ObjectFace& face,
                                    std::span<const Collider> occluders,std::span<const Collider> leaves) {
    const auto hidden=[&](const Vec& from,const Vec& ray,double reach,int own) {
        return std::ranges::any_of(occluders,[&](const Collider& box){
            return (own==0 || box.pose!=own) && box.ray_hit(identity,from,ray,reach);
        });
    };
    return card.standing_places(room,face,WalkActor::eye_height,hidden,leaves,{},true);
}

// A physical placement names its collision envelope. Inventory also owns
// smaller, individually posed grips. Both are part of the same map; neither
// requires a photo subject, a camera, or a recording archive.
inline void install_player_sides(Card& card,const machines::MapRegions& regions,
                                 const machines::MapRegions& placements,std::vector<ObjectFace> grips) {
    for(auto& box:card.solids)box.update(identity);
    for(auto& box:card.object_occluders)box.update(identity);
    const auto room_of_shape=[&](const machines::MapRegionBounds& bounds) {
        const auto name=machines::containing_region(regions,bounds);
        const auto place=std::ranges::find(card.rooms,name,&Room::name);
        return place==card.rooms.end() ? -1 : int(place-card.rooms.begin());
    };
    const auto existing_faces=card.object_faces.size();
    std::set<std::string> legacy_faces;
    for(const auto& face:card.object_faces)legacy_faces.insert(face.identity);
    std::set<std::string> names;
    const auto add=[&](ObjectFace face) {
        if(face.identity.empty() || face.identity.size()>=128 || !names.insert(face.identity).second ||
           face.owner.empty() || !(face.radius>0.) || !std::isfinite(face.radius))
            throw std::runtime_error("Invalid or duplicated map face "+face.identity);
        card.object_faces.push_back(std::move(face));
    };
    for(const auto& [owner,bounds]:placements) {
        const auto room=room_of_shape(bounds);
        if(room<0)continue;
        // Never substitute an enclosing region or the map holder for a
        // physical object. A bounds-only group may have no collider at all.
        const auto box=std::ranges::find_if(card.object_occluders,[&](const Collider& candidate){
            return candidate.minimum==bounds.minimum && candidate.maximum==bounds.maximum;
        });
        Collider composite{};
        const Collider* matched=box==card.object_occluders.end() ? nullptr : &*box;
        if(!matched) {
            constexpr double eps=1e-5;
            Vec lo{1e30,1e30,1e30}, hi{-1e30,-1e30,-1e30};
            int parts=0;
            for(const auto& candidate:card.object_occluders) {
                if(candidate.minimum[0]<bounds.minimum[0]-eps || candidate.maximum[0]>bounds.maximum[0]+eps ||
                   candidate.minimum[1]<bounds.minimum[1]-eps || candidate.maximum[1]>bounds.maximum[1]+eps ||
                   candidate.minimum[2]<bounds.minimum[2]-eps || candidate.maximum[2]>bounds.maximum[2]+eps) continue;
                for(int k=0;k<3;++k) { lo[k]=std::min(lo[k],candidate.minimum[k]); hi[k]=std::max(hi[k],candidate.maximum[k]); }
                ++parts;
            }
            if(parts>=2 &&
               std::abs(lo[0]-bounds.minimum[0])<=eps && std::abs(hi[0]-bounds.maximum[0])<=eps &&
               std::abs(lo[1]-bounds.minimum[1])<=eps && std::abs(hi[1]-bounds.maximum[1])<=eps &&
               std::abs(lo[2]-bounds.minimum[2])<=eps && std::abs(hi[2]-bounds.maximum[2])<=eps) {
                composite.pose=0;
                composite.center=(lo+hi)*.5;
                composite.radius=(hi-lo)*.5;
                composite.axes={Vec{1.,0.,0.},Vec{0.,1.,0.},Vec{0.,0.,1.}};
                composite.update(identity);
                matched=&composite;
            }
        }
        if(!matched)continue;
        upright_sides(*matched,[&](int axis,double sign,const Vec& center,Vec normal) {
            if(axis==1)return;
            const char* side=axis==2 ? (sign>0?".front":".rear") : (sign>0?".right":".left");
            normal[1]=0.;
            const double radius=std::min(matched->radius[1],matched->radius[2-axis]);
            const std::string identity=owner+side;
            if(!legacy_faces.contains(identity))
                add({identity,owner,room,matched->pose,center,unit(normal),radius});
        });
    }
    const auto surfaces=card.object_faces.size();
    const auto leaves=card.posed_leaves(std::vector<double>(card.door_opening_count,1.),-1);
    for(auto& grip:grips) {
        if(!regions.empty())grip.room=room_of_shape({grip.center,grip.center});
        if(grip.room<0)continue;
        grip.normal[1]=0.;
        if(dot(grip.normal,grip.normal)==0.) {
            // An omnidirectional pickup has no authored approach normal.
            // Approach its closest supporting surface in the same region.
            double nearest=std::numeric_limits<double>::infinity();
            for(std::size_t i=existing_faces;i<surfaces;++i) {
                const auto& face=card.object_faces[i];
                if(face.room!=grip.room)continue;
                const auto host=std::ranges::find(placements,face.owner,&machines::MapRegions::value_type::first);
                const auto& bounds=host->second;
                if(grip.center[0]<bounds.minimum[0] || grip.center[0]>bounds.maximum[0] ||
                   grip.center[2]<bounds.minimum[2] || grip.center[2]>bounds.maximum[2])continue;
                const auto delta=face.center-grip.center;
                const double distance=std::abs(dot(delta,face.normal));
                if(distance<nearest){nearest=distance;grip.normal=face.normal;}
            }
            if(!std::isfinite(nearest)) {
                // Older room exports have walk surfaces and colliders without
                // named placement bounds. Test the same stand and sight rule
                // for each side of an authored omnidirectional grip.
                for(const Vec& normal : {Vec{1.,0.,0.},Vec{-1.,0.,0.},Vec{0.,0.,1.},Vec{0.,0.,-1.}}) {
                    grip.normal=normal;
                    if(!standing_at(card,grip.room,grip,card.object_occluders,leaves).empty())break;
                    grip.normal={};
                }
                if(dot(grip.normal,grip.normal)==0.)continue;
            }
        }
        grip.normal=unit(grip.normal);
        add(std::move(grip));
    }
    std::set<std::string> targets;
    for(const auto& face:card.named_objects)targets.insert(face.identity);
    for(std::size_t i=existing_faces;i<card.object_faces.size();++i) {
        const auto& face=card.object_faces[i];
        if(!targets.contains(face.identity) &&
           !standing_at(card,face.room,face,card.object_occluders,leaves).empty()) {
            card.named_objects.push_back(face);
            targets.insert(face.identity);
        }
    }
}
} // namespace studio::navigation::paths
