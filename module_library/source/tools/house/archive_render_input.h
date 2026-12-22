#pragma once
// Exact replay metadata from the native raster source archive. These lookups
// read only indexed record headers and the selected input range.
#include "archive_node.h"
#include "phong_view_packet.h"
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

// Channel 63 is the renderer's actual selected exposure metadata in the
// existing source trailer; it fits the existing archive replay input layout.
// The selected slot is recorded by the draw that actually chooses it.
inline constexpr std::uint64_t render_selected_exposure_channel=63;
enum class ArchivedExposureKind : std::uint32_t { traversal=1, arrival=2 };
struct ArchivedRenderExposure {
    std::uint64_t frame_order{}; // selected view order; zero for default/arrival without a paired view
    std::uint32_t view_slot{};
    ArchivedExposureKind kind{};
    double ev{};
    std::uint32_t preview{},reserved{};
};
static_assert(sizeof(ArchivedRenderExposure)==32);
inline bool valid_archived_render_exposure(const ArchivedRenderExposure& exposure) {
    const bool view=exposure.view_slot==1 || exposure.view_slot==std::uint32_t(phong_bake_feed+1);
    return std::isfinite(exposure.ev) && exposure.preview<=1 && !exposure.reserved &&
        (exposure.kind==ArchivedExposureKind::traversal?view && exposure.frame_order:
         exposure.kind==ArchivedExposureKind::arrival && (view || (!exposure.view_slot && !exposure.frame_order && exposure.ev==0.)));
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