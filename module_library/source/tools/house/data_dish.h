#pragma once
// The data dish publishes exact updates to the package's static geometry.
// A keyframe contains every pose and every currently modified mesh range.
#include "house/pose_change.h"
#include "house/pather_signals.h"
#include <algorithm>
#include <limits>
#include <map>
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
