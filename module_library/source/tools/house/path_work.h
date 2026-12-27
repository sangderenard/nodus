#pragma once
// Walking everywhere: the pather's own search from many starting places to many destinations, as written work.
//
//   path_orders   holds the pather's map (navigation::Card, the bytes the pather itself is set with) and, asked for a job,
//                 writes its orders: a few starting places of one room, every destination in it, and that room's part of
//                 the map. An order is a WorkItem (nodus_work_records.h), so it runs beside this row or over a link.
//   path_flood    takes orders on threads of its own. One search a starting place (navigation::RoomSearch), each route
//                 bent into a walking line and laid into the room's picture. It holds no map: the order brings it.
//   path_sum      adds the pictures up, a room at a time, keeps them, and gives each out when the job is whole.
//   path_places   picks places from the whole job's pictures, close together where the walking is dense.
//   path_picture  draws them, a storey a file, with those places marked.
//
// A job comes on a pin, or from a list read as path_orders loads (PathOrdersSettings::list):
//   job <ticket> <grid, metres> [nodes] [objects] [grid]
//   place <x> <floor height> <z>
// Any number of places; they are walked from and to. Blank lines and lines starting with # are passed over. With no list
// there is no job, and a job whose pictures are there is not walked again: a new ticket walks anew.
// A map may also have a job of its own (PathOrdersSettings::standing), walked once for every map there is.
//
// Every rule of where a walker can stand, step and look is pather.h's. Nothing here knows how a map is laid out in bytes.
#include "walk_world.cpp"   // here, once, however many of the rows are compiled as one
#include "path_job.h"
#include "path_spline.h"
#include "nodus_work_records.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include <cmath>

namespace studio::navigation::paths {
inline constexpr std::uint64_t flood_program=0x31444F4F4C464850ull;   // what an order for path_flood names
// The room whose floor is nearest under or over a place, within a step; -1 when there is none.
inline int room_of(const Card& card,const Vec& p) {
    int room=-1;double nearest=WalkState::step_height;
    for(int r=0;r<int(card.rooms.size());++r)for(const auto& f:card.rooms[r].floor)
        if(const double away=std::abs(f.origin[1]-p[1]);away<=nearest&&(room<0||away<nearest)&&f.contains(p[0],p[2])){nearest=away;room=r;}
    return room;
}
// A picture of one room: `width` x `height` float32 after this head, rows along z, metres walked in each cell. Every
// starting place counts the same, however many destinations it reaches.
struct PictureHead {
    std::uint64_t ticket{};
    std::int32_t room{},width{},height{},starts{};
    double x0{},z0{},cell{},floor{};
    std::uint64_t lines{},unreachable{};
    double metres{};
    std::int32_t rooms{},reserved{};        // how many rooms' pictures the whole job has, once path_sum has it
};
static_assert(sizeof(PictureHead)==88);
struct Picture { PictureHead head{};std::vector<float> metres; };
inline std::vector<std::uint8_t> bytes_of(const Picture& p) {
    std::vector<std::uint8_t> b(sizeof(PictureHead)+p.metres.size()*4);
    std::memcpy(b.data(),&p.head,sizeof(PictureHead));
    if(!p.metres.empty())std::memcpy(b.data()+sizeof(PictureHead),p.metres.data(),p.metres.size()*4);
    return b;
}
inline bool read_picture(std::span<const std::uint8_t> b,Picture& p) {
    if(b.size()<sizeof(PictureHead))return false;
    std::memcpy(&p.head,b.data(),sizeof(PictureHead));
    const auto cells=std::uint64_t(std::max(0,p.head.width))*std::uint64_t(std::max(0,p.head.height));
    if(p.head.room<0||cells>(1u<<24)||b.size()!=sizeof(PictureHead)+cells*4)return false;
    p.metres.resize(std::size_t(cells));
    if(cells)std::memcpy(p.metres.data(),b.data()+sizeof(PictureHead),std::size_t(cells)*4);
    return true;
}
inline std::uint64_t byte_tensor(const std::vector<std::uint8_t>& b) {
    const std::uint64_t shape[1]={b.size()};
    const auto t=nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
    if(t&&nodus_tensor_write(t,0,b.data(),b.size())==std::int64_t(b.size()))return t;
    if(t)nodus_tensor_destroy(t);
    return 0;
}
// Takes the tensor's bytes and lets it go.
inline std::vector<std::uint8_t> take_bytes(std::uint64_t t) {
    std::vector<std::uint8_t> b;NodusTensorDesc d{};
    if(t&&nodus_tensor_describe(t,&d)==NODUS_OK&&d.dtype==NODUS_DTYPE_U8&&d.rank==1) {
        b.resize(std::size_t(d.total_bytes));
        if(nodus_tensor_read(t,0,b.data(),b.size())!=std::int64_t(b.size()))b.clear();
    }
    if(t)nodus_tensor_destroy(t);
    return b;
}

// ---- orders ------------------------------------------------------------------------------------------------------
// One room's part of the map: its floor, and what stands near it. Rooms and doors keep their numbers.
inline Card room_part(const Card& card,int room) {
    Card part=card;
    for(int r=0;r<int(part.rooms.size());++r)if(r!=room)part.rooms[r].floor.clear();
    part.object_archive.clear();part.object_faces.clear();part.object_occluders.clear();
    part.live_pose_backup=true;             // the map's newest form; the only one that may leave the objects out
    constexpr double inf=std::numeric_limits<double>::infinity();
    Vec low{inf,inf,inf},high{-inf,-inf,-inf};
    for(const auto& f:card.rooms[room].floor)for(const auto& p:{f.origin,f.origin+f.u,f.origin+f.v,f.origin+f.u+f.v})
        for(int k=0;k<3;++k){low[k]=std::min(low[k],p[k]);high[k]=std::max(high[k],p[k]);}
    const Vec margin{1.,WalkActor::eye_height+1.,1.};
    std::erase_if(part.solids,[&](const Collider& b){for(int k=0;k<3;++k)if(b.minimum[k]>high[k]+margin[k]||b.maximum[k]<low[k]-margin[k])return true;return false;});
    return part;
}
struct Order { std::uint64_t ticket{};int room{};Card map;std::vector<Vec> starts,destinations; };
inline nodus::link::TensorBytes places(const std::vector<Vec>& v) {
    nodus::link::TensorBytes t;t.dtype=NODUS_DTYPE_F64;t.shape={v.size(),3};t.bytes.resize(v.size()*24);
    if(!v.empty())std::memcpy(t.bytes.data(),v.data(),t.bytes.size());
    return t;
}
inline bool read_places(const nodus::link::TensorBytes& t,std::vector<Vec>& v) {
    static_assert(sizeof(Vec)==24);
    if(t.dtype!=NODUS_DTYPE_F64||t.shape.size()!=2||t.shape[1]!=3||t.bytes.size()!=t.shape[0]*24)return false;
    v.resize(std::size_t(t.shape[0]));
    if(!v.empty())std::memcpy(v.data(),t.bytes.data(),t.bytes.size());
    return true;
}
inline std::vector<std::uint8_t> map_bytes(const Card& card) {MemoryOutputArchive out;if(!card.serialize(out))out.bytes.clear();return out.bytes;}
inline std::vector<std::uint8_t> write_order(std::uint64_t id,std::uint64_t ticket,int room,const std::vector<std::uint8_t>& map,
                                             const std::vector<Vec>& starts,const std::vector<Vec>& destinations) {
    nodus::link::WorkItem w;w.id=id;w.definition=flood_program;w.outputs={ticket};
    w.inputs={nodus::link::tensor1<std::uint8_t>(NODUS_DTYPE_U8,map),nodus::link::tensor1<std::uint64_t>(NODUS_DTYPE_U64,{ticket,std::uint64_t(room)}),
              places(starts),places(destinations)};
    return nodus::link::encode_work(w);
}
inline bool read_order(const nodus::link::WorkItem& w,Order& o) {
    if(w.inputs.size()!=4||w.outputs.size()!=1||w.inputs[1].dtype!=NODUS_DTYPE_U64||w.inputs[1].bytes.size()!=16)return false;
    std::uint64_t which[2];std::memcpy(which,w.inputs[1].bytes.data(),16);
    MemoryInputArchive in(w.inputs[0].bytes);
    if(!o.map.deserialize(in)||which[1]>=o.map.rooms.size()||!read_places(w.inputs[2],o.starts)||!read_places(w.inputs[3],o.destinations)||o.starts.empty())return false;
    o.ticket=which[0];o.room=int(which[1]);
    for(auto& b:o.map.solids)b.update(identity);
    return true;
}

// ---- lines -------------------------------------------------------------------------------------------------------
// ---- an order carried out ----------------------------------------------------------------------------------------
inline constexpr double fine_cell=.025,picture_cell=.05;
inline Picture walk(const Order& o,const std::function<bool()>& stop={}) {
    const std::vector<double> open(o.map.door_opening_count,1.);
    const auto leaves=o.map.posed_leaves(open,-1);           // every door open, its leaf where that puts it
    const auto finish=[&](RoomSearch& s){while(!s.step(o.map,1<<18))if(stop&&stop())return false;return true;};
    Picture picture;
    auto& head=picture.head;
    head.ticket=o.ticket;head.room=o.room;head.starts=int(o.starts.size());head.cell=picture_cell;
    if(o.map.rooms[o.room].floor.empty())return picture;
    head.floor=o.map.rooms[o.room].floor.front().origin[1];
    RoomSearch fine;
    fine.begin_to(o.map,o.room,o.starts.front(),std::vector<Vec>{},leaves,{},fine_cell);
    if(!finish(fine))return picture;
    const Clearance clearance(fine);
    fine=RoomSearch{};
    head.x0=clearance.x0();head.z0=clearance.z0();
    head.width=int(std::ceil(clearance.width()*fine_cell/picture_cell));head.height=int(std::ceil(clearance.height()*fine_cell/picture_cell));
    picture.metres.assign(std::size_t(head.width)*head.height,0.f);
    auto ends=o.starts;
    for(const auto& p:o.destinations)if(clearance.stands({p[0],p[2]}))ends.push_back(p);
    RoomSearch search;
    search.begin_to(o.map,o.room,ends.front(),std::vector<Vec>(ends.begin()+1,ends.end()),leaves);
    std::vector<float> one(picture.metres.size());
    for(int s=0;s<int(o.starts.size());++s) {
        if(s)search.start(s);
        if(!finish(search))return picture;
        std::ranges::fill(one,0.f);
        std::uint64_t lines=0;
        for(std::size_t d=o.starts.size();d<ends.size();++d) {
            if(ends[d]==ends[s])continue;
            const auto route=search.path(int(d));
            if(route.empty()){++head.unreachable;continue;}
            Line line{{ends[s][0],ends[s][2]}};
            for(const auto& p:route)line.push_back({p[0],p[2]});
            line.push_back({ends[d][0],ends[d][2]});
            for(const auto& p:even(natural(clearance,line),picture_cell)) {
                const int i=std::clamp(int((p.x-head.x0)/picture_cell),0,head.width-1),j=std::clamp(int((p.z-head.z0)/picture_cell),0,head.height-1);
                one[std::size_t(j)*head.width+i]+=float(picture_cell);
                head.metres+=picture_cell;
            }
            ++lines;
            if(stop&&stop())return picture;
        }
        head.lines+=lines;
        if(lines)for(std::size_t i=0;i<one.size();++i)picture.metres[i]+=one[i]/float(lines);
    }
    return picture;
}

// ---- what there is to walk to ------------------------------------------------------------------------------------
// The doorways, stair ends and call buttons of a room.
inline std::vector<Vec> nodes_of(const Card& card,int room) {
    std::vector<Vec> all;
    const std::vector<double> open(card.door_opening_count,1.);
    for(int id=0;id<int(card.doors.size());++id)if(card.doors[id].a==room||card.doors[id].b==room)
        all.push_back(card.approach(room,id,card.posed_leaves(open,id)));
    for(const auto& button:card.buttons)if(button.room==room)all.push_back(button.approach);
    return all;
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
        for(int k=0;k<3;++k)for(const double sign:{-1.,1.}) {
            const double length=std::sqrt(dot(box.axes[k],box.axes[k]));
            if(length<1e-9)continue;
            const auto normal=box.axes[k]*(sign/length);
            if(std::hypot(normal[0],normal[2])<.9)continue;
            const auto center=box.center+box.axes[k]*(sign*box.radius[k]);
            const auto before=center+normal*.8;
            if(!std::ranges::any_of(card.rooms[room].floor,[&](const Support& f){return f.contains(before[0],before[2])&&center[1]>=f.origin[1]-.05&&center[1]<=f.origin[1]+2.5;}))continue;
            const int turn=(int(std::lround(std::atan2(normal[2],normal[0])/(std::acos(-1.)/4.)))+8)%8;
            if(had.insert({int(std::lround(before[0]/.3)),int(std::lround(center[1])),int(std::lround(before[2]/.3)),turn}).second)
                all.push_back({"Room surface","",room,box.pose,center,normal,0.});
        }
    }
    return all;
}
inline std::vector<Vec> grid_of(const Card& card,int room,double gap) {
    std::vector<Vec> all;std::set<std::tuple<int,int,int>> had;
    for(const auto& f:card.rooms[room].floor) {
        double x0=1e30,x1=-1e30,z0=1e30,z1=-1e30;
        for(const auto& p:{f.origin,f.origin+f.u,f.origin+f.v,f.origin+f.u+f.v}){x0=std::min(x0,p[0]);x1=std::max(x1,p[0]);z0=std::min(z0,p[2]);z1=std::max(z1,p[2]);}
        for(int j=int(std::floor(z0/gap));(j+.5)*gap<=z1;++j)for(int i=int(std::floor(x0/gap));(i+.5)*gap<=x1;++i) {
            const Vec p{(i+.5)*gap,f.origin[1],(j+.5)*gap};
            if(f.contains(p[0],p[2])&&had.insert({i,j,int(std::lround(p[1]))}).second)all.push_back(p);
        }
    }
    return all;
}
}
