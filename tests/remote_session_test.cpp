#include "house/vcr_capture.h"
#include "house/walk_world.h"
#include "common/tensors/abstraction/tensor_abi.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house_row_test_ports.h"
#include <memory>
#include <filesystem>
#include <chrono>
#include <fstream>

using namespace studio::machines;
using namespace studio::navigation;
static_assert(sizeof(JourneyRequest)==24 && sizeof(Decisions)==1844);
static_assert(sizeof(JourneyTick)==24 && sizeof(JourneyResult)==56 && sizeof(VcrReceipt)==32);
static_assert(sizeof(RemoteDecisionResult)==56);

int main() {
    auto session=std::unique_ptr<ITool>(make_remote_session());
    const auto root=std::filesystem::temp_directory_path()/
        ("nodus-traversal-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root/"take-71");
    MemoryOutputArchive saved;
    assert(VcrSettings{root.generic_string()}.serialize(saved));
    MemoryInputArchive input(saved.bytes);
    assert(session->deserialize(input));
    house_test::Ports pins;
    pins.access.connected=[](void*,int pin)->int32_t{return pin!=14;};
    for (int pin:{3,4,5,7,8,13,17}) pins.available[pin]=true;
    pins.send(11,JourneyRequest{72,4,10});
    pins.send(0,JourneyRequest{71,4,9});
    pins.run(*session);
    assert(pins.take<JourneyRequest>(4).ticket==71);
    assert(pins.inputs[11].size()==1 && pins.outputs[3].empty());
    // An arbitrarily delayed search must never arm the recorder prematurely.
    pins.send(6,1.);
    pins.run(*session);
    assert(pins.outputs[3].empty());
    JourneyHeader header{};
    header.ticket=71;header.room=4;header.portal=9;header.action=JourneyAction::approach_portal;header.count=1;
    header.departure_eye={1.,2.,3.};
    const std::uint64_t bytes=sizeof(header)+sizeof(std::array<double,3>);
    const auto plan=nodus_tensor_create(NODUS_DTYPE_U8,1,&bytes);
    assert(plan && nodus_tensor_write(plan,0,&header,sizeof(header))==sizeof(header));
    pins.send(12,plan);
    pins.run(*session);
    const auto begin=pins.take<VcrOrder>(3);
    assert(begin.operation==VcrOperation::begin && begin.camera.panoramic && begin.camera.eye==header.departure_eye);
    assert(pins.outputs[4].empty());
    pins.send(1,VcrReceipt{71,0,0,0,VcrOperation::begin,1});
    pins.run(*session);
    assert(pins.take<std::uint64_t>(13)==plan);
    nodus_tensor_destroy(plan);
    pins.send(6,1.);
    pins.run(*session);
    assert(pins.outputs[7].empty());
    pins.send(1,VcrReceipt{71,1,640,360,VcrOperation::frame,1});
    pins.send(6,124.04);  // a long render delay must not change the recorded step
    pins.run(*session);
    const auto tick=pins.take<JourneyTick>(7);
    assert(tick.ticket==71 && tick.seconds==recorded_frame_seconds && tick.cancel==0);
    pins.send(6,1.08);
    pins.run(*session);
    assert(pins.outputs[7].empty());
    pins.send(2,JourneyResult{71,4,9,1,JourneyAction::approach_portal,{1.,2.,3.},5});
    pins.run(*session);
    assert(pins.take<VcrOrder>(3).operation==VcrOperation::finish);
    const auto panorama=pins.take<PanoramaRequest>(8);
    assert(panorama.ticket==71 && panorama.room==5 && panorama.eye[1]==2.);
    pins.send(1,VcrReceipt{71,2,640,360,VcrOperation::frame,1});
    pins.run(*session);
    assert(pins.outputs[5].empty());
    pins.send(1,VcrReceipt{71,2,640,360,VcrOperation::finish,1});
    pins.run(*session);
    assert(pins.outputs[5].empty());
    pins.send(9,PanoramaReceipt{71,1});
    pins.run(*session);
    const auto result=pins.take<RemoteDecisionResult>(5);
    assert(result.journey.ticket==71 && result.journey.status==1 &&
           result.recording.frames==2 && result.recording.status==1);
    std::ifstream manifest(root/"take-71"/"decision.json");
    const std::string metadata((std::istreambuf_iterator<char>(manifest)),{});
    assert(metadata.find("\"request_room\":4")!=std::string::npos);
    assert(metadata.find("\"frames\":2")!=std::string::npos);
    pins.run(*session);
    assert(pins.take<JourneyRequest>(4).ticket==72);
    header.ticket=72;header.portal=10;
    const auto background_plan=nodus_tensor_create(NODUS_DTYPE_U8,1,&bytes);
    assert(background_plan && nodus_tensor_write(background_plan,0,&header,sizeof(header))==sizeof(header));
    pins.send(12,background_plan);
    pins.run(*session);
    assert(pins.take<VcrOrder>(3).ticket==72);
    pins.send(1,VcrReceipt{72,0,0,0,VcrOperation::begin,1});
    pins.run(*session);
    assert(pins.take<std::uint64_t>(13)==background_plan);
    nodus_tensor_destroy(background_plan);
    pins.send(0,JourneyRequest{73,4,9});
    pins.send(1,VcrReceipt{72,1,640,360,VcrOperation::frame,1});pins.send(6,1.);
    pins.run(*session);
    assert(pins.take<JourneyTick>(7).cancel==1);
    pins.send(2,JourneyResult{72,4,10,0,JourneyAction::cancelled,{1.,2.,3.},4});
    pins.run(*session);
    assert(pins.take<VcrOrder>(3).operation==VcrOperation::finish);
    pins.send(1,VcrReceipt{72,1,640,360,VcrOperation::finish,0});
    pins.run(*session);
    assert(pins.take<RemoteDecisionResult>(5).journey.action==JourneyAction::cancelled);
    pins.run(*session);
    assert(pins.take<JourneyRequest>(4).ticket==73);
    // A connected bake lane receives the ordinary relocation order before
    // the route request. It is separate from any local player's controls.
    auto independent=std::unique_ptr<ITool>(make_remote_session());
    house_test::Ports bake;
    for (int pin:{3,4,5,7,8,13,14,17}) bake.available[pin]=true;
    bake.send(11,JourneyRequest{82,4,10});
    bake.send(0,JourneyRequest{81,4,9});
    bake.run(*independent);
    const auto move=bake.take<studio::WalkOrder>(14);
    assert(move.ticket==81 && move.command.operation==studio::WalkOperation::reset);
    assert(bake.outputs[4].empty() && bake.inputs[11].size()==1);
    bake.send(15,studio::WalkReceipt{81,0});
    bake.run(*independent);
    assert(bake.take<JourneyRequest>(4).ticket==81);
    // A physical blockage requests another ordinary PATHER plan from the
    // stopped actor, within the same lossless recording and ticket.
    auto retry_session=std::unique_ptr<ITool>(make_remote_session());
    house_test::Ports retry;
    retry.access.connected=[](void*,int pin)->int32_t{return pin!=14;};
    for(int pin:{3,4,5,7,8,13,17})retry.available[pin]=true;
    retry.send(0,JourneyRequest{91,4,9});retry.run(*retry_session);
    assert(retry.take<JourneyRequest>(4).ticket==91);
    header.ticket=91;header.portal=9;
    const auto first_plan=nodus_tensor_create(NODUS_DTYPE_U8,1,&bytes);
    assert(first_plan&&nodus_tensor_write(first_plan,0,&header,sizeof(header))==sizeof(header));
    retry.send(12,first_plan);retry.run(*retry_session);
    assert(retry.take<VcrOrder>(3).operation==VcrOperation::begin);
    retry.send(1,VcrReceipt{91,0,0,0,VcrOperation::begin,1});retry.run(*retry_session);
    assert(retry.take<std::uint64_t>(13)==first_plan);nodus_tensor_destroy(first_plan);
    retry.send(1,VcrReceipt{91,1,640,320,VcrOperation::frame,1});retry.send(6,1.);
    retry.run(*retry_session);assert(retry.take<JourneyTick>(7).ticket==91);
    retry.send(2,JourneyResult{91,4,9,0,JourneyAction::approach_portal,{1.1,2.,3.},4});retry.run(*retry_session);
    assert(retry.outputs[3].empty()&&retry.outputs[5].empty());
    retry.run(*retry_session);assert(retry.take<JourneyRequest>(4).ticket==91);
    header.departure_eye={1.1,2.,3.};
    const auto replacement=nodus_tensor_create(NODUS_DTYPE_U8,1,&bytes);
    assert(replacement&&nodus_tensor_write(replacement,0,&header,sizeof(header))==sizeof(header));
    retry.send(12,replacement);retry.run(*retry_session);
    assert(retry.take<std::uint64_t>(13)==replacement);nodus_tensor_destroy(replacement);
    assert(retry.outputs[3].empty());
    retry.send(6,1.04);retry.run(*retry_session);
    assert(retry.take<JourneyTick>(7).seconds==recorded_frame_seconds);
    retry.send(2,JourneyResult{91,4,9,1,JourneyAction::approach_portal,{1.2,2.,3.},5});retry.run(*retry_session);
    assert(retry.take<VcrOrder>(3).operation==VcrOperation::finish);
    assert(retry.take<PanoramaRequest>(8).room==5);
    auto stationary=std::unique_ptr<ITool>(make_remote_session());MemoryInputArchive stationary_input(saved.bytes);assert(stationary->deserialize(stationary_input));
    house_test::Ports stationary_pins;stationary_pins.available[5]=stationary_pins.available[8]=true;
    const PanoramaRequest returned{92,{15.71,4.644,-3.78},20,1024,512,1};
    std::filesystem::create_directories(root/"take-92");
    stationary_pins.send(18,RecordedModeAnchor{returned,{0.,0.,1.}});stationary_pins.run(*stationary);
    const auto accepted=stationary_pins.take<PanoramaRequest>(8);assert(accepted.eye==returned.eye&&accepted.standalone==1&&accepted.room==20);
    assert(stationary_pins.outputs[3].empty()&&stationary_pins.outputs[4].empty()&&stationary_pins.outputs[5].empty());
    stationary_pins.send(9,PanoramaReceipt{92,1});stationary_pins.run(*stationary);
    const auto settled=stationary_pins.take<RemoteDecisionResult>(5);assert(settled.recording.frames==0&&settled.recording.status&&settled.recording.width==1024&&settled.journey.action==JourneyAction::stationary_node);
    assert(std::filesystem::exists(root/"take-92"/"decision.json"));
    std::filesystem::remove(root/"take-92"/"decision.json");std::filesystem::remove(root/"take-92");
    // A place waits for the journeys, goes to the raster alone, and answers its own row only.
    auto placing=std::unique_ptr<ITool>(make_remote_session());MemoryInputArchive placing_input(saved.bytes);assert(placing->deserialize(placing_input));
    house_test::Ports place_pins;for(int pin:{4,5,8,13,17,20})place_pins.available[pin]=true;
    place_pins.access.connected=[](void*,int pin)->int32_t{return pin!=14;};
    const PanoramaRequest place{3101,{1.,2.,3.},4,2048,1024,panorama_place};
    place_pins.send(19,place);place_pins.send(11,JourneyRequest{93,4,9});place_pins.run(*placing);
    assert(place_pins.take<JourneyRequest>(4).ticket==93&&place_pins.outputs[8].empty()&&place_pins.inputs[19].size()==1);
    placing=std::unique_ptr<ITool>(make_remote_session());MemoryInputArchive again_input(saved.bytes);assert(placing->deserialize(again_input));
    place_pins.run(*placing);
    const auto drawn=place_pins.take<PanoramaRequest>(8);assert(drawn.ticket==3101&&drawn.standalone==panorama_place&&drawn.width==2048&&drawn.eye==place.eye);
    place_pins.send(0,JourneyRequest{94,4,9});place_pins.send(9,PanoramaReceipt{3101,1});place_pins.run(*placing);
    const auto kept=place_pins.take<PanoramaReceipt>(20);assert(kept.ticket==3101&&kept.status==1&&place_pins.outputs[5].empty());
    place_pins.run(*placing);assert(place_pins.take<JourneyRequest>(4).ticket==94);
    assert(!std::filesystem::exists(root/"take-3101"));
    placing=std::unique_ptr<ITool>(make_remote_session());
    MemoryInputArchive deferred_input(saved.bytes);
    assert(placing->deserialize(deferred_input));
    auto deferred=place;
    deferred.standalone=panorama_timed_place|(panorama_bake_background<<4);
    place_pins.send(19,deferred);
    place_pins.run(*placing);
    assert(place_pins.take<PanoramaRequest>(8).standalone==deferred.standalone);
    place_pins.send(0,JourneyRequest{95,4,9});
    place_pins.send(21,PanoramaReceipt{deferred.ticket,0});
    place_pins.run(*placing);
    assert(place_pins.take<PanoramaReceipt>(20).status==0);
    place_pins.run(*placing);
    assert(place_pins.take<JourneyRequest>(4).ticket==95);
    manifest.close();
    std::filesystem::remove(root/"take-71"/"decision.json");
    std::filesystem::remove(root/"take-71");
    std::filesystem::remove(root);
}
