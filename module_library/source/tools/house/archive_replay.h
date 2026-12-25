#pragma once
#include "archive_node.h"
#include "row_settings.h"

namespace studio::machines {
// The library owner supplies the resident base and ranges it owns. Replay
// only issues ordinary WriteRegion and Scatter requests against those ranges.
struct ArchiveReplayBinding {
    std::uint64_t address{}, offset{}, capacity{};
};
inline constexpr std::size_t archive_replay_inputs=112;
inline std::optional<std::size_t> archive_replay_slot(std::uint64_t channel) {
    if(channel<64)return std::size_t(channel);
    if(channel>=render_mirror_channel && channel<render_mirror_channel+16)return 64+std::size_t(channel-render_mirror_channel);
    if(channel>=render_screen_size_channel && channel<render_screen_size_channel+8)return 80+std::size_t(channel-render_screen_size_channel);
    if(channel>=render_screen_pixels_channel && channel<render_screen_pixels_channel+8)return 88+std::size_t(channel-render_screen_pixels_channel);
    if(channel>=render_view_channel && channel<render_view_channel+16)return 96+std::size_t(channel-render_view_channel);
    return {};
}
struct ArchiveReplayOrder {
    ArchiveRefinementSource target{};
    ArchivedRenderPackageIdentity resident_package{};
    RecordedGeometryReference applied{}; // zero means the retained static package base
    std::uint64_t card{}, process{};
    ArchiveReplayBinding poses{}, mesh{}, input_lengths{};
    std::array<ArchiveReplayBinding,archive_replay_inputs> inputs{};
    // An owner can require additional channels beyond the four material
    // tables and exact sky state that a native archived render needs.
    std::array<std::uint8_t,archive_replay_inputs> required{};
};
enum class ArchiveReplayStatus : std::uint32_t {
    complete, invalid_source, invalid_binding, archive_read, library_rejected, gl_rejected
};
struct ArchiveReplayReceipt {
    ArchiveReplayOrder order{};
    ArchiveReplayStatus status{ArchiveReplayStatus::invalid_source};
    std::uint32_t reserved{};
    std::uint64_t library_status{};
};
// Optional ordered data stream consumed on the library's registered GL
// manager lane. Region events follow actual successful library settlements.
// The final source receipt is the last event on that same FIFO.
enum class ArchiveReplayEventKind : std::uint32_t { region=1, receipt=2 };
struct ArchiveReplayRegion {
    std::uint64_t card{}, address{}, offset{}, bytes{};
};
struct ArchiveReplayTerminal {
    ArchiveReplayReceipt receipt{};
    std::uint64_t pose_bytes{},mesh_bytes{};
};
struct ArchiveReplayEventHeader {
    std::uint32_t magic{house::magic("ARPE")}, version{1};
    ArchiveReplayEventKind kind{};
    std::uint32_t bytes{};
};
static_assert(sizeof(ArchiveReplayRegion)==32 && sizeof(ArchiveReplayEventHeader)==16);
template<class T> std::uint64_t archive_replay_event_tensor(ArchiveReplayEventKind kind,const T& value,std::uint32_t version=1) {
    const ArchiveReplayEventHeader header{house::magic("ARPE"),version,kind,sizeof(T)};
    const std::uint64_t shape[]{sizeof(header)+sizeof(T)};
    const auto token=nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
    if(!token)return 0;
    if(nodus_tensor_write(token,0,&header,sizeof(header))!=sizeof(header) ||
       nodus_tensor_write(token,sizeof(header),&value,sizeof(value))!=sizeof(value)) {
        nodus_tensor_destroy(token);
        return 0;
    }
    return token;
}
inline bool valid_archive_replay_event(const ArchiveReplayEventHeader& header,std::uint64_t size) {
    if(header.magic!=house::magic("ARPE") || size!=sizeof(header)+header.bytes)return false;
    if(header.kind==ArchiveReplayEventKind::region)return header.version==1 && header.bytes==sizeof(ArchiveReplayRegion);
    if(header.kind!=ArchiveReplayEventKind::receipt)return false;
    return (header.version==1 && header.bytes==sizeof(ArchiveReplayReceipt)) ||
           (header.version==2 && header.bytes==sizeof(ArchiveReplayTerminal));
}
inline std::optional<ArchiveReplayEventHeader> archive_replay_event_header(std::uint64_t token) {
    ArchiveReplayEventHeader header{};
    NodusTensorDesc desc{};
    if(!token || nodus_tensor_describe(token,&desc)!=NODUS_OK || desc.dtype!=NODUS_DTYPE_U8 || desc.rank!=1 ||
       nodus_tensor_read(token,0,&header,sizeof(header))!=sizeof(header) ||
       !valid_archive_replay_event(header,desc.total_bytes))return {};
    return header;
}
struct ArchiveReplaySettings {
    std::string archive;
    bool emit_regions{};
    bool seed_static_mesh{};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        const auto version=seed_static_mesh?3u:emit_regions?2u:1u;
        return house::open_settings(w,house::magic("ARPL"),version) && w(archive).ok &&
            (version==1 || w(emit_regions).ok) && (version<3 || (emit_regions && w(seed_static_mesh).ok));
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t tag{},version{};
        emit_regions=false;seed_static_mesh=false;
        return r(tag)(version).ok && tag==house::magic("ARPL") && (version>=1 && version<=3) &&
            r(archive).ok && !archive.empty() && (version==1 || (r(emit_regions).ok && emit_regions)) &&
            (version<3 || (r(seed_static_mesh).ok && seed_static_mesh));
    }
};
ITool* make_archive_replay();
}