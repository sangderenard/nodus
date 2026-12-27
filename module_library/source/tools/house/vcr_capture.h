#pragma once
#include "row_settings.h"
#include "pather_signals.h"
#include "heavens_ephemeris.h"
#include "data_dish.h"
#include "playback_signals.h"
#include <cmath>
#include <filesystem>

namespace studio::machines {
// Finished takes roll: after each take the oldest finished takes are dropped
// to keep the archive within retain_mib. Earlier versions get the default;
// version 5 is written only when a row declares another cap.
inline constexpr std::uint32_t vcr_retain_mib=1024;
struct VcrSettings {
    std::string directory;
    std::string ffmpeg;
    std::uint8_t record_environment{};
    bool record_variants{};
    std::uint32_t retain_mib=vcr_retain_mib;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if(retain_mib!=vcr_retain_mib)
            return house::open_settings(w,house::magic("HVCR"),5u) && w(directory)(ffmpeg)(record_environment)(record_variants)(retain_mib).ok;
        const auto version=record_variants?4u:record_environment?3u:ffmpeg.empty()?1u:2u;
        return house::open_settings(w,house::magic("HVCR"),version) && w(directory).ok &&
            (version==1 || w(ffmpeg).ok) && (version<3 || w(record_environment).ok) &&
            (version<4 || (record_environment==2 && !ffmpeg.empty() && w(record_variants).ok));
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t tag{}, version{};
        if (!r(tag)(version).ok || tag!=house::magic("HVCR") || version<1 || version>5) return false;
        if (!r(directory).ok || directory.empty()) return false;
        ffmpeg.clear();
        record_environment=0;
        record_variants=false;
        retain_mib=vcr_retain_mib;
        if(version==5)
            return r(ffmpeg)(record_environment)(record_variants)(retain_mib).ok && record_environment<=2 && retain_mib &&
                (!record_variants || (record_environment==2 && !ffmpeg.empty()));
        return (version==1 || (r(ffmpeg).ok && (version>=3 || !ffmpeg.empty()))) &&
            (version<3 || (r(record_environment).ok && record_environment<=2)) &&
            (version<4 || (r(record_variants).ok && record_variants && record_environment==2 && !ffmpeg.empty()));
    }
};

// The tap is installed with a paired camera FIFO by the house builder:
// 0 unpaired, 1 camera pose, 2 camera/environment, 3 adds archived geometry reference.
// The original unpaired and paired receivers retain their wire layouts.
struct VcrTapSettings {
    std::uint8_t paired_camera{};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HVTP"),1) && w(paired_camera).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        return house::open_settings(r,house::magic("HVTP"),1) && r(paired_camera).ok && paired_camera<=3;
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
// The original camera and native playback index remain fixed-size. On a
// configured recording path their paired DVI record also identifies the
// environment actually held by the raster during this draw.
struct RecordedSky {
    SkyState sky{};
    double sky_texture_revision{}, cloud_texture_revision{};
};
static_assert(sizeof(RecordedSky)==29*sizeof(double));
struct RecordedExposure { RecordedCameraPose camera{}; RecordedSky environment{}; };
struct RecordedGeometryExposure { RecordedCameraPose camera{}; RecordedSky environment{}; RecordedGeometryReference geometry{}; };
// Sparse native provenance beside the existing fixed-size camera.frames
// index. A change applies from its ordinal until the next change. A zero
// sky revision explicitly denotes an unavailable environment, not a default.
struct RecordedEnvironmentHeader {
    std::uint32_t magic{house::magic("VCEF")}, version{1};
    std::uint64_t ticket{};
};
struct RecordedEnvironmentChange {
    std::uint64_t ordinal{}, frame_order{};
    RecordedSky environment{};
};
struct RecordedGeometryHeader {
    std::uint32_t magic{house::magic("VCGF")}, version{1};
    std::uint64_t ticket{};
};
struct RecordedGeometryChange {
    std::uint64_t ordinal{}, frame_order{};
    RecordedGeometryReference geometry{};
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
struct VcrExposureOrder { VcrOrder order{}; RecordedSky environment{}; };
struct VcrGeometryOrder { VcrOrder order{}; RecordedSky environment{}; RecordedGeometryReference geometry{}; };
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
    std::uint32_t standalone{}; // low four bits: 1 stationary node, 2 legacy place, 3 timed place; upper bits are timed bake settings
};
// A place of the walkable map, pictured with the base shader at the live view's exposure. The recorder keeps it as
// places/place-<ticket>, beside the takes: it is not a journey's node, so it is neither rolled away with old takes nor
// drawn again by the archive refinement.
inline constexpr std::uint32_t panorama_place=2;
inline std::string panorama_place_name(std::uint64_t ticket) { return "place-"+std::to_string(ticket); }
inline constexpr std::uint32_t panorama_timed_place=3;
inline bool is_timed_panorama(const PanoramaRequest& request) { return (request.standalone&15)==panorama_timed_place; }
inline unsigned panorama_bake(const PanoramaRequest& request) { return request.standalone>>4; }
inline bool is_panorama_place(const PanoramaRequest& request) {
    return request.standalone==panorama_place || is_timed_panorama(request);
}
inline constexpr unsigned panorama_bake_background=4, panorama_bake_full_quality=8;
inline unsigned panorama_day_slot(double days, int longitude_minutes) {
    // J2000 starts at noon UTC. Round local solar time to the nearest six-hour slot.
    const double day=days+.5+double(longitude_minutes)/1440.;
    return unsigned(std::floor((day-std::floor(day))*4.+.5))%4;
}
inline bool panorama_bake_matches(const PanoramaRequest& request, const SkyState& sky) {
    return sky.revision>0. && std::isfinite(sky.days) && (panorama_bake(request)>>4)<=1440 &&
        panorama_day_slot(sky.days,int(panorama_bake(request)>>4)-720)==(panorama_bake(request)&3);
}
inline std::filesystem::path panorama_place_directory(std::filesystem::path places, const PanoramaRequest& request) {
    if (is_timed_panorama(request)) {
        constexpr const char* times[]{"00","06","12","18"};
        places/=times[panorama_bake(request)&3];
        places/=(panorama_bake(request)&panorama_bake_full_quality)?"full":"base";
    }
    return places/panorama_place_name(request.ticket);
}
static_assert(sizeof(PanoramaRequest)==48);
struct RecordedModeAnchor {PanoramaRequest request{};std::array<double,3> direction{};};
static_assert(sizeof(RecordedModeAnchor)==72);
struct PanoramaFrame {
    PanoramaRequest request{};
    std::uint64_t pixels{};
    std::uint64_t render_generation{};
};
struct PanoramaExposureFrame { PanoramaFrame frame{}; RecordedSky environment{}; };
struct PanoramaGeometryFrame { PanoramaFrame frame{}; RecordedSky environment{}; RecordedGeometryReference geometry{}; };
// Native retained output for a trusted arrival or traversal time slice.
// Quality and exposure variant identifiers are selected by the native draw
// order; dimensions distinguish tiers without altering the coarse node.
struct PanoramaVariantKey {
    ArchiveNodeReference node{};
    std::uint32_t quality{}, exposure_variant{};
};
struct PanoramaVariantFrame {
    PanoramaVariantKey variant{};
    PanoramaGeometryFrame exposure{};
};
struct PanoramaVariantReceipt {
    PanoramaVariantKey variant{};
    std::uint32_t width{}, height{}, status{}, reserved{};
};
struct RecordedPanoramaVariant {
    std::uint32_t magic{house::magic("VCQV")}, version{1};
    PanoramaVariantReceipt receipt{};
};
static_assert(sizeof(PanoramaVariantKey)==24 && sizeof(PanoramaVariantFrame)==336 &&
              sizeof(PanoramaVariantReceipt)==40 && sizeof(RecordedPanoramaVariant)==48);
inline std::string panorama_variant_name(const PanoramaVariantKey& variant,std::uint32_t width) {
    const auto node=variant.node.frame_ordinal==playback_panorama_frame?
        std::string("arrival"):"slice-"+std::to_string(variant.node.frame_ordinal);
    return node+"-q"+std::to_string(variant.quality)+"-e"+std::to_string(variant.exposure_variant)+"-w"+std::to_string(width);
}
struct RecordedPanoramaEnvironment {
    std::uint32_t magic{house::magic("VCEP")}, version{1};
    std::uint64_t ticket{}, render_generation{};
    RecordedSky environment{};
};
struct RecordedPanoramaGeometry {
    std::uint32_t magic{house::magic("VCPG")}, version{1};
    std::uint64_t ticket{}, render_generation{};
    RecordedGeometryReference geometry{};
};
static_assert(sizeof(RecordedCameraPose)==64 && sizeof(RecordedExposure)==296 &&
              sizeof(VcrOrder)==88 && sizeof(VcrExposureOrder)==320 &&
              sizeof(PanoramaFrame)==64 && sizeof(PanoramaExposureFrame)==296 &&
              sizeof(RecordedEnvironmentHeader)==16 && sizeof(RecordedEnvironmentChange)==248 &&
              sizeof(RecordedPanoramaEnvironment)==256 && sizeof(RecordedGeometryExposure)==312 &&
              sizeof(VcrGeometryOrder)==336 && sizeof(PanoramaGeometryFrame)==312 &&
              sizeof(RecordedGeometryHeader)==16 && sizeof(RecordedGeometryChange)==32 && sizeof(RecordedPanoramaGeometry)==40);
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
