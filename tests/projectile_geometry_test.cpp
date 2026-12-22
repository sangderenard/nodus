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

using namespace studio::machines;

template<class T,std::size_t N>
std::uint64_t tensor(std::uint32_t dtype,const std::array<T,N>& values) {
    const std::uint64_t shape[]{N};
    auto token=nodus_tensor_create(dtype,1,shape);
    assert(token&&nodus_tensor_write(token,0,values.data(),sizeof(values))==sizeof(values));
    return token;
}

int main() {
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
    GeometryArchive archive;
    archive.configure(log.generic_string());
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
    assert(packet&&archive.append(packet,header));
    nodus_tensor_destroy(packet);
    header.flags=0;
    header.sequence=92;
    header.base_sequence=91;
    const std::array<PoseChange,1> delta{{{1,pose_replace,moved}}};
    GeometrySlice changed{{0,3,1},{mesh.begin(),mesh.begin()+18},1};
    for(std::size_t i=0;i<changed.vertices.size();i+=6)changed.vertices[i]+=.25f;
    const std::array<const GeometrySlice*,1> changed_spans{{&changed}};
    packet=geometry_tensor(header,delta,changed_spans);
    assert(packet&&archive.append(packet,header));
    nodus_tensor_destroy(packet);
    archive.configure({});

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
    ProjectileGeometrySettings settings{log.generic_string(),package,{entry,exit},4,1e-6};
    auto row=std::unique_ptr<ITool>(make_projectile_geometry());
    MemoryOutputArchive out;assert(settings.serialize(out));
    MemoryInputArchive in(out.bytes);assert(row->deserialize(in));
    const std::array<double,10> bounds{1,0,0,1.5,0,2,0,0,1.5,1};
    house_test::Ports ports;
    ports.send(0,query);
    ports.send(1,tensor(NODUS_DTYPE_F32,mesh));
    ports.send(2,tensor(NODUS_DTYPE_F64,bounds));
    for(int pin=3;pin<=8;++pin)ports.available[pin]=true;
    ports.available[8]=false;
    ports.run(*row);ports.run(*row);
    assert(ports.outputs[8].empty()&&ports.outputs[11].empty());
    const auto v0=ports.take<std::uint64_t>(3);
    std::array<double,12> actual{};
    assert(nodus_tensor_read(v0,0,actual.data(),sizeof(actual))==sizeof(actual));
    nodus_tensor_destroy(v0);
    assert(actual[0]==1.25&&actual[3]==2.5&&actual[6]==0.&&actual[9]==0.);
    for(int pin=4;pin<=7;++pin)nodus_tensor_destroy(ports.take<std::uint64_t>(pin));
    ports.available[8]=true;
    ports.run(*row);
    nodus_tensor_destroy(ports.take<std::uint64_t>(8));
    const std::array<double,4> distances{1.25,2.5,0,0};
    const std::array<std::uint8_t,4> mask{1,1,0,0};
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
