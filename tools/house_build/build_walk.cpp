// build_walk: see house_build.h. The walker (Walk / Collide) and the curtains' spring fabric cards, laid in the map
// machine and the House canvas. What the old MapMachine::boot_walk, boot_curtain_cards and the property scene's walk
// lines (Scene::Scene's physics, input, output, surface, box, door, hinge, cabinet_leaf, track, sample, poses,
// minimum, maximum, camera, resident, controls, vane_pose, curtain, curtain_dial and curtain_override records) did each
// time the shell started is laid here once.
//
// Declarations read: map_machine (the machine the walker is in), map_walk_board, map_place, map_surface, map_edge,
// map_occupant (the local player's eye), map_resident_rack, map_walk_ai, map_joystick_reader, map_curtain_solver,
// map_compute_*, and the scene's walk lines in file order (h.ordered).
//
//   <map machine> (canvas)
//     <walk board>   power | loop | break(walk_done) | if walk_physics_ask | vertical law | end | walk_collide (loop end)
//   House (canvas)
//     spring.network.curtain.<i> (canvas, one per curtain whose card socket is declared)
//       <id> card   power | loop | fabric_spring_state | break(spring_done) | if spring_ask | spring law | end | end
//                   one stateful table: the spring's state is its class's fields, the law row is the curtain solver's
//                   product in object mode, the loop goes round it once per substep. No library, registry or pipeline.
//   <map machine> (canvas), when map_walk_ai names the AI control boards
//     <AI control board>      power | signal_relay (the AI's walk command; marked for the Resident unless swapped)
//     <AI receiver board>     power | signal_relay (ai_route, resident capable)   [the Game I/O board; its controller chip is
//                             laid after it by build_offices]
//
// BIOS: none. The walker's start (where it stands, which way it looks, the law's fixed inputs, its colliders' extents,
// the dial curtains' levels) is derived by the row from its settings when they load (WalkCollideTool::start).
//
// Cables laid here: the walker's place (pin 12), door openings (13) and the hatch it is sent (11) with the pond ground
// (pins 5, 6 and 12 of the ground), the heavens' heading (heavens_ephemeris_out pin 2) to the vane (pin 9), the
// heavens' sunlight (heavens_ephemeris_out pin 1) to the house power (house_power_in pin 4), and each curtain's command
// and answer cables between the walker (pins 24 + 2k, 25 + 2k) and its card's row ports "command" and "answer", the AI
// control's wires (ai_motion in, transmitter to receiver, ai_receivers_swapped to the receiver's pin 2, out to the
// walker's pin 3). The cables that name the
// walker's ports by name ("player control", "poses", the Resident's pins) are the house's (map_cable, build_offices).
//
// Run after build_machines and build_outdoors (and build_power), and BEFORE build_offices: build_offices lays a cable to
// "player control" on this walker's table the moment it runs.
#include "house_build.h"

#include "cpu_fabric_dispatch_tool.h"
#include "fabric_spring_card.h"

#include "house/curtain_mesh.h"
#include "house/signal_relays.h"
#include "house/walk_collide.h"
#include "house/pather.h"
#include "house/path_job.h"
#include "house/path_sides.h"
#include "house/playback_presented.h"
#include "house/pose_change.h"
#include "port_empty.h"

#include <numbers>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace house_build {
namespace {

using namespace studio;
using nodus::gpu::CpuLawLayout;
using nodus::gpu::CpuLawSettings;

constexpr int port(int row, int pin = 0) { return GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE + pin; }

Bytes always_on() { return latch_settings(3, 1.0, 0.0, 1); }

// The fifo of a wire, as the old boot configured it.
NodusHeadlessFifoConfig fifo(std::size_t bytes, int slots, int keep = 0) {
    return {int32_t(bytes), slots, keep, -1, 2, 0, 0};
}
NodusHeadlessFifoConfig tensor_fifo(int slots, int keep = 0) {
    return {8, slots, keep, nodus_headless_abstract_tensor_type_id(), 2, 16, 0};
}

void edge(NodusHeadlessGraph* canvas, int from, int from_contact, int to, int to_contact,
          const NodusHeadlessFifoConfig& config, const std::string& what) {
    const GP_CanvasEdgeDesc ends{from, from_contact, to, to_contact};
    const auto e = nodus_headless_add_edge(canvas, &ends, 0);
    if (e < 0 || !nodus_headless_configure_edge_fifo(canvas, e, &config)) throw std::runtime_error("Cannot wire " + what);
}
// A named port of the canvas's own boundary, wired to (in) or from (out) a table's contact.
void boundary_in(NodusHeadlessGraph* canvas, const std::string& name, int table, int contact,
                 const NodusHeadlessFifoConfig& config) {
    const auto p = nodus_headless_declare_canvas_port(canvas, name.c_str(), GP_CANVAS_PORT_IN, 1);
    const auto root = nodus_headless_canvas_root_module(canvas);
    if (root < 0 || p < 0) throw std::runtime_error("Cannot expose the port " + name);
    edge(canvas, root, p, table, contact, config, name);
}
void boundary_out(NodusHeadlessGraph* canvas, const std::string& name, int table, int contact,
                  const NodusHeadlessFifoConfig& config) {
    const auto p = nodus_headless_declare_canvas_port(canvas, name.c_str(), GP_CANVAS_PORT_OUT, 1);
    const auto root = nodus_headless_canvas_root_module(canvas);
    if (root < 0 || p < 0) throw std::runtime_error("Cannot expose the port " + name);
    edge(canvas, table, contact, root, p, config, name);
}

// A table whose place (its identity) is already in the tree, or -1.
int placed(HouseBuild& h, const std::string& identity) {
    NodusHeadlessGraph* where = nullptr;
    return nodus_headless_find_place(h.top, ("@" + identity).c_str(), &where);
}

std::vector<std::uint8_t> read_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Cannot read " + path.string());
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
// A packaged file of exactly `count` values of T.
template <class T> std::vector<T> read_values(const HouseBuild& h, const std::string& name, std::size_t count, const char* what) {
    if (name.empty() || std::filesystem::path(name) != std::filesystem::path(name).filename())
        throw std::runtime_error(std::string("Invalid ") + what + " product name");
    const auto bytes = read_file(h.packaged(name));
    if (bytes.size() != count * sizeof(T)) throw std::runtime_error(std::string("Incomplete ") + what + " product " + name);
    std::vector<T> values(count);
    std::memcpy(values.data(), bytes.data(), bytes.size());
    return values;
}

// What the property scene's walk lines say, and the walker's column names for the vertical law.
struct Scene {
    WalkCollideSettings settings;
    std::string dll, entry;
    std::vector<std::string> input_names, output_names;   // in the law's buffer order
    // The curtains' card sockets, per curtain; the curtain solver's product.
    std::vector<std::size_t> driven;
    std::vector<std::size_t> curtain_first;   // each curtain's placement's first vertex (the instance line before it)
};

Scene read_scene(const HouseBuild& h) {
    Scene scene;
    auto& state = scene.settings.world;
    int track_rows = 0;
    double fov{};
    std::size_t last_instance_count{}, last_instance_first{};
    bool camera = false;
    std::vector<int> avatar_poses;
    std::vector<std::pair<int, Mat>> soil_poses;   // a dig bank's cells and spoil tiles, placed once the pose table exists
    std::set<int> ground_soil;                     // the poses of the ground's soil boxes
    // A box of the ground's pool that shows nothing: where it stands, high above the lot, nothing meets it. The ground
    // (pond_ground) places each one by an edit when a cell or a piece of turf is to show through it.
    Mat ground_buried{};
    for (std::size_t k = 0; k < 4; ++k) ground_buried[k * 5] = 1.f;
    ground_buried[13] = 1024.f;
    const auto vec = [](std::istream& row, Vec& v) { row >> v[0] >> v[1] >> v[2]; };
    const auto more = [](std::istream& row) { return bool(row >> std::ws) && !row.eof(); };
    for (const auto& [key, rest] : h.ordered) {
        std::istringstream row(rest);
        if (key == "physics") row >> std::quoted(scene.dll) >> std::quoted(scene.entry);
        else if (key == "input") {
            std::string name;
            double value{};
            row >> name >> value;
            if (!row) throw std::runtime_error("Invalid vertical law input");
            state.physics_in.emplace(name, state.inputs.size());
            scene.input_names.push_back(name);
            state.inputs.push_back(value);
        } else if (key == "output") {
            std::string name;
            row >> name;
            if (!row) throw std::runtime_error("Invalid vertical law output");
            state.physics_out.emplace(name, state.outputs.size());
            scene.output_names.push_back(name);
            state.outputs.push_back(0);
        } else if (key == "surface") {
            Support surface{};
            vec(row, surface.origin);
            vec(row, surface.u);
            vec(row, surface.v);
            if (row && more(row)) row >> surface.pose;
            surface.u = surface.u - surface.origin;
            surface.v = surface.v - surface.origin;
            if (row) state.surfaces.push_back(surface);
        } else if (key == "box") {
            Collider box{};
            row >> box.pose >> box.surface;
            vec(row, box.center);
            vec(row, box.radius);
            for (auto& axis : box.axes) vec(row, axis);
            if (row && more(row)) row >> box.radius_scale >> box.walk_support;
            if (row) state.colliders.push_back(box);   // its extent is fitted to its pose when the row loads
        } else if (key == "door") {
            Door door{};
            row >> std::quoted(door.name);
            vec(row, door.threshold);
            row >> door.width >> door.initial >> door.open >> door.locked;
            door.target = door.value = door.initial;
            if (!row) throw std::runtime_error("Invalid door");
            state.doors.push_back(door);
        } else if (key == "roof_weather") {
            auto& ladder=scene.settings.ladder;
            vec(row,ladder.bottom); vec(row,ladder.top);
            vec(row,ladder.ground_eye); vec(row,ladder.roof_eye);
            if (!row || !ladder.enabled()) throw std::runtime_error("Invalid weather ladder landings");
        } else if (key == "vane_pose") {
            row >> state.vane_pose;
            vec(row, state.vane_pivot);
            row >> state.vane_built_heading;
            if (!row || state.vane_pose <= 0) throw std::runtime_error("Invalid weather vane pose");
            state.vane_heading = state.vane_built_heading;
        } else if (key == "hinge" && !state.doors.empty()) {
            auto& door = state.doors.back();
            row >> door.pose;
            vec(row, door.axis);
            vec(row, door.hinge);
        } else if (key == "cabinet_leaf" && !state.doors.empty()) {
            auto& door = state.doors.back();
            vec(row, door.right);
            vec(row, door.up);
            vec(row, door.normal);
            row >> door.cabinet_height;
            if (!row || door.cabinet_height <= 0.) throw std::runtime_error("Invalid cabinet door surface");
            row >> door.paper_service;
        } else if (key == "track" && !state.doors.empty()) {
            auto& door = state.doors.back();
            row >> door.pose >> door.panels >> track_rows;
            if (door.panels <= 0 || track_rows < 2) throw std::runtime_error("Invalid garage door track");
        } else if (key == "sample" && !state.doors.empty() && track_rows > 0) {
            auto& door = state.doors.back();
            auto& sample = door.track.emplace_back(std::size_t(door.panels) + 1);
            for (auto& hinge : sample) row >> hinge[0] >> hinge[1];
            --track_rows;
        } else if (key == "poses") {
            int count{};
            row >> count;
            if (count < 1) throw std::runtime_error("Missing Studio pose table");
            state.poses.assign(std::size_t(count), identity);
        } else if (key == "excavation_cell") {
            // A dig bank's cell (engine_toy house_excavation): a unit box that its pose sizes and places. Every cell
            // starts full, in its place in the bank behind its wall.
            int pose{};
            Vec center{}, size{};
            row >> pose;
            vec(row, center);
            vec(row, size);
            if (!row || pose <= 0 || !(size[0] > 0 && size[1] > 0 && size[2] > 0))
                throw std::runtime_error("Invalid excavation cell");
            Mat soil{};
            for (std::size_t k = 0; k < 3; ++k) {
                soil[k * 5] = float(size[k]);
                soil[12 + k] = float(center[k]);
            }
            soil[15] = 1.f;
            soil_poses.emplace_back(pose, soil);
        } else if (key == "pond_terrain_cell" || key == "grade_piece") {
            // The ground's pools: a cell's soil box and its water box; a piece of turf and the piece of subsoil under
            // it. None shows anything until the ground says so.
            int first{}, second{};
            if (!(row >> first >> second) || first <= 0 || second <= 0) throw std::runtime_error("Invalid ground pool poses");
            soil_poses.emplace_back(first, ground_buried);
            soil_poses.emplace_back(second, ground_buried);
            if (key == "pond_terrain_cell") ground_soil.insert(first);
        } else if (key == "tunnel_lumber") {
            // A shoring frame's three timbers: no tunnel is shored yet.
            std::size_t item{};
            std::array<int, 3> timbers{};
            if (!(row >> item >> timbers[0] >> timbers[1] >> timbers[2])) throw std::runtime_error("Invalid tunnel lumber");
            for (int pose : timbers) {
                if (pose <= 0) throw std::runtime_error("Invalid tunnel lumber");
                soil_poses.emplace_back(pose, ground_buried);
            }
        } else if (key == "excavation_spoil") {
            // A spoil tile on the lawn above a bank: nothing has been dug, so there is no mound to show.
            int pose{};
            if (!(row >> pose) || pose <= 0) throw std::runtime_error("Invalid excavation spoil tile");
            soil_poses.emplace_back(pose, studio::machines::pose_hidden());
        } else if (key == "map_hidden_pose") {
            // A part that starts unseen and not solid: a machine nobody has placed yet, a lamp its law has not lit.
            int pose{};
            if (!(row >> pose) || pose <= 0) throw std::runtime_error("Invalid hidden pose");
            soil_poses.emplace_back(pose, studio::machines::pose_hidden());
        } else if (key == "map_avatar_pose") {
            int slot{},pose{};
            if(!(row>>slot>>pose) || slot<0 || pose<=0)throw std::runtime_error("Invalid avatar body pose");
            avatar_poses.push_back(pose);
        } else if (key == "map_avatar_guest_pose") {
            int slot{},variant{},pose{};
            if(!(row>>slot>>variant>>pose) || slot<0 || variant<0 || pose<=0)
                throw std::runtime_error("Invalid guest body pose");
            avatar_poses.push_back(pose);
        } else if (key == "minimum") vec(row, state.minimum);
        else if (key == "maximum") vec(row, state.maximum);
        else if (key == "camera") {
            vec(row, scene.settings.eye);
            vec(row, scene.settings.target);
            row >> fov >> scene.settings.authored_eye;
            camera = true;
        } else if (key == "resident") row >> scene.settings.avatar_pose;
        else if (key == "controls") row >> state.move_speed >> state.run_multiplier >> state.jump_speed >> state.sensitivity;
        else if (key == "instance") {
            std::size_t first{};
            row >> first >> last_instance_count;
            last_instance_first = first;
        } else if (key == "curtain") {
            auto& motion = state.curtains.emplace_back();
            scene.curtain_first.push_back(last_instance_first);
            std::string name;
            int sample{};
            row >> std::quoted(name) >> motion.fps >> motion.open_frame >> motion.close_frame >> sample;
            vec(row, motion.pull);
            if (!row || !std::isfinite(motion.fps) || motion.fps <= 0. || motion.open_frame <= 0 ||
                motion.close_frame <= motion.open_frame || (sample != 0 && sample != motion.open_frame) || !last_instance_count)
                throw std::runtime_error("Invalid curtain pose track");
            motion.frame = sample;
            motion.target_open = sample == motion.open_frame;
        } else if (key == "curtain_dial" && !state.curtains.empty()) {
            auto& motion = state.curtains.back();
            row >> std::quoted(motion.dial_owner);
            for (double amount; row >> amount;) motion.amounts.push_back(amount);
            if (row.eof()) row.clear();   // the open-ended amount list ends on end of line
            if (motion.dial_owner.empty() || static_cast<int>(motion.amounts.size()) != motion.open_frame + 1 ||
                !std::ranges::all_of(motion.amounts, [](double v) { return v >= 0. && v <= 1.; }))
                throw std::runtime_error("Invalid divider dial track");
        } else if (key == "curtain_override" && !state.curtains.empty()) {
            auto& motion = state.curtains.back();
            std::string config, rails, faces;
            std::size_t socket{}, face_count{};
            row >> socket >> std::quoted(config) >> std::quoted(rails) >> std::quoted(faces) >> face_count >>
                motion.nodes_per_leaf;
            if (!row || motion.nodes_per_leaf < 4 || motion.nodes_per_leaf > 256 || face_count * 6 != last_instance_count)
                throw std::runtime_error("Invalid cloth card mount or topology");
            motion.socket = socket;
            motion.configuration = read_values<double>(h, config, std::size_t(nodus::gpu::kFabricNetworks) *
                                                                       nodus::gpu::kFabricNodes * nodus::gpu::kFabricFields,
                                                       "fabric");
            motion.rails = read_values<double>(h, rails,
                                               (std::size_t(motion.close_frame) + 1) * motion.nodes_per_leaf * 12, "fabric");
            motion.faces = read_values<std::uint32_t>(h, faces, face_count * 3, "fabric");
            if (*std::max_element(motion.faces.begin(), motion.faces.end()) >= motion.nodes_per_leaf * 2)
                throw std::runtime_error("Invalid fabric face index");
            scene.driven.push_back(state.curtains.size() - 1);
        }
        // every other scene line belongs to another machine
    }
    // The picture counts its own moving parts, the lighting desk's knobs after the level's, and takes no shorter table.
    if (std::ifstream picture((h.render_package.empty() ? h.package : h.render_package) / "studio-property.sdl.txt"); picture)
        for (std::string line; std::getline(picture, line);)
            if (std::size_t count{}; line.starts_with("poses ") && std::istringstream(line.substr(6)) >> count && count > state.poses.size())
                state.poses.resize(count, identity);
    if (track_rows || state.poses.empty() || state.surfaces.empty() || !camera || !(fov > 0 && fov < 180) ||
        !(state.move_speed > 0) || !(scene.settings.authored_eye > 0) || scene.dll.empty() || scene.entry.empty())
        throw std::runtime_error("Incomplete walker declarations in the property scene");
    for (const auto field : {"dt", "position_x", "position_y", "position_z", "velocity_y"})
        if (!state.physics_in.contains(field)) throw std::runtime_error("The vertical law takes no " + std::string(field));
    if (!state.physics_out.contains("position_y_next") || !state.physics_out.contains("velocity_y_next"))
        throw std::runtime_error("The vertical law gives no next position or velocity");
    const auto valid_pose = [&](int k) { return k >= 0 && std::size_t(k) < state.poses.size(); };
    for (int pose:avatar_poses) {
        if(!valid_pose(pose))throw std::runtime_error("Avatar body has no pose");
        state.poses[std::size_t(pose)]=studio::machines::pose_hidden();
    }
    for (const auto& [pose, soil] : soil_poses) {
        if (!valid_pose(pose)) throw std::runtime_error("Excavation soil has no pose");
        state.poses[std::size_t(pose)] = soil;
    }
    // A soil box holds the feet up by its top and stops them at its sides, at whatever height its cell's soil stands:
    // it is a box in the way, not a floor laid at one level.
    for (auto& box : state.colliders)
        if (ground_soil.contains(box.pose)) box.surface = false;
    for (const auto& surface : state.surfaces)
        if (!valid_pose(surface.pose)) throw std::runtime_error("Invalid garden support pose");
    for (const auto& box : state.colliders)
        if (!valid_pose(box.pose)) throw std::runtime_error("Invalid collider pose");
    return scene;
}

struct Seat {
    NodusHeadlessGraph* canvas{};
    int table = -1, row = -1;
    std::vector<std::size_t> driven;
};
Seat walker;

void lay_walker(HouseBuild& h) {
    if (!h.has("map_walk_board") || !h.has("map_machine")) return;
    std::string circuit, walk_board, walk_tool;
    {
        auto machines = h.lines_of("map_machine");
        machines.front() >> std::quoted(circuit);
        auto boards = h.lines_of("map_walk_board");
        if (boards.size() != 1 || !(boards.front() >> std::quoted(walk_board) >> std::quoted(walk_tool)) || walk_board.empty())
            throw std::runtime_error("Invalid Walk / Collide board");
    }
    if (walk_tool != "nodus.studio.walk_collide") throw std::runtime_error("Unexpected Walk / Collide firmware");

    auto scene = read_scene(h);
    auto& settings = scene.settings;
    // The roles it plays, as the old boot decided them.
    const bool resident = h.has("map_resident_rack");
    bool receivers = false;
    for (auto& row : h.lines_of("map_walk_ai")) {
        std::string ai, receiver;
        row >> std::quoted(ai);
        receivers = bool(row >> std::quoted(receiver)) && !receiver.empty();
    }
    settings.resident = resident;
    settings.controller = resident && receivers;
    settings.player = h.has("map_joystick_reader");
    settings.separate_bake = h.has("map_video_lab_vcr");
    // The local player's own place: the occupant who walks with the walker's controls stands where the house puts them.
    for (auto& row : h.lines_of("map_occupant")) {
        std::string identity, room;
        int local{};
        Vec eye{};
        row >> std::quoted(identity) >> std::quoted(room) >> local >> eye[0] >> eye[1] >> eye[2];
        if (!row || !local) continue;
        settings.target = settings.target - settings.eye + eye;
        settings.eye = eye;
    }
    // The map's places and crossings.
    navigation::Card nav;
    nav.ladder=settings.ladder;
    std::map<std::string,int> places;
    std::set<int> leaves;
    std::string spawn;
    for (auto& line:h.lines_of("map_spawn")) line>>std::quoted(spawn);
    for (auto& line:h.lines_of("map_occupant")) {
        std::string name,place; int local{};
        if (line>>std::quoted(name)>>std::quoted(place)>>local && local) spawn=place;
    }
    // map_surface belongs to the immediately preceding map_place.
    for (auto& line:h.lines_of("map_place")) {
        std::string place;
        if (line>>std::quoted(place)) places.emplace(place,int(places.size()));
    }
    if (const auto place=places.find(spawn);place!=places.end()) settings.local_room=place->second;
    for(auto& line:h.lines_of("map_occupant")) {
        WalkCollideSettings::ActorSeat actor;
        std::string room;int local{};
        if(!(line>>std::quoted(actor.identity)>>std::quoted(room)>>local>>actor.eye[0]>>actor.eye[1]>>actor.eye[2]))
            throw std::runtime_error("Invalid walker actor seat");
        if(local || actor.identity=="Resident")continue;
        actor.room=places.at(room);
        settings.actors.push_back(std::move(actor));
    }
    std::string browser_source;
    for(auto& rack:h.lines_of("map_compute_rack")) {
        std::string name;if(rack>>std::quoted(name)&&placed(h,name+"/Browser preview source")>=0)browser_source=name+"/Browser preview source";
    }
    settings.player_journeys=h.has("map_player_journeys");
    settings.player_service=settings.player_journeys && h.has("inventory_fixed_service");
    // A machine that claims a space of its own (house/confine_claim.h) is heard by the walker that has the pins for it.
    for (auto& line:h.lines_of("map_chip_cable")) {
        std::string from,out,to;
        settings.confines=settings.confines || (line>>std::quoted(from)>>std::quoted(out)>>std::quoted(to) && to=="walker");
    }
    const bool browser_actors = !browser_source.empty() && h.has("map_avatar_pose") && h.has("map_joystick_reader");
    settings.keyed_live_actors = (browser_actors || settings.player_journeys) &&
        h.has("map_occupancy") && h.pather_installed();
    if (settings.player_journeys && !settings.keyed_live_actors)
        throw std::runtime_error("Player journeys need the fitted map's identity-keyed Walker and PATHER");
    if (h.pather_installed()) nav.spawn=places.at(spawn);
    for (const auto& [key, rest] : h.ordered) {
        std::istringstream row(rest);
        if (key=="map_place") {
            row>>std::quoted(settings.places.emplace_back().name);
        } else if (key == "map_surface" && !settings.places.empty()) {
            Support s{};
            row >> s.origin[0] >> s.origin[1] >> s.origin[2] >> s.u[0] >> s.u[1] >> s.u[2] >> s.v[0] >> s.v[1] >> s.v[2];
            if (!row) throw std::runtime_error("Invalid map surface");
            s.u = s.u - s.origin;
            s.v = s.v - s.origin;
            settings.places.back().surfaces.push_back(s);
        } else if (key == "map_edge") {
            std::string name;
            auto& c = settings.crossings.emplace_back();
            row >> std::quoted(name) >> std::quoted(c.from) >> std::quoted(c.to) >> c.approach[0] >> c.approach[1] >> c.approach[2];
            if (!row) throw std::runtime_error("Invalid map crossing");
            auto& portal=nav.doors.emplace_back(navigation::Portal{places.at(c.from),places.at(c.to),c.approach});
            // The legacy crossing marker is at the upper landing. Routing
            // needs the actual walking approach on each side of stairs/lifts.
            if ((row>>std::ws) && !row.eof()) {
                for (double& x:portal.start) row>>x;
                for (double& x:portal.end) row>>x;
                if (!(row>>portal.travel) || !(portal.travel>0.) || !std::isfinite(portal.travel))
                    throw std::runtime_error("Invalid portal path for "+name);
            }
            for (const auto& door:settings.world.doors) if (door.name==name) {
                portal.locked=door.locked;
                if (!door.locked && door.pose>0) {
                    navigation::MovingDoorLeaf leaf{int(nav.doors.size()-1),int(&door-settings.world.doors.data()),door,{}};
                    for (int k=0;k<std::max(1,door.panels);++k) leaves.insert(door.pose+k);
                    for(const auto& box:settings.world.colliders)
                        if(!box.surface&&box.pose>=door.pose&&box.pose<door.pose+std::max(1,door.panels))leaf.colliders.push_back(box);
                    if(!leaf.colliders.empty())nav.moving_leaves.push_back(std::move(leaf));
                }
            }
        }
    }
    for (const auto& room:settings.places) nav.rooms.push_back({room.name,room.surfaces});
    for (const auto& box:settings.world.colliders)
        if (!box.surface && !leaves.contains(box.pose)) nav.solids.push_back(box);
    if(!nav.moving_leaves.empty())nav.door_opening_count=static_cast<std::uint32_t>(settings.world.doors.size());
    if(h.has("map_data_dish") && h.has("map_video_lab_vcr")) {
        nav.object_archive=(h.home/"vcr").generic_string();
        for(const auto& box:settings.world.colliders)
            if(!box.surface)nav.object_occluders.push_back(box);
        std::set<std::size_t> portable;
        for(auto& line:h.lines_of("inventory_portable")) {
            std::size_t index{};
            if(line>>index)portable.insert(index);
        }
        std::size_t index{};
        for(auto& line:h.lines_of("inventory_part")) {
            navigation::ObjectFace face;
            std::string label;
            int tool{};
            const bool movable=portable.contains(index++);
            if(!(line>>std::quoted(face.identity)>>std::quoted(label)>>face.pose>>tool))continue;
            for(auto& x:face.center)line>>x;
            for(auto& x:face.normal)line>>x;
            line>>face.radius;
            const auto slash=face.identity.find('/');
            const auto dot=face.identity.rfind('.');
            if(!line || movable || tool || face.pose<0 || face.identity.size()>=128 ||
               slash==std::string::npos || dot==std::string::npos || dot<=slash || !(face.radius>0.))continue;
            const auto room=places.find(face.identity.substr(0,slash));
            if(room==places.end() || studio::dot(face.normal,face.normal)<.5)continue;
            face.room=room->second;
            face.owner=face.identity.substr(0,dot);
            face.normal=studio::unit(face.normal);
            nav.object_faces.push_back(std::move(face));
        }
        for(auto& line:h.lines_of("photo_subject")) {
            auto& object=nav.named_objects.emplace_back();
            std::string name,title,side,room;
            double yaw{},skipped{};
            std::size_t runs{};
            line>>std::quoted(name)>>std::quoted(title)>>std::quoted(side)>>yaw;
            for(auto& x:object.center)line>>x;
            for(int i=0;i<8;++i)line>>skipped;
            line>>runs;
            for(std::size_t i=0;line&&i<2*runs;++i)line>>skipped;
            if(!line)throw std::runtime_error("Invalid photo subject "+name);
            line>>std::quoted(room);
            const auto place=places.find(room);
            object.room=place==places.end()?-1:place->second;
            object.identity=(name+"."+side).substr(0,127);
            const double bearing=yaw*std::numbers::pi/180.;
            object.normal={std::sin(bearing),0.,std::cos(bearing)};
        }
    }
    if (h.has("map_freight_lift")) {
        auto lines=h.lines_of("map_freight_lift");
        auto& r=lines.front();
        auto& lift=settings.lift;
        r>>lift.car>>lift.gate>>lift.west>>lift.east;
        for (auto* point:{&lift.lower,&lift.upper,&lift.key,&lift.panel})
            for (double& x:*point) r>>x;
        if (!r || !lift.enabled()) throw std::runtime_error("Malformed freight station layout");
        const int below=places.at("freight_hall"),car=places.at("freight_car"),above=places.at("private_garden");
        using Button=navigation::Button;
        for (int i=0;i<int(nav.doors.size());++i) {
            const auto& d=nav.doors[i];
            if (d.a==car && d.b==above) {
                lift.base=d.start;
                lift.travel=d.end[1]-d.start[1];
                nav.buttons.push_back({above,i,lift.upper+Vec{0,-1.02,-.55},Button::upper});
                nav.buttons.push_back({car,i,lift.panel+Vec{.55,-1.30,-.25},Button::car});
            }
            if (d.a==below && d.b==car) {
                nav.buttons.push_back({below,i,lift.lower+Vec{.55,-1.275,0},Button::lower});
                nav.buttons.push_back({car,i,lift.panel+Vec{.55,-1.30,-.25},Button::car});
            }
        }
        if (!(lift.travel>0.) || nav.buttons.size()!=4) throw std::runtime_error("Freight lift has no pair of landings");
        nav.lift=lift;
        // The lower sill joins the edge of the car to the freight hall. A
        // landing contact blocks walking into the shaft while the car is away.
        settings.world.surfaces.push_back({lift.base+Vec{-1.2,0,1.8},{2.4,0,0},{0,0,.4}});
    }
    // The curtains it drives: those with a card socket, when the house declares the curtain solver and a compute rack.
    bool compute = false;
    for (const auto& [key, rest] : h.lines)
        if (key.rfind("map_compute_", 0) == 0) compute = true;
    if (compute && h.has("map_curtain_solver"))
        for (const auto i : scene.driven) settings.driven.push_back(i);

    // The machine and its table.
    int holder = -1, holder_row = -1;
    auto* canvas = h.machine(h.house, walk_board.substr(0,walk_board.rfind('/')), &holder, &holder_row);
    if (h.has("map_go_to"))
        canvas = h.machine(canvas, walk_board + "/Go To connector", &holder, &holder_row);
    const int t = h.table(canvas, walk_board);
    std::string cls = "nodus.table-class.v1\nclass WalkCollide\n";
    cls += kPowerBoardFields;
    cls += "field operation int64 1\nfield parameters float64 4\nfield result int64 1\nfield ai_sequence int64 1\n";
    cls += "field walk_done float64 1\nfield walk_physics_ask float64 1\nfield walk_initial_zero float64 1\n";
    const auto& state = settings.world;
    for (const auto& name : scene.input_names) cls += "field " + name + " float64 1\n";
    for (const auto& name : scene.output_names) cls += "field " + name + " float64 1\n";
    h.table_class(canvas, t, cls);
    h.power_board(canvas, t, always_on(), {});

    // The vertical law: a plain positional kernel on the table's fields, inputs then outputs, the scene's order.
    CpuLawSettings law;
    law.id = "nodus.house.walk.vertical";
    law.dll = h.packaged(scene.dll).string();
    law.entry = scene.entry;
    law.batch = 1;
    law.steps = 1;
    law.layout = {};
    // The world physics law is compiled in the packed-array form (the package's "f64-input-output-arrays"): its
    // inputs in one array, its outputs in another, both in the scene's order.
    law.layout.kind = CpuLawLayout::Kind::Arrays;
    for (std::uint32_t i = 0; i < scene.input_names.size(); ++i) law.layout.inputs.push_back(i);
    for (std::uint32_t i = 0; i < scene.output_names.size(); ++i)
        law.layout.outputs.push_back(std::uint32_t(scene.input_names.size()) + i);
    law.columns = scene.input_names;
    law.columns.insert(law.columns.end(), scene.output_names.begin(), scene.output_names.end());

    // Run the same law on the next pass of this table turn, immediately before the walker consumes its answer.
    // The loop header clears last turn's flags on entry only. Its back edge preserves the walker's request.
    settings.loop_end = true;
    h.row(canvas, t, "flow_loop", flow_state("", 1, {
        {"walk_done", "walk_initial_zero"}, {"walk_physics_ask", "walk_initial_zero"}}));
    h.flow(canvas, t, "flow_break", "walk_done", 1);
    h.flow(canvas, t, "flow_if", "walk_physics_ask", 1);
    h.row(canvas, t, "cpu_fabric_dispatch", saved(law));
    h.flow(canvas, t, "flow_end");
    const int row = h.row(canvas, t, "walk_collide", saved(settings));
    const int row_count = nodus_headless_get_module_row_count(canvas, t);
    const int contacts = WalkCollideTool::configured_port_count(settings);
    if (row + 1 != row_count || gp_canvas_row_port_span(row, row_count, contacts) != contacts)
        throw std::runtime_error("Walk / Collide needs the last row's full contact span");

    // The walker's boundary ports (the shell's end of its wires), each on its pin.
    using Tool = WalkCollideTool;
    boundary_in(canvas, "walk_order", t, port(row, 4), fifo(sizeof(Tool::WalkOrder), 256));
    boundary_out(canvas, "walk_receipt", t, port(row, 5), fifo(sizeof(Tool::WalkReceipt), 256));
    if(settings.separate_bake) {
        const auto bake=Tool::first_drive+2*int(settings.driven.size())+9;
        if(!nodus_headless_set_port_empty(canvas,t,port(row,bake),nodus::kPortEmptyAny))
            throw std::runtime_error("Cannot set bake walker readiness");
    }
    if (!nodus_headless_set_port_empty(canvas,t,port(row,4),nodus::kPortEmptyAny))
        throw std::runtime_error("Cannot set walk order readiness");
    if (settings.controller) boundary_out(canvas, "walk_ai_receipt", t, port(row, Tool::ai_receipt_pin), fifo(sizeof(Tool::Receipt), 4, 4));
    boundary_out(canvas, "walk_state", t, port(row, Tool::state_pin), tensor_fifo(2, 2));
    boundary_in(canvas, "walk_edit", t, port(row, Tool::edit_pin), fifo(sizeof(Tool::Edit), 256));
    // A level whose own machine takes the other players' commands (map_chip_cable) has their one cable go there.
    bool commands_taken = false;
    for (auto& line : h.lines_of("map_chip_cable")) {
        std::string from, out;
        commands_taken |= bool(line >> std::quoted(from) >> std::quoted(out)) && from == "walker" && out == "player commands";
    }
    if (!commands_taken)
        boundary_out(canvas, "walk_player", t, port(row, Tool::player_pin), fifo(sizeof(Tool::PlayerCommand), 256));
    if (!settings.driven.empty())
        boundary_in(canvas, "curtain_seat", t, port(row, 10), fifo(sizeof(Tool::CurtainSeat), 64));
    if (h.has("map_go_to")) {
        // The connector is only the carrier's boundary traces. The same powered walker owns every contact.
        const int legacy_contacts = contacts - (settings.player_journeys ? 2 : 0) - settings.player_service - 3 * settings.confines;
        const int fps = legacy_contacts - 3;
        boundary_out(canvas, "fps_position", t, port(row, fps), fifo(sizeof(navigation::Position), 1, 1));
        boundary_in(canvas, "fps_route", t, port(row, fps + 1), tensor_fifo(1, 0));
        boundary_out(canvas, "fps_result", t, port(row, fps + 2), fifo(sizeof(navigation::JourneyResult), 1));
        for (int p = fps; p < legacy_contacts; ++p) {
            if (!nodus_headless_set_port_empty(canvas, t, port(row, p), nodus::kPortEmptySkip))
                throw std::runtime_error("Cannot set Go To connector readiness");
        }
    }
    int parent_module = -1, parent_row = -1;
    (void)state;
    walker = {canvas, t, row, settings.driven};

    // The walk board's 20-contact PATHER seat. Its powered table takes
    // scheduled idle slices, leaving live work and the window asynchronous.
    if (h.pather_installed()) {
        nav.locate_stair_treads(settings.world.surfaces);
        nav.live_pose_backup=h.has("map_view_rack");
        nav.player_journeys=settings.player_journeys;
        if(nav.player_journeys) {
            if(nav.object_archive.empty())
                for(const auto& box:settings.world.colliders)if(!box.surface)nav.object_occluders.push_back(box);
            std::vector<navigation::ObjectFace> grips;
            std::set<std::size_t> present;
            for(auto& line:h.lines_of("inventory_portable")) {
                std::size_t item{};
                if(!(line>>item))throw std::runtime_error("Invalid portable inventory index");
                present.insert(item);
            }
            // A fixed cover already has the chassis face as its approach.
            // Its individual fasteners each need their own physical aim.
            if(settings.player_service)for(auto& line:h.lines_of("inventory_service")) {
                std::size_t item{},parent{};
                bool cover{};
                if(!(line>>item>>parent>>cover))throw std::runtime_error("Invalid service inventory index");
                if(!cover)present.insert(item);
            }
            for(auto& line:h.lines_of("inventory_output_item")) {
                std::size_t profile{};
                if(!(line>>profile))throw std::runtime_error("Invalid inventory output profile");
                present.erase(profile);
            }
            std::size_t index{};
            for(auto& line:h.lines_of("inventory_part")) {
                if(!present.contains(index++))continue;
                auto& grip=grips.emplace_back();
                std::string label;
                int tool{};
                line>>std::quoted(grip.identity)>>std::quoted(label)>>grip.pose>>tool;
                for(auto& x:grip.center)line>>x;
                for(auto& x:grip.normal)line>>x;
                line>>grip.radius;
                if(!line || grip.pose<=0 || std::size_t(grip.pose)>=settings.world.poses.size())
                    throw std::runtime_error("Invalid inventory face "+grip.identity);
                if(h.regions.empty()) {
                    const auto room=places.find(h.room_of(grip.identity));
                    if(room!=places.end())grip.room=room->second;
                }
                grip.owner=grip.identity.substr(0,grip.identity.rfind('.'));
            }
            navigation::paths::install_player_sides(nav,h.regions,h.placement_bounds,std::move(grips));
        }
        const auto card=walk_board.substr(0,walk_board.rfind('.'))+".pather";
        const int pt=h.table(canvas,card);
        h.table_class(canvas,pt,std::string("nodus.table-class.v1\nclass Pather\n")+kPowerBoardFields);
        h.power_board(canvas,pt,always_on(),{});
        const int chip=h.row(canvas,pt,"pather",saved(nav));
        if(nav.player_journeys) {
            h.cable("@"+card+".pather:player journey route > @"+walk_board+".walk_collide:player journey route",
                    "bytes 8 slots 4 type abstract-tensor empty skip");
            boundary_out(canvas,"player_journey_result",t,port(row,contacts-1-settings.player_service-3*settings.confines),
                         fifo(sizeof(navigation::PlayerJourneyResult),8));
        }
        if (!nodus_headless_set_module_empty_input(canvas,pt,1)) throw std::runtime_error("Cannot clock PATHER");
        h.cable("@"+walk_board+".walk_collide:"+(settings.separate_bake?"bake navigation":"navigation")+" > @"+card+".pather:walker",
                "bytes "+std::to_string(sizeof(navigation::Position))+" slots 1 keep 1 on_change 1 empty skip");
        if(nav.door_opening_count)h.cable("@"+walk_board+".walk_collide:door openings > @"+card+".pather:door openings",
                "bytes 8 slots 4 type abstract-tensor dtype 16 empty skip");
        if(nav.live_pose_backup) {
            auto views=h.lines_of("map_view_rack");std::string camera;
            if(views.size()!=1||!(views.front()>>std::quoted(camera)))throw std::runtime_error("Missing live navigation geometry backup");
            h.cable("@"+camera+".rack_camera:navigation poses > @"+card+".pather:geometry backup",
                    "bytes 8 slots 4 keep 0 type abstract-tensor dtype 16 empty skip");
        }
        if(h.has("map_hal_panel"))h.cable("@"+walk_board+".walk_collide:Resident navigation > @"+card+".pather:Resident navigation",
                "bytes "+std::to_string(sizeof(navigation::ResidentNavigationReport))+" slots 4 empty skip");
        boundary_in(canvas,"pather_query",pt,port(chip,2),fifo(sizeof(navigation::Query),8));
        boundary_out(canvas,"pather_answer",pt,port(chip,3),fifo(sizeof(navigation::Answer),8));
        if(!h.has("map_data_dish")) {
            boundary_out(canvas,"journey_decisions",pt,port(chip,7),fifo(sizeof(navigation::Decisions),1,1));
            boundary_in(canvas,"room_decision_query",pt,port(chip,8),fifo(sizeof(navigation::DecisionQuery),8));
            boundary_out(canvas,"room_decision_answer",pt,port(chip,9),fifo(sizeof(navigation::DecisionAnswer),8));
        }
        // Walking everywhere (house/path_work.h): the pather's map and rules as written work, carried out by threads of its
        // own. Everywhere is walked once for each map, as the house starts; the list paths/paths.txt beside the canvas can say
        // more. From the pictures come the places the recorder photographs, and then all five rest. The tables hold nothing but their row, so nodus_headless_fuse_tables can make them one.
        {
            namespace paths=navigation::paths;
            const auto home=(h.home/"paths").generic_string();
            const auto lay=[&](const char* name,const char* row,const Bytes& settings) {
                const int t=h.table(canvas,name);
                h.row(canvas,t,row,settings);
                // On a clock of its own, two hundred looks a second: none of this is the game's, and no tick waits for it.
                if(!nodus_headless_set_module_empty_input(canvas,t,1)||!nodus_headless_set_module_exec_mode(canvas,t,3)||
                   !nodus_headless_set_module_free_clock(canvas,t,5000))throw std::runtime_error(std::string("Cannot clock ")+name);
                return t;
            };
            const int orders=lay("Path orders","path_orders",saved(paths::PathOrdersSettings{home+"/paths.txt",home,nav,
                {0,.25,paths::map_nodes|paths::object_sides|paths::floor_grid}}));
            lay("Path flood","path_flood",saved(paths::PathFloodSettings{}));
            lay("Path sum","path_sum",saved(paths::PathSumSettings{}));
            paths::PathPlacesSettings places;
            places.denser=h.has("map_heavens") && h.has("map_video_lab_vcr");
            lay("Path places","path_places",saved(places));
            lay("Path picture","path_picture",saved(paths::PathPictureSettings{home}));
            const std::string tensors=" type abstract-tensor dtype 16 empty skip";
            h.cable("@Path orders.path_orders:orders > @Path flood.path_flood:orders","bytes 8 slots 4"+tensors);
            h.cable("@Path flood.path_flood:results > @Path sum.path_sum:results","bytes 8 slots 16"+tensors);
            h.cable("@Path orders.path_orders:written > @Path sum.path_sum:written","bytes "+std::to_string(sizeof(paths::Written))+" slots 2 empty skip");
            h.cable("@Path sum.path_sum:held > @Path orders.path_orders:held","bytes 8 slots 1 empty skip");
            h.cable("@Path sum.path_sum:pictures > @Path places.path_places:pictures","bytes 8 slots 8"+tensors);
            h.cable("@Path sum.path_sum:drawn pictures > @Path picture.path_picture:pictures","bytes 8 slots 8"+tensors);
            h.cable("@Path places.path_places:marks > @Path picture.path_picture:marks","bytes 8 slots 2"+tensors);
            if(auto shot=h.lines_of("map_video_lab_vcr");!shot.empty()) {
                std::string recorder;shot.front()>>std::quoted(recorder);
                h.cable("@Path places.path_places:places > @"+recorder+"/Places.panorama_places:map places","bytes 8 slots 2"+tensors);
            }
            boundary_in(canvas,"path_job",orders,port(0,0),fifo(sizeof(paths::Job),4));
            boundary_in(canvas,"path_places",orders,port(0,1),tensor_fifo(4,0));
            // A table on its own clock waits for every port that does not say otherwise: these two only ever bring extra work.
            for(const int pin:{0,1})
                if(!nodus_headless_set_port_empty(canvas,orders,port(0,pin),nodus::kPortEmptySkip))throw std::runtime_error("Cannot let the path orders run without a request");
        }
        auto recorders=h.lines_of("map_video_lab_vcr");
        if (recorders.empty()) {
            h.cable("@"+card+".pather:journey plan > @"+walk_board+".walk_collide:journey plan",
                    "bytes 8 slots 4 type abstract-tensor empty any");
            boundary_in(canvas,"journey_request",pt,port(chip,5),fifo(sizeof(navigation::JourneyRequest),4));
            boundary_out(canvas,"journey_result",t,port(row,Tool::first_drive+2*int(settings.driven.size())+7),fifo(sizeof(navigation::JourneyResult),4));
        } else {
            std::string recorder;
            auto& declaration=recorders.front();
            declaration>>std::quoted(recorder);
            const auto remote="@"+recorder+"/Remote decision.remote_session:";
            h.cable(remote+"bake walk order > @"+walk_board+".walk_collide:bake walk order",
                    "bytes "+std::to_string(sizeof(Tool::WalkOrder))+" slots 4 empty any");
            h.cable("@"+walk_board+".walk_collide:bake walk receipt > "+remote+"bake walk receipt",
                    "bytes "+std::to_string(sizeof(Tool::WalkReceipt))+" slots 4 empty any");
            h.cable("@"+card+".pather:journey plan > "+remote+"journey plan in",
                    "bytes 8 slots 4 type abstract-tensor empty any");
            h.cable(remote+"journey plan out > @"+walk_board+".walk_collide:journey plan",
                    "bytes 8 slots 4 type abstract-tensor empty any");
            h.cable(remote+"journey request > @"+card+".pather:journey request",
                    "bytes "+std::to_string(sizeof(navigation::JourneyRequest))+" slots 4 empty skip");
            if(!nav.object_archive.empty())
                h.cable(remote+"object journey request > @"+card+".pather:object journey request",
                        "bytes "+std::to_string(sizeof(navigation::ObjectJourneyRequest))+" slots 4 empty skip");
            h.cable("@"+walk_board+".walk_collide:journey result > "+remote+"journey result",
                    "bytes "+std::to_string(sizeof(navigation::JourneyResult))+" slots 4 empty any");
            h.cable(remote+"journey tick > @"+walk_board+".walk_collide:journey tick",
                    "bytes "+std::to_string(sizeof(navigation::JourneyTick))+" slots 2 keep 0 empty any");
            if (h.has("map_occupancy")) {
                studio::machines::PlaybackSettings playback;
                playback.directory=(h.home/"vcr").generic_string();
                auto occupancy=h.lines_of("map_occupancy");
                if (occupancy.size()!=1 || !(occupancy.front()>>playback.capacity>>playback.identity_bytes))
                    throw std::runtime_error("Invalid playback occupancy");
                for (auto& occupant:h.lines_of("map_occupant")) {
                    std::string identity;
                    if (!(occupant>>std::quoted(identity))) throw std::runtime_error("Invalid playback identity");
                    playback.reserved.push_back(std::move(identity));
                }
                playback.refinement_observation=placed(h,recorder+"/Refinement")>=0;
                playback.browser_observation=!browser_source.empty();playback.keyed_live_mode=settings.keyed_live_actors;
                playback.navigation=nav;
                playback.navigation.solids.clear(); // room resolution only, no routing search
                playback.navigation.object_faces.clear();
                playback.navigation.named_objects.clear();
                playback.navigation.object_occluders.clear();
                playback.navigation.object_archive.clear();
                const auto playback_board=walk_board.substr(0,walk_board.rfind('.'))+".playback_presented";
                const int presented=h.table(canvas,playback_board);
                h.table_class(canvas,presented,std::string("nodus.table-class.v1\nclass PlaybackPresented\n")+kPowerBoardFields);
                h.power_board(canvas,presented,always_on(),{});
                const int presented_row=h.row(canvas,presented,"playback_presented",saved(playback));
                if(playback.refinement_observation)
                    h.cable("@"+playback_board+".playback_presented:accepted node observation > @"+recorder+
                            "/Refinement.archive_refinement_candidates:accepted node observation",
                            "bytes 16 slots 4 keep 4 empty skip");
                if(playback.browser_observation)
                    h.cable("@"+playback_board+".playback_presented:accepted browser view > @"+browser_source+
                            ".browser_phong_preview_source:accepted browser view",
                            "bytes 104 slots 2 keep 2 empty skip");
                if(playback.keyed_live_mode)
                    h.cable("@"+browser_source+".browser_phong_preview_source:live mode event > @"+playback_board+".playback_presented:events",
                            "bytes "+std::to_string(sizeof(studio::machines::PlaybackEvent))+" slots 4 empty skip");
                if (!h.has("map_data_dish")) {
                    boundary_in(canvas,"playback_presented",presented,port(presented_row,0),fifo(sizeof(studio::machines::PlaybackPresented),64));
                    boundary_in(canvas,"playback_events",presented,port(presented_row,4),fifo(sizeof(studio::machines::PlaybackEvent),64));
                }
            }
        }
        if (const auto raster=h.raster_board(); !raster.empty())
            h.cable("@"+card+".pather:door signs > @"+raster+".phong_raster:"+std::to_string(navigation::raster_signs),
                    "bytes "+std::to_string(sizeof(navigation::Signs))+" slots 1 keep 1 empty skip");
    }
    if (auto* parent = nodus_headless_canvas_parent(canvas, &parent_module, &parent_row))
        nodus_headless_row_canvas(parent, parent_module, parent_row);   // its canvas row takes up the ports

    // The weather vane's heading, the pond ground's three wires, the heavens' sunlight to the house power.
    const std::string at = "@" + walk_board + ".walk_collide:";
    for (auto& declaration : h.lines_of("map_chicken_flock")) {
        std::string carrier;
        if (!(declaration >> std::quoted(carrier))) throw std::runtime_error("Invalid chicken flock carrier");
        h.cable("@" + carrier + "/flock controls.chicken_flock_out:hen poses > " + at + "edits",
                "bytes " + std::to_string(sizeof(studio::machines::WalkEdit)) + " slots 256 empty skip");
    }
    // The curtains' pose track samples are the Phong raster row's port 29 (the row on the first GPU worker board).
    if (!settings.world.curtains.empty()) {
        const std::string raster = h.raster_board();
        if (!raster.empty())
            h.cable(at + std::to_string(Tool::samples_pin) + " > @" + raster + ".phong_raster:29",
                    "bytes 8 slots 2 type abstract-tensor dtype 16 empty skip");
    }
    // A cloth curtain's mesh: the walker's cloth pin to the curtain mesh row, its updates to the raster's port 28.
    if (!settings.driven.empty()) {
        const std::string raster = h.raster_board();
        if (!raster.empty()) {
            studio::machines::CurtainMeshSettings mesh;
            for (const auto i : settings.driven) {
                const auto& motion = settings.world.curtains.at(i);
                mesh.curtains.push_back({std::int32_t(i), std::uint32_t(scene.curtain_first.at(i)),
                                         std::uint32_t(motion.faces.size() * 2), std::uint32_t(motion.nodes_per_leaf), motion.faces});
            }
            const int mesh_table = h.table(canvas, "Curtain mesh");
            h.table_class(canvas, mesh_table, std::string("nodus.table-class.v1\nclass CurtainMesh\n") + kPowerBoardFields);
            h.power_board(canvas, mesh_table, always_on(), {});
            h.row(canvas, mesh_table, "curtain_mesh", saved(mesh));
            h.cable(at + std::to_string(Tool::cloth_pin) + " > @Curtain mesh.curtain_mesh:0", "bytes 8 slots 4 type abstract-tensor dtype 16");
            h.cable("@Curtain mesh.curtain_mesh:1 > @" + raster + ".phong_raster:28", "bytes 8 slots 4 type abstract-tensor dtype 16 empty skip");
        }
    }
    if (placed(h, "Heavens") >= 0)
        h.cable("@Heavens.heavens_ephemeris_out:2 > " + at + "9", "bytes 8 slots 2 keep 2");
    if (placed(h, "Pond ground") >= 0) {
        h.cable(at + "12 > @Pond ground.pond_ground:5", "bytes " + std::to_string(sizeof(studio::machines::WalkerPlace)) + " slots 2 keep 2");
        const auto opening_source=h.pather_installed()&&nav.door_opening_count
            ? "@"+walk_board.substr(0,walk_board.rfind('.'))+".pather.pather:pond door openings" : at+"13";
        h.cable(opening_source+" > @Pond ground.pond_ground:6", "bytes 8 slots 4 type abstract-tensor dtype 16");
        h.cable("@Pond ground.pond_ground:12 > " + at + "11", "bytes 4 slots 4");
        // The ground's boxes are the walker's: each shown cell's soil and water, the turf round the cuts, and how deep
        // the walker's world goes.
        h.cable("@Pond ground.pond_ground:walker edits > " + at + "edits",
                "bytes " + std::to_string(sizeof(studio::machines::WalkEdit)) + " slots 512 empty skip");
    }
    if (placed(h, "Heavens") >= 0) {
        if (placed(h, "House power work") >= 0)
            h.cable("@Heavens.heavens_ephemeris_out:1 > @House power work.house_power_in:4", "bytes 8 slots 2 keep 2");
        else if (h.has("house_power_kernel"))
            throw std::runtime_error("The house power's table \"House power work\" is not laid; lay it before the walker");
    }
}

// The AI's control of the walker (map_walk_ai: the AI control board, then, when the Resident has receivers, the Game I/O
// AI receiver board): the "ai_motion" port in, the transmitter's relay, the receiver's relay with its "ai_receivers_swapped"
// port, and the walker's AI motion pin 3. As the old boot wired them, each board a signal relay of its own kind:
//   no receivers   transmitter ai_route: the command and the Resident mark, to the walker
//   receivers      transmitter pass: the command; receiver ai_route (Resident capable, pin 2 swapped): the command and the
//                  mark, to the walker. The swap is the bridge's: one byte, the newest kept.
void lay_walk_ai(HouseBuild& h) {
    auto lines = h.lines_of("map_walk_ai");
    if (lines.empty() || walker.table < 0) return;
    if (lines.size() != 1) throw std::runtime_error("One AI control record only");
    std::string ai, receiver;
    auto& record = lines.front();
    record >> std::quoted(ai);
    if (!record.eof()) record >> std::ws;
    if (!record.eof() && !(record >> std::quoted(receiver))) throw std::runtime_error("Invalid Game I/O AI receiver board");
    if (ai.empty()) return;
    const bool split = !receiver.empty();
    if (split && !h.has("map_resident_rack")) throw std::runtime_error("The Game I/O AI receiver needs the independent Resident rack");

    using studio::machines::SignalRelay;
    constexpr auto motion = std::uint32_t(sizeof(WalkCommand)), routed = std::uint32_t(sizeof(AiMotion));
    static_assert(motion == 5 * sizeof(std::int64_t));
    auto* canvas = walker.canvas;
    const auto table_of_board = [&](const std::string& name, const char* class_name, bool* made) {
        NodusHeadlessGraph* where = nullptr;
        const int found = nodus_headless_find_place(h.top, ("@" + name).c_str(), &where);
        *made = found < 0;
        if (found >= 0) {
            if (where != canvas) throw std::runtime_error(name + " is a table of another machine");
            return found;
        }
        const int t = h.table(canvas, name);
        h.table_class(canvas, t, std::string("nodus.table-class.v1\nclass ") + class_name + "\n" + kPowerBoardFields);
        h.machine_power_board(canvas, t, name, always_on(), {});
        return t;
    };

    bool made = false;
    const int sender = table_of_board(ai, "AiControl", &made);
    const SignalRelay transmit{split ? SignalRelay::pass : SignalRelay::ai_route, motion, split ? motion : routed};
    const int transmitter = h.row(canvas, sender, "signal_relay", saved(transmit));
    boundary_in(canvas, "ai_motion", sender, port(transmitter, 0), fifo(motion, 2));
    int from_table = sender, from_row = transmitter;
    if (split) {
        // The receiver is the Game I/O board; the controller chip build_offices lays on it comes after this row.
        const int io = table_of_board(receiver, "GameIo", &made);
        const SignalRelay receive{SignalRelay::ai_route, motion, routed, 8, 3, 0, true};
        const int relay = h.row(canvas, io, "signal_relay", saved(receive));
        edge(canvas, sender, port(transmitter, 1), io, port(relay, 0), fifo(motion, 4), "the AI control to its receiver");
        // Which way the receivers' plugs are swapped: from the shell's bridge, latest only.
        boundary_in(canvas, "ai_receivers_swapped", io, port(relay, 2), fifo(1, 2, 2));
        from_table = io;
        from_row = relay;
    }
    edge(canvas, from_table, port(from_row, 1), walker.table, port(walker.row, 3), fifo(routed, 4), "the AI motion to the walker");
    int parent_module = -1, parent_row = -1;
    if (auto* parent = nodus_headless_canvas_parent(canvas, &parent_module, &parent_row))
        nodus_headless_row_canvas(parent, parent_module, parent_row);   // its canvas row takes up the ports
}

void lay_curtain_cards(HouseBuild& h) {
    if (walker.driven.empty()) return;
    std::string library, entry;
    {
        auto lines = h.lines_of("map_curtain_solver");
        if (lines.size() != 1 || !(lines.front() >> std::quoted(library) >> std::quoted(entry)) || library.empty() || entry.empty())
            throw std::runtime_error("Invalid curtain firmware product");
    }
    const auto packets = tensor_fifo(2);
    for (std::size_t k = 0; k < walker.driven.size(); ++k) {
        const auto i = walker.driven[k];
        const auto id = "spring.network.curtain." + std::to_string(i);
        // The card is one stateful table: the spring's state is the fields of its class, the curtain solver's product is
        // the table's own law row (object mode), and the substeps are the table's loop round it. It reaches no library.
        auto* card = h.machine(h.house, id);
        const int table = h.table(card, id + " card");
        h.table_class(card, table, "nodus.table-class.v1\nclass FabricSpringCard\n" + std::string(kPowerBoardFields) +
                                       nodus::gpu::fabric_spring_class_fields());
        h.power_board(card, table, always_on(), {});
        nodus::gpu::FabricSpringRowSettings program;
        program.id = id;
        CpuLawSettings law;
        law.id = "nodus.fabric.spring.law.cpu";
        law.dll = h.packaged(library).string();
        law.entry = entry;
        law.batch = nodus::gpu::kFabricBatch;
        law.steps = 1;
        law.layout = {};
        law.layout.kind = CpuLawLayout::Kind::Law;
        for (std::uint32_t f = 0; f < 24; ++f) law.layout.inputs.push_back(f);
        law.layout.outputs = {24, 25};
        law.columns.assign(nodus::gpu::kFabricLawColumns.begin(), nodus::gpu::kFabricLawColumns.end());
        // flow_loop | fabric_spring_state | flow_break spring_done | flow_if spring_ask | law | flow_end | flow_end
        h.flow(card, table, "flow_loop");
        const int row = h.row(card, table, "fabric_spring_state", saved(program));
        h.flow(card, table, "flow_break", "spring_done", 1);
        h.flow(card, table, "flow_if", "spring_ask", 1);
        h.row(card, table, "cpu_fabric_dispatch", saved(law));
        h.flow(card, table, "flow_end");
        h.flow(card, table, "flow_end");
        int holder = -1, holder_row = -1;
        if (auto* parent = nodus_headless_canvas_parent(card, &holder, &holder_row)) nodus_headless_row_canvas(parent, holder, holder_row);
        // The walker's command out to the card's command port and the card's answer port back to the walker, one cable each.
        char error[256]{};
        const auto name = "curtain" + std::to_string(i);
        const int out = port(walker.row, int(WalkCollideTool::first_drive) + 2 * int(k));
        if (nodus_headless_connect_across(walker.canvas, walker.table, out, card, table, port(row, 0), (name + "_command").c_str(),
                                          &packets, error, sizeof(error)) < 0 ||
            nodus_headless_connect_across(card, table, port(row, 1), walker.canvas, walker.table, out + 1, (name + "_answer").c_str(),
                                          &packets, error, sizeof(error)) < 0)
            throw std::runtime_error(std::string("Cannot cable the curtain card: ") + error);
    }
}

}  // namespace

// The walker, the AI control wired to it, then each curtain's card. Call after build_machines, build_power and build_outdoors, before build_offices.
void restore_raster_job_rows(HouseBuild& h);

void build_walk(HouseBuild& h) {
    restore_raster_job_rows(h);
    lay_walker(h);
    lay_walk_ai(h);
    lay_curtain_cards(h);
}

// The walker is carried by its table's place, found again in a loaded canvas.
void carry_walk(HouseBuild& h, Carry& c, bool restore) {
    if (!restore) {
        if (!walker.canvas || walker.table < 0) return;
        char place[2048]{};
        if (nodus_headless_place_of(walker.canvas, walker.table, place, sizeof(place)) < 0)
            throw std::runtime_error("Cannot name the walker's place for the checkpoint");
        c.put("walk.place", std::string(place));
        c.put("walk.row", (long long)walker.row);
        std::string driven;
        for (const auto d : walker.driven) driven += (driven.empty() ? "" : ",") + std::to_string(d);
        c.put("walk.driven", driven);
        return;
    }
    const auto place = c.text("walk.place");
    if (place.empty()) return;
    walker.table = nodus_headless_find_place(h.top, place.c_str(), &walker.canvas);
    if (walker.table < 0) throw std::runtime_error("The checkpoint's walker is not at " + place);
    walker.row = int(c.number("walk.row", -1));
    walker.driven.clear();
    std::istringstream list(c.text("walk.driven"));
    for (std::string item; std::getline(list, item, ',');) walker.driven.push_back(std::stoull(item));
}

}  // namespace house_build
