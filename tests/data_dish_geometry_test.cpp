#include "house/archive_render_input.h"
#include "house/data_dish.h"
#include "house/house_map.h"
#include "house/playback_signals.h"
#include "house/vcr_capture.h"
#include <cstdio>
#include <chrono>

using namespace studio::machines;
static_assert(sizeof(MapOrder)==120 && sizeof(studio::navigation::JourneyRequest)==24 &&
              sizeof(RemoteDecisionResult)==56 && sizeof(VcrReceipt)==32 &&
              sizeof(RecordedCameraPose)==64 && sizeof(PlaybackPresented)==104);

int main() {
    GeometryDataState state;
    const auto directory=std::filesystem::temp_directory_path()/
        ("nodus-geometry-archive-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    GeometryArchive archive;
    archive.configure(directory.generic_string());
    std::vector<std::vector<std::uint8_t>> packets;
    GeometryHeader first;
    first.flags=geometry_keyframe;first.sequence=9007199254740999ull;first.pose_count=2;first.vertex_count=20;
    GeometryPose one{},two{};one[0]=1;two[0]=2;
    std::vector<PoseChange> poses{{0,pose_replace,one},{1,pose_replace,two}};
    GeometrySlice mesh{{4,1,1},{1,2,3,4,5,6},1};
    const std::vector<const GeometrySlice*> slices{&mesh};
    auto token=geometry_tensor(first,poses,slices);
    GeometryHeader decoded;
    if(!token || !state.absorb(token,decoded))return 1;
    const auto append=[&](std::uint64_t packet,const GeometryHeader& h) {
        NodusTensorDesc desc{};
        if(nodus_tensor_describe(packet,&desc)!=NODUS_OK || !archive.append(packet,h))return false;
        packets.emplace_back(desc.total_bytes);
        return nodus_tensor_read(packet,0,packets.back().data(),packets.back().size())==std::int64_t(packets.back().size());
    };
    if(!append(token,decoded))return 9;
    nodus_tensor_destroy(token);
    GeometryHeader delta;
    delta.version=2;
    delta.sequence=first.sequence+1;delta.base_sequence=first.sequence;delta.pose_count=2;delta.vertex_count=20;
    two[0]=3;
    poses={{1,pose_replace,two}};
    mesh.header.revision=2;mesh.vertices[0]=17;
    const std::array<std::uint8_t,8> material{1,2,3,4,5,6,7,8};
    const std::array<std::uint8_t,4> light{9,10,11,12};
    const std::array<GeometryRenderInput,2> render{{{40,material},{33,light}}};
    token=geometry_tensor(delta,poses,slices,render);
    std::uint64_t prefix{};
    if(!token || state.absorb(token,decoded) || !state.absorb(token,decoded,&prefix) || decoded.version!=2)return 2;
    const auto transport=geometry_transport_prefix(token,prefix);
    const auto expected=sizeof(GeometryHeader)+poses.size()*sizeof(PoseChange)+sizeof(GeometrySliceHeader)+6*sizeof(float);
    if(!transport || prefix!=expected)return 16;
    GeometryHeader client=decoded;
    client.version=1;
    if(nodus_tensor_write(transport,0,&client,sizeof(client))!=sizeof(client))return 17;
    NodusTensorDesc transport_desc{};
    if(nodus_tensor_describe(transport,&transport_desc)!=NODUS_OK || transport_desc.total_bytes!=expected)return 18;
    nodus_tensor_destroy(transport);
    std::uint64_t count{};
    GeometryRenderInputHeader input{};
    std::array<std::uint8_t,8> payload{};
    auto offset=prefix;
    if(nodus_tensor_read(token,offset,&count,sizeof(count))!=sizeof(count) || count!=2)return 19;
    offset+=sizeof(count);
    if(nodus_tensor_read(token,offset,&input,sizeof(input))!=sizeof(input) || input.channel!=40 || input.bytes!=material.size())return 20;
    offset+=sizeof(input);
    if(nodus_tensor_read(token,offset,payload.data(),payload.size())!=sizeof(payload) || payload!=material)return 21;
    if(!append(token,decoded))return 10;
    nodus_tensor_destroy(token);
    delta.sequence=first.sequence+3;delta.base_sequence=first.sequence+2;
    token=geometry_tensor(delta,poses,slices);
    if(!token || state.absorb(token,decoded,&prefix))return 3;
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
    archive.configure(GeometryArchiveSettings{});
    std::ifstream file(directory/("geometry-"+std::to_string(first.sequence))/"packets.sgd",std::ios::binary);
    GeometryArchiveHeader archive_header{};
    if(!file.read(reinterpret_cast<char*>(&archive_header),sizeof(archive_header)) || archive_header.magic!=house::magic("SGAR") ||
       archive_header.version!=1 || archive_header.source_stream!=first.sequence)return 11;
    for(const auto& bytes:packets) {
        std::uint64_t size{};
        if(!file.read(reinterpret_cast<char*>(&size),sizeof(size)) || size!=bytes.size())return 12;
        std::vector<std::uint8_t> actual(size);
        if(!file.read(reinterpret_cast<char*>(actual.data()),actual.size()) || actual!=bytes)return 13;
    }
    if(file.peek()!=std::char_traits<char>::eof())return 14;
    file.close();
    const auto key=geometry_archive_index(directory,{first.sequence,first.sequence});
    const auto patch=geometry_archive_index(directory,{first.sequence,first.sequence+1});
    if(!key || key->packet_offset!=sizeof(GeometryArchiveHeader) || !patch || patch->keyframe_sequence!=first.sequence ||
       patch->packet_offset<=key->packet_offset || geometry_archive_index(directory,{first.sequence,first.sequence+2}))return 15;
    const auto original=geometry_archive_pose(directory,{first.sequence,first.sequence},1);
    const auto changed_pose=geometry_archive_pose(directory,{first.sequence,first.sequence+1},1);
    const auto held_pose=geometry_archive_pose(directory,{first.sequence,first.sequence+1},0);
    if(!original || (*original)[0]!=2.f || !changed_pose || *changed_pose!=two ||
       !held_pose || *held_pose!=one || geometry_archive_pose(directory,{first.sequence,first.sequence+1},2))return 24;
    const std::array<std::uint32_t,3> requested{1,0,1};
    const auto both=geometry_archive_poses(directory,{first.sequence,first.sequence+1},requested);
    if(!both || both->size()!=2 || both->at(0)!=one || both->at(1)!=two)return 25;
    const auto first_mesh=geometry_archive_mesh_headers(directory,{first.sequence,first.sequence});
    const auto final_mesh=geometry_archive_mesh_headers(directory,{first.sequence,first.sequence+1});
    if(!first_mesh || first_mesh->at(4).revision!=1 || !final_mesh || final_mesh->at(4).revision!=2 ||
       final_mesh->at(4).vertices!=1)return 26;
    const auto archived=geometry_archive_render_inputs(directory,{first.sequence,first.sequence+1});
    if(!archived || archived->size()!=2 || (*archived)[0].channel!=40 || (*archived)[1].channel!=33 ||
       geometry_archive_render_inputs(directory,{first.sequence,first.sequence}))return 22;
    file.open(directory/("geometry-"+std::to_string(first.sequence))/"packets.sgd",std::ios::binary);
    file.seekg(std::streamoff((*archived)[0].file_offset));
    std::array<std::uint8_t,8> archived_material{};
    if(!file.read(reinterpret_cast<char*>(archived_material.data()),archived_material.size()) || archived_material!=material)return 23;
    file.close();
    std::filesystem::remove_all(directory);
    // A declared directory records nothing until a row asks, also after a saved round trip.
    for(const bool record:{false,true}) {
        GeometryArchiveSettings written{directory.generic_string()},read;
        written.record=record;
        MemoryOutputArchive saved;
        if(!written.serialize(saved))return 27;
        MemoryInputArchive state_in(saved.bytes);
        if(!read.deserialize(state_in) || read.record!=record || read.directory!=written.directory)return 28;
        GeometryArchive opted;
        opted.configure(read);
        auto keyframe=state.keyframe(9);
        GeometryHeader header;
        if(!keyframe || nodus_tensor_read(keyframe,0,&header,sizeof(header))!=sizeof(header) || !opted.append(keyframe,header))return 29;
        nodus_tensor_destroy(keyframe);
        opted.configure(GeometryArchiveSettings{});
        if(std::filesystem::exists(directory)!=record)return 30;
    }
    std::filesystem::remove_all(directory);
    // A view kept from memory reads back whole, by the recorded readers, from one keyframe of its own.
    {
        const std::array<PoseChange,2> all{{{0,pose_replace,one},{1,pose_replace,one}}};
        const std::vector<std::uint8_t> table(100,7),picture(5000,9);
        const std::array<GeometryRenderInput,2> state{{{8,table},{render_view_channel,picture}}};
        GeometryHeader h;h.version=2;h.flags=geometry_keyframe;h.sequence=500;h.pose_count=2;h.vertex_count=20;
        GeometrySlice slice{{4,1,3},{1,2,3,4,5,6},1};
        const std::array<const GeometrySlice*,1> changed{&slice};
        GeometryHistory history;
        auto packet=geometry_tensor(h,all,changed,state);
        if(!history.absorb(packet))return 40;
        nodus_tensor_destroy(packet);
        auto two=one;two[13]=3.f;
        const std::array<PoseChange,1> moved{{{1,pose_replace,two}}};
        h.flags=0;h.base_sequence=500;h.sequence=501;slice.vertices[0]=8;
        packet=geometry_tensor(h,moved,changed);
        if(!history.absorb(packet) || history.absorb(packet))return 41;
        nodus_tensor_destroy(packet);
        const RecordedGeometryReference live{500,501};
        if(history.find({500,502}) || !history.ahead({500,502}) || !history.find({500,500}) ||
           (*history.find({500,500})->pose(1))!=one || history.find({500,500})->meshes.at(4)->vertices[0]!=1)return 42;
        GeometryKeeper keeper;
        keeper.configure(GeometryArchiveSettings{directory.generic_string()});
        if(!keeper.keep(history.find(live)))return 43;
        keeper.stop();
        const std::array<std::uint64_t,2> wanted{8,render_view_channel};
        const auto kept=recorded_geometry_snapshot(directory,GeometryKeeper::kept(live),wanted);
        if(!kept || *kept->pose(0)!=one || *kept->pose(1)!=two || kept->meshes.at(4)->vertices[0]!=8 ||
           !std::ranges::equal(kept->input(8),table) || !std::ranges::equal(kept->input(render_view_channel),picture))return 44;
        const auto sent=history.find(live)->tensor(true);
        const auto received=geometry_snapshot(sent,{},500);
        nodus_tensor_destroy(sent);
        if(!received || *received->pose(1)!=two || received->reference.source_stream!=500 ||
           !std::ranges::equal(received->input(8),table) || !received->input(render_view_channel).empty())return 45;
        std::filesystem::remove_all(directory);
    }
    std::puts("PASS native data-dish geometry: exact delta, rejected gap, complete periodic keyframe");
    return 0;
}
