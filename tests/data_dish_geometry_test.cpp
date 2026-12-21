#include "house/data_dish.h"
#include "house/house_map.h"
#include "house/playback_signals.h"
#include "house/vcr_capture.h"
#include <cstdio>

using namespace studio::machines;
static_assert(sizeof(MapOrder)==120 && sizeof(studio::navigation::JourneyRequest)==24 &&
              sizeof(RemoteDecisionResult)==56 && sizeof(VcrReceipt)==32 &&
              sizeof(RecordedCameraPose)==64 && sizeof(PlaybackPresented)==104);

int main() {
    GeometryDataState state;
    GeometryHeader first;
    first.flags=geometry_keyframe;first.sequence=1;first.pose_count=2;first.vertex_count=20;
    GeometryPose one{},two{};one[0]=1;two[0]=2;
    std::vector<PoseChange> poses{{0,pose_replace,one},{1,pose_replace,two}};
    GeometrySlice mesh{{4,1,1},{1,2,3,4,5,6},1};
    const std::vector<const GeometrySlice*> slices{&mesh};
    auto token=geometry_tensor(first,poses,slices);
    GeometryHeader decoded;
    if(!token || !state.absorb(token,decoded))return 1;
    nodus_tensor_destroy(token);
    GeometryHeader delta;
    delta.sequence=2;delta.base_sequence=1;delta.pose_count=2;delta.vertex_count=20;
    two[0]=3;
    poses={{1,pose_replace,two}};
    mesh.header.revision=2;mesh.vertices[0]=17;
    token=geometry_tensor(delta,poses,slices);
    if(!token || !state.absorb(token,decoded))return 2;
    nodus_tensor_destroy(token);
    delta.sequence=4;delta.base_sequence=3;
    token=geometry_tensor(delta,poses,slices);
    if(!token || state.absorb(token,decoded))return 3;
    nodus_tensor_destroy(token);
    // A periodic full keyframe contains both current poses and current sparse
    // vertex allocation. A rejected gap did not alter the authoritative state.
    token=state.keyframe(9);
    if(!token || nodus_tensor_read(token,0,&decoded,sizeof(decoded))!=sizeof(decoded) ||
       decoded.sequence!=9 || decoded.base_sequence || decoded.flags!=geometry_keyframe ||
       decoded.pose_changes!=2 || decoded.mesh_changes!=1 || decoded.vertex_count!=20)return 4;
    std::array<PoseChange,2> full{};
    GeometrySliceHeader changed{};
    std::array<float,6> data{};
    auto at=sizeof(decoded);
    if(nodus_tensor_read(token,at,full.data(),sizeof(full))!=sizeof(full))return 5;
    at+=sizeof(full);
    if(nodus_tensor_read(token,at,&changed,sizeof(changed))!=sizeof(changed))return 6;
    at+=sizeof(changed);
    if(nodus_tensor_read(token,at,data.data(),sizeof(data))!=sizeof(data))return 7;
    nodus_tensor_destroy(token);
    if(full[0].pose!=0 || full[0].matrix!=one || full[1].pose!=1 || full[1].matrix!=two ||
       changed.first!=4 || changed.vertices!=1 || changed.revision!=2 || data[0]!=17 || data[5]!=6)return 8;
    std::puts("PASS native data-dish geometry: exact delta, rejected gap, complete periodic keyframe");
    return 0;
}
