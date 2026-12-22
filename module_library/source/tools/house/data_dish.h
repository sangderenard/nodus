#pragma once
// The data dish publishes exact updates to the package's static geometry.
// A keyframe contains every pose and every currently modified mesh range.
#include "house/pose_change.h"
#include "house/pather_signals.h"
#include "house/row_settings.h"
#include "house/archive_retention.h"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <set>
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
// The archive rolls: a new segment starts at the next producer keyframe once
// the current one reaches segment_mib, and the oldest segments are dropped to
// keep the log within retain_mib. Version 1 rows get these defaults; version 2
// is written only when a row declares other values.
inline constexpr std::uint32_t geometry_archive_segment_mib=256;
inline constexpr std::uint32_t geometry_archive_retain_mib=2048;
struct GeometryArchiveSettings {
    std::string directory;
    std::uint32_t segment_mib=geometry_archive_segment_mib;
    std::uint32_t retain_mib=geometry_archive_retain_mib;
    // Logging is opt-in (owner, 2026-12-22): a declared directory alone records nothing. Version 3 asks for it.
    bool record=false;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        const bool rolled=record || segment_mib!=geometry_archive_segment_mib || retain_mib!=geometry_archive_retain_mib;
        return house::open_settings(w,house::magic("GDAR"),record?3u:rolled?2u:1u) && w(directory).ok &&
            (!rolled || w(segment_mib)(retain_mib).ok);
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t tag{},version{};
        if(!r(tag)(version).ok || tag!=house::magic("GDAR") || version<1 || version>3 || !r(directory).ok)return false;
        segment_mib=geometry_archive_segment_mib;
        retain_mib=geometry_archive_retain_mib;
        record=version==3;
        return version==1 || (r(segment_mib)(retain_mib).ok && segment_mib && retain_mib>=segment_mib);
    }
};
class GeometryArchive {
public:
    void configure(const GeometryArchiveSettings& settings) {
        if(file_.is_open())file_.close();
        if(index_.is_open())index_.close();
        directory_=settings.record?settings.directory:std::string();
        segment_bytes_=std::uint64_t(settings.segment_mib)*archive_mebibyte;
        retain_bytes_=std::uint64_t(settings.retain_mib)*archive_mebibyte;
        source_stream_=sequence_=keyframe_=0;
    }
    void configure(const std::string& directory) {
        GeometryArchiveSettings settings;
        settings.directory=directory;
        settings.record=true;
        configure(settings);
    }
    bool append(std::uint64_t token,const GeometryHeader& h) {
        if(directory_.empty())return true;
        // A full segment closes at the producer's next keyframe; the next
        // segment begins there, so every segment opens on a keyframe and
        // its references stay (segment, sequence) like any other stream.
        if(sequence_ && h.flags==geometry_keyframe && h.sequence==sequence_+1 && segment_bytes_) {
            const auto written=file_.tellp();
            if(written>=0 && std::uint64_t(written)>=segment_bytes_) {
                file_.close();
                index_.close();
                sequence_=0;
            }
        }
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
            source_stream_=h.sequence;
            roll_archive(parent,"geometry-",retain_bytes_,stream);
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
    RecordedGeometryReference source_reference() const noexcept {
        return {source_stream_,sequence_};
    }
private:
    std::string directory_;
    std::ofstream file_;
    std::ofstream index_;
    std::uint64_t source_stream_{},sequence_{},keyframe_{};
    std::uint64_t segment_bytes_{},retain_bytes_{};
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
       (geometry.version!=1 && geometry.version!=2) || geometry.sequence!=entry.sequence)return {};
    return entry;
}
struct GeometrySlice {
    GeometrySliceHeader header;
    std::vector<float> vertices;
    std::uint64_t order{};
};
using GeometryMeshes=std::map<std::uint32_t,GeometrySlice>;
using GeometryPose=std::array<float,16>;
// Find only requested archived poses. Scan each relevant packet once, from
// the source reference back to the producer keyframe. No mesh is loaded.
inline std::optional<std::map<std::uint32_t,GeometryPose>> geometry_archive_poses(
    const std::filesystem::path& directory,RecordedGeometryReference reference,std::span<const std::uint32_t> poses) {
    const auto selected=geometry_archive_index(directory,reference);
    if(!selected)return {};
    std::set<std::uint32_t> missing(poses.begin(),poses.end());
    std::map<std::uint32_t,GeometryPose> result;
    if(missing.empty())return result;
    const auto path=directory/("geometry-"+std::to_string(reference.source_stream))/"packets.sgd";
    std::ifstream file(path,std::ios::binary);
    for(std::uint64_t sequence=reference.sequence;;--sequence) {
        const auto entry=geometry_archive_index(directory,{reference.source_stream,sequence});
        if(!entry || entry->keyframe_sequence!=selected->keyframe_sequence)return {};
        file.clear();
        file.seekg(std::streamoff(entry->packet_offset));
        std::uint64_t bytes{};
        GeometryHeader header{};
        if(!file.read(reinterpret_cast<char*>(&bytes),sizeof(bytes)) ||
           !file.read(reinterpret_cast<char*>(&header),sizeof(header)) ||
           header.pose_count<=*missing.rbegin() || header.pose_changes>header.pose_count ||
           bytes<sizeof(header) || std::uint64_t(header.pose_changes)*sizeof(PoseChange)>bytes-sizeof(header))return {};
        std::array<PoseChange,256> changes;
        for(std::uint32_t at=0;at<header.pose_changes;) {
            const auto count=std::min<std::uint32_t>(std::uint32_t(changes.size()),header.pose_changes-at);
            if(!file.read(reinterpret_cast<char*>(changes.data()),std::streamsize(count*sizeof(PoseChange))))return {};
            for(std::uint32_t i=0;i<count;++i) {
                const auto& change=changes[i];
                if(change.mode!=pose_replace || change.pose>=header.pose_count)return {};
                if(missing.erase(change.pose))result.emplace(change.pose,change.matrix);
            }
            if(missing.empty())return result;
            at+=count;
        }
        if(sequence==selected->keyframe_sequence)return {};
    }
}
inline std::optional<GeometryPose> geometry_archive_pose(const std::filesystem::path& directory,
                                                         RecordedGeometryReference reference,std::uint32_t pose) {
    const auto result=geometry_archive_poses(directory,reference,std::span(&pose,1));
    return result?std::optional{result->at(pose)}:std::nullopt;
}
// The archived renderer also needs the actual draw counts of changed mesh
// allocations. Resolve just the headers, walking the producer sequence
// forward from the keyframe and taking each range's latest revision/count.
struct ArchivedGeometryMeshRange {
    GeometrySliceHeader header{};
    std::uint64_t file_offset{};
};
inline std::optional<std::map<std::uint32_t,GeometrySliceHeader>> geometry_archive_mesh_headers(
    const std::filesystem::path& directory,RecordedGeometryReference reference,
    std::map<std::uint32_t,std::uint32_t>* changed_extents=nullptr,
    std::vector<ArchivedGeometryMeshRange>* payload_ranges=nullptr) {
    const auto selected=geometry_archive_index(directory,reference);
    if(!selected)return {};
    std::map<std::uint32_t,GeometrySliceHeader> result;
    std::ifstream file(directory/("geometry-"+std::to_string(reference.source_stream))/"packets.sgd",std::ios::binary);
    for(auto sequence=selected->keyframe_sequence;;++sequence) {
        const auto index=geometry_archive_index(directory,{reference.source_stream,sequence});
        if(!index || index->keyframe_sequence!=selected->keyframe_sequence)return {};
        file.clear();
        file.seekg(std::streamoff(index->packet_offset));
        std::uint64_t size{};
        GeometryHeader header{};
        if(!file.read(reinterpret_cast<char*>(&size),sizeof(size)) ||
           !file.read(reinterpret_cast<char*>(&header),sizeof(header)) || size<sizeof(header))return {};
        std::uint64_t offset=sizeof(header);
        const auto skip=[&](std::uint64_t bytes) {
            if(offset>size || bytes>size-offset)return false;
            offset+=bytes;
            return bool(file.seekg(std::streamoff(bytes),std::ios::cur));
        };
        if(!skip(std::uint64_t(header.pose_changes)*sizeof(PoseChange)))return {};
        for(std::uint32_t i=0;i<header.mesh_changes;++i) {
            GeometrySliceHeader mesh{};
            if(offset>size || sizeof(mesh)>size-offset ||
               !file.read(reinterpret_cast<char*>(&mesh),sizeof(mesh)) ||
               mesh.first>header.vertex_count || mesh.vertices>header.vertex_count-mesh.first)return {};
            offset+=sizeof(mesh);
            result[mesh.first]=mesh;
            if(payload_ranges) {
                payload_ranges->push_back({mesh,index->packet_offset+sizeof(size)+offset});
            }
            if(changed_extents) {
                auto& extent=(*changed_extents)[mesh.first];
                extent=std::max(extent,mesh.vertices);
            }
            if(!skip(std::uint64_t(mesh.vertices)*6*sizeof(float)))return {};
        }
        if(sequence==reference.sequence)return result;
    }
}
// Version 2 is a native archive packet. Its prefix is the ordinary SGD1
// geometry delta; the trailer carries changed, already-received raster inputs.
// The data dish archives it before forwarding the v1 prefix to clients.
struct GeometryRenderInput {
    std::uint64_t channel{};
    std::span<const std::uint8_t> bytes;
};
struct GeometryRenderInputHeader {
    std::uint64_t channel{}, bytes{};
};
inline constexpr std::uint64_t render_mirror_channel=1ull<<32;
inline constexpr std::uint64_t render_screen_size_channel=2ull<<32;
inline constexpr std::uint64_t render_screen_pixels_channel=3ull<<32;
inline constexpr std::uint64_t render_view_channel=4ull<<32;
inline constexpr std::uint64_t render_package_identity_channel=5ull<<32;
static_assert(sizeof(GeometryRenderInputHeader)==16);
// Read only headers and offsets. A replay consumer can stream the selected
// archived input ranges directly into its native library orders.
struct GeometryArchivedInputRange {
    std::uint64_t channel{}, file_offset{}, bytes{};
};
inline std::optional<std::vector<GeometryArchivedInputRange>> geometry_archive_render_inputs(
    const std::filesystem::path& directory,RecordedGeometryReference reference) {
    const auto index=geometry_archive_index(directory,reference);
    if(!index)return {};
    std::ifstream file(directory/("geometry-"+std::to_string(reference.source_stream))/"packets.sgd",std::ios::binary);
    file.seekg(std::streamoff(index->packet_offset));
    std::uint64_t size{};
    GeometryHeader header{};
    if(!file.read(reinterpret_cast<char*>(&size),sizeof(size)) ||
       !file.read(reinterpret_cast<char*>(&header),sizeof(header)) || header.version!=2)return {};
    std::uint64_t at=sizeof(header);
    const auto skip=[&](std::uint64_t bytes) {
        if(at>size || bytes>size-at)return false;
        at+=bytes;
        return bool(file.seekg(std::streamoff(bytes),std::ios::cur));
    };
    const auto read=[&](void* into,std::size_t bytes) {
        if(at>size || bytes>size-at)return false;
        at+=bytes;
        return bool(file.read(reinterpret_cast<char*>(into),bytes));
    };
    if(!skip(std::uint64_t(header.pose_changes)*sizeof(PoseChange)))return {};
    for(std::uint32_t i=0;i<header.mesh_changes;++i) {
        GeometrySliceHeader mesh{};
        if(!read(&mesh,sizeof(mesh)) || !skip(std::uint64_t(mesh.vertices)*6*sizeof(float)))return {};
    }
    std::uint64_t count{};
    if(!read(&count,sizeof(count)) || count>4096)return {};
    std::vector<GeometryArchivedInputRange> ranges;
    std::set<std::uint64_t> channels;
    for(std::uint64_t i=0;i<count;++i) {
        GeometryRenderInputHeader item{};
        if(!read(&item,sizeof(item)) || !channels.insert(item.channel).second)return {};
        ranges.push_back({item.channel,index->packet_offset+sizeof(size)+at,item.bytes});
        if(!skip(item.bytes))return {};
    }
    if(at!=size)return {};
    return ranges;
}

// A static asset reference is carried by the producer keyframe. Validate its
// archive name and presence cheaply; the replay consumer verifies file digests
// once when opening that retained package, never once per exposure.
using ArchivedRenderPackageIdentity=std::array<char,64>;
inline std::optional<ArchivedRenderPackageIdentity> geometry_archive_package(
    const std::filesystem::path& log,RecordedGeometryReference keyframe) {
    const auto ranges=geometry_archive_render_inputs(log,keyframe);
    if(!ranges)return {};
    const auto found=std::ranges::find_if(*ranges,[](const auto& range){return range.channel==render_package_identity_channel;});
    if(found==ranges->end() || found->bytes!=sizeof(ArchivedRenderPackageIdentity))return {};
    std::ifstream file(log/("geometry-"+std::to_string(keyframe.source_stream))/"packets.sgd",std::ios::binary);
    file.seekg(std::streamoff(found->file_offset));
    ArchivedRenderPackageIdentity identity{};
    if(!file.read(identity.data(),identity.size()) ||
       !std::ranges::all_of(identity,[](char c){return (c>='0' && c<='9') || (c>='a' && c<='f');}))return {};
    const auto manifest=log/"packages"/std::string(identity.data(),identity.size())/"render-package.manifest";
    std::error_code error;
    if(!std::filesystem::is_regular_file(manifest,error) || error)return {};
    return identity;
}
inline std::uint64_t geometry_transport_prefix(std::uint64_t source,std::uint64_t size) {
    const std::uint64_t shape[]{size};
    const auto token=nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
    if(!token)return 0;
    std::array<std::uint8_t,64*1024> block;
    for(std::uint64_t at=0;at<size;) {
        const auto n=std::min<std::uint64_t>(block.size(),size-at);
        if(nodus_tensor_read(source,at,block.data(),n)!=std::int64_t(n) ||
           nodus_tensor_write(token,at,block.data(),n)!=std::int64_t(n)) {
            nodus_tensor_destroy(token);
            return 0;
        }
        at+=n;
    }
    return token;
}

// The tensor is written by range directly. No full static geometry copy is
// needed to pack a changed allocation.
inline std::uint64_t geometry_tensor(GeometryHeader header,std::span<const PoseChange> poses,
                                    std::span<const GeometrySlice* const> meshes,
                                    std::span<const GeometryRenderInput> render_inputs={}) {
    if(poses.size()>UINT32_MAX || meshes.size()>UINT32_MAX) return 0;
    header.pose_changes=static_cast<std::uint32_t>(poses.size());
    header.mesh_changes=static_cast<std::uint32_t>(meshes.size());
    std::uint64_t n=sizeof(header)+poses.size_bytes();
    for(const auto* mesh:meshes) {
        if(!mesh || mesh->vertices.size()!=std::uint64_t(mesh->header.vertices)*6 ||
           n>UINT64_MAX-sizeof(GeometrySliceHeader)-mesh->vertices.size()*sizeof(float)) return 0;
        n+=sizeof(GeometrySliceHeader)+mesh->vertices.size()*sizeof(float);
    }
    if(header.version==2) {
        if(render_inputs.size()>4096 || n>UINT64_MAX-sizeof(std::uint64_t))return 0;
        n+=sizeof(std::uint64_t);
        for(const auto& input:render_inputs) {
            if(n>UINT64_MAX-sizeof(GeometryRenderInputHeader) ||
               input.bytes.size()>UINT64_MAX-n-sizeof(GeometryRenderInputHeader))return 0;
            n+=sizeof(GeometryRenderInputHeader)+input.bytes.size();
        }
    } else if(header.version!=1 || !render_inputs.empty())return 0;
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
    if(ok && header.version==2) {
        const std::uint64_t count=render_inputs.size();
        ok=write(&count,sizeof(count));
        for(const auto& input:render_inputs) if(ok) {
            const GeometryRenderInputHeader item{input.channel,input.bytes.size()};
            ok=write(&item,sizeof(item))&&write(input.bytes.data(),input.bytes.size());
        }
    }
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
    bool absorb(std::uint64_t token,GeometryHeader& h,std::uint64_t* transport_bytes=nullptr) {
        NodusTensorDesc desc{};
        if(!token || nodus_tensor_describe(token,&desc)!=NODUS_OK || desc.dtype!=NODUS_DTYPE_U8 ||
           desc.rank!=1 || desc.total_bytes<sizeof(h) ||
           nodus_tensor_read(token,0,&h,sizeof(h))!=sizeof(h))return false;
        const bool key=h.flags==geometry_keyframe;
        if(h.magic!=geometry_magic || (h.version!=1 && !(h.version==2 && transport_bytes)) || (h.flags && !key) || !h.sequence || (key && sequence_ && h.sequence<=sequence_) ||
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
        const auto prefix=at;
        if(h.version==2) {
            std::uint64_t count{};
            if(!read(&count,sizeof(count)) || count>4096)return false;
            std::set<std::uint64_t> channels;
            for(std::uint64_t i=0;i<count;++i) {
                GeometryRenderInputHeader item{};
                if(!read(&item,sizeof(item)) || item.bytes>desc.total_bytes-at ||
                   !channels.insert(item.channel).second)return false;
                at+=item.bytes;
            }
        }
        if(at!=desc.total_bytes)return false;
        if(transport_bytes)*transport_bytes=prefix;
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
