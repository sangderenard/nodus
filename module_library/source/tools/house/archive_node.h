#pragma once
// Ordinary panorama nodes and each time slice of a recorded traversal use
// the same native archive reference. Resolve only from trusted VCR records;
// older color-only takes remain navigable but have no refinement baseline.
#include "playback_signals.h"
#include "vcr_capture.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <optional>

namespace studio::machines {
struct ArchiveNodeSource {
    ArchiveNodeReference reference{};
    std::array<double,3> eye{};
    int room{-1};                         // known for an arrival; slice room is PATHER's to resolve
    std::optional<RecordedCameraPose> camera;
    std::optional<RecordedSky> environment;
    std::optional<RecordedGeometryReference> geometry;
    std::optional<GeometryArchiveIndex> geometry_index;  // present only when the source packet has actually been archived
};

namespace archive_node_detail {
template<class T> bool finite(const T& vector) {
    return std::ranges::all_of(vector,[](double value){return std::isfinite(value);});
}
inline bool valid(const RecordedSky& environment) {
    std::array<double,27> values{};
    std::memcpy(values.data(),&environment.sky,sizeof(environment.sky));
    return environment.sky.revision>0. && finite(values) && std::isfinite(environment.sky_texture_revision) &&
        std::isfinite(environment.cloud_texture_revision);
}
inline bool valid(const RecordedGeometryReference& geometry) {
    return geometry.source_stream && geometry.sequence>=geometry.source_stream;
}

inline std::optional<RecordedCameraFrame> camera(const std::filesystem::path& take,std::uint64_t ticket,std::uint64_t ordinal) {
    std::ifstream file(take/"camera.frames",std::ios::binary|std::ios::ate);
    const auto bytes=file.tellg();
    if(bytes<std::streamoff(sizeof(RecordedCameraHeader)))return {};
    const auto records=std::uint64_t(bytes-std::streamoff(sizeof(RecordedCameraHeader)));
    if(records%sizeof(RecordedCameraFrame) || ordinal>=records/sizeof(RecordedCameraFrame))return {};
    file.seekg(0);
    RecordedCameraHeader header{};
    if(!file.read(reinterpret_cast<char*>(&header),sizeof(header)) || header.magic!=house::magic("VCPF") ||
       header.version!=1 || header.ticket!=ticket)return {};
    file.seekg(std::streamoff(sizeof(header)+ordinal*sizeof(RecordedCameraFrame)));
    RecordedCameraFrame record{};
    if(!file.read(reinterpret_cast<char*>(&record),sizeof(record)) || record.ordinal!=ordinal || !record.camera.frame_order ||
       record.camera.reserved || record.camera.panoramic>1 || !finite(record.camera.eye) || !finite(record.camera.direction))return {};
    double norm=0.;
    for(double v:record.camera.direction)norm+=v*v;
    return std::abs(norm-1.)<=1.e-6?std::optional{record}:std::nullopt;
}

template<class Record> std::optional<Record> exact(const std::filesystem::path& path) {
    std::ifstream file(path,std::ios::binary);
    Record record{};
    if(!file.read(reinterpret_cast<char*>(&record),sizeof(record)) || file.peek()!=std::char_traits<char>::eof())return {};
    return record;
}
inline std::optional<RecordedPanoramaPose> panorama(const std::filesystem::path& take,std::uint64_t ticket) {
    const auto pose=exact<RecordedPanoramaPose>(take/"panorama.pose");
    if(!pose || pose->magic!=house::magic("VCPP") || pose->version!=1 || pose->request.ticket!=ticket ||
       pose->request.room<0 || !pose->request.height || pose->request.width!=2*pose->request.height || !finite(pose->request.eye))return {};
    return pose;
}

// Sparse change records are sought directly. The record must match the
// frame order of the trusted camera index at its own change ordinal.
template<class Header,class Change>
std::optional<Change> change(const std::filesystem::path& take,const char* name,std::uint32_t magic,ArchiveNodeReference node) {
    std::ifstream file(take/name,std::ios::binary|std::ios::ate);
    const auto bytes=file.tellg();
    if(bytes<std::streamoff(sizeof(Header)))return {};
    const auto remainder=std::uint64_t(bytes-std::streamoff(sizeof(Header)));
    if(remainder%sizeof(Change))return {};
    file.seekg(0);
    Header header{};
    if(!file.read(reinterpret_cast<char*>(&header),sizeof(header)) || header.magic!=magic || header.version!=1 ||
       header.ticket!=node.take_ticket)return {};
    const auto count=remainder/sizeof(Change);
    std::uint64_t first=0,last=count;
    Change selected{};
    const auto read=[&](std::uint64_t index,Change& value) {
        file.seekg(std::streamoff(sizeof(Header)+index*sizeof(Change)));
        return bool(file.read(reinterpret_cast<char*>(&value),sizeof(value)));
    };
    while(first<last) {
        const auto middle=first+(last-first)/2;
        Change value{};
        if(!read(middle,value))return {};
        if(value.ordinal<=node.frame_ordinal)first=middle+1;
        else last=middle;
    }
    if(!first || !read(first-1,selected) || selected.ordinal>node.frame_ordinal)return {};
    const auto anchor=camera(take,node.take_ticket,selected.ordinal);
    if(!anchor || anchor->camera.frame_order!=selected.frame_order)return {};
    return selected;
}
}

inline std::optional<ArchiveNodeSource> archived_node(const std::filesystem::path& archive,ArchiveNodeReference reference) {
    using namespace archive_node_detail;
    if(!reference.take_ticket)return {};
    const auto take=archive/("take-"+std::to_string(reference.take_ticket));
    ArchiveNodeSource source{};
    source.reference=reference;
    if(reference.frame_ordinal==playback_panorama_frame) {
        const auto pose=panorama(take,reference.take_ticket);
        if(!pose)return {};
        source.eye=pose->request.eye;source.room=pose->request.room;
        const auto environment=exact<RecordedPanoramaEnvironment>(take/"panorama.environment");
        if(environment && environment->magic==house::magic("VCEP") && environment->version==1 &&
           environment->ticket==reference.take_ticket && environment->render_generation==pose->render_generation &&
           valid(environment->environment))source.environment=environment->environment;
        const auto geometry=exact<RecordedPanoramaGeometry>(take/"panorama.geometry");
        if(geometry && geometry->magic==house::magic("VCPG") && geometry->version==1 && geometry->ticket==reference.take_ticket &&
           geometry->render_generation==pose->render_generation && valid(geometry->geometry))
            source.geometry=geometry->geometry;
    } else {
        const auto recorded=camera(take,reference.take_ticket,reference.frame_ordinal);
        if(!recorded)return {};
        source.camera=recorded->camera;source.eye=recorded->camera.eye;
        const auto environment=change<RecordedEnvironmentHeader,RecordedEnvironmentChange>(take,"environment.frames",house::magic("VCEF"),reference);
        if(environment && valid(environment->environment))source.environment=environment->environment;
        const auto geometry=change<RecordedGeometryHeader,RecordedGeometryChange>(take,"geometry.frames",house::magic("VCGF"),reference);
        if(geometry && valid(geometry->geometry))source.geometry=geometry->geometry;
    }
    if(source.geometry)source.geometry_index=geometry_archive_index(archive.parent_path()/"geometry-log",*source.geometry);
    return source;
}
inline std::optional<ArchiveNodeSource> object_journey_source(const std::filesystem::path& archive,
                                                            const navigation::ObjectJourneyRequest& request) {
    const auto source=archived_node(archive,{request.source_node,playback_panorama_frame});
    if(!source || source->room!=request.room || !source->geometry || !source->geometry_index)return {};
    return source;
}

// A deferred source order is a typed data packet for the native replay lane.
// It is not a GPU ticket. Replay must use these exact archived inputs.
struct ArchiveRefinementRequest {
    PanoramaVariantKey variant{};
    std::uint32_t width{}, height{};
};
struct ArchiveRefinementSource {
    ArchiveRefinementRequest request{};
    std::array<double,3> eye{};
    std::int32_t room{-1};
    std::uint32_t reserved{};
    RecordedSky environment{};
    RecordedGeometryReference geometry{};
    GeometryArchiveIndex index{};
    ArchivedRenderPackageIdentity package{};
};
static_assert(sizeof(ArchiveRefinementRequest)==32 && sizeof(ArchiveRefinementSource)==400);
inline bool valid_archive_refinement(const ArchiveRefinementRequest& request) {
    return request.variant.node.take_ticket && request.variant.quality && request.height && request.height<=4096 &&
        request.width<=8192 && request.width==2*request.height;
}
inline std::optional<ArchiveRefinementSource> archive_refinement_source(
    const std::filesystem::path& archive,const ArchiveRefinementRequest& request) {
    if(!valid_archive_refinement(request))return {};
    const auto source=archived_node(archive,request.variant.node);
    if(!source || !source->environment || !source->geometry || !source->geometry_index)return {};
    const auto log=archive.parent_path()/"geometry-log";
    const auto package=geometry_archive_package(log,{source->geometry->source_stream,source->geometry_index->keyframe_sequence});
    if(!geometry_archive_render_inputs(log,*source->geometry) || !package)return {};
    return ArchiveRefinementSource{request,source->eye,source->room,0,*source->environment,*source->geometry,*source->geometry_index,*package};
}} // namespace studio::machines
