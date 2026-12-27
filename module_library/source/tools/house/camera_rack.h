#pragma once
// The camera rack: the Blueprint's geometry index (desk), the Walk / Collide pose output, the Player Camera, the
// Geometry Filter, the emissive importance input and output, and the studio camera heads. Each board keeps its own
// state; boards talk on their optical fibers, and the shell's view talks to them on canvas ports only.
#include "row_settings.h"

#include <array>
#include <algorithm>
#include <cmath>
#include <numbers>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {
using RackVec = std::array<double,3>;
using RackMat = std::array<float,16>;

struct CameraHeadSettings {
    bool archive_exposure{};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HRCH"), archive_exposure ? 2 : 1);
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t tag{}, version{};
        if (!r(tag)(version).ok || tag != house::magic("HRCH") || (version != 1 && version != 2)) return false;
        archive_exposure = version == 2;
        return true;
    }
};

// The Blueprint appends one flag word per placement to its layout on the bounds fiber.
// Rigid bounds use the walker matrices with the inventory overlay applied by the camera.
inline constexpr double indexed_layout_packet = -10.;
// After the indexed layout, each registered triangle light has xyz, member count,
// and emissive placement indices. The final words are light count and this tag.
inline constexpr double emissive_layout_packet = -11.;
inline constexpr int rack_rigid_pose = 1, rack_solid_candidate = 2, rack_live_mesh = 4;

struct CameraOptics {
    double focal_mm{}, focus_m{}, f_number{}, gate_width{}, gate_height{};
    double image_distance{}, pupil_radius{}, film_irradiance{};
    double field(double aspect) const {return 2.*std::atan(std::min(gate_height,gate_width/aspect)/(2.*image_distance))*180./std::numbers::pi;}
};
struct CameraPlan {
    RackVec eye{}, direction{};
    double fov{}, aspect{}, exposure{};
    std::vector<double> visible;
    std::vector<unsigned> linear_passes;
    std::size_t scene_occluded{};
    bool high_detail = true;
    bool from_filter{};
    bool sampled{};
    std::optional<CameraOptics> optics;
    double player_focal_mm{};
    int player_projection{};
};
struct CameraStill {
    RackVec eye{}, direction{};
    double fov{};
    std::optional<CameraOptics> optics;
};
struct CameraExposure {
    int x{}, y{}, width{}, height{}, light{-1};
    int light_count{};
    bool last{};
};
struct CameraViewPacket {
    int feed{-1};
    CameraPlan plan;
    std::uint64_t render_revision{};
};
std::vector<double> encode_camera_view(int feed, const CameraPlan& plan, std::uint64_t render_revision,
                                       std::uint64_t sequence);
std::optional<CameraViewPacket> decode_camera_view(std::span<const double> packet);
// Whether a light reaches a camera's view: its strength's falloff sphere against the view cone.
bool light_reaches_view(const RackVec& position, double max_color, double intensity, double gain, double falloff,
                        const RackVec& eye, const RackVec& direction, double fov, double aspect,
                        double threshold, double near, double far);

inline constexpr const char* camera_rack_tools[6]{"nodus.studio.geometry.bounds", "nodus.studio.geometry.pose",
    "nodus.studio.geometry.camera", "nodus.studio.geometry.filter", "nodus.studio.geometry.emissive_input",
    "nodus.studio.geometry.emissive_output"};
inline constexpr char camera_head_tool[] = "nodus.studio.camera.head";
inline constexpr std::size_t emissive_batch = 512;
inline constexpr std::array<const char*,6> importance_fields{
    "delta_x","delta_y","delta_z","light_radius","viewer_radius","overlap_margin_m2"};
// The importance table's own sequencing fields, shared by the rows mounted on it.
inline constexpr char importance_batch_fields[] =
    "field batch float64 4\nfield batch_group float64 512\nfield result_pending float64 1\n";
// The Player Camera's display pin: window width, height, and the player's exposure.
using CameraDisplay = std::array<double,3>;
// A frame order to the Phong board: width, height, redraw, exposure, sequence (the board's PhongRequest).
using FrameOrder = std::array<double,5>;

// The fibers the Player Camera knows by number, for seat orders.
namespace rack_link {
enum : int { geometry_bounds, geometry_pose, camera_view, camera_plan, camera_backup, walk_override, camera_groups,
             shadow_views, shadow_masks, emissive_importance, phong_view, phong_importance, walker, count };
}
// Orders to the Player Camera (its orders pin), each an F64 packet [kind, ...].
namespace camera_order {
enum : int {
    lens = 1,        // field of view, lamps
    buffered,        // 0 or 1: plan every video feed on every turn
    guidance,        // 0 or 1
    occlusion,       // 0 or 1
    detail,          // steps (0 toggles)
    sampled,         // steps (0 toggles)
    group,           // index: toggle that geometry group
    head,            // index: select that head (the selected one again turns the finder off)
    detent,          // control, steps (0: one press on the faceplate, which goes round)
    invalidate,      // a discontinuous placement: never reuse the old room's mask
    translate,       // pose, x, y, z
    seat,            // link, seated
    shadow,          // serial, then 16 values per view
    light,           // serial, then the light key
    shot,            // width, height, tile, group size
};
}
// The Player Camera's status packet (status pin), F64.
namespace camera_status {
enum : std::size_t { request, filter_revision, rendered_revision, from_filter, group_revision, detail, sampled,
                     selected_head, mounted, detents /*5*/, instances = detents+5, header };
// header, then instances group mask values, then the group count and each group's override (-1 default, 0, 1).
// Internal Phong status additionally carries current player optics after the group data.
inline constexpr double player_optics_tag=-14.;
inline constexpr std::size_t player_optics_words=14; // fov, focal, projection, enabled, optics present, eight optics values, then tag
}
// Tags closing the Player Camera's replies (replies pin).
inline constexpr double shadow_reply_packet = -11., light_reply_packet = -12., shot_reply_packet = -13.;

struct CameraRackSetup {
    std::size_t instances{};
    std::vector<std::size_t> group_members;
    std::vector<bool> group_defaults;
    std::array<int,4> optics_shape{};
    std::vector<CameraOptics> optics_profiles;
    std::vector<std::array<double,6>> heads;   // eye and forward of each placed head, in order
    bool sampled_visibility{};                 // the filter carries the sampled visibility chip
    bool has_phong{};
    std::vector<std::string> group_names;      // each geometry group's identity, in group order (empty: none are published)
    double lens_fov{};                         // the lens: its field of view in degrees (0: none fitted, no view is planned)
    std::uint64_t lamps{};                     // the light sources its exposures are planned over
    bool video_feeds{};                        // cabled to a video matrix: it plans each of the matrix's feeds
    bool independent_bake{};                   // separate lossless bake camera input
    bool ordered_video{};                      // frame orders reserve their exact, lossless feed views
    std::vector<std::uint32_t> navigation_pose_ids;  // actual geometry pose IDs needed by PATHER
    // The settings of the row "rack_camera" (magic 'HRCM', version 1): this setup. One definition: the row saves and
    // reads through `write`, and the house build lays the row with `serialize`.
    house::Writer& write(house::Writer& w) const {
        std::vector<std::uint8_t> defaults(group_defaults.begin(),group_defaults.end());
        std::vector<std::uint64_t> members(group_members.begin(),group_members.end());
        w(std::uint64_t(instances))(members)(defaults)(optics_shape)(optics_profiles)(heads)
            (std::uint8_t(sampled_visibility))(std::uint8_t(has_phong))(group_names)(lens_fov)(lamps)
            (std::uint8_t((video_feeds?1:0)|(ordered_video?2:0)|(independent_bake?4:0)|(!navigation_pose_ids.empty()?8:0)));
        if(!navigation_pose_ids.empty())w(navigation_pose_ids);
        return w;
    }
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HRCM"),1) && write(w).ok;
    }
};
// The settings of the row "rack_desk" (magic 'HRDK', version 1): the geometry index (instances x 5 values, then the
// solid-face boxes), the mesh layout (18 values per instance, optional flags and a tag) and the instance count.
struct RackDeskSettings {
    std::uint64_t instances{};
    std::vector<double> bounds, layout;
    house::Writer& write(house::Writer& w) const { return w(instances)(bounds)(layout); }
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HRDK"),1) && write(w).ok;
    }
};
// The settings of the row "rack_pose" (magic 'HRPO', version 1): the instance count.
struct RackPoseSettings {
    std::uint64_t instances{};
    house::Writer& write(house::Writer& w) const { return w(instances); }
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HRPO"),1) && write(w).ok;
    }
};
// The settings of the row "rack_filter" (magic 'HRFL', version 1): the instance count and the Blueprint folder the
// sampled visibility chip reads its materials from.
struct RackFilterSettings {
    std::uint64_t instances{};
    std::string chip_folder;
    house::Writer& write(house::Writer& w) const { return w(instances)(chip_folder); }
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HRFL"),1) && write(w).ok;
    }
};
// The row "rack_desk", made with no arguments. Settings: the geometry index, the mesh layout and the instance count.
// Desk pins: 0 bounds out, 1 backup out, 2 fault out (u8 text),
// 3 projectile backup out (the same authored bounds, with independent tensor custody).
ITool* make_rack_desk();
// The row "rack_pose", made with no arguments. Settings: the instance count.
// Pose output pins: 0 pose out, 1 override in, 2 camera pose in, 3 walker override out, 4 walk revision out
// (uint64), 5 fault out.
ITool* make_rack_pose();
// The row "rack_camera", made with no arguments. Settings: its CameraRackSetup.
// Player Camera pins: 0 view out, 1 plan in, 2 backup in, 3 Phong view out, 4 head pose in, 5 groups out,
// 6 shadow views out, 7 shadow masks in, 8 importance in, 9 Phong importance out, 10 display in (NodusShellDisplayInfo),
// 11 walker in, 12 geometry pose out, 13 orders in, 14 status out, 15 planned view out, 16 replies out, 17 status out to the Phong board, 18 frame order out (FrameOrder), 19 fault out,
// 20 shadow caster masks out (F64: each ordered view's words, stride (instances+31)/32, then the order's serial),
// 21 light influence mask out (F64: a mask value per ordered light, then the order's serial), 22 geometry group names out (a U8
// text tensor, one quoted identity a line, sent once), 23 studio Phong view out, 24 inventory pose changes in (U8).
// Pins 20 and 21 carry the answers pin 16's replies carry, without their tag,
// for the Phong raster row; the orders they answer (camera_order::shadow, ::light) come in on pin 13.
ITool* make_rack_camera();
// The row "rack_filter", made with no arguments. Settings: the instance count and the Blueprint folder for the sampled
// visibility chip (the table's Python row, house/rack_sampled_visibility.pyrow). Pin 16 "sample_mask" takes its mask.
// Geometry Filter pins: 0 bounds in, 1 pose in, 2 view in, 3 plan out, 4 override out, 5 emissive result in,
// 6 emissive view out, 7 group mask in, 8 shadow views in, 9 shadow masks out, 10 importance out, 11 room proximity in,
// 12 orders in (F64 [1, emitters present] or [2, group count, each group's room]), 13 mesh in (F32),
// 14 rooms out to the importance output, 15 status out ([proximity received]), 16 fault out.
ITool* make_rack_filter();
// The row "rack_importance_in", made with no arguments. No settings.
// Importance input pins: 0 emissive view in, 1 emitters in (F64, 5 values each: x, y, z, group, radius), 2 fault out.
ITool* make_rack_importance_in();
// The row "rack_importance_out", made with no arguments. No settings.
// Importance output pins: 0 emissive result out, 1 rooms in, 2 fault out.
ITool* make_rack_importance_out();
// The row "camera_head", made with no arguments. No settings.
// Camera head pins: 0 pose out (eye, forward, index); it sends its pose whenever its table's pose changes.
ITool* make_camera_head();
} // namespace studio::machines
