#pragma once
// The data dish publishes exact updates to the package's static geometry.
// A keyframe contains every pose and every currently modified mesh range.
#include "house/pose_change.h"
#include "house/pather_signals.h"
#include "house/row_settings.h"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>

namespace studio::machines {
inline constexpr int raster_data_geometry_pin=navigation::raster_signs+3;
inline constexpr int raster_data_bake_camera_pin=navigation::raster_signs+4;
inline constexpr std::uint32_t geometry_magic=0x31444753; // SGD1, little-endian
inline constexpr std::uint32_t geometry_keyframe=1;
struct GeometryHeader {
    std::uint32_t magic=geometry_magic, version=1, flags{}, pose_count{};
    std::uint64_t sequence{}, base_sequence{}, vertex_count{};
    std::uint32_t pose_changes{}, mesh_changes{};
};
struct GeometrySliceHeader {
    std::uint32_t first{}, vertices{};
    std::uint64_t revision{};
};
static_assert(sizeof(GeometryHeader)==48 && sizeof(GeometrySliceHeader)==16);
// Append the original producer packets before the data dish translates their
// sequence for a joining browser. Only changed ranges and producer keyframes
// enter this archive; the package remains the source of the static mesh.
struct GeometryArchiveHeader {
    std::uint32_t magic{house::magic("SGAR")}, version{1};
    std::uint64_t source_stream{};
};
struct RecordedGeometryReference { std::uint64_t source_stream{}, sequence{}; };
static_assert(sizeof(RecordedGeometryReference)==16);
static_assert(sizeof(GeometryArchiveHeader)==16);
struct GeometryArchiveIndex {
    std::uint64_t sequence{}, packet_offset{}, keyframe_sequence{};
};
static_assert(sizeof(GeometryArchiveIndex)==24);
struct GeometryArchiveSettings {
    std::string directory;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("GDAR"),1) && w(directory).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        return house::open_settings(r,house::magic("GDAR"),1) && r(directory).ok;
    }
};
class GeometryArchive {
public:
    void configure(const std::string& directory) {
        if(file_.is_open())file_.close();
        if(index_.is_open())index_.close();
        directory_=directory;
        sequence_=keyframe_=0;
    }
    bool append(std::uint64_t token,const GeometryHeader& h) {
        if(directory_.empty())return true;
        if(!sequence_) {
            if(h.flags!=geometry_keyframe || !h.sequence)return false;
            std::error_code error;
            const auto parent=std::filesystem::u8path(directory_);
            std::filesystem::create_directories(parent,error);
            const auto stream=parent/("geometry-"+std::to_string(h.sequence));
            // Never overwrite an earlier source stream, even if a producer
            // has unexpectedly repeated its initial sequence.
            if(error || !std::filesystem::create_directory(stream,error) || error)return false;
            file_.open(stream/"packets.sgd",std::ios::binary);
            index_.open(stream/"packets.index",std::ios::binary);
            const GeometryArchiveHeader header{house::magic("SGAR"),1,h.sequence};
            file_.write(reinterpret_cast<const char*>(&header),sizeof(header));
            index_.write(reinterpret_cast<const char*>(&header),sizeof(header));
        } else if(h.sequence!=sequence_+1 || (h.flags!=geometry_keyframe && h.base_sequence!=sequence_))return false;
        NodusTensorDesc desc{};
        if(!file_ || !index_ || nodus_tensor_describe(token,&desc)!=NODUS_OK || desc.dtype!=NODUS_DTYPE_U8 || desc.rank!=1 ||
            desc.total_bytes<sizeof(GeometryHeader))return false;
        const auto offset=file_.tellp();
        if(offset<0)return false;
        const auto bytes=desc.total_bytes;
        file_.write(reinterpret_cast<const char*>(&bytes),sizeof(bytes));
        std::array<std::uint8_t,64*1024> block{};
        for(std::uint64_t at=0;at<bytes;) {
            const auto n=std::min<std::uint64_t>(block.size(),bytes-at);
            if(nodus_tensor_read(token,at,block.data(),n)!=std::int64_t(n))return false;
            file_.write(reinterpret_cast<const char*>(block.data()),std::streamsize(n));
            if(!file_)return false;
            at+=n;
        }
        file_.flush();
        if(!file_)return false;
        if(h.flags==geometry_keyframe)keyframe_=h.sequence;
        const GeometryArchiveIndex entry{h.sequence,std::uint64_t(offset),keyframe_};
        index_.write(reinterpret_cast<const char*>(&entry),sizeof(entry));
        index_.flush();
        if(!index_)return false;
        sequence_=h.sequence;
        return true;
    }
private:
    std::string directory_;
    std::ofstream file_;
    std::ofstream index_;
    std::uint64_t sequence_{},keyframe_{};
};

// A native reader can seek directly to the committed source packet and its
// preceding producer keyframe. No geometry state is reconstructed here.
inline std::optional<GeometryArchiveIndex> geometry_archive_index(const std::filesystem::path& directory,
                                                                 RecordedGeometryReference reference) {
    if(!reference.source_stream || reference.sequence<reference.source_stream)return {};
    const auto stream=directory/("geometry-"+std::to_string(reference.source_stream));
    std::ifstream index(stream/"packets.index",std::ios::binary|std::ios::ate);
    const auto bytes=index.tellg();
    if(bytes<std::streamoff(sizeof(GeometryArchiveHeader)))return {};
    const auto count=std::uint64_t(bytes-std::streamoff(sizeof(GeometryArchiveHeader)))/sizeof(GeometryArchiveIndex);
    const auto ordinal=reference.sequence-reference.source_stream;
    if(ordinal>=count)return {};
    index.seekg(0);
    GeometryArchiveHeader header{};
    if(!index.read(reinterpret_cast<char*>(&header),sizeof(header)) || header.magic!=house::magic("SGAR") ||
       header.version!=1 || header.source_stream!=reference.source_stream)return {};
    index.seekg(std::streamoff(sizeof(header)+ordinal*sizeof(GeometryArchiveIndex)));
    GeometryArchiveIndex entry{};
    if(!index.read(reinterpret_cast<char*>(&entry),sizeof(entry)) || entry.sequence!=reference.sequence ||
       entry.keyframe_sequence<reference.source_stream || entry.keyframe_sequence>entry.sequence)return {};
    std::ifstream packet(stream/"packets.sgd",std::ios::binary|std::ios::ate);
    const auto packet_bytes=packet.tellg();
    if(packet_bytes<std::streamoff(sizeof(GeometryArchiveHeader)) || entry.packet_offset<sizeof(GeometryArchiveHeader) ||
       entry.packet_offset>std::uint64_t(packet_bytes) || std::uint64_t(packet_bytes)-entry.packet_offset<sizeof(std::uint64_t)+sizeof(GeometryHeader))return {};
    packet.seekg(0);
    GeometryArchiveHeader source{};
    if(!packet.read(reinterpret_cast<char*>(&source),sizeof(source)) || source.magic!=header.magic ||
       source.version!=header.version || source.source_stream!=header.source_stream)return {};
    packet.seekg(std::streamoff(entry.packet_offset));
    std::uint64_t packet_size{};
    GeometryHeader geometry{};
    if(!packet.read(reinterpret_cast<char*>(&packet_size),sizeof(packet_size)) || packet_size<sizeof(geometry) ||
       packet_size>std::uint64_t(packet_bytes)-entry.packet_offset-sizeof(packet_size) ||
       !packet.read(reinterpret_cast<char*>(&geometry),sizeof(geometry)) || geometry.magic!=geometry_magic ||
       geometry.version!=1 || geometry.sequence!=entry.sequence)return {};
    return entry;
}
struct GeometrySlice {
    GeometrySliceHeader header;
    std::vector<float> vertices;
    std::uint64_t order{};
};
using GeometryMeshes=std::map<std::uint32_t,GeometrySlice>;
using GeometryPose=std::array<float,16>;

// The tensor is written by range directly. No full static geometry copy is
// needed to pack a changed allocation.
inline std::uint64_t geometry_tensor(GeometryHeader header,std::span<const PoseChange> poses,
                                    std::span<const GeometrySlice* const> meshes) {
    if(poses.size()>UINT32_MAX || meshes.size()>UINT32_MAX) return 0;
    header.pose_changes=static_cast<std::uint32_t>(poses.size());
    header.mesh_changes=static_cast<std::uint32_t>(meshes.size());
    std::uint64_t n=sizeof(header)+poses.size_bytes();
    for(const auto* mesh:meshes) {
        if(!mesh || mesh->vertices.size()!=std::uint64_t(mesh->header.vertices)*6 ||
           n>UINT64_MAX-sizeof(GeometrySliceHeader)-mesh->vertices.size()*sizeof(float)) return 0;
        n+=sizeof(GeometrySliceHeader)+mesh->vertices.size()*sizeof(float);
    }
    const std::uint64_t shape[]{n};
    const auto tensor=nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
    if(!tensor)return 0;
    std::uint64_t at=0;
    auto write=[&](const void* data,std::size_t bytes){
        if(!bytes)return true;
        if(nodus_tensor_write(tensor,at,data,bytes)!=std::int64_t(bytes))return false;
        at+=bytes;return true;
    };
    bool ok=write(&header,sizeof(header))&&write(poses.data(),poses.size_bytes());
    for(const auto* mesh:meshes) if(ok)
        ok=write(&mesh->header,sizeof(mesh->header))&&write(mesh->vertices.data(),mesh->vertices.size()*sizeof(float));
    if(!ok){nodus_tensor_destroy(tensor);return 0;}
    return tensor;
}
inline std::vector<const GeometrySlice*> ordered_meshes(const GeometryMeshes& meshes) {
    std::vector<const GeometrySlice*> result;
    for(const auto& [first,mesh]:meshes){(void)first;result.push_back(&mesh);}
    std::sort(result.begin(),result.end(),[](const auto* a,const auto* b){return a->order<b->order;});
    return result;
}

// The data terminal owns the faithfully received current state so it can
// issue a periodic keyframe even when the producer has not changed anything.
class GeometryDataState {
public:
    bool absorb(std::uint64_t token,GeometryHeader& h) {
        NodusTensorDesc desc{};
        if(!token || nodus_tensor_describe(token,&desc)!=NODUS_OK || desc.dtype!=NODUS_DTYPE_U8 ||
           desc.rank!=1 || desc.total_bytes<sizeof(h) ||
           nodus_tensor_read(token,0,&h,sizeof(h))!=sizeof(h))return false;
        const bool key=h.flags==geometry_keyframe;
        if(h.magic!=geometry_magic || h.version!=1 || (h.flags && !key) || !h.sequence || (key && sequence_ && h.sequence<=sequence_) ||
           !h.pose_count || h.pose_count>(1u<<24) || h.mesh_changes>desc.total_bytes/sizeof(GeometrySliceHeader) || h.pose_changes>h.pose_count || (key && (h.pose_changes!=h.pose_count || h.base_sequence)) ||
           (!key && (h.base_sequence!=sequence_ || h.sequence!=sequence_+1 ||
                     h.pose_count!=poses_.size() || h.vertex_count!=vertices_)))return false;
        std::uint64_t at=sizeof(h);
        const auto read=[&](void* into,std::size_t bytes){
            if(at>desc.total_bytes || bytes>desc.total_bytes-at)return false;
            if(bytes && nodus_tensor_read(token,at,into,bytes)!=std::int64_t(bytes))return false;
            at+=bytes;return true;
        };
        std::vector<PoseChange> changes(h.pose_changes);
        if(!read(changes.data(),changes.size()*sizeof(PoseChange)))return false;
        std::vector<bool> seen(h.pose_count);
        for(const auto& change:changes) {
            if(change.pose>=h.pose_count || change.mode!=pose_replace || seen[change.pose])return false;
            seen[change.pose]=true;
        }
        std::vector<GeometrySlice> slices;
        slices.reserve(h.mesh_changes);
        for(std::uint32_t i=0;i<h.mesh_changes;++i){
            GeometrySlice slice;
            if(!read(&slice.header,sizeof(slice.header)) ||
               slice.header.first>h.vertex_count || slice.header.vertices>h.vertex_count-slice.header.first)return false;
            const auto count=std::uint64_t(slice.header.vertices)*6;
            if(count>std::numeric_limits<std::size_t>::max()/sizeof(float) ||
               count*sizeof(float)>desc.total_bytes-at)return false;
            slice.vertices.resize(static_cast<std::size_t>(count));
            if(!read(slice.vertices.data(),slice.vertices.size()*sizeof(float)))return false;
            slices.push_back(std::move(slice));
        }
        if(at!=desc.total_bytes)return false;
        if(key){poses_.assign(h.pose_count,{});meshes_.clear();}
        for(const auto& change:changes)poses_[change.pose]=change.matrix;
        for(auto& slice:slices){slice.order=++order_;meshes_[slice.header.first]=std::move(slice);}
        vertices_=h.vertex_count;sequence_=h.sequence;
        return true;
    }
    std::uint64_t keyframe(std::uint64_t sequence) const {
        if(poses_.empty())return 0;
        std::vector<PoseChange> changes;
        changes.reserve(poses_.size());
        for(std::uint32_t i=0;i<poses_.size();++i)changes.push_back({i,pose_replace,poses_[i]});
        const auto meshes=ordered_meshes(meshes_);
        GeometryHeader h;
        h.flags=geometry_keyframe;h.sequence=sequence;h.pose_count=static_cast<std::uint32_t>(poses_.size());
        h.vertex_count=vertices_;
        return geometry_tensor(h,changes,meshes);
    }
    bool present()const{return sequence_!=0;}
private:
    std::uint64_t sequence_{},vertices_{},order_{};
    std::vector<GeometryPose> poses_;
    GeometryMeshes meshes_;
};
}  // namespace studio::machines
