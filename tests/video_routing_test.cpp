#include "house/video_switch.h"
#include "house/file_source.h"
#include "nodus_shell_contract.h"
#include "house/phong_board.h"
#include "house/archive_node.h"
#include "house/archive_refinement_candidates.h"
#include "house_render_archive_fixture.h"
#include <chrono>
#include "house/phong_view_packet.h"
#include "house/pixel_frame.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house_row_test_ports.h"
#include <memory>
using namespace studio::machines;

// Whether anything is on the far end of the board's mirror wire: a cell of the test's ports that no pin uses.
constexpr int mirror_wire=62;
static_assert(phong_refinement_source_pin<mirror_wire);

// A missing input, a blocked notification and a blocked window are
// independent reasons to wait. None requires another camera request.
static void startup_and_backpressure() {
    auto source=std::unique_ptr<ITool>(make_file_source());
    FileSourceSettings file{__FILE__};
    MemoryOutputArchive path;
    assert(file.serialize(path));
    MemoryInputArchive read_path(path.bytes);
    assert(source->deserialize(read_path));
    house_test::Ports f;
    f.available[1]=true;
    f.run(*source);
    assert(f.outputs[0].empty() && f.outputs[1].empty());
    f.available[0]=true; f.available[1]=false;
    f.run(*source);
    nodus_tensor_destroy(f.take<std::uint64_t>(0));
    f.run(*source);
    assert(f.outputs[0].empty() && f.outputs[1].empty());
    f.available[1]=true;
    f.run(*source); f.run(*source);
    assert(f.outputs[0].empty() && f.outputs[1].size()==1);

    auto board=std::unique_ptr<ITool>(make_phong_resolve());
    PhongSettings cfg{};
    cfg.scene_inputs=3;
    cfg.addresses={1,2,3,4,5,8,4096};
    cfg.addresses.devices.push_back({1,""});
    MemoryOutputArchive setup;
    assert(cfg.serialize(setup));
    MemoryInputArchive read_setup(setup.bytes);
    assert(board->deserialize(read_setup));
    house_test::Ports p;
    p.access.connected=[](void* host,int pin)->int32_t {
        return pin!=phong_mirror_pin || static_cast<house_test::Ports*>(host)->available[mirror_wire];
    };
    p.available[mirror_wire]=true;
    std::int64_t powered=1;
    ToolTableObject table{&powered,nullptr,[](void* host,const char*,std::uint64_t* n,const char** type)->void* {
        *n=1; *type="int64"; return host;
    }};
    p.available[10]=true;
    p.send(8,NodusShellGpu{});
    p.available[phong_mirror_pin]=true;
    p.send(3,PhongRequest{});
    p.send(phong_delivery_pin+2,std::uint8_t{1});
    p.send(phong_delivery_pin,f.take<std::uint8_t>(1));
    p.run(*board,&table);
    assert(p.outputs[10].empty());
    // Device registration must not publish a fabricated frame to the raster.
    while(!p.outputs[phong_mirror_pin].empty()) {
        auto packet=p.take<std::uint64_t>(phong_mirror_pin);
        std::array<std::uint64_t,12> header{};
        assert(nodus_tensor_read(packet,0,header.data(),sizeof(header))==sizeof(header));
        assert(header[3]!=cfg.addresses.frame);
        nodus_tensor_destroy(packet);
    }
    // A board with no raster on its mirror wire goes on ordering.
    p.available[phong_mirror_pin]=p.available[mirror_wire]=false;
    p.send(3,PhongRequest{1280,720,1,0,41});
    p.run(*board,&table);
    p.run(*board,&table);
    assert(p.outputs[10].empty());
    p.send(phong_delivery_pin+1,std::uint8_t{1});
    p.run(*board,&table);
    const auto issued=p.take<PhongWorkState>(10);
    assert(issued.issued==41 && issued.generation==1);
    p.send(9,PhongSettled{1,2,1,0});
    p.send(phong_sent_pin,CameraFrames{1,0});
    p.send(3,PhongRequest{1280,720,0,0,42});
    p.run(*board,&table);
    assert(p.take<PhongWorkState>(10).generation==1);
    p.run(*board,&table);
    assert(p.outputs[10].empty());
    p.send(phong_ready_pin,CameraFrames{1,0});
    p.run(*board,&table);
    const auto resumed=p.take<PhongWorkState>(10);
    assert(resumed.issued==42 && resumed.generation==2 && !resumed.failures);
    // A frame takes the exact paired view, even when a newer player view
    // arrives before the studio view of the older order.
    auto paired_view=[&](int feed,int sequence) {
        std::array<double,phong_view_header+1> packet{};
        packet[phong_view_feed]=feed;
        packet.back()=-double(sequence);
        const std::uint64_t count=packet.size();
        auto h=nodus_tensor_create(NODUS_DTYPE_F64,1,&count);
        assert(h && nodus_tensor_write(h,0,packet.data(),sizeof(packet))==sizeof(packet));
        p.send(5,h);
    };
    p.send(9,PhongSettled{1,2,2,0});
    p.send(3,PhongRequest{1280,720,0,-3,43});
    paired_view(0,43);
    paired_view(0,44);
    p.run(*board,&table);
    assert(p.take<PhongWorkState>(10).generation==2);
    p.run(*board,&table);
    assert(p.outputs[10].empty());
    paired_view(1,43);
    p.run(*board,&table);
    auto matched=p.take<PhongWorkState>(10);
    assert(matched.issued==43 && matched.generation==3);
    p.send(9,PhongSettled{1,2,3,0});
    p.send(3,PhongRequest{1280,720,0,-3,44});
    paired_view(1,44);
    p.run(*board,&table);
    auto following=p.take<PhongWorkState>(10);
    assert(following.issued==44 && following.generation==4);

    // A raster on the wire is owed every packet: while its mirror is full the board holds, taking neither the
    // settlement nor the next request, and carries on from both once there is room.
    const auto mirrored=[&](double sequence) {
        const auto packet=p.take<std::uint64_t>(phong_mirror_pin);
        std::array<std::uint64_t,12> header{};
        PhongRequest request{};
        assert(nodus_tensor_read(packet,0,header.data(),sizeof(header))==sizeof(header));
        assert(header[0]==8 && header[3]==cfg.addresses.frame);
        assert(nodus_tensor_read(packet,sizeof(header),request.data(),sizeof(request))==sizeof(request));
        assert(request[4]==sequence);
        nodus_tensor_destroy(packet);
    };
    p.available[phong_mirror_pin]=p.available[mirror_wire]=true;
    p.run(*board,&table);
    assert(p.outputs[10].empty());
    while(!p.outputs[phong_mirror_pin].empty())nodus_tensor_destroy(p.take<std::uint64_t>(phong_mirror_pin));
    p.available[phong_mirror_pin]=false;
    p.send(9,PhongSettled{1,2,4,0});
    p.send(3,PhongRequest{1280,720,0,0,45});
    p.run(*board,&table);
    const auto last=p.take<PhongWorkState>(10);
    assert(last.issued==45 && last.generation==5);
    p.send(9,PhongSettled{1,2,5,0});
    p.send(3,PhongRequest{1280,720,0,0,46});
    p.run(*board,&table);
    p.run(*board,&table);
    assert(p.outputs[10].empty() && p.outputs[phong_mirror_pin].empty());
    assert(p.inputs[9].size()==1 && p.inputs[3].size()==1);
    p.available[phong_mirror_pin]=true;
    p.run(*board,&table);
    const auto carried=p.take<PhongWorkState>(10);
    assert(carried.issued==46 && carried.generation==6 && carried.finished==5);
    mirrored(45.);
    mirrored(46.);
    assert(p.outputs[phong_mirror_pin].empty());
}

// Real PhongResolve accepts archived source orders only when its normal path
// is idle and the replay data FIFO is connected and writable.
static void deferred_refinement_priority() {
    const auto home=std::filesystem::temp_directory_path()/
        ("nodus-refinement-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto archive=home/"vcr";
    const auto take=archive/"take-71";
    std::filesystem::create_directories(take);
    const auto write=[&](const char* name,const auto&... records) {
        std::ofstream file(take/name,std::ios::binary);
        (file.write(reinterpret_cast<const char*>(&records),sizeof(records)),...);
        assert(file);
    };
    const RecordedGeometryReference reference{81,81};
    RecordedSky sky{};
    sky.sky.revision=1.;
    sky.sky.days=9830.;
    const RecordedCameraPose camera{9,{1.,2.,3.},{0.,0.,1.},1,0};
    const PanoramaRequest panorama{71,{4.,5.,6.},2,4,2};
    write("camera.frames",RecordedCameraHeader{house::magic("VCPF"),1,71},RecordedCameraFrame{0,camera});
    write("environment.frames",RecordedEnvironmentHeader{house::magic("VCEF"),1,71},RecordedEnvironmentChange{0,9,sky});
    write("geometry.frames",RecordedGeometryHeader{house::magic("VCGF"),1,71},RecordedGeometryChange{0,9,reference});
    write("panorama.pose",RecordedPanoramaPose{house::magic("VCPP"),1,panorama,10});
    write("panorama.environment",RecordedPanoramaEnvironment{house::magic("VCEP"),1,71,10,sky});
    write("panorama.geometry",RecordedPanoramaGeometry{house::magic("VCPG"),1,71,10,reference});

    auto board=std::unique_ptr<ITool>(make_phong_resolve());
    PhongSettings cfg{};
    cfg.addresses={1,2,3,4,5,8,4096};
    cfg.addresses.panorama=500;
    cfg.addresses.devices.push_back({1,""});
    cfg.scene_inputs=3;
    cfg.refinement_archive=archive.generic_string();
    MemoryOutputArchive setup;
    assert(cfg.serialize(setup));
    MemoryInputArchive input(setup.bytes);
    assert(board->deserialize(input) && board->row_port_count()==phong_refinement_source_pin+1);
    house_test::Ports p;
    // A separate cell in the test fixture represents physical connectivity.
    p.access.connected=[](void* host,int pin)->int32_t {
        const auto& cells=static_cast<house_test::Ports*>(host)->available;
        return pin==phong_mirror_pin ? cells[mirror_wire] : pin!=phong_refinement_source_pin || cells[63];
    };
    p.available[mirror_wire]=true;
    p.available[0]=p.available[10]=p.available[phong_mirror_pin]=true;
    p.available[phong_refinement_source_pin]=true;
    std::int64_t powered=1;
    ToolTableObject table{&powered,nullptr,[](void* host,const char*,std::uint64_t* n,const char** type)->void* {
        *n=1; *type="int64"; return host;
    }};
    const auto run=[&]() {
        p.run(*board,&table);
        for(int pin:{0,phong_mirror_pin})while(!p.outputs[pin].empty())nodus_tensor_destroy(p.take<std::uint64_t>(pin));
    };
    const ArchiveRefinementRequest near_request{{{71,0},3,0},8,4};
    const ArchiveRefinementRequest backbone{{{71,playback_panorama_frame},2,0},8,4};
    const ArchiveRefinementRequest slice{{{71,0},1,0},8,4};
    p.send(phong_refinement_pin+2,slice);
    p.send(phong_refinement_pin+1,backbone);
    p.send(phong_refinement_pin,near_request);
    run(); // physically unconnected
    for(int lane=0;lane<3;++lane)assert(p.inputs[phong_refinement_pin+lane].size()==1);
    p.available[63]=true;
    p.available[phong_refinement_source_pin]=false;
    run(); // connected but bounded output full
    for(int lane=0;lane<3;++lane)assert(p.inputs[phong_refinement_pin+lane].size()==1);
    p.available[phong_refinement_source_pin]=true;
    run(); // the take exists, but its source packets are not durable yet
    assert(p.outputs[phong_refinement_source_pin].empty());

    GeometryArchive geometry;
    geometry.configure((home/"geometry-log").generic_string());
    GeometryHeader header;
    header.version=2;header.flags=geometry_keyframe;header.sequence=reference.sequence;header.pose_count=1;
    const std::array<PoseChange,1> poses{{{0,pose_replace,{}}}};
    const auto package=house_test::retained_render_fixture(home);
    const std::array<GeometryRenderInput,1> identity{{{render_package_identity_channel,
        {reinterpret_cast<const std::uint8_t*>(package.identity.data()),package.identity.size()}}}};
    const auto packet=geometry_tensor(header,poses,{},identity);
    assert(packet && geometry.append(packet,header));
    nodus_tensor_destroy(packet);
    geometry.configure(GeometryArchiveSettings{});

    // The native producer consumes actual accepted observations and VCR
    // completion receipts, retaining one slice cursor rather than a queue.
    auto candidates=std::unique_ptr<ITool>(make_archive_refinement_candidates());
    MemoryOutputArchive candidate_settings;
    assert((ArchiveRefinementCandidateSettings{archive.generic_string(),1,0,8,4}.serialize(candidate_settings)));
    MemoryInputArchive candidate_input(candidate_settings.bytes);
    assert(candidates->deserialize(candidate_input));
    house_test::Ports cp;
    cp.send(0,ArchiveNodeReference{71,0});
    cp.send(1,PanoramaReceipt{71,1});
    cp.send(2,VcrReceipt{71,1,8,4,VcrOperation::finish,1});
    cp.run(*candidates);
    assert(cp.inputs[0].size()==1 && cp.inputs[1].size()==1 && cp.inputs[2].size()==1);
    cp.available[3]=cp.available[4]=cp.available[5]=true;
    cp.run(*candidates);
    assert(cp.take<ArchiveRefinementRequest>(3).variant.node.frame_ordinal==0 && cp.outputs[4].empty());
    cp.run(*candidates);
    assert(cp.take<ArchiveRefinementRequest>(4).variant.node.frame_ordinal==playback_panorama_frame);
    cp.run(*candidates);
    const auto slice_candidate=cp.take<ArchiveRefinementRequest>(5);
    assert(slice_candidate.variant.node.frame_ordinal==0);
    cp.run(*candidates);
    assert(cp.outputs[5].empty());
    const auto variant=take/"variants"/panorama_variant_name(slice_candidate.variant,slice_candidate.width);
    std::filesystem::create_directories(variant);
    const RecordedPanoramaVariant completed{house::magic("VCQV"),1,{slice_candidate.variant,8,4,1,0}};
    std::ofstream native(variant/"variant.native",std::ios::binary);
    native.write(reinterpret_cast<const char*>(&completed),sizeof(completed));native.close();
    std::ofstream image(variant/"panorama.webp",std::ios::binary);image.put('x');image.close();
    cp.send(0,ArchiveNodeReference{71,0});
    cp.run(*candidates);
    assert(cp.outputs[3].empty()); // durable completed variant needs no duplicate request

    // The archive is independently resident. It can proceed while a
    // headless live renderer still has no adapter or scene acknowledgements.
    run();
    const auto headless=p.take<ArchiveRefinementSource>(phong_refinement_source_pin);
    assert(headless.request.variant.quality==3 && headless.eye==camera.eye);
    p.send(phong_refinement_pin,near_request);

    // Existing arrival and current frame are ordered before any deferred work.
    p.send(8,NodusShellGpu{});
    for(int i=0;i<3;++i)p.send(phong_delivery_pin+i,std::uint8_t{1});
    // The archive's order does not need a raster on the mirror wire.
    p.available[phong_mirror_pin]=p.available[mirror_wire]=false;
    p.send(phong_panorama_pin,panorama);
    p.send(3,PhongRequest{1280,720,1,0,41});
    run();
    assert(p.outputs[phong_refinement_source_pin].empty());
    assert(p.take<PhongWorkState>(10).generation==1);
    p.send(9,PhongSettled{1,500,1,0});
    run();
    assert(p.outputs[phong_refinement_source_pin].empty());
    assert(p.take<PhongWorkState>(10).generation==2);
    p.send(9,PhongSettled{1,2,2,0});
    run();
    const auto selected_near=p.take<ArchiveRefinementSource>(phong_refinement_source_pin);
    assert(selected_near.request.variant.quality==3 && selected_near.eye==camera.eye &&
           selected_near.geometry.sequence==81 && selected_near.index.keyframe_sequence==81 &&
           std::string(selected_near.package.data(),selected_near.package.size())==package.identity);
    run();
    const auto selected_backbone=p.take<ArchiveRefinementSource>(phong_refinement_source_pin);
    assert(selected_backbone.request.variant.quality==2 && selected_backbone.eye==panorama.eye && selected_backbone.room==2);
    run();
    const auto selected_slice=p.take<ArchiveRefinementSource>(phong_refinement_source_pin);
    assert(selected_slice.request.variant.quality==1 && selected_slice.eye==camera.eye);
    run();
    assert(p.outputs[phong_refinement_source_pin].empty());
    p.available[phong_mirror_pin]=p.available[mirror_wire]=true;
    run();
    std::filesystem::remove_all(home);
}

int main() {
    startup_and_backpressure();
    deferred_refinement_priority();
    auto row = std::unique_ptr<ITool>(make_video_switch());
    VideoSwitchConfig config{3,3,false,{0,3,3}};
    MemoryOutputArchive output;
    assert(config.serialize(output));
    MemoryInputArchive input(output.bytes);
    assert(row->deserialize(input));
    house_test::Ports p;
    constexpr int controls = 9, route = controls+6, still = controls+4;
    p.available[route] = p.available[still] = p.available[controls+8] = true;
    const auto demand = [&](bool player, bool head, bool map) {
        p.run(*row);
        auto handle = p.take<std::uint64_t>(route);
        PhongRouting r{};
        assert(nodus_tensor_read(handle,0,&r,sizeof(r)) == sizeof(r));
        nodus_tensor_destroy(handle);
        assert(r.present && r.sources == 3 && r.map_dvi && r.needs[0] == player &&
               r.needs[1] == head && r.needs[2] == map);
    };
    demand(true,false,false);
    p.run(*row);
    assert(p.outputs[route].empty());
    p.send(8,std::int64_t{2}); // TV selects studio but has no DVI cable
    p.run(*row);
    assert(p.outputs[route].empty());
    p.send(controls,std::uint8_t{1});
    p.available[route] = false;
    p.run(*row);
    p.available[route] = true;
    demand(true,true,false);
    p.send(controls,std::uint8_t{0});
    p.send(6,std::int64_t{2}); // HAL still takes player on a map window
    demand(true,false,true);
    // A map subscriber receives existing pixels but does not request feed 2.
    const std::uint64_t map_shape[]{1,1,4};
    const auto map_frame=nodus_tensor_create(NODUS_DTYPE_U8,3,map_shape);
    const std::array<std::uint8_t,4> map_pixel{7,17,27,255};
    assert(map_frame && nodus_tensor_write(map_frame,0,map_pixel.data(),map_pixel.size())==map_pixel.size());
    p.send(2,map_frame);
    p.run(*row);
    assert(p.outputs[route].empty());
    const auto map_copy=p.take<std::uint64_t>(controls+8);
    std::array<std::uint8_t,4> map_result{};
    assert(map_copy!=map_frame && nodus_tensor_read(map_copy,0,map_result.data(),map_result.size())==map_result.size());
    assert(map_result==map_pixel);
    nodus_tensor_destroy(map_copy);
    p.run(*row);
    assert(p.outputs[controls+8].empty());
    p.send(controls+3,std::int64_t{1});
    demand(true,true,true);
    assert(p.outputs[still].empty());
    const std::uint64_t shape[]{1,1,4};
    const auto frame = nodus_tensor_create(NODUS_DTYPE_U8,3,shape);
    assert(frame);
    p.available[controls+7]=true;
    p.send(1,frame);
    demand(true,false,true);
    assert((p.take<CameraFrames>(controls+7)==CameraFrames{0,1}));
    const auto copy = p.take<std::uint64_t>(still);
    assert(pixel_frame_valid(copy) && copy != frame);
    nodus_tensor_destroy(copy);
    p.send(7,std::int64_t{2});
    demand(true,true,true);
    p.send(7,std::int64_t{2});
    demand(true,false,true);
    p.send(6,std::int64_t{1}); // back to player
    const auto player=nodus_tensor_create(NODUS_DTYPE_U8,3,shape);
    assert(player);
    p.send(0,player);
    demand(true,false,false);
    assert(p.outputs[controls+7].empty()); // display blocked
    p.available[3]=true;
    p.run(*row);
    assert((p.take<CameraFrames>(controls+7)==CameraFrames{1,1}));
    nodus_tensor_destroy(p.take<std::uint64_t>(3));
    p.run(*row);
    assert(p.outputs[controls+7].empty());
}
