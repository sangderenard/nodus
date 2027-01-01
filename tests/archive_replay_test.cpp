#include "house/archive_replay.h"
#include "house_render_archive_fixture.h"
#include "tensor_state_library_tool.h"
#include "value_types.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house_row_test_ports.h"
#include <chrono>
#include <memory>
#include <vector>

using namespace studio::machines;
using Library=nodus::gpu::TensorStateLibraryTool;

int main() {
    const auto home=std::filesystem::temp_directory_path()/
        ("nodus-replay-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto archive=home/"vcr",take=archive/"take-21";
    std::filesystem::create_directories(take);
    const auto package=house_test::retained_render_fixture(home);
    const auto write=[&](const char* name,const auto&... records) {
        std::ofstream file(take/name,std::ios::binary);
        (file.write(reinterpret_cast<const char*>(&records),sizeof(records)),...);
        assert(file);
    };
    RecordedSky sky{};
    sky.sky.revision=1.;
    const RecordedGeometryReference reference{91,92};
    write("camera.frames",RecordedCameraHeader{house::magic("VCPF"),1,21},
        RecordedCameraFrame{0,RecordedCameraPose{1,{1.,2.,3.},{0.,0.,1.},1,0}},
        RecordedCameraFrame{1,RecordedCameraPose{2,{2.,2.,3.},{0.,0.,1.},1,0}});
    write("environment.frames",RecordedEnvironmentHeader{house::magic("VCEF"),1,21},RecordedEnvironmentChange{0,1,sky});
    write("geometry.frames",RecordedGeometryHeader{house::magic("VCGF"),1,21},
        RecordedGeometryChange{0,1,{91,91}},RecordedGeometryChange{1,2,reference});
    GeometryArchive source;
    source.configure((home/"geometry-log").generic_string());
    GeometryHeader header;
    header.version=2;header.flags=geometry_keyframe;header.sequence=91;header.pose_count=2;header.vertex_count=4;
    GeometryPose p0{},p1{};
    p0[0]=1;p1[0]=2;
    std::array<PoseChange,2> first_poses{{{0,pose_replace,p0},{1,pose_replace,p1}}};
    GeometrySlice first_mesh{{0,1,1},{1,2,3,4,5,6},1};
    std::array<const GeometrySlice*,1> meshes{{&first_mesh}};
    const std::array<std::uint8_t,2> material{5,6},updated{7,8};
    std::array<GeometryRenderInput,6> inputs{{
        {8,material},{9,material},{10,material},{11,material},
        {15,{reinterpret_cast<const std::uint8_t*>(&sky.sky),sizeof(sky.sky)}},
        {render_package_identity_channel,{reinterpret_cast<const std::uint8_t*>(package.identity.data()),package.identity.size()}}
    }};
    auto token=geometry_tensor(header,first_poses,meshes,inputs);
    assert(token && source.append(token,header));
    nodus_tensor_destroy(token);
    header.flags=0;header.base_sequence=91;header.sequence=92;
    p1[0]=10;
    const std::array<PoseChange,1> delta_poses{{{1,pose_replace,p1}}};
    GeometrySlice delta_mesh{{1,1,2},{9,8,7,6,5,4},2};
    meshes[0]=&delta_mesh;
    const std::array<GeometryRenderInput,1> delta_inputs{{{9,updated}}};
    token=geometry_tensor(header,delta_poses,meshes,delta_inputs);
    assert(token && source.append(token,header));
    nodus_tensor_destroy(token);
    source.configure(GeometryArchiveSettings{});
    const auto first_target=archive_refinement_source(archive,{{{21,0},2,0},8,4});
    const auto target=archive_refinement_source(archive,{{{21,1},2,0},8,4});
    assert(first_target && target);

    Library library(64ull<<20,{},false);
    library.configure_order_ports({"archive"});
    library.initialize({});
    house_test::Ports library_ports;
    library_ports.available[library.settled_pin()]=true;
    const auto library_run=[&](std::uint64_t request) {
        library_ports.send(library.settled_pin()+1,request);
        RawStackFrame stack{};
        raw_stack_init_frame(stack,4096);
        ToolStackContext context{};
        context.stack.raw=&stack;
        context.row_ports=&library_ports.access;
        library.execute_stack(context);
        assert(context.succeeded);
        raw_stack_free_mask(stack);
        if(stack.backend)gp_mem_backend_release(stack.backend);
        return library_ports.take<Library::Settled>(library.settled_pin());
    };
    constexpr std::uint64_t card=78,process=1;
    const auto packet=[&](Library::Operation operation,std::uint64_t address,std::size_t bytes,std::uint64_t quota=0) {
        std::array<std::uint64_t,Library::kRequestWords> words{std::uint64_t(operation),card,process,address,quota};
        const std::uint64_t shape[]{sizeof(words)+bytes};
        const auto token=nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
        assert(token && nodus_tensor_write(token,0,words.data(),sizeof(words))==sizeof(words));
        if(bytes) {
            std::vector<std::uint8_t> clean(bytes);
            assert(nodus_tensor_write(token,sizeof(words),clean.data(),clean.size())==std::int64_t(clean.size()));
        }
        return token;
    };
    assert(library_run(packet(Library::Operation::Card,0,0,1u<<20))[3]==0);
    constexpr std::uint64_t pose_address=100,mesh_address=101,length_address=102,input_address=103,input_stride=512;
    for(const auto [address,size]:std::array<std::pair<std::uint64_t,std::size_t>,4>{{
        {pose_address,2*sizeof(GeometryPose)},{mesh_address,4*6*sizeof(float)},
        {length_address,archive_replay_inputs*sizeof(std::uint64_t)},{input_address,archive_replay_inputs*input_stride}}})
        assert(library_run(packet(Library::Operation::Write,address,size))[3]==0);

    ArchiveReplayOrder order;
    order.target=*first_target;
    order.resident_package=target->package;
    order.card=card;order.process=process;
    order.poses={pose_address,0,2*sizeof(GeometryPose)};
    order.mesh={mesh_address,0,4*6*sizeof(float)};
    order.input_lengths={length_address,0,archive_replay_inputs*sizeof(std::uint64_t)};
    for(std::size_t i=0;i<order.inputs.size();++i)order.inputs[i]={input_address,i*input_stride,input_stride};
    order.required[9]=1;
    auto replay=std::unique_ptr<ITool>(make_archive_replay());
    MemoryOutputArchive settings;
    assert(ArchiveReplaySettings{archive.generic_string()}.serialize(settings));
    MemoryInputArchive saved(settings.bytes);
    assert(replay->deserialize(saved));
    house_test::Ports pins;
    pins.available[3]=true;
    pins.send(0,order);
    pins.run(*replay);
    assert(pins.inputs[0].size()==1 && pins.outputs[1].empty());
    pins.available[1]=true;
    pins.run(*replay);
    assert(pins.outputs[1].size()==1);
    pins.run(*replay);
    assert(pins.outputs[1].size()==1 && pins.outputs[3].empty()); // waits on actual settlement
    std::vector<std::array<std::uint64_t,Library::kRequestWords>> requests;
    const auto settle=[&]() {
        const auto token=pins.take<std::uint64_t>(1);
        std::array<std::uint64_t,Library::kRequestWords> words{};
        assert(nodus_tensor_read(token,0,words.data(),sizeof(words))==sizeof(words));
        requests.push_back(words);
        pins.send(2,library_run(token));
    };
    const auto finish=[&]() {
        for(int i=0;i<200 && pins.outputs[3].empty();++i) {
            if(!pins.outputs[1].empty())settle();
            pins.run(*replay);
        }
        return pins.take<ArchiveReplayReceipt>(3);
    };
    assert(finish().status==ArchiveReplayStatus::complete);
    {
        auto poses=library.borrow_cpu(card,pose_address,false);
        assert(poses && static_cast<const GeometryPose*>(poses.data())[1][0]==2.f);
    }
    // The library owner retains the exact prior exposure rather than asking
    // to reinitialize a package. Only ordinal 1's changes should be issued.
    order.target=*target;
    order.applied={91,91};
    replay.reset(make_archive_replay());
    MemoryOutputArchive event_settings;
    assert((ArchiveReplaySettings{archive.generic_string(),true}.serialize(event_settings)));
    MemoryInputArchive event_input(event_settings.bytes);
    assert(replay->deserialize(event_input));
    requests.clear();
    pins.send(0,order);
    for(int i=0;i<200 && pins.outputs[1].empty();++i)pins.run(*replay);
    assert(pins.outputs[1].size()==1 && pins.outputs[3].empty());
    pins.run(*replay);
    assert(pins.outputs[1].size()==1 && pins.outputs[3].empty());
    settle();
    pins.available[3]=false; // exact accepted region must leave before more work
    pins.run(*replay);
    pins.run(*replay);
    assert(pins.outputs[1].empty() && pins.outputs[3].empty());
    pins.available[3]=true;
    std::vector<ArchiveReplayRegion> regions;
    const auto finish_regions=[&]() {
        std::optional<ArchiveReplayReceipt> receipt;
        for(int i=0;i<300 && !receipt;++i) {
            if(!pins.outputs[1].empty())settle();
            pins.run(*replay);
            while(!pins.outputs[3].empty()) {
                const auto token=pins.take<std::uint64_t>(3);
                const auto header=archive_replay_event_header(token);
                assert(header);
                if(header->kind==ArchiveReplayEventKind::region) {
                    ArchiveReplayRegion region{};
                    assert(!receipt && nodus_tensor_read(token,sizeof(*header),&region,sizeof(region))==sizeof(region));
                    regions.push_back(region);
                } else {
                    ArchiveReplayTerminal terminal{};
                    assert(header->version==2 && nodus_tensor_read(token,sizeof(*header),&terminal,sizeof(terminal))==sizeof(terminal));
                    receipt=terminal.receipt;
                    if(receipt->status==ArchiveReplayStatus::complete)
                        assert(terminal.pose_bytes==2*sizeof(GeometryPose) && terminal.mesh_bytes==4*6*sizeof(float));
                }
                nodus_tensor_destroy(token);
            }
        }
        assert(receipt);
        return *receipt;
    };
    assert(finish_regions().status==ArchiveReplayStatus::complete);
    assert(regions.size()==4 && regions[0].address==pose_address && regions[0].offset==sizeof(GeometryPose) &&
           regions[0].bytes==sizeof(GeometryPose) && regions[1].address==mesh_address && regions[1].offset==6*sizeof(float));
    assert(requests.size()==4 && requests[0][0]==std::uint64_t(Library::Operation::Scatter) &&
           requests[0][4]==1 && requests[1][3]==mesh_address && requests[1][4]==6*sizeof(float));
    {
        auto poses=library.borrow_cpu(card,pose_address,false);
        auto mesh=library.borrow_cpu(card,mesh_address,false);
        auto lengths=library.borrow_cpu(card,length_address,false);
        auto state=library.borrow_cpu(card,input_address,false);
        assert(poses && mesh && lengths && state);
        const auto* p=static_cast<const GeometryPose*>(poses.data());
        const auto* v=static_cast<const float*>(mesh.data());
        assert(p[0]==p0 && p[1]==p1);
        assert(v[0]==1.f && v[6]==9.f && v[12]==0.f);
        assert(static_cast<const std::uint64_t*>(lengths.data())[9]==updated.size());
        assert(std::memcmp(static_cast<const std::uint8_t*>(state.data())+9*input_stride,updated.data(),updated.size())==0);
    }
    // Invalid owner-provided range is rejected by the actual library; the
    // replay result cannot claim a ready historical draw.
    order.poses.address=999;
    pins.send(0,order);
    regions.clear();
    const auto rejected=finish_regions();
    assert(regions.empty());
    assert(rejected.status==ArchiveReplayStatus::library_rejected && rejected.library_status);
    library.shutdown();
    std::filesystem::remove_all(home);
}