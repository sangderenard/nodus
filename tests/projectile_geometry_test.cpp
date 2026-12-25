// Exact archived geometry selection, native tile transfer and traversal
// pairing. The two numerical outputs below are controlled chip receipts;
// the actual compiled ray law has its separate native parity fixture.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house/projectile_geometry.h"
#include "house_render_archive_fixture.h"
#include "house_row_test_ports.h"
#include <chrono>
#include <memory>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

using namespace studio::machines;

template<class T,std::size_t N>
std::uint64_t tensor(std::uint32_t dtype,const std::array<T,N>& values) {
    const std::uint64_t shape[]{N};
    auto token=nodus_tensor_create(dtype,1,shape);
    assert(token&&nodus_tensor_write(token,0,values.data(),sizeof(values))==sizeof(values));
    return token;
}

int main(int argc,char** argv) {
    constexpr std::size_t width=128;
    const auto home=std::filesystem::temp_directory_path()/
        ("nodus-projectile-geometry-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto retained=house_test::retained_render_fixture(home);
    const auto log=home/"geometry-log";
    ArchivedRenderPackageIdentity package{};
    std::copy(retained.identity.begin(),retained.identity.end(),package.begin());
    GeometryPose identity{1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    GeometryPose moved=identity;
    moved[12]=.5f;
    // The entry and exit triangles are separate placements of one physical
    // part. Their authored normals point out of that part.
    const std::array<float,36> mesh{
        1,-1,-1,-1,0,0, 1,1,-1,-1,0,0, 1,0,1,-1,0,0,
        2,-1,-1,1,0,0, 2,0,1,1,0,0, 2,1,-1,1,0,0
    };
    GeometryHistory history;
    GeometryHeader header{};
    header.version=2;
    header.flags=geometry_keyframe;
    header.sequence=91;
    header.pose_count=2;
    header.vertex_count=6;
    const std::array<PoseChange,2> first_poses{{{0,pose_replace,identity},{1,pose_replace,identity}}};
    const std::array<GeometryRenderInput,1> inputs{{
        {render_package_identity_channel,{reinterpret_cast<const std::uint8_t*>(package.data()),package.size()}}
    }};
    auto packet=geometry_tensor(header,first_poses,{},inputs);
    assert(packet&&history.absorb(packet));
    nodus_tensor_destroy(packet);
    header.flags=0;
    header.sequence=92;
    header.base_sequence=91;
    const std::array<PoseChange,1> delta{{{1,pose_replace,moved}}};
    GeometrySlice changed{{0,3,1},{mesh.begin(),mesh.begin()+18},1};
    for(std::size_t i=0;i<changed.vertices.size();i+=6)changed.vertices[i]+=.25f;
    const std::array<const GeometrySlice*,1> changed_spans{{&changed}};
    packet=geometry_tensor(header,delta,changed_spans);
    assert(packet&&history.absorb(packet));
    nodus_tensor_destroy(packet);

    ProjectileGeometryQuery query{};
    query.geometry_stream=91;
    query.geometry_sequence=92;
    query.segment.end.ticket=7;
    query.segment.end.shot=8;
    query.segment.end.position={1.5,0.,0.};
    ProjectilePlacement entry{};
    entry.vertices=3;entry.part=1;entry.transform=identity;
    ProjectilePlacement exit=entry;
    exit.first=3;exit.pose=1;exit.instance=1;
    ProjectileGeometrySettings settings{log.generic_string(),package,{entry,exit},width,1e-6};
    auto row=std::unique_ptr<ITool>(make_projectile_geometry());
    MemoryOutputArchive out;assert(settings.serialize(out));
    MemoryInputArchive in(out.bytes);assert(row->deserialize(in));
    const std::array<double,10> bounds{1,0,0,1.5,0,2,0,0,1.5,1};
    house_test::Ports ports;
    ports.send(0,query);
    ports.send(1,tensor(NODUS_DTYPE_F32,mesh));
    ports.send(2,tensor(NODUS_DTYPE_F64,bounds));
    for(int pin=3;pin<=8;++pin)ports.available[pin]=true;
    // The row asks for the geometry its shot was made in and waits for it.
    ports.available[12]=true;
    ports.run(*row);ports.run(*row);
    const auto asked=ports.take<RecordedGeometryReference>(12);
    assert(asked.source_stream==91&&asked.sequence==92&&ports.outputs[12].empty()&&ports.outputs[3].empty());
    assert(!history.ahead(asked)&&history.find(asked));
    ports.send(13,history.find(asked)->tensor(true));
    ports.available[8]=false;
    ports.run(*row);ports.run(*row);
    assert(ports.outputs[8].empty()&&ports.outputs[11].empty());
    std::array<double,width*3> v0{},e1{},e2{};
    ShotVector origin{},direction{};
    double t_min{};
    const auto read_tensor=[&](int pin,auto& values) {
        auto token=ports.take<std::uint64_t>(pin);
        assert(nodus_tensor_read(token,0,values.data(),sizeof(values))==sizeof(values));
        nodus_tensor_destroy(token);
    };
    read_tensor(3,v0);read_tensor(4,e1);read_tensor(5,e2);
    read_tensor(6,origin);read_tensor(7,direction);
    assert(v0[0]==1.25&&v0[3]==2.5&&v0[6]==0.&&v0[9]==0.);
    ports.available[8]=true;
    ports.run(*row);
    const auto t_min_token=ports.take<std::uint64_t>(8);
    assert(nodus_tensor_read(t_min_token,0,&t_min,sizeof(t_min))==sizeof(t_min));
    nodus_tensor_destroy(t_min_token);
    std::array<double,width> distances{1.25,2.5};
    std::array<std::uint8_t,width> mask{1,1};
    if(argc==2) {
        // The retained product's verified NODUS BUFFER ABI: six authored
        // inputs, two outputs, all fixed shapes and no dynamic extents.
        using Entry=void(*)(void**,std::int32_t*);
#ifdef _WIN32
        auto library=LoadLibraryA(argv[1]);assert(library);
        const auto entry=reinterpret_cast<Entry>(GetProcAddress(library,"posed_ray_triangle_columns"));
#else
        auto library=dlopen(argv[1],RTLD_NOW);assert(library);
        const auto entry=reinterpret_cast<Entry>(dlsym(library,"posed_ray_triangle_columns"));
#endif
        assert(entry);
        distances.fill(0.);mask.fill(0);
        std::array<void*,8> buffers{v0.data(),e1.data(),e2.data(),origin.data(),
                                   direction.data(),&t_min,distances.data(),mask.data()};
        entry(buffers.data(),nullptr);
        assert(distances[0]==1.25&&distances[1]==2.5&&mask[0]==1&&mask[1]==1);
        assert(std::all_of(mask.begin()+2,mask.end(),[](auto bit){return bit==0;}));
#ifdef _WIN32
        FreeLibrary(library);
#else
        dlclose(library);
#endif
    }
    ports.send(9,tensor(NODUS_DTYPE_F64,distances));
    ports.run(*row);assert(ports.outputs[11].empty());
    ports.send(10,tensor(NODUS_DTYPE_BOOL,mask));
    ports.run(*row);ports.run(*row);
    assert(ports.outputs[11].empty());
    ports.available[11]=true;
    ports.run(*row);
    const auto result=ports.take<ProjectileGeometryResult>(11);
    assert(result.kind==ProjectileGeometryResult::Kind::crossing);
    assert(result.geometry_stream==91&&result.geometry_sequence==92);
    assert(result.traversal.ticket==7&&result.traversal.shot==8&&result.traversal.instance==1);
    assert(result.traversal.t_in_m==1.25&&result.traversal.t_out_m==2.5);
    assert(result.traversal.normal[0]==-1.);
    row.reset();
    std::filesystem::remove_all(home);
}
