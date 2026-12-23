#pragma once
// Exact replay metadata from the native raster source archive. These lookups
// read only indexed record headers and the selected input range.
#include "archive_node.h"
#include "archived_render_exposure.h"
#include "geometry_snapshot.h"
#include <type_traits>

namespace studio::machines {
struct ArchiveInputLocation {
    RecordedGeometryReference reference{};
    GeometryArchivedInputRange range{};
};
inline std::optional<ArchiveInputLocation> geometry_archive_latest_input(
    const std::filesystem::path& log,RecordedGeometryReference reference,std::uint64_t channel) {
    const auto selected=geometry_archive_index(log,reference);
    if(!selected)return {};
    for(auto sequence=reference.sequence;;--sequence) {
        const RecordedGeometryReference packet{reference.source_stream,sequence};
        const auto index=geometry_archive_index(log,packet);
        if(!index || index->keyframe_sequence!=selected->keyframe_sequence)return {};
        const auto ranges=geometry_archive_render_inputs(log,packet);
        if(!ranges)return {};
        const auto found=std::ranges::find_if(*ranges,[&](const auto& range){return range.channel==channel;});
        // An explicit empty range supersedes an earlier value. Never read
        // through to an old sample when the source says it is absent.
        if(found!=ranges->end())return ArchiveInputLocation{packet,*found};
        if(sequence==selected->keyframe_sequence)return {};
    }
}
template<class T> std::optional<T> geometry_archive_exact_input(const std::filesystem::path& log,
    RecordedGeometryReference reference,std::uint64_t channel) {
    static_assert(std::is_trivially_copyable_v<T>);
    const auto location=geometry_archive_latest_input(log,reference,channel);
    if(!location || location->range.bytes!=sizeof(T))return {};
    const auto path=log/("geometry-"+std::to_string(location->reference.source_stream))/"packets.sgd";
    std::ifstream file(path,std::ios::binary);
    file.seekg(std::streamoff(location->range.file_offset));
    T value{};
    if(!file.read(reinterpret_cast<char*>(&value),sizeof(value)))return {};
    return value;
}

// The snapshot at a recorded reference: a kept view's own keyframe, or the optional packet log walked back to one.
// Poses and changed ranges are complete; of the inputs only the named channels are read.
inline GeometrySnapshotPtr recorded_geometry_snapshot(const std::filesystem::path& log,RecordedGeometryReference reference,
                                                      std::span<const std::uint64_t> channels) {
    const auto index=geometry_archive_index(log,reference);
    if(!index)return {};
    std::ifstream file(log/("geometry-"+std::to_string(reference.source_stream))/"packets.sgd",std::ios::binary);
    GeometryHeader h;
    file.seekg(std::streamoff(index->packet_offset+sizeof(std::uint64_t)));
    if(!file.read(reinterpret_cast<char*>(&h),sizeof(h)) || !h.pose_count || h.pose_count>(1u<<24))return {};
    auto next=std::make_shared<GeometrySnapshot>();
    next->reference=reference;next->pose_count=h.pose_count;next->vertices=h.vertex_count;
    std::vector<std::uint32_t> all(h.pose_count);
    for(std::uint32_t i=0;i<h.pose_count;++i)all[i]=i;
    const auto poses=geometry_archive_poses(log,reference,all);
    std::vector<ArchivedGeometryMeshRange> ranges;
    if(!poses || !geometry_archive_mesh_headers(log,reference,nullptr,&ranges))return {};
    std::vector<std::shared_ptr<GeometrySnapshot::Poses>> blocks((h.pose_count+GeometrySnapshot::block-1)/GeometrySnapshot::block);
    for(auto& block:blocks)block=std::make_shared<GeometrySnapshot::Poses>();
    for(const auto& [pose,matrix]:*poses)(*blocks[pose/GeometrySnapshot::block])[pose%GeometrySnapshot::block]=matrix;
    next->poses.assign(blocks.begin(),blocks.end());
    std::map<std::uint32_t,const ArchivedGeometryMeshRange*> last;
    for(const auto& range:ranges)last[range.header.first]=&range;
    for(const auto& range:ranges) {
        if(last[range.header.first]!=&range)continue;
        auto slice=std::make_shared<GeometrySlice>();
        slice->header=range.header;slice->order=++next->order;slice->vertices.resize(std::size_t(range.header.vertices)*6);
        file.clear();file.seekg(std::streamoff(range.file_offset));
        if(!slice->vertices.empty() &&
           !file.read(reinterpret_cast<char*>(slice->vertices.data()),std::streamsize(slice->vertices.size()*sizeof(float))))return {};
        next->meshes[range.header.first]=std::move(slice);
    }
    for(const auto channel:channels) {
        const auto location=geometry_archive_latest_input(log,reference,channel);
        if(!location || location->range.bytes>(64ull<<20))continue;
        auto bytes=std::make_shared<GeometrySnapshot::Bytes>(std::size_t(location->range.bytes));
        file.clear();file.seekg(std::streamoff(location->range.file_offset));
        if(!bytes->empty() && !file.read(reinterpret_cast<char*>(bytes->data()),std::streamsize(bytes->size())))return {};
        next->inputs[channel]=std::move(bytes);
    }
    return next;
}

inline std::optional<ArchivedRenderExposure> archived_refinement_exposure(
    const std::filesystem::path& archive,const ArchiveRefinementRequest& request) {
    // Variant zero preserves the exact exposure chosen for the native draw.
    // Other exposure permutations need an actual declared native exposure plan.
    if(request.variant.exposure_variant)return {};
    const auto source=archived_node(archive,request.variant.node);
    if(!source || !source->geometry || !source->geometry_index)return {};
    const auto exposure=geometry_archive_exact_input<ArchivedRenderExposure>(
        archive.parent_path()/"geometry-log",*source->geometry,render_selected_exposure_channel);
    if(!exposure || !valid_archived_render_exposure(*exposure))return {};
    const bool arrival=request.variant.node.frame_ordinal==playback_panorama_frame;
    if(arrival) {
        if(exposure->kind!=ArchivedExposureKind::arrival)return {};
    } else if(exposure->kind!=ArchivedExposureKind::traversal || !source->camera ||
              exposure->frame_order!=source->camera->frame_order)return {};
    return exposure;
}
}