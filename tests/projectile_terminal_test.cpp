// Native terminal custody and posed wound routing. Preparation and numerical
// classification are controlled receipts; the native classifier has its own
// certified DLL test. No ballistic or circulation solver is simulated here.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house/projectile_terminal.h"
#include "house/data_dish.h"
#include "house_row_test_ports.h"
#include <chrono>
#include <memory>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

using namespace studio::machines;

template<class T> std::uint64_t scalar(std::uint32_t type,const T& x) {
    auto token=nodus_tensor_create(type,0,nullptr);
    assert(token&&nodus_tensor_write(token,0,&x,sizeof(x))==sizeof(x));return token;
}
int main(int argc,char** argv) {
    const auto home=std::filesystem::temp_directory_path()/
        ("nodus-projectile-terminal-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    GeometryArchive archive;archive.configure(home.generic_string());
    GeometryHeader header{};header.version=2;header.flags=geometry_keyframe;header.sequence=1;header.pose_count=1;
    GeometryPose pose{1,0,0,0,0,1,0,0,0,0,1,0,10,0,0,1};
    const std::array<PoseChange,1> poses{{{0,pose_replace,pose}}};
    auto packet=geometry_tensor(header,poses,{});assert(packet&&archive.append(packet,header));nodus_tensor_destroy(packet);
    archive.configure({});
    ProjectileTerminalSettings settings;settings.geometry_log=home.generic_string();
    settings.fluids={{0,0,0.,0.,101325.}};
    settings.anatomy.actors=2;
    settings.anatomy.junctions={{{.5,-.25,0.}},{{.5,.25,0.}},{{.5,-.25,1.}},{{.5,.25,1.}}};
    settings.anatomy.lines={{0,0,1,AvatarVesselLine::arterial,.02},{0,2,3,AvatarVesselLine::venous,.02}};
    settings.anatomy.parts={{0,1,0,0,0}};
    auto owner=std::unique_ptr<ITool>(make_projectile_terminal());
    MemoryOutputArchive out;assert(settings.serialize(out));MemoryInputArchive in(out.bytes);assert(owner->deserialize(in));
    BoundProjectileImpact bound{};bound.actor=0;bound.item=8;bound.ordinal=1;bound.geometry_stream=bound.geometry_sequence=1;
    auto& s=bound.segment.end;s.ticket=2;s.shot=3;s.velocity={100.,0.,0.};s.position={11.,0.,0.};
    s.diameter_m=.01;s.mass_kg=.01;s.integrity=1.;s.flight_s=.01;bound.segment.start={10.,0.,0.};bound.segment.speed_m_s=100.;
    bound.traversal={2,3,0,0,{10.,0.,0.},{11.,0.,0.},{-1.,0.,0.},0.,1.};
    bound.terminal={1.e9,1.e6,1.e6,1000.,.5,70.,0,0,0.};
    house_test::Ports ports;for(int pin=6;pin<12;++pin)ports.available[pin]=true;
    ports.send(0,bound);ports.run(*owner);
    double crossed{},shell_wall{};bool has_shell{};
    ShotVector segment_direction{},projectile_velocity{},normal{};
    std::array<void*,16> buffers{&crossed,segment_direction.data(),projectile_velocity.data(),normal.data(),&has_shell,&shell_wall};
    constexpr std::array<std::size_t,6> sizes{8,24,24,24,1,8};
    for(int i=0;i<6;++i) {
        const auto token=ports.take<std::uint64_t>(6+i);
        assert(nodus_tensor_read(token,0,buffers[i],sizes[i])==sizes[i]);nodus_tensor_destroy(token);
    }
    std::array<double,10> preparation{1.,0.,1.,0.,1.,0.,0.,-1.,0.,0.};
    if(argc==2) {
        using Entry=void(*)(void**,std::int32_t*);
#ifdef _WIN32
        auto library=LoadLibraryA(argv[1]);assert(library);
        auto entry=reinterpret_cast<Entry>(GetProcAddress(library,"prepare_impact_geometry_columns"));
#else
        auto library=dlopen(argv[1],RTLD_NOW);assert(library);
        auto entry=reinterpret_cast<Entry>(dlsym(library,"prepare_impact_geometry_columns"));
#endif
        assert(entry);
        preparation.fill(-10.);
        for(int i=0;i<10;++i)buffers[6+i]=&preparation[i];
        entry(buffers.data(),nullptr);
        const std::array<double,10> expected{1.,0.,1.,0.,1.,0.,0.,-1.,0.,0.};
        assert(preparation==expected);
    }
    for(int i=0;i<10;++i)ports.send(12+i,scalar(NODUS_DTYPE_F64,preparation[i]));
    ports.available[1]=true;ports.run(*owner);
    const auto request=ports.take<ImpactRequest>(1);
    assert(request.crossed_thickness_m==1.&&request.incidence_cos==1.&&request.fluid_path_m==0.);
    ClassifiedProjectileImpact impact{};impact.impact.request=request;impact.impact.values.diameter_after_m=.01;
    impact.impact.values.effective_thickness_m=1.;impact.perforated=true;impact.depth_m=1.;impact.speed_m_s=50.;impact.integrity=.8;
    ports.send(2,impact);ports.available[3]=ports.available[4]=true;ports.run(*owner);
    assert(ports.outputs[3].empty()&&ports.outputs[4].empty());
    ports.available[5]=true;ports.run(*owner);
    const auto tissue=ports.take<AvatarVesselWound>(5),vessel=ports.take<AvatarVesselWound>(5);
    assert(tissue.kind==AvatarVesselWound::tissue&&tissue.actor==1&&tissue.instance==0&&tissue.local_entry==ShotVector{});
    assert(vessel.kind==AvatarVesselWound::vessel_hit&&vessel.vessel==0&&vessel.local_entry[0]==.5&&ports.outputs[5].empty());
    const auto hit=ports.take<ConfirmedAvatarImpact>(4);assert(hit.actor==0&&hit.item==8&&hit.ordinal==1&&hit.stop_actor==0);
    const auto resolution=ports.take<ProjectileFlightResolution>(3);
    assert(resolution.continued==1&&resolution.state.position==s.position&&resolution.state.velocity[0]==50.);
    ports.run(*owner);assert(ports.outputs[5].empty()&&ports.outputs[3].empty());
    std::filesystem::remove_all(home);
}
