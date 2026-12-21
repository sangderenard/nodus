#include "house/vcr_capture.h"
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
    for (int pin:{3,4,5,7,8,13}) pins.available[pin]=true;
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
    header.ticket=71;header.room=4;header.portal=9;
    const std::uint64_t bytes=sizeof(header);
    const auto plan=nodus_tensor_create(NODUS_DTYPE_U8,1,&bytes);
    assert(plan && nodus_tensor_write(plan,0,&header,sizeof(header))==sizeof(header));
    pins.send(12,plan);
    pins.run(*session);
    assert(pins.take<VcrOrder>(3).operation==VcrOperation::begin);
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
    manifest.close();
    std::filesystem::remove(root/"take-71"/"decision.json");
    std::filesystem::remove(root/"take-71");
    std::filesystem::remove(root);
}
