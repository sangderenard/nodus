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
    complete, invalid_source, invalid_binding, archive_read, library_rejected
};
struct ArchiveReplayReceipt {
    ArchiveReplayOrder order{};
    ArchiveReplayStatus status{ArchiveReplayStatus::invalid_source};
    std::uint32_t reserved{};
    std::uint64_t library_status{};
};
struct ArchiveReplaySettings {
    std::string archive;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("ARPL"),1) && w(archive).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        return house::open_settings(r,house::magic("ARPL"),1) && r(archive).ok && !archive.empty();
    }
};
ITool* make_archive_replay();
}