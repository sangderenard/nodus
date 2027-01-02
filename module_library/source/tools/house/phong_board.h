#pragma once
// The Phong board: four chips on one table (scene, shade, resolve, panel). It reads only its pins and its own table.
// The resolve chip sends the render job's inputs to the tensor state library as request packets on its work wire,
// ahead of each work order, and learns that an order is drawn from the library's settled pin.
#include "tool_api.h"
#include "house/row_settings.h"
#include <array>
#include <string>
#include <utility>
#include <vector>
#include <cstdint>

namespace studio::machines {
inline constexpr const char* phong_row_names[]{"phong_scene","phong_shade","phong_resolve","phong_panel"};

// A frame request: width, height, redraw, exposure, then the request's sequence number.
using PhongRequest = std::array<double,5>;
// A screen frame on a monitor wire (the layout of the shell's VideoFrame).
struct PhongScreen { std::uint64_t sequence{}; std::uint32_t texture{}, width{}, height{}, feed{}; };
// Where the render job's inputs live in the library, and the card's budget.
struct PhongAddresses {
    std::uint64_t card{}, frame{}, image{}, slime{}, view{}, screens{}, budget{};
    // The draw's other inputs: state record k (phong_state_*) lives at state + k, written whenever its wire brings a
    // new one. The draw jobs read them from the library under their ticket.
    std::uint64_t state{};
    // The house's objects: object class k's object, as the object store's changes keep it, lives at objects + k.
    std::uint64_t objects{};
    // The graphics workers the render job is installed on (worker number, the adapter name the library reports) and
    // the job's first program. The shell reports the adapter it opened (shell.gpu); the board picks the worker.
    std::vector<std::pair<std::uint64_t,std::string>> devices;
    std::uint64_t program{};
    std::uint64_t panorama{};
    bool library_select{};  // this scene's placed library knows the program's compatible workers
};
// What the four Phong rows are set up with (magic 'HPHG', version 2): the library addresses, the graphics workers and the
// digit glyph table. One definition: the rows save and read through it, and the house build lays them with it.
struct PhongSettings {
    PhongAddresses addresses;
    std::array<int,10> glyphs{};
    // Number of first-delivery wires on resolve. Older boards have none.
    std::uint32_t scene_inputs{};
    std::string refinement_archive;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        const auto version=refinement_archive.empty()?4u:5u;
        if (!house::open_settings(w,house::magic("HPHG"),version)) return false;
        const auto& a=addresses;
        w(a.card)(a.frame)(a.image)(a.slime)(a.view)(a.screens)(a.budget)(a.state)(a.objects)(a.program);
        w(std::uint64_t(a.devices.size()));
        for (const auto& [worker,name] : a.devices) w(worker)(name);
        w(glyphs)(scene_inputs)(a.panorama)(std::uint32_t(a.library_select));
        if(version==5)w(refinement_archive);
        return w.ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        PhongSettings s;
        auto& a=s.addresses;
        std::uint64_t n{};
        std::uint32_t tag{},version{};
        if (!r(tag)(version).ok || tag!=house::magic("HPHG") || version<1 || version>5) return false;
        r(a.card)(a.frame)(a.image)(a.slime)(a.view)(a.screens)(a.budget)(a.state)(a.objects)(a.program)(n);
        if (!r.ok || n > 256) return false;
        for (std::uint64_t i = 0; i < n; ++i) {
            std::uint64_t worker{};
            std::string name;
            r(worker)(name);
            if (!r.ok) return false;
            a.devices.emplace_back(worker,std::move(name));
        }
        r(s.glyphs);
        if (version>=2 && (!r(s.scene_inputs).ok || s.scene_inputs>6)) return false;
        if (version>=3 && !r(a.panorama).ok) return false;
        if (version>=4) { std::uint32_t select{}; if (!r(select).ok || select>1) return false; a.library_select=select!=0; }
        if (version>=5 && (!r(s.refinement_archive).ok || s.refinement_archive.empty() || !a.panorama))return false;
        if (!r.ok) return false;
        *this=std::move(s);
        return true;
    }
};
// The draw's state inputs, one wire each into the resolve chip (pins phong_state_pin + k). Each signal is a U8 tensor
// holding the record; the library keeps the newest.
enum PhongStateInput : int {
    phong_state_panel,    // PhongPanelState, from the panel chip
    phong_state_poses,    // the walker's poses, 16 floats each, from Walk / Collide
    phong_state_routing,  // PhongRouting, the video matrix's routing
    phong_state_camera,   // the Player Camera's status (machines::camera_status), F64 values
    phong_state_lighting, // Light's lighting: a LightState, then its source mix (F64, 3 per source)
    phong_state_importance, // the emissive groups in importance order (F64 group ids, [-1] when none)
    phong_state_inputs    // the sky is an object (the register's sky object), on the objects input
};
inline constexpr int phong_state_pin = 11;
// The object store's changes (machines/object_store.h) come in on the pin after the state inputs.
inline constexpr int phong_objects_pin = phong_state_pin + phong_state_inputs;
// The resolve chip's mirror pin: every input packet it writes to the library, also sent on this wire (U8 tensors: the
// library request header of 12 words {op, card, 1, address, ...}, then the payload) for the Phong raster row's port.
inline constexpr int phong_mirror_pin = phong_objects_pin + 1;
// Cumulative counts survive coalescing and either order of arrival. Only a
// successfully published frame consumes capacity. No boot token is needed.
using CameraFrames = std::array<std::uint64_t,2>;
inline constexpr int phong_sent_pin = phong_mirror_pin+1, phong_ready_pin=phong_sent_pin+1;
inline constexpr int phong_delivery_pin = phong_ready_pin+1;
inline constexpr int phong_panorama_pin=phong_delivery_pin+6;
// Optional archived work inputs are bounded circular lossless FIFOs. Their
// order is user-near, stationary backbone, then traversal slices.
inline constexpr int phong_refinement_pin=phong_panorama_pin+1;
inline constexpr int phong_refinement_source_pin=phong_refinement_pin+3;
inline constexpr int raster_sent_pin = 41;
// The raster row's last pin: a drawn feed's frame time as a PhongProfile, one a frame, for the panel chip's profile
// pin. First the milliseconds from the start of the feed's draw to its picture's publication; the draw waits for the
// graphics card to finish and the picture is read back inside that time, so it is what the picture took. Then the draw
// alone, three unset, and last the feed's number. A recorded frame's exposures are not sent.
inline constexpr int raster_profile_pin = 48;
// The video matrix's routing as the draw needs it: which feeds an output takes, which cables are seated, and the
// frames the matrix and the VCR still hold.
struct PhongRouting {
    std::uint32_t present{}, sources{};
    std::array<std::uint8_t,8> needs{};       // feed k is taken by an output (or the recording VCR)
    std::uint8_t map_dvi{}, slime_dvi{}, slime_mixed{}, vcr_connected{}, vcr_recording{};
    std::array<std::uint8_t,3> reserved{};
    std::array<std::uint64_t,4> inputs{};     // each feed's held frame
    std::array<std::uint64_t,3> delivered{};  // each output's last frame
    std::uint64_t slime_mixer_after{}, vcr_seen{};
    bool operator==(const PhongRouting&) const = default;
};
inline constexpr int phong_slime_feed = 3;
// A frame the matrix, its mixer or the VCR may still read: its slot must not be drawn over.
inline bool phong_retains(const PhongRouting& r, std::uint32_t feed, std::uint64_t sequence) {
    const bool mixer_pending = (feed != phong_slime_feed || (r.slime_mixed && sequence > r.slime_mixer_after)) &&
                               feed < r.inputs.size() && r.inputs[feed] <= sequence;
    const bool vcr_pending = feed == phong_slime_feed && r.vcr_connected && r.slime_mixed && r.vcr_seen < sequence;
    bool delivered = false;
    for (const auto d : r.delivered) delivered |= d == sequence;
    return sequence && (mixer_pending || vcr_pending || delivered);
}
// The jobs of the Phong raster row (phong_raster.h), one program each: the frame and feeds, the slime, the inventory images,
// and the HDR still (an order of the still table, not of the board: it has no library address).
enum PhongJob : std::uint64_t { phong_job_frame, phong_job_slime, phong_job_image, phong_job_panorama, phong_job_still, phong_jobs };
// The graphics worker the render jobs run on: device + 1, the first job's program (job k is program + k), and the view
// input's length.
struct PhongDevice { std::uint64_t device{}, program{}; };
// The library's settled record {card, base, work id, status}.
using PhongSettled = std::array<std::uint64_t,4>;

// What the resolve chip reports: the newest request it ordered, the orders it made and saw drawn, the last failure
// the library settled, and the screens it holds.
struct PhongWorkState {
    std::uint64_t issued{}, generation{}, finished{}, failures{}, last_status{};
    std::array<PhongScreen,2> screens{};
    std::uint64_t revision{};
};

// In PhongAction order (phong_board.h).
    inline const std::array<std::string,11> phong_actions{"coverage","aa","bounce","redraw","ev","softness","lane","shader","layers",
                                                   "marks","manual_quality"};
enum PhongAction : std::int32_t { phong_coverage, phong_aa, phong_bounce, phong_redraw, phong_ev, phong_softness,
                                  phong_lane, phong_shader, phong_layers, phong_marks, phong_manual_quality };
// The SHADER switch: which scene shader draws a feed, and so which buffers its frame needs. Studio is Marble Studio
// Phong; Base and Cartoon are the live shaders (spectral-analyzer live_*.glsl), drawn only when the package carries
// them (engine_toy house_compute PHONG_SHADERS is the same list).
enum PhongShader : std::int64_t { phong_shader_studio, phong_shader_base, phong_shader_cartoon, phong_shader_auto,
                                  phong_shader_count };
// AUTO is the panel chip's alone, and each lane's own: Marble Studio Phong until that lane's feed is slow, the Base
// shader until it is quick again. A lane whose feed is not drawn has no frames and does not turn. What the chip
// publishes for a lane is the shader to draw with, never AUTO. The rule's five numbers are the board's auto_rule
// column and these are what it starts with:
//   how many frames the median is taken over;
//   the median (ms) above which a lane turns to Base;
//   the median (ms) below which it may turn back;
//   the seconds of such drawing it takes to turn back, which are also the seconds after any turn before the next;
//   the least seconds on Base, so a view that stays heavy for Studio is not tried again every few seconds.
inline constexpr double phong_auto_rule[5]{30.,33.,12.,3.,10.};
// A lane in the auto_state column: frames held, the ring's next place, seconds of quick drawing, seconds still to
// wait before a turn, seconds since its last frame.
inline constexpr int phong_auto_fields = 5;
inline constexpr int phong_auto_window = 64;   // the most frames the median can be taken over
// The LAYERS switch's positions: the layer each turns off, by the name the raster row's own switches have; the first
// turns none off and the last leaves the surfaces' colour alone (engine_toy house_compute PHONG_LAYERS is the same
// list).
inline constexpr const char* phong_layer_names[]{"","direct","shadows","specular","skylight","background","sky","blur",
                                                 "optics","glass","emission","lighting"};
inline constexpr int phong_layer_count = int(sizeof(phong_layer_names)/sizeof(*phong_layer_names));
// A frame order's levels: what level k drops for speed on top of the levels before it, by the raster row's own pass
// names, and the share of the picture's width and of its height it is drawn at. Passes go first: samples and the lens's
// blur (the exposure stays), then highlights, then Base with unshadowed lamps. After the direct shadows go, the sky's
// occlusion stays through both reductions in size. The smaller picture is enlarged into the original target.
// Only a live feed's display draw is stripped.
struct PhongLevel { const char* drops; double size; };
inline constexpr PhongLevel phong_level_steps[]{
    {"msaa,blur",1.},{"specular",1.},{"fast shader",1.},{"shadows",1.},{"",.75},{"",.5},{"sky occlusion",.5}
};
inline constexpr std::uint64_t phong_levels = sizeof(phong_level_steps)/sizeof(*phong_level_steps);
// The saved manual_quality column and selector: Auto at zero, then fixed levels 0 through phong_levels.
// Older saved values, 0 for Adaptive and 1 for Manual/full quality, retain their meaning.
inline constexpr std::int64_t phong_quality_last = phong_levels+1;
// The MARKS switch's positions: what the cartoon shader draws its shade with. `mix` is how much of each of its eight
// marks (pen strokes, dots, big dots, leopard, cheetah, zebra, tiger, giraffe: spectral-analyzer live_cel.frag.glsl);
// `by_part` gives each part one mark drawn from the mix, otherwise they lie together; `strength` is how dark they are.
// engine_toy house_compute PHONG_MARKS is the same list.
struct PhongMarkMix { float mix[8]; bool by_part; float strength; };
inline constexpr PhongMarkMix phong_mark_mixes[]{
    {{0.f,1.f,.6f,0.f,0.f,0.f,0.f,0.f},false,.3f},     // Dots: dots with big dots over them
    {{0.f,1.f,0.f,0.f,0.f,0.f,0.f,0.f},false,.3f},     // Fine dots
    {{0.f,0.f,1.f,0.f,0.f,0.f,0.f,0.f},false,.3f},     // Big dots
    {{1.f,0.f,0.f,0.f,0.f,0.f,0.f,0.f},false,.2f},     // Strokes
    {{0.f,0.f,0.f,1.f,0.f,0.f,0.f,0.f},false,.35f},    // Leopard
    {{0.f,0.f,0.f,0.f,1.f,0.f,0.f,0.f},false,.35f},    // Cheetah
    {{0.f,0.f,0.f,0.f,0.f,1.f,0.f,0.f},false,.35f},    // Zebra
    {{0.f,0.f,0.f,0.f,0.f,0.f,1.f,0.f},false,.35f},    // Tiger
    {{0.f,0.f,0.f,0.f,0.f,0.f,0.f,1.f},false,.35f},    // Giraffe
    {{1.f,4.f,1.5f,1.f,1.f,1.f,1.f,1.f},true,.3f},     // Menagerie: every part its own, mostly dots
    {{0.f,0.f,0.f,0.f,0.f,0.f,0.f,0.f},false,0.f},     // Plain: no marks
};
inline constexpr int phong_mark_count = int(sizeof(phong_mark_mixes)/sizeof(*phong_mark_mixes));
// The feed lanes: one per video feed the board draws (player, studio, map, slime), each with its own settings. The
// FEED LANE switch picks which lane the knobs show and set; on a switch their servos turn them to that lane's.
inline constexpr int phong_lanes = 4;
inline constexpr int phong_lane_fields = 8;    // a lane in the panel's table: the PhongLane members, in order
struct PhongLane {
    std::int64_t coverage{}, aa{2}, redraw{};
    double ev{}, softness{1.};
    std::int64_t shader{}, layers{};            // a PhongShader; a position of phong_layer_names
    std::int64_t marks{};                       // a position of phong_mark_mixes
    bool operator==(const PhongLane&) const = default;
};
// A servo'd control's speed, travels a second (servo_chip.SERVO_RATE).
inline constexpr double phong_servo_rate = 1.5;
struct PhongControl { std::int32_t action{}, steps{}; };
using PhongProfile = std::array<double,6>;
// The front panel: its switches and dials and the digits it shows.
struct PhongPanelState {
    std::int64_t powered{}, coverage{}, aa{};   // coverage, aa, redraw, ev and softness: the selected lane's
    double bounce{};                            // the LAMP BOUNCE knob, the board's (phong_bounce_*)
    std::int64_t redraw{};
    double ev{}, softness{};
    std::array<std::int64_t,30> digits{};
    std::uint64_t revision{};
    std::int64_t lane{};                               // the FEED LANE switch
    std::array<PhongLane,phong_lanes> lanes{};          // each feed's settings
    // Where each knob's servo has got to, 0..1 of its travel, in PhongAction order.
    std::array<double,10> knobs{};
    std::int64_t shader{}, layers{}, marks{};           // the selected lane's
};
// The gateway reads this record off its data lane (tools/house_remote.py PHONG_PANEL).
static_assert(sizeof(PhongPanelState) == 84*sizeof(double));
inline constexpr double phong_ev_limit = 6., phong_filter_limit = 3.;
// The LAMP BOUNCE knob: the share of a room's lamp light the live shaders give every facing, as light off the room's
// own surfaces (Marble Studio Phong has none and does not read it). Where it starts, its top, and one click.
inline constexpr double phong_bounce_start = .2, phong_bounce_limit = .5, phong_bounce_step = .05;

// Chip pins.
//  scene   (0): 0 view in, 1 importance in, 2 context out (to shade), 3 importance out (F64 tensor of group ids),
//               4 importance out to the resolve chip.
//  shade   (1): 0 context in, 1 linear out (to resolve).
//  resolve (2): 0 work out (request packets and work orders, to the library), 1/2 image in (local, Ethernet),
//               3 frame request in, 4 slime frame in (a U8 tensor whose first word is its revision; written
//               to the slime input ahead of the slime's own order), 5 linear in, 6/7 projector / lab TV screen in,
//               8 device in, 9 settled in (from the library), 10 work state out, 11.. the state inputs, then the
//               object store's changes, then the inputs mirror out.
//  panel   (3): 0 profile in, 1 controls in, 2 panel state out, 3 panel state out to the resolve chip (a U8 tensor),
//               4 room clock in (ClockSample): the servos' time.
// The four rows "phong_scene", "phong_shade", "phong_resolve", "phong_panel", each made with no arguments. Settings
// (all four): the PhongAddresses (library addresses, graphics workers, first program) and the ten-digit glyph table.
ITool* make_phong_scene();
ITool* make_phong_shade();
ITool* make_phong_resolve();
ITool* make_phong_panel();
} // namespace studio::machines
