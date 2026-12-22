#pragma once
#include "row_settings.h"
#include "pather_signals.h"

namespace studio::machines {
struct VcrSettings {
    std::string directory;
    std::string ffmpeg;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HVCR"),ffmpeg.empty()?1:2) &&
            w(directory).ok && (ffmpeg.empty() || w(ffmpeg).ok);
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t tag{}, version{};
        if (!r(tag)(version).ok || tag!=house::magic("HVCR") || (version!=1 && version!=2)) return false;
        if (!r(directory).ok || directory.empty()) return false;
        ffmpeg.clear();
        return version==1 || (r(ffmpeg).ok && !ffmpeg.empty());
    }
};

// The tap is installed with a paired camera-pose FIFO by the house builder.
// Older unpaired video receivers retain their original DVI behavior.
struct VcrTapSettings {
    std::uint8_t paired_camera{};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HVTP"),1) && w(paired_camera).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        return house::open_settings(r,house::magic("HVTP"),1) && r(paired_camera).ok && paired_camera<=1;
    }
};

// The same ordered DVI stream carries boundaries and pixel handles. A
// recorder acknowledges a boundary only after earlier frames are written.
enum class VcrOperation : std::uint32_t { begin=1, frame=2, finish=3 };
struct RecordedCameraPose {
    std::uint64_t frame_order{};
    std::array<double,3> eye{}, direction{};
    std::uint32_t panoramic{}, reserved{};
};
// A fixed-size trusted index, with one slot per encoded frame (including an absent pose).
// Only the completed `camera.frames` file may be read by the playback row.
struct RecordedCameraHeader {
    std::uint32_t magic{house::magic("VCPF")}, version{1};
    std::uint64_t ticket{};
};
struct RecordedCameraFrame {
    std::uint64_t ordinal{};
    RecordedCameraPose camera{};
};
static_assert(sizeof(RecordedCameraHeader)==16 && sizeof(RecordedCameraFrame)==72);
inline constexpr int raster_recorded_pose_pin=navigation::raster_signs+2;
inline constexpr int raster_bake_video_pin=navigation::raster_signs+5;
struct VcrOrder {
    std::uint64_t ticket{};
    std::uint64_t pixels{}; // owned U8 [height,width,4] tensor for frame
    VcrOperation operation{};
    std::uint32_t sequence{}; // recording-frame ordinal, 1-based; zero for legacy streams
    RecordedCameraPose camera{};
};
struct VcrReceipt {
    std::uint64_t ticket{}, frames{};
    std::uint32_t width{}, height{};
    VcrOperation operation{};
    std::uint32_t status{}; // 1 success; 0 failure
};
// The render and recorder exchange one immutable, display-referred spherical
// image. The render order belongs to the same ticket as the final walk pose.
struct PanoramaRequest {
    std::uint64_t ticket{};
    std::array<double,3> eye{};
    std::int32_t room{-1};
    std::uint32_t width{4096}, height{2048};
};
struct PanoramaFrame {
    PanoramaRequest request{};
    std::uint64_t pixels{};
    std::uint64_t render_generation{};
};
struct RecordedPanoramaPose {
    std::uint32_t magic{house::magic("VCPP")}, version{1};
    PanoramaRequest request{};
    std::uint64_t render_generation{};
};
static_assert(std::is_trivially_copyable_v<RecordedPanoramaPose>);
struct PanoramaReceipt {
    std::uint64_t ticket{};
    std::uint32_t status{};
    std::uint32_t reserved{};
};
// The external REST receipt retains its existing wire layout. The actual
// arrival eye stays in the durable native panorama receipt.
struct RemoteJourneyResult {
    std::uint64_t ticket{};
    std::int32_t room{}, portal{};
    std::uint32_t status{};
    navigation::JourneyAction action{};
};
struct RemoteDecisionResult {
    RemoteJourneyResult journey{};
    VcrReceipt recording{};
};
ITool* make_vcr_capture();
ITool* make_vcr_tap();
ITool* make_remote_session();
}
