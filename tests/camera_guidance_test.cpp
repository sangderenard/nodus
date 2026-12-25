// The two video feeds share the existing geometry request/reply fibers but have independent visibility plans.
#include "module_library/source/tools/house/camera_rack.h"
#include "nodus_shell_contract.h"
#include "module_library/source/tools/house/phong_view_packet.h"
#include "module_library/source/tools/house/pose_change.h"
#include "module_library/source/tools/house/machine_signals.h"
#include "module_library/source/tools/house/panorama_projection.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "tool_api.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <algorithm>
#include <array>
#include <cassert>
#include <cstring>
#include <deque>
#include <memory>
#include <vector>

using namespace studio::machines;

namespace {
struct Ports {
    using Packet=std::vector<std::uint8_t>;
    std::array<std::deque<Packet>,29> inputs, outputs;
    std::array<bool,29> available{};
    bool navigation_connected{};
    ToolRowPortAccess access{
        this,
        [](void* host,int pin,const void* data,std::size_t bytes)->int32_t {
            auto& p=*static_cast<Ports*>(host);
            if (!p.available[pin]) return 0;
            const auto* first=static_cast<const std::uint8_t*>(data);
            p.outputs[pin].emplace_back(first,first+bytes);
            return 1;
        },
        [](void* host,int pin,void* data,std::size_t capacity,std::size_t* used)->int32_t {
            auto& q=static_cast<Ports*>(host)->inputs[pin];
            if (q.empty() || q.front().size()>capacity) return 0;
            *used=q.front().size();
            std::memcpy(data,q.front().data(),*used);
            q.pop_front();
            return 1;
        },
        [](void* host,int pin,int)->int32_t { return static_cast<Ports*>(host)->available[pin]; },
        [](void* host,int pin)->int32_t {
            const auto& p=*static_cast<Ports*>(host);
            return p.available[pin]||(pin==28&&p.navigation_connected);
        }
    };
    template<class T> void input(int pin,const T& value) {
        const auto* data=reinterpret_cast<const std::uint8_t*>(&value);
        inputs[pin].emplace_back(data,data+sizeof(value));
    }
    void tensor(int pin,const std::vector<double>& values) {
        const std::uint64_t length=values.size();
        const auto handle=nodus_tensor_create(NODUS_DTYPE_F64,1,&length);
        const auto bytes=std::int64_t(length*sizeof(double));
        assert(handle && nodus_tensor_write(handle,0,values.data(),bytes)==bytes);
        input(pin,handle);
    }
    template<class T> T take(int pin) {
        auto& q=outputs[pin];
        assert(!q.empty() && q.front().size()==sizeof(T));
        T value{};
        std::memcpy(&value,q.front().data(),sizeof(value));
        q.pop_front();
        return value;
    }
    std::vector<double> read(int pin) {
        const auto handle=take<std::uint64_t>(pin);
        NodusTensorDesc desc{};
        assert(nodus_tensor_describe(handle,&desc)==NODUS_OK && desc.rank==1 && desc.dtype==NODUS_DTYPE_F64);
        std::vector<double> values(desc.shape[0]);
        const auto bytes=std::int64_t(values.size()*sizeof(double));
        assert(nodus_tensor_read(handle,0,values.data(),bytes)==bytes);
        nodus_tensor_destroy(handle);
        return values;
    }
    void drain(int pin) { while (!outputs[pin].empty()) read(pin); }
    void transfer(int pin,Ports& other,int target) {
        auto& q=outputs[pin];
        while (!q.empty()) { other.inputs[target].push_back(std::move(q.front())); q.pop_front(); }
    }
    void run(ITool& row) {
        ToolStackContext context{};
        context.row_ports=&access;
        row.execute_stack(context);
        assert(context.succeeded);
    }
};

template<class Settings> void load(ITool& row,const Settings& settings) {
    MemoryOutputArchive out;
    assert(settings.serialize(out));
    MemoryInputArchive in(out.bytes);
    assert(row.deserialize(in));
}

CameraViewPacket latest(Ports& p,int pin) {
    std::optional<CameraViewPacket> view;
    while (!p.outputs[pin].empty()) {
        view=decode_camera_view(p.read(pin));
        assert(view);
    }
    assert(view);
    return *view;
}
}

// One closed opaque leaf, a target behind it, a target clear of its edge and a
// terrain placement outside the view. A revised hinge matrix must reveal the target.
void door_visibility() {
    auto row=std::unique_ptr<ITool>(make_rack_filter());
    load(*row,RackFilterSettings{4,{}});
    Ports f;
    f.available[3]=f.available[4]=true;
    f.tensor(0,{0.,0.,1.,1.5,1., 0.,0.,3.,.1,0., 3.1,0.,3.,.1,0., 0.,0.,0.,.1,1.});
    std::vector<double> layout(4*18,0.);
    layout[1]=36; layout[4]=1; layout[8]=1; layout[9]=layout[13]=layout[17]=1;
    layout[3*18+4]=2;
    layout.insert(layout.end(),{double(rack_rigid_pose|rack_solid_candidate),0.,0.,double(rack_rigid_pose),indexed_layout_packet});
    f.tensor(0,layout);
    std::vector<float> mesh;
    for (int axis=0;axis<3;++axis) for (int side=0;side<2;++side) {
        for (int corner : {0,1,3,0,3,2}) {
            float pos[3]{};
            pos[axis]=side?1.f:-1.f;
            pos[(axis+1)%3]=corner&1?1.f:-1.f;
            pos[(axis+2)%3]=corner&2?1.f:-1.f;
            mesh.insert(mesh.end(),{pos[0]*.5f,pos[1],pos[2]*.03f,0.f,0.f,1.f});
        }
    }
    const auto upload=[&] {
        const std::uint64_t count=mesh.size();
        auto id=nodus_tensor_create(NODUS_DTYPE_F32,1,&count);
        const auto bytes=std::int64_t(count*sizeof(float));
        assert(id && nodus_tensor_write(id,0,mesh.data(),bytes)==bytes);
        f.input(13,id);
    };
    upload();
    f.run(*row);
    const auto request=[&](double serial,bool open,bool enabled,bool hidden) {
        f.tensor(7,{double(enabled),1.,1.,1.,serial,-4.});
        f.tensor(1,{0.,0.,0.,0.,0.,1.,serial});
        f.tensor(2,{65.,2.,1.,1.,serial,0.,11.,serial});
        f.run(*row);
        assert(f.outputs[3].empty()); // a new eye alone cannot reuse an old hinge
        std::vector<double> m(3*16,0.);
        for (int i=0;i<3;++i) for (int j=0;j<4;++j) m[16*i+5*j]=1.;
        if (open) { // quarter turn about the left jamb, x=-.5, z=1
            m[16]=m[26]=0.; m[18]=1.; m[24]=-1.; m[28]=.5; m[30]=1.5;
        }
        m[44]=10.; m[46]=1.;
        m.insert(m.end(),{serial,-3.});
        f.tensor(1,m);
        f.run(*row);
        const auto plan=f.read(3), walk=f.read(4);
        assert(plan[0]==double(enabled) && plan[1]==double(!hidden) && plan[2]==1. && plan[3]==0.);
        assert(walk[0]==1. && walk[1]==1. && walk[3]==1.);
    };
    request(1.,false,true,true);
    request(2.,true,true,false);
    request(3.,false,false,false);
    // A bad face with the same eight extrema does not count as solid.
    std::copy_n(mesh.begin(),18,mesh.begin()+18);
    upload();
    request(4.,false,true,false);
}

// Neither wing can hide this target alone. Together they block the view only
// with overlap, and never remove a near object or a walker collision.
void joined_faces() {
    for (double half : {.55,.4999}) {
        auto row=std::unique_ptr<ITool>(make_rack_filter());
        load(*row,RackFilterSettings{2,{}});
        Ports f;
        f.available[3]=f.available[4]=true;
        f.tensor(0,{0.,0.,4.,.2,0., 0.,0.,.5,.05,0.,
                    -.5,0.,1., half,0.,0., 0.,1.,0., 0.,0.,.01,
                     .5,0.,1., half,0.,0., 0.,1.,0., 0.,0.,.01});
        f.tensor(1,{0.,0.,0.,0.,0.,1.,1.});
        f.tensor(2,{60.,1.,1.,1.,1.,0.,3.,1.});
        f.tensor(7,{1.,1.,1.,-4.});
        f.run(*row);
        const auto plan=f.read(3), walk=f.read(4);
        assert(plan[0]==double(half<.5) && plan[1]==1.);
        assert(walk[0]==1. && walk[1]==1.);
    }
}

// The coarse sphere of a long run intersects the eye, although its two sections
// are far to either side. Replacing the mesh with one visible triangle must
// invalidate the cached boxes. A front triangle in the detail range also wins.
void cable_visibility() {
    auto row=std::unique_ptr<ITool>(make_rack_filter());
    load(*row,RackFilterSettings{3,{}});
    Ports f;
    f.available[3]=f.available[4]=true;
    f.tensor(0,{0.,0.,1.,3.,0., 0.,0.,.5,5.,0., 0.,0.,.5,5.,0.});
    std::vector<double> layout(3*18,0.);
    for (int i=0;i<3;++i) layout[18*i+9]=layout[18*i+13]=layout[18*i+17]=1.;
    layout[1]=36; layout[8]=1.;
    for (int i : {1,2}) { layout[18*i]=36; layout[18*i+1]=192; }
    layout[38]=228; layout[39]=3;
    // Two culled lamps share source 1. One is behind the wall, one is off
    // camera on our side with an open segment to the wall. Source 2 is visible.
    layout.insert(layout.end(),{double(rack_solid_candidate),0.,0.,
        0.,0.,3.,1.,1.,  -3.,0.,.4,1.,1.,  0.,0.,3.,1.,2.,  3.,emissive_layout_packet});
    f.tensor(0,layout);
    std::vector<float> mesh;
    for (int a=0;a<3;++a) for (int side : {-1,1}) for (int k : {0,1,3,0,3,2}) {
        float v[3]{};
        v[a]=float(side); v[(a+1)%3]=k&1?1.f:-1.f; v[(a+2)%3]=k&2?1.f:-1.f;
        mesh.insert(mesh.end(),{v[0]*2,v[1]*2,v[2]*.03f,0.f,0.f,1.f});
    }
    for (int t=0;t<65;++t) {
        float x=t==64?0.f:t<32?-5.f:5.f;
        for (int k=0;k<3;++k) mesh.insert(mesh.end(),{x+.01f*(k==1),.01f*(k==2),.5f,0.f,0.f,1.f});
    }
    f.run(*row);
    for (double serial : {1.,2.}) {
        if (serial==2.) std::copy_n(mesh.begin()+228*6,18,mesh.begin()+36*6);
        const std::uint64_t count=mesh.size();
        const auto id=nodus_tensor_create(NODUS_DTYPE_F32,1,&count);
        const auto bytes=std::int64_t(count*sizeof(float));
        assert(id && nodus_tensor_write(id,0,mesh.data(),bytes)==bytes);
        f.input(13,id);
        f.tensor(1,{0.,0.,0.,0.,0.,1.,serial});
        f.tensor(2,{60.,1.,1.,4.,serial,0.,19.,serial});
        f.tensor(7,{1.,1.,1.,serial,-4.});
        f.run(*row);
        const auto plan=f.read(3), walk=f.read(4);
        assert(plan[0]==1. && plan[1]==double(serial==2.) && plan[2]==1.);
        assert(walk[1]==1. && walk[2]==1.);
        const std::vector<double> lights(plan.begin()+3+12,plan.end()-1);
        assert(lights==(serial==1. ? std::vector<double>{0.,2.,3.} : std::vector<double>{0.,1.,2.,3.}));
    }
}

void inventory_camera() {
    auto camera=std::unique_ptr<ITool>(make_rack_camera());
    CameraRackSetup settings;
    settings.instances=1; settings.group_members={0}; settings.group_defaults={true};
    settings.lens_fov=60.; settings.lamps=1; settings.has_phong=true;
    load(*camera,settings);
    Ports c;
    for (int pin : {0,3,5,12,18}) c.available[pin]=true;
    c.input(10,NodusShellDisplayInfo{640,480,1,1,60});
    std::vector<double> eye{0.,0.,0.,0.,0.,1.};
    const auto base=pose_rigid({0.,1.,0.},0.,{},{1.,2.,3.});
    for (int i=0;i<2;++i) eye.insert(eye.end(),base.begin(),base.end());
    c.tensor(11,eye);
    c.input(24,pose_changes_tensor({{1,pose_multiply,pose_rigid({0.,1.,0.},0.,{},{4.,0.,0.})}}));
    c.run(*camera);
    c.read(12);
    const auto matrices=c.read(12);
    assert(matrices.size()==35 && matrices.back()==-3. && matrices[13]==1. && matrices[29]==5.);
    c.drain(0); c.drain(5);
}

void native_player_lens() {
    auto camera=std::unique_ptr<ITool>(make_rack_camera());
    CameraRackSetup settings;
    settings.instances=1;settings.group_members={0};settings.group_defaults={true};
    settings.lens_fov=55.;settings.has_phong=true;
    load(*camera,settings);
    Ports c;
    c.available[3]=true;c.available[18]=true;
    c.tensor(13,{double(camera_order::guidance),0.});
    c.input(10,NodusShellDisplayInfo{1280,720,1,1,60.});
    c.tensor(11,{0.,0.,0.,0.,0.,1.});
    c.input(27,studio::signals::LensAdjustment{1.,0.});
    c.run(*camera);
    auto view=latest(c,3);
    assert(view.plan.player_focal_mm==21. && view.plan.player_projection==int(panorama::Projection::equisolid));
    assert(view.plan.fov==*panorama::perspective_field(panorama::Projection::equisolid,21.,1280./720.));
    const auto encoded=encode_camera_view(view.feed,view.plan,1,1);
    assert(phong_view_valid(encoded));
    const auto decoded=decode_camera_view(encoded);
    assert(decoded && decoded->plan.player_focal_mm==21. && decoded->plan.player_projection==view.plan.player_projection);
}

// A camera's finder is looked through until its button is pressed again or whoever looks steps away from it. Turning on
// the spot stays in it, so its lens can be set; the camera's lens is not the walker's.
void finder_way_out() {
    auto camera=std::unique_ptr<ITool>(make_rack_camera());
    CameraRackSetup settings;
    settings.instances=1;settings.group_members={0};settings.group_defaults={true};
    settings.lens_fov=55.;settings.has_phong=true;
    settings.optics_shape={3,2,2,1};
    for (const double focal : {35.,50.,135.}) for (const double focus : {1.,3.}) for (const double stop : {1.4,8.})
        settings.optics_profiles.push_back({focal,focus,stop,.036,.024,1./(1000./focal-1./focus),.0005*focal/stop,1./(stop*stop)});
    settings.heads={{5.,1.,5.,0.,0.,-1.}};
    load(*camera,settings);
    Ports c;
    c.available[3]=c.available[14]=c.available[18]=true;
    c.tensor(13,{double(camera_order::guidance),0.});
    c.input(10,NodusShellDisplayInfo{1280,720,1,1,60.});
    c.tensor(4,{5.,1.,5.,0.,0.,-1.,0.});
    const auto look=[&](double x,double heading) {
        c.tensor(11,{x,0.,0.,std::sin(heading),0.,std::cos(heading)});
        c.run(*camera);
        c.run(*camera);
        while (!c.outputs[18].empty()) c.take<FrameOrder>(18);
        return latest(c,3).plan;
    };
    const auto press=[&] { c.tensor(13,{double(camera_order::head),0.}); };
    assert(look(0.,0.).eye[0]==0.);
    press();
    assert(look(0.,0.).eye[0]==5.);
    const auto turned=look(.1,1.);
    assert(turned.eye[0]==5. && turned.optics && turned.optics->focal_mm==35. && turned.optics->focus_m==3. && turned.optics->f_number==1.4);
    c.input(27,studio::signals::LensAdjustment{2.,0.,0.,1.});     // the wheel up two clicks, the aperture closed one
    const auto set=look(.1,1.);
    assert(turned.optics->film_irradiance==1. && set.optics->film_irradiance==1.);   // metered: an opening is chosen for its depth
    assert(set.optics->focal_mm==135. && set.optics->f_number==8. && set.fov<turned.fov);
    c.input(27,studio::signals::LensAdjustment{5.,0.,-3.,0.});     // each stops at its end
    assert(look(.1,1.).optics->focal_mm==135. && look(.1,1.).optics->focus_m==1.);
    c.tensor(13,{double(camera_order::detent),0.,0.});             // a press on the lens knob goes round
    assert(look(.1,1.).optics->focal_mm==35.);
    const auto away=look(.6,1.);
    assert(away.eye[0]==.6 && !away.optics && away.fov==55.);
    press();                                   // from here, and out again by the button
    assert(look(.6,1.).eye[0]==5.);
    press();
    assert(look(.6,1.).eye[0]==.6);
}

// The finder: opened and closed by the player, seen through the camera's own lens, and the walking lens back after it.
void finder() {
    auto camera=std::unique_ptr<ITool>(make_rack_camera());
    CameraRackSetup settings;
    settings.instances=1;settings.group_members={0};settings.group_defaults={true};
    settings.lens_fov=55.;settings.has_phong=settings.video_feeds=true;
    settings.heads={{5.,0.,0.,0.,0.,-1.}};
    settings.optics_shape={3,3,2,2};
    for(double focal:{24.,50.,135.})for(double focus:{1.,2.,8.})for(double stop:{1.4,2.8})for(double back:{.024,.013})
        settings.optics_profiles.push_back({focal,focus,stop,back*1.5,back,focal/1000.,focal/2000./stop,.25});
    load(*camera,settings);
    Ports c;
    for(int pin:{3,18,23})c.available[pin]=true;
    c.tensor(13,{double(camera_order::guidance),0.});
    c.input(10,NodusShellDisplayInfo{1280,720,1,1,60.});
    using Lens=studio::signals::LensAdjustment;
    const auto turn=[&](const Lens& lens) {
        c.input(27,lens);
        c.tensor(11,{0.,0.,0.,0.,0.,1.});
        c.run(*camera);
        while(!c.outputs[18].empty())c.take<FrameOrder>(18);
        c.drain(23);
        return latest(c,3).plan;
    };
    const auto walking=turn({});
    assert(!walking.optics && walking.player_focal_mm==20.);
    auto plan=turn({0.,0.,0.,0.,1.});                       // V
    assert(plan.optics && plan.player_focal_mm==0. && plan.optics->focal_mm==24. && plan.optics->focus_m==2. && plan.optics->f_number==1.4);
    assert(plan.fov==plan.optics->field(1280./720.) && plan.optics->film_irradiance==1.);
    plan=turn({.5});assert(plan.optics->focal_mm==24.);      // half a click of the wheel is no stop yet
    plan=turn({.5});assert(plan.optics->focal_mm==50.);
    plan=turn({9.,0.,1.,1.});                               // past the ends the dials stand still
    assert(plan.optics->focal_mm==135. && plan.optics->focus_m==8. && plan.optics->f_number==2.8);
    c.tensor(13,{double(camera_order::detent),0.,0.});      // a press on the faceplate goes round
    assert(turn({}).optics->focal_mm==24.);
    plan=turn({0.,0.,0.,0.,1.});                            // V again
    assert(!plan.optics && plan.player_focal_mm==walking.player_focal_mm && plan.player_projection==walking.player_projection && plan.fov==walking.fov);
    assert(turn({1.}).player_focal_mm==21.);
    // A placed head has its finder on the studio feed; the player's own picture stays, and V then opens the player's.
    c.tensor(13,{double(camera_order::head),0.});
    plan=turn({});assert(!plan.optics && plan.player_focal_mm==21.);
    plan=turn({0.,0.,0.,0.,1.});assert(plan.optics && plan.eye[0]==0.);
    assert(!turn({0.,0.,0.,0.,1.}).optics);
}

void navigation_geometry_backup() {
    auto camera=std::unique_ptr<ITool>(make_rack_camera());
    CameraRackSetup settings;settings.instances=1;settings.group_members={0};settings.group_defaults={true};settings.navigation_pose_ids={1,3};
    load(*camera,settings);
    Ports c;c.navigation_connected=true;
    std::vector<double> eye{0.,0.,0.,0.,0.,1.};
    const auto identity=pose_rigid({0.,1.,0.},0.,{},{});
    for(int i=0;i<4;++i)eye.insert(eye.end(),identity.begin(),identity.end());
    c.tensor(11,eye);c.run(*camera);assert(c.outputs[28].empty()&&c.inputs[11].size()==1);
    c.available[28]=true;c.run(*camera);
    const auto read=[&] {
        const auto token=c.take<std::uint64_t>(28);NodusTensorDesc desc{};
        assert(nodus_tensor_describe(token,&desc)==NODUS_OK&&desc.dtype==NODUS_DTYPE_U8&&desc.total_bytes%sizeof(PoseChange)==0);
        std::vector<PoseChange> changes(desc.total_bytes/sizeof(PoseChange));
        assert(nodus_tensor_read(token,0,changes.data(),desc.total_bytes)==std::int64_t(desc.total_bytes));
        nodus_tensor_destroy(token);return changes;
    };
    auto poses=read();assert(poses.size()==2&&poses[0].pose==1&&poses[1].pose==3);
    eye[6+16*2+12]=10.;c.tensor(11,eye);c.run(*camera);assert(c.outputs[28].empty());
    eye[6+16*3+12]=4.;c.available[28]=false;c.tensor(11,eye);c.run(*camera);
    assert(c.inputs[11].size()==1&&c.outputs[28].empty());
    c.available[28]=true;c.run(*camera);
    poses=read();assert(poses.size()==1&&poses[0].pose==3&&poses[0].matrix[12]==4.f);
    c.input(24,pose_changes_tensor({{1,pose_replace,pose_hidden()}}));c.run(*camera);
    poses=read();assert(poses.size()==1&&poses[0].pose==1&&poses[0].matrix==pose_hidden());
}

int main() {
    inventory_camera();
    native_player_lens();
    finder_way_out();
    finder();
    navigation_geometry_backup();
    cable_visibility();
    joined_faces();
    door_visibility();
    auto camera=std::unique_ptr<ITool>(make_rack_camera());
    auto pose=std::unique_ptr<ITool>(make_rack_pose());
    auto filter=std::unique_ptr<ITool>(make_rack_filter());
    CameraRackSetup settings;
    settings.instances=2; settings.group_members={0,0}; settings.group_defaults={true};
    settings.heads={{0.,0.,0.,0.,0.,-1.}};
    settings.lens_fov=60.; settings.lamps=1; settings.has_phong=settings.video_feeds=true;
    load(*camera,settings);
    load(*pose,RackPoseSettings{2});
    load(*filter,RackFilterSettings{2,{}});
    Ports c,p,f;
    for (int pin : {0,3,5,12,18,23}) c.available[pin]=true;
    p.available[0]=p.available[3]=true;
    f.available[3]=f.available[4]=true;
    f.tensor(0,{0.,0.,5.,.1,0., 0.,0.,-5.,.1,0.});
    c.input(10,NodusShellDisplayInfo{640,480,1,1,60});
    c.tensor(11,{0.,0.,0.,0.,0.,1.});

    const auto answer=[&](bool studio) {
        c.transfer(5,f,7);
        c.transfer(12,p,2);
        c.transfer(0,f,2);
        p.run(*pose);
        p.transfer(0,f,1);
        f.run(*filter);
        assert(f.outputs[3].size()==1);
        assert(f.outputs[4].empty()==studio); // a studio request cannot author a walker override
        f.transfer(3,c,1);
        f.transfer(4,p,1);
        p.run(*pose);
        p.drain(3);
    };
    c.run(*camera);
    assert(c.outputs[3].empty() && c.outputs[23].empty() && c.outputs[18].empty());
    answer(false);
    c.run(*camera); // receives first guidance and issues the studio request in the same turn
    const auto player=latest(c,3);
    assert(player.feed==0 && player.plan.from_filter && player.plan.visible==std::vector<double>({1.,0.}));
    assert(c.outputs[23].empty() && c.outputs[18].empty());
    answer(true);
    c.run(*camera); // accepts the studio reply and makes both feeds drawable
    const auto still_player=latest(c,3), studio=latest(c,23);
    assert(still_player.plan.visible==std::vector<double>({1.,0.}));
    assert(studio.feed==1 && studio.plan.from_filter && studio.plan.visible==std::vector<double>({0.,1.}));
    assert(c.take<FrameOrder>(18)[2]==1.);
    c.run(*camera);
    assert(c.take<FrameOrder>(18)[2]==0.); // unchanged geometry does not force redraw
    c.drain(3); c.drain(23);

    // While its new request is in flight, the moving player uses the last good player mask and its current eye.
    c.tensor(11,{.5,0.,0.,0.,0.,1.});
    c.run(*camera);
    const auto moving=latest(c,3);
    assert(moving.plan.eye[0]==.5 && moving.plan.from_filter && moving.plan.visible==player.plan.visible);
    assert(latest(c,23).plan.visible==studio.plan.visible);
    c.take<FrameOrder>(18);
    answer(false);
    c.run(*camera);
    c.drain(3); c.drain(23);
    while (!c.outputs[18].empty()) c.take<FrameOrder>(18);

    // An explicitly disabled guide can still draw the group mask, and does not initiate another filter request.
    c.tensor(13,{double(camera_order::guidance),0.});
    c.run(*camera);
    assert(c.outputs[0].empty());
    assert(!latest(c,3).plan.from_filter && !latest(c,23).plan.from_filter);
    c.take<FrameOrder>(18);

    // An independent bake view uses its own eye and frame order, never the live pose.
    auto independent=std::unique_ptr<ITool>(make_rack_camera());
    settings.ordered_video=settings.independent_bake=true;
    load(*independent,settings);
    Ports two;
    for (int pin : {3,18,23,26}) two.available[pin]=true;
    two.input(10,NodusShellDisplayInfo{800,600,1,1,60});
    two.tensor(11,{1.,2.,3.,0.,0.,1.});
    two.tensor(25,{10.,20.,30.,1.,0.,0.});
    two.tensor(13,{double(camera_order::guidance),0.});
    two.run(*independent);
    const auto bake=latest(two,26);
    assert(bake.feed==phong_bake_feed && bake.plan.eye[0]==10. && bake.plan.visible==std::vector<double>({1.,1.}));
    assert(two.take<FrameOrder>(18)[3]==-double(1u<<phong_bake_feed));
    assert(two.outputs[3].empty());
    two.run(*independent);
    assert(latest(two,3).plan.eye[0]==1.);
    assert(latest(two,23).feed==1);
    assert(two.take<FrameOrder>(18)[3]==-3.);
    two.run(*independent);
    assert(two.outputs[18].empty() && two.outputs[26].empty());
    // The independent VCR camera keeps its explicit spherical size when no
    // native desktop is connected, including multiple consecutive samples.
    two.input(10,NodusShellDisplayInfo{});
    two.tensor(11,{1.,2.,3.,0.,0.,1.});
    for(double x:{11.,12.}) {
        two.tensor(25,{x,20.,30.,1.,0.,0.});
        two.run(*independent);
        assert(latest(two,26).plan.eye[0]==x);
        const auto order=two.take<FrameOrder>(18);
        assert(order[0]==640. && order[1]==320. && order[3]==-double(1u<<phong_bake_feed));
        assert(two.outputs[3].empty() && two.outputs[23].empty());
    }
}
