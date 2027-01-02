// build_objects: see house_build.h. The house's objects and its books of who and what is where:
//   - the House Map's register (map_occupancy, map_occupant): the house_map row on the map chip's table, its canvas
//     ports (the console's twelve controls, the orders in, the state out), the occupants as the table starts;
//   - the objects (map_object_class, map_object, map_object_store, and the sky when the heavens are declared): the
//     Objects canvas the Blueprint's interior design layer holds, one table per class with its columns and its
//     object_class row, the Object directory with the object_store row and its power board, and each class's changes
//     cable to the store;
//   - the inventory (map_inventory_board, inventory_* lines): the board in the map machine's canvas with the
//     inventory row, its config and its starting fields, and its order / receipt / edit / load / state ports;
//   - the control desk (every board_controls row laid in the house) and the Room edit asker (map_edit_clearance);
//   - the wall press (wall_press_target): the Room editor tool's work, asked of the Room edit card, on the house's walls.
//
// These run after the machines, compute, power, outdoors, timing and offices were laid: the map machine and the
// Blueprint's machine are found in the tree by their identities, and so are the socketed boards' controls.
//
// BIOS rows: none. The start prep of each of these (the occupants' seat, the class columns, the inventory's starting
// fields) is the data of its table or the settings of its row, laid here once.
#include "house_build.h"
#include "photo_set.h"
#include "player_permissions.h"
#include "policy_port.h"
#include "port_empty.h"
#include "port_split.h"

#include "house/board_controls.h"
#include "house/bench_cable_stock.h"
#include "nodus_shell_contract.h"
#include "house/phong_board.h"
#include "house/face_photo.h"
#include "house/photo_desk.h"
#include "house/terminal.h"
#include "house/work_view.h"
#include "house/field_init.h"
#include "house/photo_settings.h"
#include "house/photo_sync.h"
#include "house/pond_ground.h"
#include "house/studio_lights.h"
#include "house/hdr_board.h"
#include "house/light_board.h"
#include "house/camera_rack.h"
#include "house/camera_spool.h"
#include "house/card_asker.h"
#include "house/creature_eyes.h"
#include "house/heavens_atmosphere.h"
#include "house/heavens_clouds.h"
#include "house/heavens_ephemeris.h"
#include "house/house_map.h"
#include "house/projectile_signals.h"
#include "house/inventory.h"
#include "house/inventory_poses.h"
#include "house/object_store.h"
#include "house/unit_register.h"
#include "house/walk_signals.h"
#include "house/vcr_capture.h"
#include "house/walk_world.h"
#include "house/wall_press.h"
#include "machine_table.h"
#include "port_empty.h"
#include "python_row_workflow.h"
#include "table_object.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace house_build {
namespace {

constexpr int board_port(int row, int pin = 0) {
    return GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE + pin;
}

std::string read_text(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Cannot read " + path.string());
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// The canvas a machine holds, found in the tree by the machine's identity.
NodusHeadlessGraph* machine_canvas(HouseBuild& h, const std::string& identity, int* out_table = nullptr,
                                   NodusHeadlessGraph** out_holder = nullptr) {
    NodusHeadlessGraph* holder = nullptr;
    const int table = nodus_headless_find_place(h.top, ("@" + identity).c_str(), &holder);
    if (table < 0 || !holder) throw std::runtime_error("The house has no machine " + identity);
    auto* canvas = nodus_headless_row_canvas(holder, table, 0);
    if (!canvas) throw std::runtime_error(identity + " holds no canvas");
    if (out_table) *out_table = table;
    if (out_holder) *out_holder = holder;
    return canvas;
}

// A table's start values: a field of the table's object, checked against its class.
void* column(NodusHeadlessGraph* canvas, int table, const std::string& name, std::uint64_t count, const char* storage) {
    std::uint64_t have{};
    const char* kind{};
    auto* data = nodus_headless_module_object_field(canvas, table, name.c_str(), &have, &kind);
    if (!data || have != count || !kind || std::string(storage) != kind)
        throw std::runtime_error("The table field " + name + " is not laid out as its class says");
    return data;
}

void wire(NodusHeadlessGraph* canvas, const GP_CanvasEdgeDesc& ends, const NodusHeadlessFifoConfig& fifo,
          const char* what) {
    const auto edge = nodus_headless_add_edge(canvas, &ends, 0);
    if (edge < 0 || !nodus_headless_configure_edge_fifo(canvas, edge, &fifo))
        throw std::runtime_error(std::string("Cannot wire ") + what);
}

// A canvas port and the edge from it (an input) or to it (an output) on a table's row port.
void port_in(NodusHeadlessGraph* canvas, const char* name, int table, int row, int pin, const NodusHeadlessFifoConfig& fifo) {
    const auto port = nodus_headless_declare_canvas_port(canvas, name, 1, 1);
    const auto boundary = nodus_headless_canvas_root_module(canvas);
    if (port < 0 || boundary < 0) throw std::runtime_error(std::string("Cannot expose the port ") + name);
    wire(canvas, {boundary, port, table, board_port(row, pin)}, fifo, name);
}
void port_out(NodusHeadlessGraph* canvas, const char* name, int table, int row, int pin, const NodusHeadlessFifoConfig& fifo) {
    const auto port = nodus_headless_declare_canvas_port(canvas, name, 0, 1);
    const auto boundary = nodus_headless_canvas_root_module(canvas);
    if (port < 0 || boundary < 0) throw std::runtime_error(std::string("Cannot expose the port ") + name);
    wire(canvas, {table, board_port(row, pin), boundary, port}, fifo, name);
}

NodusHeadlessFifoConfig packets(std::int32_t bytes, std::int32_t slots) { return {bytes, slots, 0, -1, 2, 0, 0}; }
NodusHeadlessFifoConfig tensors(std::int32_t slots, std::int32_t top_k = 0) {
    return {8, slots, top_k, nodus_headless_abstract_tensor_type_id(), 2, 16, 0};
}

// A machine's always-on power board: the objects' machines come on with the house.
Bytes always_on() { return latch_settings(3, 1.0, 0.0, 1); }

// ---- the map machine, found: its canvas, its chip table, its places ------------------------------------------------
struct MapSeat {
    NodusHeadlessGraph* canvas = nullptr;
    int table = -1;
    std::vector<std::string> places;
};

MapSeat map_seat(HouseBuild& h) {
    MapSeat seat;
    auto lines = h.lines_of("map_machine");
    if (lines.size() != 1) throw std::runtime_error("The house declares no single map machine");
    std::string circuit, board, chip;
    lines.front() >> std::quoted(circuit) >> std::quoted(board) >> std::quoted(chip);
    if (!lines.front()) throw std::runtime_error("Invalid placed map machine");
    seat.canvas = machine_canvas(h, circuit);
    NodusHeadlessGraph* where = nullptr;
    seat.table = nodus_headless_find_place(seat.canvas, ("@" + circuit + "/" + chip).c_str(), &where);
    if (seat.table < 0) throw std::runtime_error("The map machine has no table " + chip);
    for (auto& row : h.lines_of("map_place")) {
        std::string name;
        row >> std::quoted(name);
        seat.places.push_back(std::move(name));
    }
    return seat;
}

const char* const kFrameContract = "bytes 8 slots 2 type abstract-tensor dtype 16 empty skip";

// ---- the House Map's register ---------------------------------------------------------------------------------------
constexpr const char* kConsolePins[12] = {"seek", "freeze", "mute", "ban", "teleport", "floor",
                                          "follow", "zoom", "pan_left", "pan_right", "pan_up", "pan_down"};

// The console monitor's display: the map console's pictures drawn from the register's state (map_console_display), on its own
// table in the map machine, fed by the register's console state pin; its overlay, roster, view and map-player pixel go to the
// Phong raster row's ports 18, 19, 20 and 21. The monitor is the property file's: its size, its levels and its roster.
void lay_console_display(HouseBuild& h, const MapSeat& seat, int map_row, std::int64_t local) {
    auto monitor = h.lines_of("monitor");
    if (monitor.empty()) return;
    studio::machines::MapConsoleSettings settings;
    settings.local = local;
    settings.places = seat.places;
    {
        auto& line = monitor.front();
        int material{};
        double center[3]{}, right[3]{}, up[3]{};
        line >> material >> settings.width >> settings.height >> center[0] >> center[1] >> center[2] >> right[0] >> right[1] >> right[2] >>
            up[0] >> up[1] >> up[2] >> settings.knob_normal[0] >> settings.knob_normal[1] >> settings.knob_normal[2];
        if (!line || settings.width < 1 || settings.height < 1) throw std::runtime_error("Invalid map console monitor");
    }
    // The monitor's seek knob: the pose the property turns (monitor_knob_pose) and the control's centre (monitor_control seek).
    for (auto& line : h.lines_of("monitor_knob_pose")) line >> settings.knob_pose;
    for (auto& line : h.lines_of("monitor_control")) {
        std::string action;
        std::array<double, 3> center{};
        if (line >> action >> center[0] >> center[1] >> center[2] && action == "seek") settings.knob_center = center;
    }
    for (auto& line : h.lines_of("monitor_level")) {
        auto& level = settings.levels.emplace_back();
        line >> level.height >> level.x >> level.y >> level.scale;
        if (!line) throw std::runtime_error("Invalid map console level");
        if (line.rdbuf()->in_avail()) line >> level.tile[0] >> level.tile[1] >> level.tile[2] >> level.tile[3];
    }
    for (auto& line : h.lines_of("monitor_roster")) {
        line >> settings.roster_width >> settings.roster_height;
        if (!line || settings.roster_width < 1 || settings.roster_height < 1) throw std::runtime_error("Invalid map console roster");
    }
    const int table = h.table(seat.canvas, "Map console display");
    h.table_class(seat.canvas, table, std::string("nodus.table-class.v1\nclass MapConsoleDisplay\n") + kPowerBoardFields);
    h.power_board(seat.canvas, table, always_on(), {});
    const int row = h.row(seat.canvas, table, "map_console_display", saved(settings));
    wire(seat.canvas, {seat.table, board_port(map_row, studio::machines::map_console::pins + 4), table, board_port(row, 0)},
         tensors(2), "the map console's state");
    if (const auto raster = h.raster_board(); !raster.empty()) {
        const std::string from = "@Map console display.map_console_display:", to = "@" + raster + ".phong_raster:";
        for (int k = 0; k < 4; ++k) h.cable(from + std::to_string(k + 1) + " > " + to + std::to_string(18 + k), kFrameContract);
        // The seek knob's pose (the draw's pose extra, raster port 38), when the property names the knob.
        if (settings.knob_pose > 0) h.cable(from + "5 > " + to + "38", kFrameContract);
    }
}

// The map's register, to cable from; empty without one.
std::string map_register(HouseBuild& h) {
    if (!h.has("map_occupancy")) return {};
    std::string circuit, board, chip;
    auto map = h.lines_of("map_machine");
    if (map.size() != 1 || !(map.front() >> std::quoted(circuit) >> std::quoted(board) >> std::quoted(chip)))
        throw std::runtime_error("Invalid map machine");
    return circuit + "/" + chip;
}
// The board the browser players' picture comes from; empty in a house that admits no live ones.
std::string live_browser_source(HouseBuild& h) {
    std::string source;
    for (auto& rack : h.lines_of("map_compute_rack")) {
        std::string name;
        NodusHeadlessGraph* graph = nullptr;
        if (rack >> std::quoted(name) && nodus_headless_find_place(h.top, ("@" + name + "/Browser preview source").c_str(), &graph) >= 0)
            source = name + "/Browser preview source";
    }
    return h.has("map_avatar_pose") && h.has("map_walk_board") && h.has("map_joystick_reader") && h.pather_installed() ? source : "";
}
// Where everybody in the house stands, to a machine that must not move anything onto a player.
void cable_occupants(HouseBuild& h, const std::string& to) {
    if (const auto map = map_register(h); !map.empty() && h.has("map_avatar_pose"))
        h.cable("@" + map + ".house_map:avatar state > " + to, "bytes 8 slots 4 type abstract-tensor dtype 2 empty skip");
}

void lay_house_map(HouseBuild& h) {
    if (!h.has("map_occupancy")) return;
    const auto seat = map_seat(h);
    std::uint64_t capacity{}, identity_bytes{};
    std::int64_t floors{};
    const bool retain_inventory_on_disconnect = h.has("map_retain_player_inventory");
    {
        auto lines = h.lines_of("map_occupancy");
        if (lines.size() != 1) throw std::runtime_error("The house declares more than one occupancy");
        lines.front() >> capacity >> identity_bytes >> floors;
        if (!lines.front()) throw std::runtime_error("Invalid map occupancy");
    }
    if (identity_bytes < 2 || capacity == 0 || floors < 1) throw std::runtime_error("Invalid house occupant capacity");
    struct Occupant { std::string identity, room; bool local{}; std::array<double, 3> eye{}; };
    std::vector<Occupant> occupants;
    for (auto& row : h.lines_of("map_occupant")) {
        auto& o = occupants.emplace_back();
        row >> std::quoted(o.identity) >> std::quoted(o.room) >> o.local >> o.eye[0] >> o.eye[1] >> o.eye[2];
        if (!row || o.identity.empty() || o.identity.size() >= identity_bytes)
            throw std::runtime_error("Invalid map occupant");
    }
    if (occupants.size() > capacity) throw std::runtime_error("Invalid house occupant capacity");
    std::int64_t local = -1;
    for (std::size_t i = 0; i < occupants.size(); ++i)
        if (occupants[i].local) {
            if (local >= 0) throw std::runtime_error("Two occupants claim the local walking controls");
            local = static_cast<std::int64_t>(i);
        }
    if (local < 0) throw std::runtime_error("No local player in the house's MapState");

    // The register's row on the map chip's table, and its wires: the console's controls and the orders in, the state out.
    studio::machines::HouseMapSettings map_settings{local, capacity, identity_bytes};
    for(auto& line:h.lines_of("map_avatar_learning")) {
        std::string identity,owner,product;
        line>>std::quoted(identity)>>std::quoted(owner)>>std::quoted(product);
        if(!line||identity.empty()||owner.empty()||product.empty()||
            std::ranges::none_of(occupants,[&](const auto& o){return !o.local&&o.identity==identity;}))
            throw std::runtime_error("Invalid avatar learning occupant");
        map_settings.learning_actors.push_back(identity);
    }
    for (auto& line:h.lines_of("map_avatar_hit_group")) {
        studio::machines::AvatarHitGroup group;
        std::string zone;
        line >> group.instance >> group.actor >> std::quoted(zone) >> group.weight;
        if (!line || (zone!="core" && zone!="limb")) throw std::runtime_error("Invalid avatar hit group");
        group.zone=zone=="core"?studio::machines::AvatarHitGroup::core:studio::machines::AvatarHitGroup::limb;
        map_settings.hit_groups.push_back(group);
    }
    map_settings.circulation_enabled=h.has("map_avatar_circulation_law");
    const auto browser_source=live_browser_source(h);
    map_settings.player_journeys = h.has("map_player_journeys");
    map_settings.keyed_live_actors=!browser_source.empty()||map_settings.player_journeys;
    if (map_settings.keyed_live_actors && h.has("map_player_seat_board")) {
        auto& limits = map_settings.seat_limits.emplace();
        limits.reserved = 0;
        std::set<std::string> boards;
        for (auto& line : h.lines_of("map_player_seat_board")) {
            std::string board;
            std::uint32_t reserved{}, public_seats{};
            if (!(line >> std::quoted(board) >> reserved >> public_seats) || board.empty() ||
                reserved > 255 || public_seats > 255 || !boards.insert(board).second)
                throw std::runtime_error("Invalid player machine seat switches");
            limits.reserved += reserved;
            limits.public_seats += public_seats;
        }
        if (std::uint64_t(limits.reserved) + limits.public_seats > capacity - occupants.size())
            throw std::runtime_error("The map register has fewer player slots than its fitted player machines");
    }
    if (retain_inventory_on_disconnect && !map_settings.keyed_live_actors)
        throw std::runtime_error("Retained player inventory needs identity-keyed seats");
    map_settings.retain_inventory_on_disconnect = retain_inventory_on_disconnect;
    if(map_settings.keyed_live_actors) {
        const auto& spawn=occupants[local];map_settings.keyed_spawn_eye=spawn.eye;
        std::int64_t room=0;
        for(auto& place:h.lines_of("map_place")) {
            std::string label;if(place>>std::quoted(label)&&label==spawn.room){map_settings.keyed_spawn_room=room;break;}++room;
        }
        auto cameras=h.lines_of("camera");studio::Vec from{},target{};
        if(cameras.size()!=1||!(cameras.front()>>from[0]>>from[1]>>from[2]>>target[0]>>target[1]>>target[2])||map_settings.keyed_spawn_room<0)
            throw std::runtime_error("Live browser actor needs the authored entrance camera");
        map_settings.keyed_spawn_direction=studio::unit(studio::operator-(target,from));
    }
    const int row = h.row(seat.canvas, seat.table, "house_map", saved(map_settings));
    if(h.has("map_projectile_trigger")) {
        std::string circuit,board,chip,trigger;
        auto map=h.lines_of("map_machine"),triggers=h.lines_of("map_projectile_trigger");
        if(map.size()!=1||triggers.size()!=1||!(map.front()>>std::quoted(circuit)>>std::quoted(board)>>std::quoted(chip))||
           !(triggers.front()>>std::quoted(trigger)))throw std::runtime_error("Projectile impact needs its actual map actor receiver");
        h.cable("@"+trigger+" terminal.*:confirmed avatar impact > @"+circuit+"/"+chip+".house_map:confirmed avatar impact",
                "bytes "+std::to_string(sizeof(studio::machines::ConfirmedAvatarImpact))+" slots 32");
    }
    if(h.has("map_avatar_circulation_law")) {
        std::string circuit,board,chip;
        auto map=h.lines_of("map_machine");
        if(map.size()!=1 || !(map.front()>>std::quoted(circuit)>>std::quoted(board)>>std::quoted(chip)))
            throw std::runtime_error("Invalid map for circulation health");
        h.cable("@clinical_lab/avatar_rack/Circulation.avatar_circulation:health > @"+circuit+"/"+chip+".house_map:circulation health",
                "bytes 32 slots 32 empty skip");
        // The map's authored seat order must match the walk board's. This
        // uses its existing edit FIFO rather than a new walker pin.
        std::vector<std::string> seats;
        for(const auto& occupant:occupants)if(!occupant.local&&occupant.identity!="Resident")seats.push_back(occupant.identity);
        if(seats!=map_settings.learning_actors)throw std::runtime_error("Circulation admission does not match authored walker seats");
        auto walkers=h.lines_of("map_walk_board");std::string walker;
        if(walkers.size()!=1||!(walkers.front()>>std::quoted(walker)))throw std::runtime_error("Circulation requires native walker");
        h.cable("@"+circuit+"/"+chip+".house_map:actor admission > @"+walker+".walk_collide:edits",
                "bytes "+std::to_string(sizeof(studio::machines::WalkEdit))+" slots 32 empty skip");
    }
    if(map_settings.keyed_live_actors) {
        std::string circuit,board,chip,walker;auto map=h.lines_of("map_machine"),walkers=h.lines_of("map_walk_board");
        if(map.size()!=1||walkers.size()!=1||!(map.front()>>std::quoted(circuit)>>std::quoted(board)>>std::quoted(chip))||!(walkers.front()>>std::quoted(walker)))
            throw std::runtime_error("Live browser actor needs native map and walker");
        const auto source="@"+circuit+"/"+chip+".house_map:";
        if (map_settings.player_journeys) {
            const auto card=walker.substr(0,walker.rfind('.'))+".pather";
            const int input=studio::machines::map_console::pins+22+2*int(map_settings.learning_actors.size());
            port_in(seat.canvas,"player_destination",seat.table,row,input,packets(sizeof(studio::machines::MapPlayerJourney),8));
            h.cable(source+"player journey request > @"+card+".pather:player journey request",
                "bytes "+std::to_string(sizeof(studio::navigation::PlayerJourneyRequest))+" slots 8 empty skip");
        }
        if(!map_settings.circulation_enabled)
            h.cable(source+"actor admission > @"+walker+".walk_collide:edits","bytes "+std::to_string(sizeof(studio::machines::WalkEdit))+" slots 32 empty skip");
        if (!browser_source.empty()) {
            h.cable(source+"keyed actor camera > @"+browser_source+".browser_phong_preview_source:keyed actor camera",
                "bytes "+std::to_string(sizeof(studio::machines::MapActorMovement))+" slots 8 empty skip");
            auto recorders=h.lines_of("map_video_lab_vcr");std::string recorder;
            if(recorders.size()!=1||!(recorders.front()>>std::quoted(recorder)))throw std::runtime_error("Live browser return needs its existing recorder");
            h.cable(source+"recorded mode anchor > @"+recorder+"/Remote decision.remote_session:recorded mode anchor",
                "bytes "+std::to_string(sizeof(studio::machines::RecordedModeAnchor))+" slots 4 empty skip");
        } else {
            const int output=studio::machines::map_console::pins+19+2*int(map_settings.learning_actors.size());
            port_out(seat.canvas,"player_movement",seat.table,row,output,packets(sizeof(studio::machines::MapActorMovement),16));
            if (!h.has("map_video_lab_vcr"))
                port_in(seat.canvas,"player_control_event",seat.table,row,studio::machines::map_console::pins+10,
                    packets(sizeof(studio::machines::MapPlaybackEvent),32));
        }
    }
    for (int pin = 0; pin < studio::machines::map_console::pins; ++pin)
        port_in(seat.canvas, kConsolePins[pin], seat.table, row, pin, packets(sizeof(std::int64_t), 2));
    if(auto dishes=h.lines_of("map_data_dish");!dishes.empty()){
        std::string dish;
        dishes.front()>>std::quoted(dish);
        if(dishes.size()!=1 || dish.empty())throw std::runtime_error("Invalid map data dish");
        std::string circuit,board,chip;
        auto map=h.lines_of("map_machine");
        if(map.size()!=1 || !(map.front()>>std::quoted(circuit)>>std::quoted(board)>>std::quoted(chip)))
            throw std::runtime_error("Invalid map machine for data dish");
        h.cable("@"+dish+".data_dish:map order out > @"+circuit+"/"+chip+".house_map:orders",
                "bytes "+std::to_string(sizeof(studio::machines::MapOrder))+" slots 256 empty skip");
    } else port_in(seat.canvas, "map_order", seat.table, row, studio::machines::map_console::pins,
            packets(static_cast<std::int32_t>(sizeof(studio::machines::MapOrder)), 256));
    port_out(seat.canvas, "map_state", seat.table, row, studio::machines::map_console::pins + 1, tensors(2, 2));
    if(h.has("map_data_dish")) {
        std::string circuit,board,chip;
        auto map=h.lines_of("map_machine");
        if(map.size()!=1 || !(map.front()>>std::quoted(circuit)>>std::quoted(board)>>std::quoted(chip)))
            throw std::runtime_error("Invalid map machine for map state packets");
        const auto place = circuit+"/"+chip;
        if (map_settings.player_journeys)
            h.split(place,"house_map",{"network state"},8,true,true);
        h.cable("@"+place+".house_map:network state > @Map state packet.frame_tensor_packet:tensor in",
                "bytes 8 slots 4 type abstract-tensor dtype 2 empty skip");
    }
    if (h.has("map_walk_board") && h.has("map_joystick_reader")) {
        std::string walker,circuit,board,chip;
        auto boards=h.lines_of("map_walk_board");
        auto map=h.lines_of("map_machine");
        if(boards.size()!=1 || !(boards.front()>>std::quoted(walker)) ||
           map.size()!=1 || !(map.front()>>std::quoted(circuit)>>std::quoted(board)>>std::quoted(chip)))
            throw std::runtime_error("Invalid local walker map machine");
        h.cable("@"+walker+".walk_collide:local move > @"+circuit+"/"+chip+".house_map:local moves",
                "bytes "+std::to_string(sizeof(studio::machines::MapOrder))+" slots 64 empty skip");
    }
    if (h.has("map_avatar_pose")) {
        std::string walker,circuit,board,chip,resident,projector;
        auto boards=h.lines_of("map_walk_board");
        auto map=h.lines_of("map_machine");
        auto rack=h.lines_of("map_resident_rack");
        if(boards.size()!=1 || !(boards.front()>>std::quoted(walker)) ||
           map.size()!=1 || !(map.front()>>std::quoted(circuit)>>std::quoted(board)>>std::quoted(chip)) ||
           rack.size()!=1 || !(rack.front()>>std::quoted(resident)>>std::quoted(projector)))
            throw std::runtime_error("Invalid avatar projector map machine");
        h.split(circuit+"/"+chip,"house_map",{"avatar state"},8,true,true);
        h.cable("@"+circuit+"/"+chip+".house_map:avatar state > @Avatar Projector board.avatar_projector:occupants",
                "bytes 8 slots 4 type abstract-tensor dtype 2 empty skip");
        h.cable("@Avatar Projector board.avatar_projector:occupant poses > @"+walker+".walk_collide:edits",
                "bytes "+std::to_string(sizeof(studio::machines::WalkEdit))+" slots 64 empty skip");
    }
    // The walker is laid earlier. Connect its independent actors when the
    // receiving map register actually has its row and ports.
    if (map_settings.keyed_live_actors || std::ranges::any_of(occupants,[](const Occupant& occupant) {
            return !occupant.local && occupant.identity!="Resident";
        })) {
        std::string walker,circuit,board,chip;
        auto boards=h.lines_of("map_walk_board");
        auto map=h.lines_of("map_machine");
        if(boards.size()!=1 || !(boards.front()>>std::quoted(walker)) ||
           map.size()!=1 || !(map.front()>>std::quoted(circuit)>>std::quoted(board)>>std::quoted(chip)))
            throw std::runtime_error("Invalid actor map machine");
        h.cable("@"+walker+".walk_collide:actor moves > @"+circuit+"/"+chip+".house_map:actor moves",
                "bytes "+std::to_string(map_settings.keyed_live_actors?sizeof(studio::machines::MapActorMovement):sizeof(studio::machines::MapOrder))+" slots 64 empty skip");
        if(h.has("map_avatar_learning")||map_settings.keyed_live_actors||h.has("map_occupancy")) {
            h.cable("@"+walker+".walk_collide:live actor use > @"+circuit+"/"+chip+".house_map:live actor use",
                    "bytes "+std::to_string(sizeof(studio::machines::LiveUseIntent))+" slots 8 empty skip");
            if(!(h.pather_installed()&&h.has("map_video_lab_vcr")))
                h.cable("@"+circuit+"/"+chip+".house_map:admitted use > @"+walker+".walk_collide:admitted use",
                        "bytes "+std::to_string(sizeof(studio::machines::AdmittedUse))+" slots 8 empty skip");
        }
    }
    if (h.pather_installed() && h.has("map_video_lab_vcr")) {
        std::string walker;
        auto boards=h.lines_of("map_walk_board");
        if (boards.size()!=1 || !(boards.front()>>std::quoted(walker))) throw std::runtime_error("Invalid playback walker");
        const auto playback=walker.substr(0,walker.rfind('.'))+".playback_presented";
        std::string circuit,board,chip;
        auto map=h.lines_of("map_machine");
        if (map.size()!=1 || !(map.front()>>std::quoted(circuit)>>std::quoted(board)>>std::quoted(chip)))
            throw std::runtime_error("Invalid playback map machine");
        h.cable("@"+playback+".playback_presented:occupant > @"+circuit+"/"+chip+".house_map:playback moves",
                "bytes "+std::to_string(sizeof(studio::machines::MapOrder))+" slots 64 empty skip");
        h.cable("@"+playback+".playback_presented:ordered map > @"+circuit+"/"+chip+".house_map:ordered playback",
                "bytes "+std::to_string(sizeof(studio::machines::MapPlaybackEvent))+" slots 64 empty skip");
        h.cable("@"+circuit+"/"+chip+".house_map:admitted use > @"+walker+".walk_collide:admitted use",
                "bytes "+std::to_string(sizeof(studio::machines::AdmittedUse))+" slots 8 empty skip");
    }
    lay_console_display(h, seat, row, local);

    // The occupants as the table starts: each in its slot, its room and its feet, the local player selected.
    const auto cap = capacity;
    *static_cast<std::int64_t*>(column(seat.canvas, seat.table, "occupant_count", 1, "int64")) =
        static_cast<std::int64_t>(occupants.size());
    auto* rooms = static_cast<std::int64_t*>(column(seat.canvas, seat.table, "occupant_room", cap, "int64"));
    auto* identities =
        static_cast<std::int64_t*>(column(seat.canvas, seat.table, "occupant_identity", cap * identity_bytes, "int64"));
    auto* feet = static_cast<double*>(column(seat.canvas, seat.table, "occupant_feet", cap * 3, "float64"));
    (void)column(seat.canvas, seat.table, "occupant_flags", cap, "int64");   // every flag starts clear
    for (std::size_t i = 0; i < occupants.size(); ++i) {
        const auto& o = occupants[i];
        const auto place = std::find(seat.places.begin(), seat.places.end(), o.room);
        if (place == seat.places.end()) throw std::runtime_error("Occupant " + o.identity + " stands in no place of the map");
        rooms[i] = place - seat.places.begin();
        for (std::size_t k = 0; k < o.identity.size(); ++k)
            identities[i * identity_bytes + k] = static_cast<unsigned char>(o.identity[k]);
        feet[3 * i] = o.eye[0];
        feet[3 * i + 1] = o.eye[1] - studio::WalkActor::eye_height;
        feet[3 * i + 2] = o.eye[2];
    }
    *static_cast<std::int64_t*>(column(seat.canvas, seat.table, "occupant_selected", 1, "int64")) = local;
    *static_cast<std::int64_t*>(column(seat.canvas, seat.table, "monitor_floor", 1, "int64")) = -1;
    *static_cast<std::int64_t*>(column(seat.canvas, seat.table, "monitor_floors", 1, "int64")) = floors;
    int parent_module = -1, parent_row = -1;
    if (auto* parent = nodus_headless_canvas_parent(seat.canvas, &parent_module, &parent_row))
        nodus_headless_row_canvas(parent, parent_module, parent_row);
}

// ---- the units ------------------------------------------------------------------------------------------------------
// The book of units (engine_toy/manufacture.py): each manufactured or purchased object's accounting, from the map_unit
// lines ("<object path, its unit segment on it>" make model version lot batch serial made "made_by" "order"), laid as
// the starting records of the unit_register row on its own table of the Objects canvas. Every unit names an object of
// the house; the next serial is past every one laid. The fabricators ask the row for new units on its input.
void lay_units(HouseBuild& h, NodusHeadlessGraph* objects, const std::set<std::string>& paths) {
    studio::machines::UnitRegisterSettings book;
    std::set<std::uint64_t> serials;
    for (auto& row : h.lines_of("map_unit")) {
        studio::machines::UnitRecord unit;
        if (!(row >> std::quoted(unit.object) >> std::quoted(unit.make) >> std::quoted(unit.model) >> std::quoted(unit.version) >>
              std::quoted(unit.lot) >> std::quoted(unit.batch) >> unit.serial >> unit.made >> std::quoted(unit.made_by) >>
              std::quoted(unit.order)) ||
            unit.serial < 1 || !serials.insert(unit.serial).second || !paths.count(unit.object))
            throw std::runtime_error("Invalid map unit");
        // The object's path carries its own unit: its last segment is "<name>@<this record's code>".
        const auto segment = unit.object.substr(unit.object.rfind('/') + 1);
        const auto at = segment.find('@');
        if (at == std::string::npos || segment.compare(at + 1, std::string::npos, studio::machines::unit_code(unit)) != 0)
            throw std::runtime_error("A map unit's object does not carry its unit: " + unit.object);
        book.next_serial = std::max<std::uint64_t>(book.next_serial, unit.serial + 1);
        book.records.push_back(std::move(unit));
    }
    if (book.records.empty()) return;
    // One lane of the register for each fabricator that makes anything (build_fabricators cables them in this order).
    {
        std::set<std::string> makers;
        for (auto& row : h.lines_of("map_product")) {
            std::string machine;
            row >> std::quoted(machine);
            makers.insert(machine);
        }
        book.lanes = static_cast<std::uint32_t>(std::max<std::size_t>(1, makers.size()));
        if (book.lanes > studio::machines::unit_register_max_lanes) throw std::runtime_error("More fabricators than the unit register has lanes");
    }
    const int table = h.table(objects, "Unit register");
    h.table_class(objects, table, "nodus.table-class.v1\nclass unit-register\n" + std::string(kPowerBoardFields));
    h.power_board(objects, table, always_on(), {});
    h.row(objects, table, "unit_register", saved(book));
}

// ---- the objects ----------------------------------------------------------------------------------------------------
void lay_objects(HouseBuild& h) {
    if (!h.has("map_object_class")) return;
    struct Class { int index{}; std::string maker; int objects{}, fields{}; int table{-1}; };
    std::vector<Class> classes;
    for (auto& row : h.lines_of("map_object_class")) {
        auto& cls = classes.emplace_back();
        if (!(row >> cls.index >> std::quoted(cls.maker) >> cls.objects >> cls.fields) ||
            cls.index != static_cast<int>(classes.size()) - 1 || cls.objects <= 0 || cls.fields <= 0)
            throw std::runtime_error("Invalid map object class");
    }
    struct Name { int object_class{}, column{}; std::string path; };
    std::vector<Name> names;
    for (auto& row : h.lines_of("map_object")) {
        auto& name = names.emplace_back();
        if (!(row >> name.object_class >> name.column >> std::quoted(name.path)) || name.object_class < 0 ||
            name.object_class >= static_cast<int>(classes.size()) || name.column < 0 ||
            name.column >= classes[name.object_class].objects)
            throw std::runtime_error("Invalid map object");
    }
    std::string store_board;
    {
        auto lines = h.lines_of("map_object_store");
        std::string tool;
        if (lines.size() != 1 || !(lines.front() >> std::quoted(store_board) >> std::quoted(tool)) || store_board.empty())
            throw std::runtime_error("The house's objects have no interior design layer on the Blueprint");
    }
    // The Blueprint's interior design layer holds the Objects canvas, beside the geometry it sources: its board is
    // "<the Blueprint's machine>/<layer>".
    const auto owner = store_board.substr(0, store_board.rfind('/'));
    if (owner.size() == store_board.size()) throw std::runtime_error("The interior design layer has no Blueprint: " + store_board);
    const bool library = h.has("map_player_journeys");
    auto* owner_parent = h.room_of(owner).empty() ? machine_canvas(h, h.map_identity) : h.place_parent(owner);
    auto* holder = library ? h.machine(owner_parent, owner) : machine_canvas(h, owner);
    auto* objects = h.machine(holder, store_board);
    studio::machines::ObjectStoreSettings directory_settings{};

    for (auto& cls : classes) {
        const auto text = read_text(h.packaged("objects/" + std::to_string(cls.index) + ".class"));
        const auto cells = read_text(h.packaged("objects/" + std::to_string(cls.index) + ".i32"));
        nodus::TableClass layout;
        std::string why;
        if (!nodus::parse_table_class(text, &layout, &why) || layout.identity != cls.maker ||
            static_cast<int>(layout.fields.size()) != cls.fields + 2 ||
            cells.size() != std::size_t(cls.fields) * std::size_t(cls.objects) * sizeof(std::int32_t))
            throw std::runtime_error("Object class " + cls.maker + " does not match its record: " + why);
        cls.table = h.table(objects, cls.maker);
        h.table_class(objects, cls.table, text);
        for (int f = 0; f < cls.fields; ++f)
            std::memcpy(column(objects, cls.table, layout.fields[f].name, cls.objects, "int32"),
                        cells.data() + std::size_t(f) * cls.objects * sizeof(std::int32_t),
                        cls.objects * sizeof(std::int32_t));
        // The class's row: orders by identity in, its changed cells out.
        studio::machines::ObjectClassSettings settings;
        settings.object_class = static_cast<std::uint32_t>(cls.index);
        settings.bytes = layout.bytes;
        for (const auto& f : layout.fields) settings.fields.push_back({f.name, f.count, f.itemsize, f.offset, false});
        h.row(objects, cls.table, "object_class", saved(settings));
        if (library) directory_settings.instance_classes.push_back(settings);
    }
    // The sky: the heavens' object, its three fields fed by the heavens' boards (their cables are the house's).
    if (h.has("map_heavens")) {
        namespace m = studio::machines;
        auto& cls = classes.emplace_back();
        cls.index = static_cast<int>(classes.size()) - 1;
        cls.maker = "heavens-sky";
        cls.objects = 1;
        cls.fields = 3;
        const auto text = "nodus.table-class.v1\nclass " + cls.maker + "\nfield sky uint8 " + std::to_string(sizeof(m::SkyState)) +
                          "\nfield sky_texture uint8 " + std::to_string(sizeof(m::SkyTexture)) + "\nfield clouds uint8 " +
                          std::to_string(sizeof(m::CloudTexture)) + "\n";
        nodus::TableClass layout;
        std::string why;
        if (!nodus::parse_table_class(text, &layout, &why)) throw std::runtime_error("Cannot lay out the sky's object: " + why);
        cls.table = h.table(objects, cls.maker);
        h.table_class(objects, cls.table, text);
        m::ObjectClassSettings settings;
        settings.object_class = static_cast<std::uint32_t>(cls.index);
        settings.bytes = layout.bytes;
        for (const auto& f : layout.fields) settings.fields.push_back({f.name, f.count, f.itemsize, f.offset, true});
        h.row(objects, cls.table, "object_class", saved(settings));
        if (library) directory_settings.instance_classes.push_back(settings);
        names.push_back({cls.index, 0, cls.maker + "/sky"});
    }

    // The directory: each object's class, its column there, and its path; the store row is on it.
    std::string path_bytes;
    std::vector<std::int64_t> at{0};
    for (const auto& name : names) { path_bytes += name.path; at.push_back(static_cast<std::int64_t>(path_bytes.size())); }
    const auto count = names.size();
    const auto text = "nodus.table-class.v1\nclass object-directory\n" + std::string(kPowerBoardFields) + "field class int32 " +
                      std::to_string(count) + "\nfield column int32 " + std::to_string(count) + "\nfield name_at int64 " +
                      std::to_string(count + 1) + "\nfield names uint8 " + std::to_string(std::max<std::size_t>(path_bytes.size(), 1)) + "\n";
    const int directory = h.table(objects, "Object directory");
    const std::string directory_at = "@" + h.identity(objects, directory);
    h.table_class(objects, directory, text);
    auto* class_of = static_cast<std::int32_t*>(column(objects, directory, "class", count, "int32"));
    auto* column_of = static_cast<std::int32_t*>(column(objects, directory, "column", count, "int32"));
    for (std::size_t i = 0; i < count; ++i) { class_of[i] = names[i].object_class; column_of[i] = names[i].column; }
    std::memcpy(column(objects, directory, "name_at", count + 1, "int64"), at.data(), at.size() * sizeof(std::int64_t));
    std::memcpy(column(objects, directory, "names", std::max<std::size_t>(path_bytes.size(), 1), "uint8"),
                path_bytes.data(), path_bytes.size());
    const int next = h.power_board(objects, directory, always_on(), {});
    directory_settings.classes = static_cast<std::uint32_t>(classes.size());
    const int store = h.row(objects, directory, "object_store", saved(directory_settings));
    if (library) {
        port_in(objects,"instance_query",directory,store,2,packets(sizeof(studio::machines::ObjectInstanceQuery),4));
        port_out(objects,"instance_reply",directory,store,3,tensors(4));
    }
    (void)next; (void)store;
    {
        std::set<std::string> paths;
        for (const auto& name : names) paths.insert(name.path);
        lay_units(h, objects, paths);
    }
    // Each class announces its changes on its own cable to the reference copy: the layer's faculty over every class of
    // the house, invisible: they exist and carry, and are never drawn. Orders reach a class from the machines that move
    // its objects, not from the layer.
    for (const auto& cls : classes)
        h.cable("@" + h.identity(objects, cls.table) + ".*:changes > " + directory_at + ".*:class changes" +
                (library ? " " + std::to_string(cls.index) : std::string{}),
                "bytes 8 slots 8 type abstract-tensor dtype 16 medium invisible");
    // The authored cable owns the contract when present. Older property
    // exports have no declaration, so lay their original default connection.
    bool declared=false;
    for (auto& cable:h.lines_of("map_cable")) {
        std::string ends,contract;
        if (cable>>std::quoted(ends)>>std::quoted(contract))
            declared|=ends.starts_with(directory_at+".*:changes > @") && ends.ends_with(".*:objects");
    }
    if (!declared) for (auto& board : h.lines_of("map_compute_board")) {
        std::string phong, tool;
        if (!(board >> std::quoted(phong) >> std::quoted(tool)) || tool.find("phong") == std::string::npos) continue;
        h.cable(directory_at + ".*:changes > @" + phong + ".*:objects", "bytes 8 slots 8 type abstract-tensor dtype 16");
        break;
    }
}

// ---- the inventory --------------------------------------------------------------------------------------------------
struct Part {
    std::string identity, label, power_target, fabrication_key, machine_owner, chip_board, output_producer, output_recipe;
    std::string override_interface, fastening_tool;
    bool tool{}, requires_tool{}, lead{}, chassis{}, cover{}, workpiece{}, output_bin{}, output_item{}, rear_board{};
    bool plate_mount{}, override_socket{}, override_card{}, portable{};
    std::optional<studio::machines::InventoryGameItem> game_item;
    int programmer_socket{};
    int pose{-1};   // the part's pose in the scene (the property's inventory_part pose)
    std::array<double,3> center{}, normal{};
    double radius{};
    std::array<double,3> rest_origin{};
    bool has_rest_origin{};
    std::vector<std::size_t> release;
    std::optional<std::size_t> bench_parent, panel_cover, pcb_plate, pickup_bin, worn_by;
    struct MountVariant { std::size_t plate{}; int pose{}; std::string revision; };
    std::optional<MountVariant> mount_variant;
    struct KnobMount { std::size_t board{}; int plate{}; std::string revision; bool requires_revised_plate{}; };
    std::optional<KnobMount> knob_mount;
    std::vector<std::size_t> harness_plates;   // the first rear harness variant's plate seats
    bool has_harness{};
};

bool fabrication_hash(const std::string& key) {
    return key.size() == 64 && key.find_first_not_of("0123456789abcdef") == std::string::npos;
}

std::vector<Part> read_parts(HouseBuild& h) {
    std::vector<Part> parts;
    for (auto& row : h.lines_of("inventory_part")) {
        auto& part = parts.emplace_back();
        int pose{};
        double v[7]{};
        row >> std::quoted(part.identity) >> std::quoted(part.label) >> pose >> part.tool;
        part.pose = pose;
        for (auto& x : v) row >> x;   // center, normal, radius
        if (!row || part.identity.empty() || part.label.empty() || v[6] <= 0) throw std::runtime_error("Invalid inventory part");
        std::copy_n(v,3,part.center.begin());
        std::copy_n(v+3,3,part.normal.begin());
        part.radius=v[6];
        part.requires_tool = !part.tool;
        if (!row.eof()) row >> std::ws;
        if (!row.eof() && !(row >> part.requires_tool >> part.lead >> std::quoted(part.power_target)))
            throw std::runtime_error("Invalid inventory connection");
    }
    const auto at = [&](std::size_t index) -> Part& {
        if (index >= parts.size()) throw std::runtime_error("An inventory line names the part " + std::to_string(index) + " of " + std::to_string(parts.size()));
        return parts[index];
    };
    for (auto& row : h.lines_of("construction_tool")) {
        std::size_t item{};
        row >> item;
        row >> std::quoted(at(item).fastening_tool);
    }
    for (auto& row : h.lines_of("inventory_override")) {
        std::size_t index{};
        bool socket{};
        row >> index;
        auto& part = at(index);
        row >> std::quoted(part.override_interface) >> std::quoted(part.fabrication_key) >> socket;
        part.override_socket = socket;
        part.override_card = !socket;
        if (!row || part.override_interface.empty() || (!socket && part.fabrication_key.empty()))
            throw std::runtime_error("Invalid simulation card inventory part");
    }
    for (auto& row : h.lines_of("inventory_workpiece")) {
        std::size_t index{};
        if (!(row >> index)) throw std::runtime_error("Invalid bench workpiece");
        auto& part=at(index);
        part.workpiece = true;
        if (row >> std::ws && !row.eof()) {
            for (double& v : part.rest_origin) row >> v;
            if (!row) throw std::runtime_error("Invalid bench workpiece origin");
            part.has_rest_origin=true;
        }
    }
    for (auto& row : h.lines_of("inventory_portable")) {
        std::size_t index{};
        if (!(row >> index)) throw std::runtime_error("Invalid portable inventory item");
        at(index).portable = true;
    }
    // Who carries it at first, and so whose machine gives it its pose: on a back, on its stand, or out of sight.
    for (auto& row : h.lines_of("inventory_worn")) {
        std::size_t index{}, actor{};
        if (!(row >> index >> actor) || !at(index).portable || at(index).worn_by) throw std::runtime_error("Invalid worn inventory item");
        at(index).worn_by = actor;
    }
    for (auto& row : h.lines_of("inventory_game_item")) {
        std::size_t index{};
        studio::machines::InventoryGameItem item;
        unsigned loaded{};
        if (!(row >> index >> std::quoted(item.kind) >> std::quoted(item.mode) >> loaded) || loaded > 1)
            throw std::runtime_error("Invalid authored game inventory item");
        item.loaded=static_cast<std::uint8_t>(loaded);
        auto& part=at(index);
        if (!part.portable || part.game_item || !studio::machines::valid_game_item(item))
            throw std::runtime_error("Invalid authored game inventory custody");
        part.game_item=std::move(item);
    }
    for (auto& row : h.lines_of("inventory_output_bin")) {
        std::size_t index{};
        if (!(row >> index)) throw std::runtime_error("Invalid Fabricator inventory item");
        at(index).output_bin = true;
    }
    for (auto& row : h.lines_of("inventory_output_item")) {
        std::size_t index{}, bin{};
        auto& part = (row >> index, at(index));
        if (!(row >> bin >> std::quoted(part.fabrication_key)) ||
            ((!part.workpiece || !part.fabrication_key.empty()) && !fabrication_hash(part.fabrication_key)) ||
            bin >= parts.size() || !parts[bin].output_bin)
            throw std::runtime_error("Invalid manufactured item");
        part.output_item = true;
        part.pickup_bin = bin;
    }
    for (auto& row : h.lines_of("inventory_programmer_socket")) {
        std::size_t index{};
        int site{};
        if (!(row >> index >> site) || site < 1) throw std::runtime_error("Invalid programmer socket inventory part");
        auto& part = at(index);
        part.programmer_socket = site;
        if (!part.output_bin) {
            std::size_t bin{};
            if (!(row >> bin) || bin >= parts.size() || !parts[bin].output_bin) throw std::runtime_error("Invalid programmed chip geometry");
            part.output_item = true;
            part.pickup_bin = bin;
        }
    }
    for (auto& row : h.lines_of("inventory_output_producer")) {
        std::size_t index{};
        std::string producer;
        if (!(row >> index >> std::quoted(producer)) || producer.empty()) throw std::runtime_error("Invalid workpiece output producer");
        auto& part = at(index);
        part.output_producer = std::move(producer);
        if (!row.eof()) row >> std::ws;
        if (!row.eof() && !(row >> std::quoted(part.output_recipe))) throw std::runtime_error("Invalid workpiece output job");
    }
    for (auto& row : h.lines_of("inventory_chassis")) {
        std::size_t index{}, needed{};
        if (!(row >> index)) throw std::runtime_error("Invalid serviceable chassis");
        auto& part = at(index);
        part.chassis = true;
        double face[5]{};
        for (auto& x : face) row >> x;   // rest origin (3), half (2)
        if (!row) throw std::runtime_error("Invalid chassis face");
        std::copy_n(face,3,part.rest_origin.begin());
        part.has_rest_origin=true;
        while (row >> needed) part.release.push_back(needed);
    }
    for (auto& row : h.lines_of("inventory_service")) {
        std::size_t index{}, parent{}, needed{};
        bool cover{};
        if (!(row >> index >> parent >> cover) || parent >= parts.size() || !parts[parent].chassis)
            throw std::runtime_error("Invalid bench service part");
        auto& part = at(index);
        part.bench_parent = parent;
        part.cover = cover;
        row.clear();
        while (row >> needed) part.release.push_back(needed);
    }
    for (auto& row : h.lines_of("inventory_chip_seat")) {
        std::size_t index{};
        int cover{};
        if (!(row >> index >> cover) || cover < -1 || (cover >= 0 && (std::size_t(cover) >= parts.size() || !parts[cover].cover)))
            throw std::runtime_error("Invalid chip seat");
        auto& part = at(index);
        if (!(row >> std::quoted(part.chip_board) >> std::quoted(part.machine_owner)) || part.chip_board.empty() ||
            (cover >= 0 && (!part.bench_parent || part.bench_parent != parts[cover].bench_parent)))
            throw std::runtime_error("Invalid chip board");
        if (cover >= 0) part.panel_cover = std::size_t(cover);
        part.fabrication_key = part.chip_board;
    }
    for (auto& row : h.lines_of("inventory_panel_board")) {
        std::size_t index{}, cover{};
        auto& part = (row >> index, at(index));
        if (!(row >> cover >> std::quoted(part.fabrication_key) >> std::quoted(part.machine_owner)) || cover >= parts.size() ||
            !parts[cover].cover || !part.bench_parent || parts[cover].bench_parent != part.bench_parent ||
            (!part.fabrication_key.empty() && part.fabrication_key.size() != 64) || part.machine_owner.empty())
            throw std::runtime_error("Invalid bench PCB mount");
        part.panel_cover = cover;
        if (!row.eof()) row >> std::ws;
        if (!row.eof() && !(row >> part.rear_board)) throw std::runtime_error("Invalid PCB seat side");
    }
    for (auto& row : h.lines_of("inventory_plate_mount")) {
        std::size_t index{};
        row >> index;
        at(index).plate_mount = true;
    }
    for (auto& row : h.lines_of("inventory_pcb_plate")) {
        std::size_t index{}, plate{};
        if (!(row >> index >> plate) || plate >= parts.size() || plate == index) throw std::runtime_error("Invalid PCB faceplate dependency");
        at(index).pcb_plate = plate;
    }
    for (auto& row : h.lines_of("inventory_mount_variant")) {
        std::size_t index{}, plate{};
        int pose{};
        std::string revision;
        if (!(row >> index >> plate >> pose >> std::quoted(revision)) || plate >= parts.size() || !parts[plate].workpiece ||
            pose <= 0 || (!revision.empty() && revision.size() != 64))
            throw std::runtime_error("Invalid alternate mounting detail");
        at(index).mount_variant = Part::MountVariant{plate, pose, std::move(revision)};
    }
    for (auto& row : h.lines_of("inventory_harness_variant")) {
        std::size_t index{}, plate{};
        int pose{};
        bool revised{};
        if (!(row >> index >> pose) || pose <= 0) throw std::runtime_error("Invalid rear harness variant");
        auto& part = at(index);
        if (!part.lead) throw std::runtime_error("Invalid rear harness variant");
        std::vector<std::size_t> plates;
        while (row >> plate) {
            if (!(row >> revised) || plate >= parts.size()) throw std::runtime_error("Invalid harness plate seat");
            plates.push_back(plate);
        }
        if (plates.empty()) throw std::runtime_error("A revised harness needs its plate seats");
        if (!part.has_harness) { part.harness_plates = std::move(plates); part.has_harness = true; }
    }
    for (auto& row : h.lines_of("inventory_knob_mount")) {
        std::size_t index{};
        Part::KnobMount mount{};
        int shaft{}, cap{}, pointer{}, fitting{};
        double extension{};
        if (!(row >> index >> mount.board >> mount.plate >> shaft >> cap >> pointer >> fitting >> extension >>
              std::quoted(mount.revision)) || mount.plate < -1)
            throw std::runtime_error("Invalid workbench knob mount");
        if (!row.eof()) row >> mount.requires_revised_plate;
        auto& part = at(index);
        if (!part.bench_parent) throw std::runtime_error("Invalid workbench knob mount");
        part.knob_mount = std::move(mount);
    }
    return parts;
}

void lay_inventory(HouseBuild& h) {
    if (!h.has("map_inventory_board")) return;
    std::string board, tool;
    std::size_t items{}, width{}, actors{};
    {
        auto lines = h.lines_of("map_inventory_board");
        if (lines.size() != 1) throw std::runtime_error("The house declares more than one inventory board");
        lines.front() >> std::quoted(board) >> std::quoted(tool) >> items >> width >> actors;
        if (!lines.front()) throw std::runtime_error("Invalid House Map Server inventory board");
    }
    std::uint64_t occupant_capacity = h.has("map_blank_service_rack") && h.has("map_native_head_peer") ? 1 : 0;
    for (auto& row : h.lines_of("map_occupancy")) row >> occupant_capacity;
    const auto parts = read_parts(h);
    if (board.empty() || tool != "nodus.studio.inventory" || items != parts.size() || width != 10 || !actors ||
        actors != occupant_capacity)
        throw std::runtime_error("Invalid House Map Server inventory board");

    studio::machines::InventoryConfig config;
    const PlayerPermissions permissions(h.lines_of("map_player_rack"),h.lines_of("map_player_permission"));
    config.width = width;
    config.actors = actors;
    config.revisions.assign(items, {});
    config.output_items.assign(items, false);
    config.workpieces.assign(items, false);
    config.fixed_bins.assign(items, false);
    config.portable.assign(items, false);
    config.guest_actions.assign(items,0);
    std::size_t occupant{};
    for (auto& row : h.lines_of("map_occupant")) {
        std::string identity, room;
        bool local{};
        if (row >> std::quoted(identity) >> std::quoted(room) >> local && local) config.pickup_actor = occupant;
        ++occupant;
    }
    std::map<std::size_t, std::string> mount_revisions;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const auto& part = parts[i];
        if (part.bench_parent) config.bench_parent.emplace(i, *part.bench_parent);
        config.revisions[i] = part.fabrication_key;
        if (part.override_socket) config.override_sockets.emplace(i, part.override_interface);
        if (part.override_card) config.override_cards.emplace(i, part.override_interface);
        config.output_items[i] = part.output_item;
        if ((part.output_item || ((part.tool || part.portable) && !part.bench_parent)) && part.pose > 0)
            config.pickup_targets.emplace(i, studio::machines::InventoryPickupTarget{
                part.pose, part.center, part.normal, part.radius});
        config.workpieces[i] = part.workpiece;
        config.fixed_bins[i] = part.output_bin && !part.chassis;
        config.portable[i] = part.portable;
        // A fastener, chassis or installed component cannot become guest
        // equipment by adding a grant for its visible label.
        if (!part.chassis && !part.bench_parent && !part.cover && !part.requires_tool &&
            (part.portable || part.tool || part.output_item) && config.pickup_targets.contains(i)) {
            using Access = studio::machines::InventoryConfig;
            if (permissions.permits(part.identity,"pickup")) config.guest_actions[i] |= Access::pickup;
            if (permissions.permits(part.identity,"hold")) config.guest_actions[i] |= Access::hold;
            if (permissions.permits(part.identity,"fire")) config.guest_actions[i] |= Access::fire;
        }
        if (part.game_item) config.game_items.emplace(i,*part.game_item);
        if (part.identity == "freight_hall/shell/freight-hall-shell.lift_key") {
            if (!part.portable || !config.pickup_targets.contains(i) || config.lift_key)
                throw std::runtime_error("Invalid freight lift key");
            config.lift_key = i;
        }
        if (part.knob_mount) {
            const auto& mount = *part.knob_mount;
            if (mount.board >= items || !parts[mount.board].panel_cover || parts[mount.board].rear_board ||
                part.bench_parent != parts[mount.board].bench_parent ||
                (mount.plate >= 0 && (static_cast<std::size_t>(mount.plate) >= items || !parts[mount.plate].plate_mount ||
                                      parts[mount.plate].bench_parent != part.bench_parent)) ||
                (mount.requires_revised_plate && (mount.plate < 0 || !parts[mount.plate].mount_variant ||
                                                  parts[mount.board].pcb_plate != std::optional<std::size_t>(mount.plate))) ||
                !fabrication_hash(mount.revision))
                throw std::runtime_error("Invalid knob seat on a front-panel board");
            config.knobs.emplace(i, studio::machines::InventoryKnob{mount.board, mount.plate, mount.requires_revised_plate, mount.revision});
        }
        if (part.has_harness) config.harness_plates[i] = part.harness_plates;
        if (part.panel_cover) config.panel_cover.emplace(i, *part.panel_cover);
        if (!part.chip_board.empty() && !part.panel_cover) config.panel_cover.emplace(i, i);
        if (part.pcb_plate) {
            const auto plate = *part.pcb_plate;
            if (!part.mount_variant || !parts[plate].plate_mount || !parts[plate].mount_variant ||
                part.mount_variant->plate != parts[plate].mount_variant->plate ||
                part.bench_parent != parts[plate].bench_parent || part.panel_cover != parts[plate].panel_cover ||
                part.mount_variant->revision.empty() || part.fabrication_key.empty())
                throw std::runtime_error("Invalid paired faceplate and PCB seats");
            auto [parent, inserted] = config.mounts.try_emplace(plate, studio::machines::InventoryMount{{}, {}, parts[plate].mount_variant->plate});
            if (inserted) mount_revisions.emplace(plate, parts[plate].mount_variant->revision);
            parent->second.boards.push_back(i);
            mount_revisions.emplace(i, part.mount_variant->revision);
            config.mounts.emplace(i, studio::machines::InventoryMount{{}, plate, part.mount_variant->plate});
        } else if (part.panel_cover && !part.plate_mount && part.fabrication_key.empty()) {
            throw std::runtime_error("A PCB seat needs a fabrication revision");
        }
        if (!part.chassis && !part.cover) continue;
        if (std::any_of(part.release.begin(), part.release.end(), [i, items](std::size_t r) { return r >= items || r == i; }))
            throw std::runtime_error("Invalid assembly fastener list");
        config.release.emplace(i, part.release);
        if (part.chassis)
            for (const auto fastener : part.release) config.rack_mounts[fastener].push_back(i);
        if (part.cover) {
            std::optional<std::size_t> replacement;
            if (const auto& mount = part.mount_variant) {
                if (mount->plate >= items || !parts[mount->plate].workpiece || !parts[mount->plate].output_item ||
                    parts[mount->plate].output_recipe != "fold" || !fabrication_hash(mount->revision) ||
                    parts[mount->plate].fabrication_key != mount->revision)
                    throw std::runtime_error("Invalid folded cover workpiece");
                replacement = mount->plate;
                mount_revisions.emplace(i,mount->revision);
            }
            config.covers.emplace(i, replacement);
            for (const auto screw : part.release)
                if (!parts[screw].requires_tool || parts[screw].bench_parent != part.bench_parent ||
                    !config.cover_of_fastener.emplace(screw, i).second)
                    throw std::runtime_error("Invalid cover fastener");
        }
    }
    config.mount_revisions = std::move(mount_revisions);

    const auto add_fixed_target = [&](std::size_t item) {
        const auto& part = parts[item];
        const auto finite = [](double value) { return std::isfinite(value); };
        if (part.pose <= 0 || !finite(part.radius) || !std::ranges::all_of(part.center,finite) ||
            !std::ranges::all_of(part.normal,finite) ||
            std::ranges::none_of(part.normal,[](double value) { return value != 0.; }) ||
            std::ranges::count(parts,part.pose,&Part::pose) != 1 ||
            std::ranges::count(parts,part.identity,&Part::identity) != 1 ||
            !config.pickup_targets.emplace(item,studio::machines::InventoryPickupTarget{
                part.pose,part.center,part.normal,part.radius}).second)
            throw std::runtime_error("Invalid fixed inventory seat: " + part.identity);
    };
    for (auto& record : h.lines_of("inventory_fixed_service")) {
        std::size_t cover{};
        std::string wrench;
        if (!(record >> cover >> std::quoted(wrench)) || cover >= items || !parts[cover].cover ||
            parts[cover].output_item || !parts[cover].bench_parent || parts[cover].release.empty() ||
            !studio::machines::inventory_service_revision(wrench) ||
            !config.fixed_service.emplace(cover,wrench).second)
            throw std::runtime_error("Invalid fixed inventory cover or wrench revision");
        if (record >> std::ws && !record.eof()) throw std::runtime_error("Extra fixed inventory service fields");
        const auto& chassis = parts[*parts[cover].bench_parent];
        if (chassis.portable || chassis.output_item)
            throw std::runtime_error("A fixed inventory chassis cannot be portable");
        add_fixed_target(cover);
        for (auto bolt : parts[cover].release) {
            if (parts[bolt].portable || parts[bolt].output_item || parts[bolt].tool || parts[bolt].lead)
                throw std::runtime_error("Invalid fixed cover bolt: " + parts[bolt].identity);
            add_fixed_target(bolt);
        }
    }

    // What the fields hold at the start (the shell sent these to the board as its first load): the tool kinds, what
    // requires a tool, what is fitted at the start (covers, front-panel boards, the HAL chip, the Slime card) and what
    // a pickup bin has already released.
    std::vector<std::vector<std::int64_t>> start(static_cast<std::size_t>(studio::machines::InventoryField::count));
    using F = studio::machines::InventoryField;
    for (int f = 0; f < int(F::count); ++f)
        start[f].assign(F(f) == F::selected ? actors : F(f) == F::slots ? actors * width : F(f) == F::workbench ? 1 : items, 0);
    std::ranges::fill(start[std::size_t(F::selected)], 1);   // the first slot is in the hand: so is the first tool taken
    auto& kind = start[std::size_t(F::tool)];
    auto& requires_tool = start[std::size_t(F::requires_tool)];
    auto& installed = start[std::size_t(F::installed)];
    auto& released = start[std::size_t(F::output_released)];
    std::string hal_chip;
    for (auto& row : h.lines_of("map_hal_panel")) { std::string hal_board; row >> std::quoted(hal_board) >> std::quoted(hal_chip); }
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const auto& part = parts[i];
        if (!hal_chip.empty() && part.identity == hal_chip) installed[i] = std::int64_t(i + 1);
        kind[i] = part.tool ? (part.fastening_tool.empty() ? 1 : 2) : 0;
        requires_tool[i] = part.requires_tool;
        if ((part.panel_cover && part.chip_board.empty()) ||
            (part.knob_mount && !part.knob_mount->requires_revised_plate) || part.cover)
            installed[i] = std::int64_t(i + 1);
        if (part.output_item && !part.programmer_socket && part.output_producer.empty()) released[i] = 1;
        if (part.worn_by) {
            if (*part.worn_by >= actors) throw std::runtime_error("Nobody can wear " + part.identity);
            const auto slots = std::span(start[std::size_t(F::slots)]).subspan(*part.worn_by * width, width);
            const auto free = std::ranges::find(slots, 0);
            if (free == slots.end()) throw std::runtime_error("No slot for " + part.identity);
            *free = std::int64_t(i + 1);
            start[std::size_t(F::held_by)][i] = std::int64_t(*part.worn_by + 1);
        }
    }
    if (h.has("map_slime_particles")) {
        std::optional<std::size_t> card, scalar, batch;
        for (std::size_t i = 0; i < parts.size(); ++i) {
            if (parts[i].override_interface != "slime.core") continue;
            if (parts[i].override_socket) card = i;
            if (parts[i].fabrication_key == "slime-scalar") scalar = i;
            if (parts[i].fabrication_key == "slime-batch") batch = i;
        }
        if (!card || !scalar || !batch) throw std::runtime_error("Missing Slime card or spare parts bin");
        installed[*card] = std::int64_t(*scalar + 1);
    }
    config.initial = std::move(start);

    // The board: its table in the map machine, the inventory row, and the order, receipt, edit, load and state ports.
    const auto text = std::string("nodus.table-class.v1\nclass EntityInventory\n") + kPowerBoardFields +
                      "field command int64 3\nfield result int64 1\nfield workbench int64 1\n" +
                      "field tool_wear int64 " + std::to_string(items) + "\nfield tool int64 " + std::to_string(items) +
                      "\nfield requires_tool int64 " + std::to_string(items) + "\nfield held_by int64 " + std::to_string(items) +
                      "\nfield output_released int64 " + std::to_string(items) + "\nfield installed int64 " + std::to_string(items) +
                      "\nfield selected int64 " + std::to_string(actors) + "\nfield slots int64 " + std::to_string(width * actors) + "\n";
    auto* server=h.machine(h.house,board.substr(0,board.rfind('/')));
    const int table = h.table(server, board);
    h.table_class(server, table, text);
    h.power_board(server, table, always_on(), {});
    Bytes settings;
    {
        MemoryOutputArchive out;
        if (!studio::machines::inventory_format::save(config, out)) throw std::runtime_error("The inventory settings did not write");
        settings = out.bytes;
    }
    const int row = h.row(server, table, "inventory", settings);
    port_in(server, "inventory_order", table, row, 0, packets(sizeof(studio::machines::InventoryOrder), 64));
    if (!config.fixed_service.empty()) {
        port_in(server, "inventory_service_order", table, row, 20, packets(sizeof(studio::machines::InventoryServiceOrder), 64));
        if(h.has("map_player_journeys")) {
            auto boards=h.lines_of("map_walk_board");
            std::string walker;
            if(boards.size()!=1 || !(boards.front()>>std::quoted(walker)))
                throw std::runtime_error("Fitted service needs the player walker");
            h.cable("@"+walker+".walk_collide:player service use > @"+board+".inventory:inventory_service_order",
                    "bytes "+std::to_string(sizeof(studio::machines::InventoryServiceOrder))+" slots 64 empty skip");
        }
    }
    for (const auto& reader : h.inventory_readers) {
        if (reader.port == "unclaimed fire") continue;      // it goes by whatever works by the trigger first (lay_control_desk)
        h.split(board, "inventory", {reader.port}, 8, true, true);
        h.cable("@" + board + ".inventory:" + reader.port + " > " + reader.to, reader.contract);
    }
    // The number keys: the player's Game I/O chip (build_offices, laid before) chooses the slot.
    for (auto& reader : h.lines_of("map_joystick_reader")) {
        std::string stick, io;
        if (!(reader >> std::quoted(stick) >> std::quoted(io))) throw std::runtime_error("Invalid Joystick Reader");
        h.cable("@" + io + ".game_controller:inventory order > @" + board + ".inventory:inventory_order",
                "bytes " + std::to_string(sizeof(studio::machines::InventoryOrder)) + " slots 8 empty skip");
    }
    // A browser player's: the map, which admits them, says which slot they chose, and when they have left.
    if (const auto map = map_register(h); !map.empty() && (!live_browser_source(h).empty()||h.has("map_player_journeys")))
        h.cable("@" + map + ".house_map:inventory order > @" + board + ".inventory:inventory_order",
                "bytes " + std::to_string(sizeof(studio::machines::InventoryOrder)) + " slots 32 empty skip");
    // The head's hotbar, on its stream (build_offices, laid before): whose slots it watches in, those slots out.
    if (h.has("map_native_head_peer")) {
        h.cable("@Native head hotbar.tcp_byte_stream:receive > @" + board + ".inventory:slots watched", "bytes 8 slots 4 empty skip");
        h.cable("@" + board + ".inventory:slots > @Native head hotbar.tcp_byte_stream:send",
                "bytes " + std::to_string(sizeof(studio::machines::HotbarSlots)) + " slots 1 keep 1 empty skip");
    }
    // What everybody carries, to the live page by way of the data dish and to the head's own page (build_offices, laid
    // before); each asks for it when it comes, and the head's says what to take in the hand.
    auto dishes = h.lines_of("map_data_dish");
    const bool page = !dishes.empty() && h.has("map_occupancy"), head = h.has("map_native_head_peer");
    if ((page && (head || h.has("map_player_journeys"))) || (head && h.has("map_player_journeys")))
        h.split(board, "inventory", {"belongings"}, 8, true, true);
    const auto belongings = [&](const std::string& packet, const std::string& orders) {
        h.cable("@" + board + ".inventory:belongings > @" + packet + ".frame_tensor_packet:tensor in",
                "bytes 8 slots 1 keep 1 type abstract-tensor dtype 16 empty skip");
        h.cable("@" + orders + ".tcp_byte_stream:receive > @" + board + ".inventory:inventory_order",
                "bytes " + std::to_string(sizeof(studio::machines::InventoryOrder)) + " slots 8 empty skip");
    };
    if (page) {
        std::string dish;
        dishes.front() >> std::quoted(dish);
        belongings("Belongings packet", dish + "/network/belongings_ask");
    }
    if (head) belongings("Native head carried packet", "Native head carried");
    // The newest receipt is kept: orders wait while a receipt has no room, and nobody has to read this port.
    port_out(server, "inventory_receipt", table, row, 1, {sizeof(studio::machines::InventoryReceipt), 1, 1, -1, 2, 0, 0});
    // The shell's changes to the table as edits, a whole restored table as a load; the table back on its state wire.
    port_in(server, "inventory_edit", table, row, 2, packets(sizeof(studio::machines::InventoryEdit), 256));
    port_in(server, "inventory_load", table, row, 3, tensors(4));
    port_out(server, "inventory_state", table, row, 4, tensors(2, 2));
    for(auto& panel:h.lines_of("map_hal_panel")) {
        std::string hal_board;
        if(!(panel>>std::quoted(hal_board)) || hal_board.empty())throw std::runtime_error("Invalid HAL panel board");
        h.cable("@"+board+".inventory:state for installed sockets > @"+hal_board+"/physical supply.hal_supply:installed sockets",
                "bytes 8 slots 2 type abstract-tensor dtype 16 empty skip");
    }
    if (config.lift_key) {
        std::string walker;
        if (auto lines = h.lines_of("map_walk_board"); !lines.empty()) lines.front() >> std::quoted(walker);
        if (walker.empty()) throw std::runtime_error("A freight lift key needs a walker board");
        h.cable("@"+board+".inventory:lift key > @"+walker+".walk_collide:lift key",
                "bytes 1 slots 1 keep 1 empty skip");
    }
    // The parts out of the room (in a hand, a cover off its seat): the pose extra for the raster (port 36), from the
    // inventory's second state pin.
    if (const auto raster = h.raster_board(); !raster.empty() || !config.fixed_service.empty()) {
        studio::machines::InventoryPosesSettings poses;
        for (std::size_t i=0;i<parts.size();++i) {
            const auto& part=parts[i];
            auto& placed=poses.parts.emplace_back();
            placed.pose=part.worn_by ? -1 : part.pose;
            placed.panel_cover=part.panel_cover.has_value() || part.cover || !part.chip_board.empty();
            placed.output_item=part.output_item;
            if (part.bench_parent) placed.parent=std::int64_t(*part.bench_parent);
            placed.has_rest_origin=part.has_rest_origin;
            placed.rest_origin=part.rest_origin;
            if (part.mount_variant) {
                placed.variant_pose=part.mount_variant->pose;
                placed.variant_profile=std::int64_t(part.mount_variant->plate);
                placed.variant_seat=std::int64_t(part.pcb_plate.value_or(i));
            }
        }
        for (auto& line : h.lines_of("inventory_workbench")) {
            for (double& value : poses.workbench) line >> value;
            if (!line) throw std::runtime_error("Invalid inventory workbench");
            poses.has_workbench=1;
        }
        const int poses_table = h.table(server, "Inventory poses");
        h.table_class(server, poses_table, std::string("nodus.table-class.v1\nclass InventoryPoses\n") + kPowerBoardFields);
        h.power_board(server, poses_table, always_on(), {});
        const int poses_row = h.row(server, poses_table, "inventory_poses", saved(poses));
        wire(server, {table, board_port(row, 5), poses_table, board_port(poses_row, 0)}, tensors(2, 2), "the inventory's parts");
        if (!raster.empty()) {
            const auto place = h.identity(server, poses_table);
            if (h.has("map_player_journeys")) h.split(place, "inventory_poses", {"poses"}, 8, true, true);
            h.cable("@" + place + ".inventory_poses:poses > @" + raster + ".phong_raster:36",
                    "bytes 8 slots 2 type abstract-tensor dtype 16 empty skip");
        } else
            port_out(server,"inventory_pose_changes",poses_table,poses_row,1,tensors(2,2));
        for (auto& line : h.lines_of("map_view_rack")) {
            std::string camera;
            if (line >> std::quoted(camera) && !camera.empty())
                h.cable("@Inventory poses.inventory_poses:2 > @"+camera+".*:inventory_poses",
                        "bytes 8 slots 2 type abstract-tensor dtype 16 empty skip");
        }
    }
    int parent_module = -1, parent_row = -1;
    if (auto* parent = nodus_headless_canvas_parent(server, &parent_module, &parent_row))
        nodus_headless_row_canvas(parent, parent_module, parent_row);
}

// ---- the control desk and the Room edit asker -----------------------------------------------------------------------
struct ControlTarget { NodusHeadlessGraph* graph{}; int table{}, row{}; std::string name; };

void find_controls(NodusHeadlessGraph* graph, const std::string& controls_id, std::vector<ControlTarget>& out) {
    const int tables = nodus_headless_get_module_count(graph);
    for (int module = 0; module < tables; ++module) {
        const int rows = nodus_headless_get_module_row_count(graph, module);
        for (int row = 0; row < rows; ++row) {
            GP_CanvasModuleRowInfo info{};
            char id[512]{};
            if (nodus_headless_get_module_row(graph, module, row, &info, id, sizeof(id)) && same_tool(controls_id, id)) {
                char identity[256]{};
                if (nodus_headless_module_identity(graph, module, identity, sizeof(identity)) < 0)
                    throw std::runtime_error("A board with controls has no identity");
                out.push_back({graph, module, row, identity});
            }
            if (auto* nested = nodus_headless_row_canvas(graph, module, row)) find_controls(nested, controls_id, out);
        }
    }
}

// The Bright Studio's photo desk (map_photo_desk): its server's board, wired to what it moves and to the renderer. What
// it can photograph (photo_subject), the studio it does it in (photo_room, photo_lens) and the studio's movable units
// (studio_set) are the package's. Its buttons and the control desk's copy of the moved stands are the control desk's
// (lay_control_desk).
std::string photo_desk_board(HouseBuild& h) {
    std::string board;
    if (auto lines = h.lines_of("map_photo_desk"); !lines.empty()) lines.front() >> std::quoted(board);
    return board;
}
std::string photo_rack_board(HouseBuild& h) {
    std::string board;
    if (auto lines = h.lines_of("map_photo_rack"); !lines.empty()) lines.front() >> std::quoted(board);
    return board;
}
// A camera that takes the house's photos: the table of its head, and the table its spool (house/camera_spool.h) runs in,
// which is its Wi-Fi card (map_camera_wifi) when it has one. `head` is its place among the camera rack's heads; the
// carried camera has none there, and is exposed with the studio camera's lens.
struct CameraSeat {
    std::string owner, board, spool;
    std::int32_t head{};
    bool carried{};
    std::array<double, 6> pose{};
};
constexpr char kStudioCamera[] = "photo_studio/studio_camera";
std::vector<CameraSeat> camera_seats(HouseBuild& h) {
    std::vector<CameraSeat> seats;
    std::ifstream input(h.package / "camera-heads.txt");
    CameraSeat seat;
    for (std::int32_t k = 0; input >> std::quoted(seat.owner) >> std::quoted(seat.board); ++k) {
        for (auto& value : seat.pose) input >> value;
        if (!input) throw std::runtime_error("The camera head of " + seat.owner + " is invalid");
        seat.head = k;
        seat.spool = seat.board + " spool";
        seats.push_back(seat);
    }
    // A creature view looks through the eyes of a living thing: nobody photographs with it.
    for (auto& line : h.lines_of("map_creature_view")) {
        std::string rack, board;
        line >> std::quoted(rack) >> std::quoted(board);
        std::erase_if(seats, [&](const auto& s) { return s.board == board; });
    }
    const auto studio = std::ranges::find(seats, kStudioCamera, &CameraSeat::owner);
    if (studio == seats.end()) return {};
    const auto lens = *studio;
    for (auto& line : h.lines_of("map_camera_wifi")) {
        std::string owner, card;
        bool carried{};
        if (!(line >> std::quoted(owner) >> std::quoted(card) >> carried) || card.empty())
            throw std::runtime_error("The Wi-Fi card of the camera " + owner + " is invalid");
        if (carried) seats.push_back({owner, card + " head", card, lens.head, true, lens.pose});
        else if (const auto found = std::ranges::find(seats, owner, &CameraSeat::owner); found != seats.end()) found->spool = card;
        else throw std::runtime_error("The Wi-Fi camera " + owner + " has no head");
    }
    if (seats.size() > 8) throw std::runtime_error("The photo rack takes eight cameras");
    return seats;
}
// The photo rack's card: the row between the cameras' shutters and the renderer, which also switches the studio's lamps.
void lay_photo_rack(HouseBuild& h, const std::string& board, int cameras, bool share_phong = false) {
    using namespace studio::machines;
    PhotoSyncSettings sync;
    sync.cameras = cameras;
    std::int32_t outputs{};
    for (auto& line : h.lines_of("photo_rack_lamp")) {
        auto& l = sync.lamps.emplace_back();
        if (!(line >> std::quoted(l.group) >> l.output) || l.output < 0 || l.output > 64) throw std::runtime_error("The photo rack's lamp " + l.group + " is invalid");
        outputs = std::max(outputs, l.output);
    }
    sync.outputs.assign(std::size_t(outputs), 1);
    const auto slash = board.rfind('/');
    if (slash == std::string::npos) throw std::runtime_error(board + " names no machine");
    auto* canvas = h.machine(h.place_parent(board.substr(0, slash)), board.substr(0, slash), nullptr);
    const int table = h.table(canvas, board);
    const auto timing = crystal_timing_product(h);
    const double crystal = board_crystal(h, board);
    if (timing.empty() || !(crystal > 0.)) throw std::runtime_error(board + ": no timing-card product or fitted crystal");
    h.table_class(canvas, table, timed_class(h, timing, std::string("nodus.table-class.v1\nclass PhotoRack\n") + kPowerBoardFields));
    h.machine_power_board(canvas, table, board, always_on(), {});
    lay_timing_card(h, canvas, table, timing, "dt", crystal);
    h.row(canvas, table, "photo_sync", saved(sync));
    // The heads can use the same Phong shutter. The spool serializes them and routes
    // each reply to its own camera, including when several heads use the same ticket.
    if (share_phong) h.row(canvas, table, "camera_spool", saved(CameraSpoolSettings{cameras}));
}
// The photo rack's control units (map_photo_settings): each one's knobs are its table's fields, and what they are set to
// goes to the camera the selector names (house/photo_settings.h).
void lay_photo_settings(HouseBuild& h, const std::vector<CameraSeat>& seats) {
    using namespace studio::machines;
    struct Unit { std::string board, selector; PhotoSettingsSettings controls; };
    std::vector<Unit> units;
    for (auto& line : h.lines_of("map_photo_settings")) {
        auto& u = units.emplace_back();
        if (!(line >> std::quoted(u.board) >> std::quoted(u.selector)) || u.board.rfind('/') == std::string::npos)
            throw std::runtime_error("The photo control unit " + u.board + " is invalid");
    }
    if (units.empty()) return;
    for (auto& line : h.lines_of("photo_setting")) {
        std::string board;
        PhotoControl c;
        int whole{};
        std::size_t positions{};
        if (!(line >> std::quoted(board) >> std::quoted(c.field) >> std::quoted(c.name) >> c.start >> c.stops[0] >> c.stops[1] >> whole >> positions) ||
            positions > 64 || !(c.stops[0] <= c.start && c.start <= c.stops[1]))
            throw std::runtime_error("The photo control " + c.field + " is invalid");
        c.whole = std::uint8_t(whole);
        c.positions.resize(positions);
        for (auto& value : c.positions) line >> std::quoted(value);
        const auto unit = std::ranges::find(units, board, &Unit::board);
        if (!line || unit == units.end()) throw std::runtime_error("The photo control " + c.field + " belongs to no unit");
        unit->controls.controls.push_back(std::move(c));
    }
    std::vector<std::string> cameras;
    for (auto& line : h.lines_of("photo_setting_camera")) line >> std::quoted(cameras.emplace_back());
    const auto selecting = std::ranges::find_if(units, [](const Unit& u) { return !u.selector.empty(); });
    if (selecting == units.end() || cameras.empty() || cameras.size() > 8 || units.size() > 8)
        throw std::runtime_error("The photo control units have no camera selector");
    const std::string lines = "bytes 8 slots 2 type abstract-tensor dtype 7 empty skip", route = "@" + selecting->board + ".photo_settings_route:";
    for (const auto& u : units) {
        const auto machine = u.board.substr(0, u.board.rfind('/'));
        auto* canvas = h.machine(h.place_parent(machine), machine, nullptr);
        const int table = h.table(canvas, u.board);
        std::string fields;
        FieldInitSettings starts;
        for (const auto& c : u.controls.controls) {
            fields += "field " + c.field + " float64 1\n";
            starts.set_one(c.field, c.start);
        }
        if (!u.selector.empty()) {
            fields += "field " + u.selector + " float64 1\n";
            starts.set_one(u.selector, 0.);
        }
        h.table_class(canvas, table, std::string("nodus.table-class.v1\nclass PhotoSettings\n") + kPowerBoardFields + fields);
        h.machine_power_board(canvas, table, u.board, always_on(), {{"field_init", saved(starts)}});
        const auto photos = board_photos(h, u.board, [&](const std::string& field) {
            return (!u.selector.empty() && field == u.selector) ||
                   std::ranges::find(u.controls.controls, field, &PhotoControl::field) != u.controls.controls.end();
        });
        h.row(canvas, table, "board_controls", saved(photos));
        h.row(canvas, table, "photo_settings", saved(u.controls));
        if (!u.selector.empty())
            h.row(canvas, table, "photo_settings_route",
                  saved(PhotoSettingsRouteSettings{u.selector, std::int32_t(units.size()), std::int32_t(cameras.size())}));
    }
    for (std::size_t k = 0; k < units.size(); ++k)
        h.cable("@" + units[k].board + ".photo_settings:settings > " + route + "lines_" + std::to_string(k), lines);
    for (std::size_t k = 0; k < cameras.size(); ++k) {
        const auto seat = std::ranges::find_if(seats, [&](const CameraSeat& s) {
            return cameras[k] == (s.carried ? "player-camera" : s.owner);
        });
        if (seat != seats.end()) h.cable(route + "camera_" + std::to_string(k) + " > @" + seat->board + ".camera_head:photo settings", lines);
    }
}
void lay_photo_desk(HouseBuild& h) {
    const auto board = photo_desk_board(h);
    if (board.empty()) return;
    using namespace studio::machines;
    PhotoDeskSettings desk;
    const auto invalid = [&](const std::string& what) { return std::runtime_error("The photo desk's " + what + " is missing or invalid"); };
    for (auto& line : h.lines_of("photo_subject")) {
        auto& s = desk.subjects.emplace_back();
        std::size_t runs{};
        line >> std::quoted(s.name) >> std::quoted(s.title) >> std::quoted(s.side) >> s.yaw;
        for (auto* v : {&s.middle}) for (double& x : *v) line >> x;
        for (double& x : s.half) line >> x;
        for (auto* v : {&s.low, &s.high}) for (double& x : *v) line >> x;
        if (!(line >> runs) || !runs || runs > 100000) throw invalid("subject " + s.name);
        s.parts.resize(runs);
        for (auto& [first, count] : s.parts) line >> first >> count;
        if (!line) throw invalid("subject " + s.name);
    }
    read_photo_set(h, desk);
    if (auto cameras = h.lines_of("map_inventory_camera"); !cameras.empty()) {
        std::string identity;
        if (cameras.size() != 1 || !(cameras.front() >> std::quoted(identity)) || identity.empty())
            throw invalid("handheld camera");
        const auto parts = read_parts(h);
        const auto item = std::ranges::find(parts, identity, &Part::identity);
        if (item == parts.end() || !item->tool) throw invalid("handheld camera inventory tool");
        desk.handheld = item - parts.begin() + 1;
    }
    const auto seats = camera_seats(h);
    const auto studio_seat = std::ranges::find(seats, kStudioCamera, &CameraSeat::owner);
    if (studio_seat == seats.end()) throw invalid("studio camera");
    desk.head = studio_seat->head;
    std::copy_n(studio_seat->pose.begin(), 3, desk.eye.begin());
    std::copy_n(studio_seat->pose.begin() + 3, 3, desk.direction.begin());
    if (h.has("map_studio_spectral_photo"))
        for (const auto& seat : seats) {
            auto& c = desk.cameras.emplace_back(PhotoCamera{seat.owner, seat.head, {}, {}, std::uint8_t(seat.carried)});
            std::copy_n(seat.pose.begin(), 3, c.eye.begin());
            std::copy_n(seat.pose.begin() + 3, 3, c.direction.begin());
        }
    const auto slash = board.rfind('/');
    if (slash == std::string::npos) throw std::runtime_error(board + " names no machine");
    auto* canvas = h.machine(h.place_parent(board.substr(0, slash)), board.substr(0, slash), nullptr);
    const int table = h.table(canvas, board);
    // The card runs on the crystal fitted to it, as the dyno desk's does.
    const auto timing = crystal_timing_product(h);
    const double crystal = board_crystal(h, board);
    if (timing.empty() || !(crystal > 0.)) throw std::runtime_error(board + ": no timing-card product or fitted crystal");
    h.table_class(canvas, table, timed_class(h, timing, std::string("nodus.table-class.v1\nclass PhotoDesk\n") + kPowerBoardFields));
    h.machine_power_board(canvas, table, board, always_on(), {});
    lay_timing_card(h, canvas, table, timing, "dt", crystal);
    const int desk_row = h.row(canvas, table, "photo_desk", saved(desk));
    port_in(canvas, "house.photo_command", table, desk_row, 0, packets(sizeof(PhotoCommand), 8));

    std::string walker, camera;
    const auto raster = h.raster_board();
    if (auto lines = h.lines_of("map_walk_board"); !lines.empty()) lines.front() >> std::quoted(walker);
    if (auto lines = h.lines_of("map_view_rack"); !lines.empty()) lines.front() >> std::quoted(camera);
    if (walker.empty() || camera.empty() || raster.empty()) throw std::runtime_error("The photo desk needs the walk board, the view rack and the Phong renderer");
    const auto at = "@" + board + ".photo_desk:";
    auto spectral = h.lines_of("map_studio_spectral_photo");
    // Where its stands go: the walker moves them, and the control desk presses the controls on them where they now are.
    h.split(board, "photo_desk", {"stands"}, sizeof(WalkEdit), false, false);
    const std::string tensors = "bytes 8 slots 2 type abstract-tensor dtype 16 empty skip";
    // The album is a table of its own in the same machine, run on its own: the disk keeps nobody waiting.
    const int album = h.table(canvas, board + " album");
    h.table_class(canvas, album, std::string("nodus.table-class.v1\nclass PhotoAlbum\n") + kPowerBoardFields);
    h.machine_power_board(canvas, album, board + " album", always_on(), {});
    const auto folder = (h.home / (spectral.empty() ? "photos" : "studio-photos")).u8string();
    h.row(canvas, album, "photo_album", saved(PhotoAlbumSettings{{folder.begin(), folder.end()}}));
    if (!nodus_headless_set_module_exec_mode(canvas, album, 3)) throw std::runtime_error("Cannot run the photo album on its own");
    h.cable(at + "print > @" + board + " album.photo_album:prints", "bytes " + std::to_string(sizeof(PhotoPrint)) + " slots 2 empty wait");
    // Its second chip holds the lamps' dials: what each gives goes to the light board, from what its circuit delivers.
    StudioLightsSettings lamps;
    int studio_lights = -1;
    for (auto& line : h.lines_of("studio_lamp")) {
        auto& l = lamps.lamps.emplace_back();
        if (!(line >> std::quoted(l.group) >> std::quoted(l.profile) >> l.full >> l.level)) throw invalid("lamp " + l.group);
    }
    if (!lamps.lamps.empty()) {
        studio_lights = h.row(canvas, table, "studio_lights", saved(lamps));
        std::string light;
        for (auto& line : h.lines_of("map_compute_board")) {
            std::string name, chip;
            if (line >> std::quoted(name) >> std::quoted(chip) && chip == "nodus.studio.light") light = name;
        }
        if (light.empty()) throw std::runtime_error("The studio's lamps need the light board");
        const std::string text = "bytes 8 slots 2 type abstract-tensor dtype 16 empty skip";
        if (!spectral.empty()) h.split(board, "studio_lights", {"lamp levels"}, 8, true, true);
        h.cable("@" + board + ".studio_lights:lamp levels > @" + light + ".light_in:11", text);
        h.cable("@House power work.house_power_publish:light levels > @" + board + ".studio_lights:circuit levels", text);
    }
    h.cable(at + "stands > @" + walker + ".walk_collide:edits", "bytes " + std::to_string(sizeof(WalkEdit)) + " slots 64 empty skip");
    h.cable(at + "camera head > @" + camera + ".rack_camera:4", tensors);
    const auto head = "@" + studio_seat->board + ".camera_head:";
    const std::string shutter = head + "photo order", picture = head + "photo taken",
                      photos = "bytes " + std::to_string(sizeof(PhotoTaken)) + " slots 4 empty skip";
    if (spectral.empty()) {
        h.cable(head + "shutter > @" + raster + ".phong_raster:" + std::to_string(raster_photo_order_pin), tensors);
        h.cable("@" + raster + ".phong_raster:" + std::to_string(raster_photo_pin) + " > " + head + "image", photos);
    } else {
        h.cable("@" + camera + ".rack_camera:29 > " + at + "player pose",
                "bytes " + std::to_string(sizeof(PlayerPhotoPose)) + " slots 1 empty skip");
        if (auto readers = h.lines_of("map_joystick_reader"); desk.handheld && !readers.empty()) {
            std::string reader, controller;
            if (!(readers.front() >> std::quoted(reader) >> std::quoted(controller)) || controller.empty())
                throw invalid("player shutter controller");
            h.cable("@" + controller + ".game_controller:camera controls > " + at + "commands",
                    "bytes " + std::to_string(sizeof(PhotoCommand)) + " slots 4 empty skip");
        }
        if (desk.handheld) {
            const auto menu = "bytes " + std::to_string(sizeof(PlayerCameraMenu)) + " slots 1 keep 1 empty skip";
            if (h.has("map_native_head_peer"))
                h.cable(at + "camera menu > @Native head camera menu.tcp_byte_stream:send", menu);
            else
                port_out(canvas, "house.player_camera_menu", table, desk_row, 10, packets(sizeof(PlayerCameraMenu), 1));
        }
        std::string descriptor, retouch_descriptor, filament_descriptor;
        if (spectral.size() != 1 || !(spectral.front() >> std::quoted(descriptor)) || lamps.lamps.empty())
            throw invalid("Spectral exposure card");
        auto& recipe = spectral.front();
        recipe >> std::ws;
        if (!recipe.eof() && !(recipe >> std::quoted(retouch_descriptor)))
            throw invalid("Spectral HDR retouch card");
        recipe >> std::ws;
        if (!recipe.eof() && !(recipe >> std::quoted(filament_descriptor)))
            throw invalid("Fresnel chips");
        const auto row_library = h.home / "spectral-module-library";
        const auto python_card = [&](NodusHeadlessGraph* canvas, const std::string& name, const std::string& source) {
            const auto table = h.table(canvas, name);
            GP_PythonRowDeploymentReport report{};
            char tool[1024]{};
            if (!nodus_headless_deploy_python_row(h.packaged(source).string().c_str(), "cpython", nullptr, nullptr, nullptr, nullptr,
                    NODUS_REPO_ROOT, row_library.string().c_str(), &report, tool, sizeof(tool), nullptr, 0, nullptr, 0))
                throw invalid("Python firmware for " + name);
            const GP_CanvasModuleRowDesc rows[]{{0, 0, 1, 0, nullptr}, {1, 0, 0, 1, tool}, {2, 0, 1, 0, nullptr}};
            if (!nodus_headless_set_module_rows(canvas, table, rows, 3) ||
                !nodus_headless_set_module_exec_mode(canvas, table, 3))
                throw invalid(name);
            return table;
        };
        const NodusHeadlessFifoConfig bytes{8, 2, 0, nodus_headless_abstract_tensor_type_id(), 2, 7, 0};
        char error[512]{};
        // The dimmer's filaments, to every camera.
        NodusHeadlessGraph* dimmer_canvas = nullptr;
        int filaments = -1;
        if (!filament_descriptor.empty()) {
            constexpr std::array groups{"photo_studio/key_left", "photo_studio/key_right", "photo_studio/background"};
            auto channels = h.lines_of("photo_rack_fresnel");
            if (channels.size() != groups.size()) throw invalid("three Fresnel dimmer channels");
            for (std::size_t k = 0; k < channels.size(); ++k) {
                std::string group;
                std::size_t channel{};
                if (!(channels[k] >> std::quoted(group) >> channel) || group != groups[k] || channel != k + 1)
                    throw invalid("Fresnel dimmer channel");
            }
            const std::string dimmer = "photo_studio/photo_rack/dimmer", states = dimmer + " Fresnel chips/split";
            dimmer_canvas = h.machine(h.place_parent(dimmer), dimmer, nullptr);
            const auto chip = python_card(dimmer_canvas, dimmer + " Fresnel chips", filament_descriptor);
            port_in(canvas, "house.photo_dim", table, studio_lights, 0, packets(sizeof(StudioLampOrder), 8));
            if (nodus_headless_connect_across(canvas, table, board_port(studio_lights, 4), dimmer_canvas, chip, 0,
                    "Fresnel supply and dimmer controls", &bytes, error, sizeof(error)) < 0)
                throw std::runtime_error(std::string("Cannot wire the Fresnel dimmer: ") + error);
            h.split_table(dimmer_canvas, states, 8, true, true);
            NodusHeadlessGraph* found = nullptr;
            filaments = nodus_headless_find_place(h.top, ("@" + states).c_str(), &found);
            if (filaments < 0 || found != dimmer_canvas) throw invalid("Fresnel filament split");
            wire(dimmer_canvas, {chip, 1, filaments, board_port(0, 0)}, bytes, "Fresnel filament states");
        }
        std::string hdr_board;
        NodusHeadlessGraph* rack_canvas = nullptr;
        if (!retouch_descriptor.empty()) {
            for (auto& line : h.lines_of("map_compute_board")) {
                std::string board_name, tool;
                if ((line >> std::quoted(board_name) >> std::quoted(tool)) && tool == "nodus.studio.hdr") {
                    hdr_board = board_name;
                    break;
                }
            }
            if (hdr_board.empty() || nodus_headless_find_place(h.top, ("@" + hdr_board).c_str(), &rack_canvas) < 0 || !rack_canvas)
                throw invalid("HDR rack board for Marble Studio retouch");
        }
        const auto sync_board = photo_rack_board(h);
        const auto pin = [](std::size_t camera, int k) { return std::to_string(camera ? 6 + 4 * int(camera - 1) + k : k); };
        for (std::size_t k = 0; k < seats.size(); ++k) {
            const auto& seat = seats[k];
            const bool studio = seat.owner == kStudioCamera;
            const auto of = studio ? std::string{} : "/" + seat.owner;
            if (seat.carried) {
                // The carried camera's own head, exposed with the studio camera's lens.
                auto* held = h.machine(h.place_parent(seat.owner), seat.owner, nullptr);
                const int t = h.table(held, seat.board);
                std::vector<double> pose(seat.pose.begin(), seat.pose.end());
                pose.push_back(seat.head);
                h.table_class(held, t, std::string("nodus.table-class.v1\nclass StudioCameraHead\n") + kPowerBoardFields + "field pose float64 7\n");
                h.machine_power_board(held, t, seat.board, always_on(), {{"field_init", saved(FieldInitSettings{}.set("pose", pose))}});
                h.row(held, t, "camera_head");
            }
            NodusHeadlessGraph* head_canvas = nullptr;
            const auto head_table = nodus_headless_find_place(h.top, ("@" + seat.board).c_str(), &head_canvas);
            if (head_table < 0 || !head_canvas) throw invalid("Spectral camera head " + seat.board);
            int head_row = -1;
            for (int r = 0; r < nodus_headless_get_module_row_count(head_canvas, head_table); ++r) {
                GP_CanvasModuleRowInfo info{};
                char id[512]{};
                if (nodus_headless_get_module_row(head_canvas, head_table, r, &info, id, sizeof(id)) &&
                    std::string_view(id).starts_with("camera_head")) { head_row = r; break; }
            }
            if (head_row < 0) throw invalid("Spectral shutter row of " + seat.board);
            const auto worker = python_card(head_canvas, seat.board + " Spectral exposure", descriptor);
            wire(head_canvas, {head_table, board_port(head_row, 6), worker, 0}, bytes, "Spectral shutter");
            if (filaments >= 0) {
                port_out(head_canvas, ("house.photo_exposure_started" + of).c_str(), head_table, head_row, 9,
                         packets(sizeof(std::uint64_t), 4));
                if (nodus_headless_connect_across(dimmer_canvas, filaments, board_port(0, int(k) + 1), head_canvas, head_table,
                        board_port(head_row, 8), "Firing camera filament state", &bytes, error, sizeof(error)) < 0)
                    throw std::runtime_error(std::string("Cannot wire the filament state: ") + error);
            }
            if (!rack_canvas) {
                wire(head_canvas, {worker, 1, head_table, board_port(head_row, 7)}, bytes, "Spectral image return");
            } else {
                const auto retouch = python_card(rack_canvas, hdr_board + " retouch" + of, retouch_descriptor);
                if (nodus_headless_connect_across(head_canvas, worker, 1, rack_canvas, retouch, 0,
                        "Marble Studio completed HDR", &bytes, error, sizeof(error)) < 0 ||
                    nodus_headless_connect_across(rack_canvas, retouch, 1, head_canvas, head_table, board_port(head_row, 7),
                        "Marble Studio retouched image", &bytes, error, sizeof(error)) < 0)
                    throw std::runtime_error(std::string("Cannot wire Marble Studio HDR retouch: ") + error);
            }
            const auto here = "@" + seat.board + ".camera_head:";
            h.cable("@" + board + ".studio_lights:lamp levels > " + here + "lamp levels",
                    "bytes 8 slots 2 type abstract-tensor dtype 7 empty skip");
            if (studio && h.has("map_record_geometry")) {
                auto dishes = h.lines_of("map_data_dish");
                std::string dish;
                if (dishes.size() != 1 || !(dishes.front() >> std::quoted(dish)) || filament_descriptor.empty())
                    throw invalid("archived camera geometry and shutter timing");
                const auto settings = saved(CameraHeadSettings{true});
                if (!nodus_headless_set_row_state(head_canvas, head_table, head_row, settings.data(), settings.size()))
                    throw invalid("archived camera head settings");
                h.cable("@" + dish + ".data_dish:source geometry reference > " + here + "archive reference",
                        "bytes 16 slots 1 keep 1 empty skip");
            }
            // Its spool: the desk's orders wait in the camera, which fires the lamps and its head one picture at a time.
            // The studio camera's takes the desk's set pictures as well.
            const int requesters = studio ? 2 : 1;
            const int spool_table = h.table(head_canvas, seat.spool);
            h.table_class(head_canvas, spool_table, std::string("nodus.table-class.v1\nclass CameraSpool\n") + kPowerBoardFields);
            h.machine_power_board(head_canvas, spool_table, seat.spool, always_on(), {});
            const int spool_row = h.row(head_canvas, spool_table, "camera_spool", saved(CameraSpoolSettings{requesters}));
            port_out(head_canvas, ("house.camera_spool/" + seat.owner).c_str(), spool_table, spool_row, 2 * requesters + 2,
                     packets(sizeof(CameraSpoolState), 4));
            const auto spool = "@" + seat.spool + ".camera_spool:", lane = std::to_string(requesters - 1), number = std::to_string(k);
            if (studio) {
                h.cable(at + "photo order > " + spool + "order_0", tensors);
                h.cable(spool + "taken_0 > " + at + "photo", photos);
            }
            h.cable(at + "camera order " + number + " > " + spool + "order_" + lane, tensors);
            h.cable(spool + "taken_" + lane + " > " + at + "camera photo " + number, photos);
            if (sync_board.empty()) {
                h.cable(spool + "shutter > " + here + "photo order", tensors);
                h.cable(here + "photo taken > " + spool + "photo", photos);
            }
        }
        if (!sync_board.empty()) {
            lay_photo_rack(h, sync_board, int(seats.size()), true);
            const auto shared = "@" + sync_board + ".camera_spool:";
            h.cable(shared + "shutter > @" + raster + ".phong_raster:" + std::to_string(raster_studio_order_pin), tensors);
            h.cable("@" + raster + ".phong_raster:" + std::to_string(raster_studio_image_pin) + " > " + shared + "photo", photos);
            const auto sync = "@" + sync_board + ".photo_sync:";
            for (std::size_t k = 0; k < seats.size(); ++k) {
                const auto here = "@" + seats[k].board + ".camera_head:", spool = "@" + seats[k].spool + ".camera_spool:";
                h.cable(here + "shutter > " + shared + "order_" + std::to_string(k), tensors);
                h.cable(shared + "taken_" + std::to_string(k) + " > " + here + "image", photos);
                h.cable(spool + "shutter > " + sync + pin(k, 0), tensors);
                h.cable(sync + pin(k, 1) + " > " + here + "photo order", tensors);
                h.cable(here + "photo taken > " + sync + pin(k, 2), photos);
                h.cable(sync + pin(k, 3) + " > " + spool + "photo", photos);
            }
            h.cable(sync + "lamp levels > @" + board + ".studio_lights:rack levels", tensors);
        }
        lay_photo_settings(h, seats);
        return;
    }
    if (const auto rack = photo_rack_board(h); !rack.empty() && !lamps.lamps.empty()) {
        lay_photo_rack(h, rack, 1);
        const auto sync = "@" + rack + ".photo_sync:";
        h.cable(at + "photo order > " + sync + "photo order", tensors);
        h.cable(sync + "shutter > " + shutter, tensors);
        h.cable(picture + " > " + sync + "photo", photos);
        h.cable(sync + "photo taken > " + at + "photo", photos);
        h.cable(sync + "lamp levels > @" + board + ".studio_lights:rack levels", tensors);
    } else {
        h.cable(at + "photo order > " + shutter, tensors);
        h.cable(picture + " > " + at + "photo", photos);
    }
}

// The monitors that show a row's own picture (panel_screen: the glass, its place and pixels, whose picture it is): the
// row's newest picture to the renderer's port for that line.
void lay_panel_screens(HouseBuild& h) {
    const auto raster = h.raster_board();
    std::string readout;
    if (raster.empty()) return;
    if (auto lines = h.lines_of("map_dyno_cell"); !lines.empty()) lines.front() >> std::quoted(readout);
    const auto desk = photo_desk_board(h);
    int port = studio::machines::raster_panel_pin;
    for (auto& line : h.lines_of("panel_screen")) {
        std::string glass, shows;
        double skipped{};
        line >> std::quoted(glass);
        for (int i = 0; i < 13; ++i) line >> skipped;
        line >> std::quoted(shows);
        if (!line) throw std::runtime_error("Invalid monitor " + glass);
        if (port == studio::machines::raster_panel_pin + studio::machines::raster_panel_count)
            throw std::runtime_error("The renderer has no port for the monitor " + glass);
        if (shows=="photo_desk" && !desk.empty() && h.has("map_native_head_peer") && h.has("map_walk_board") && h.has("map_terminal"))
            h.cable("@Terminal switch.terminal_switch:"+glass+" > @"+desk+".photo_desk:terminal",
                    "bytes "+std::to_string(sizeof(studio::machines::TerminalDelivery))+" slots 16 empty skip");
        const std::string from = shows == "photo_desk" && !desk.empty() ? desk + ".photo_desk:screen"
                               : shows == "EngineCycleSim" && !readout.empty() ? readout + ".dyno_readout:0" : "";
        if (!from.empty())
            h.cable("@" + from + " > @" + raster + ".phong_raster:" + std::to_string(port),
                    "bytes 8 slots 2 type abstract-tensor dtype 16 empty skip");
        ++port;
    }
}

// What is drawn as this graph's own cables shows what they carry (map_graph_light "<settings>" <the panel_screen it paints>): the
// row (house/graph_light.cpp) asks the map's own canvas for its readings, on a hook port of its own.
void lay_graph_light(HouseBuild& h) {
    for (auto& line : h.lines_of("map_graph_light")) {
        std::string product;
        int panel{};
        if (!(line >> std::quoted(product) >> panel) || panel < 0 || panel >= studio::machines::raster_panel_count || h.raster_board().empty())
            throw std::runtime_error("Invalid graph light");
        std::ifstream file(h.packaged(product),std::ios::binary);
        const std::string settings{std::istreambuf_iterator<char>(file),{}};
        if (settings.empty()) throw std::runtime_error("Cannot read " + product);
        const std::uint64_t size = settings.size();
        MemoryOutputArchive state;
        state.write(&size,sizeof(size));
        state.write(settings.data(),settings.size());
        const std::string name = "Graph light";
        const int table = h.table(h.top,name);
        h.row(h.top,table,"graph_light",state.bytes);
        const int port = nodus_headless_declare_canvas_port(h.top,"graph_light",GP_CANVAS_PORT_HOOK,0), root = nodus_headless_canvas_root_module(h.top);
        if (port < 0 || root < 0) throw std::runtime_error("The map has no hook for its graph's light");
        lay_cable(h.top,{table,row_contact(0,1),root,port},tensors(8));
        lay_cable(h.top,{root,port,table,row_contact(0,0)},tensors(8));
        h.cable("@" + name + ".graph_light:2 > @" + h.raster_board() + ".phong_raster:" + std::to_string(studio::machines::raster_panel_pin + panel),
                "bytes 8 slots 1 keep 1 type abstract-tensor empty skip");
        h.own_clocks.push_back(name);
    }
}

// A level's own camera, where nothing else orders the renderer's photographs. map_level_camera "<camera>" <seconds from round to round>,
// then map_level_shot "<name>" <eye> <direction> <degrees high> <width> <height> <exposure>, each a photograph in the level's album.
void lay_level_camera(HouseBuild& h) {
    using namespace studio::machines;
    if (!h.has("map_level_camera")) return;
    FacePhotoSettings camera;
    std::string name;
    if (!(h.lines_of("map_level_camera").front() >> std::quoted(name) >> camera.every)) throw std::runtime_error("Invalid level camera");
    for (auto& line : h.lines_of("map_level_shot")) {
        auto& shot = camera.shots.emplace_back();
        std::string title;
        PhotoOrder order;
        order.ticket = camera.shots.size();
        line >> std::quoted(title);
        for (auto* v : {&order.eye, &order.direction}) for (double& x : *v) line >> x;
        line >> order.vertical_fov >> order.width >> order.height >> order.ev;
        if (!line || title.empty()) throw std::runtime_error("Invalid photograph of " + name);
        std::copy_n(title.begin(), std::min(title.size(), shot.print.name.size() - 1), shot.print.name.begin());
        shot.print.title = shot.print.name;
        shot.print.side = {'v', 'i', 'e', 'w'};
        shot.print.middle = order.eye;
        shot.print.distance = shot.print.scale = 1.;
        shot.request = encode_photo_order(order);
        if (!decode_photo_order(shot.request)) throw std::runtime_error("Invalid photograph " + title);
    }
    const auto raster = h.raster_board();
    if (camera.shots.empty() || raster.empty()) throw std::runtime_error(name + " has nothing to photograph");
    const auto folder = (h.home / "photos").u8string();
    const int table = h.table(h.top, name), album = h.table(h.top, name + " album");
    h.power_board(h.top, table, always_on(), {});
    h.row(h.top, table, "face_photo", saved(camera));
    h.power_board(h.top, album, always_on(), {});
    h.row(h.top, album, "photo_album", saved(PhotoAlbumSettings{{folder.begin(), folder.end()}}));
    if (!nodus_headless_set_module_exec_mode(h.top, album, 3)) throw std::runtime_error("Cannot run " + name + "'s album on its own");
    // "any", as for the rack's camera (build_offices): a photograph goes on where no live picture is asked for.
    h.cable("@" + name + ".face_photo:shutter > @" + raster + ".phong_raster:" + std::to_string(studio::machines::raster_photo_order_pin),
            "bytes 8 slots 1 type abstract-tensor dtype 16 empty any");
    h.cable("@" + raster + ".phong_raster:" + std::to_string(studio::machines::raster_photo_pin) + " > @" + name + ".face_photo:photo",
            "bytes " + std::to_string(sizeof(PhotoTaken)) + " slots 2 empty skip");
    h.cable("@" + name + ".face_photo:print > @" + name + " album.photo_album:prints", "bytes " + std::to_string(sizeof(PhotoPrint)) + " slots 2 empty any");
}

// The wall press (wall_press_* lines): the row that moves a wall with the Room editor tool. It takes the hand's uses and
// trigger pulls after the inventory and hands on what is not for a wall (lay_control_desk); the Room edit card answers it
// (lay_edit_asker). Its parts are the walker's, and the soil outside a wall is the ground's when the house has one.
constexpr const char* kWallPress = "Wall press";
// A body the walker moves by orders, other than the player's own and the Resident's: what it uses goes by the map to the controls.
bool actors_use_controls(const HouseBuild& h) {
    for (auto& row : h.lines_of("map_occupant")) {
        std::string identity, room;
        bool local{};
        if (row >> std::quoted(identity) >> std::quoted(room) >> local && !local && identity != "Resident") return true;
    }
    return false;
}
bool lays_wall_press(const HouseBuild& h) {
    return h.has("wall_press_target") && h.has("map_edit_clearance") && h.has("map_walk_board") && h.has("map_inventory_board");
}
void lay_wall_press(HouseBuild& h) {
    if (!lays_wall_press(h)) return;
    using namespace studio::machines;
    WallPressSettings press;
    {   // The worker is the old shell's; the lawn's level is its last value.
        auto lines = h.lines_of("wall_press_worker");
        std::string skipped;
        if (lines.size() != 1) throw std::runtime_error("The wall press needs one wall_press_worker line");
        for (int i = 0; i < 6; ++i) lines.front() >> std::quoted(skipped);
        if (!(lines.front() >> press.grade)) throw std::runtime_error("Invalid wall press grade");
    }
    // A wall's soil and its parts are the lines after its own.
    std::ifstream scene(h.package / "studio-property.sdl.txt");
    if (!scene) throw std::runtime_error("Cannot read the house's scene for its walls");
    const auto wall = [&]() -> WallPressWall& {
        if (press.walls.empty()) throw std::runtime_error("A wall press line belongs to no wall");
        return press.walls.back();
    };
    for (std::string text; std::getline(scene, text);) {
        if (!text.starts_with("wall_press_")) continue;
        std::istringstream line(text);
        std::string kind;
        line >> kind;
        if (kind == "wall_press_target") {
            auto& w = press.walls.emplace_back();
            bool opening{};
            line >> std::quoted(w.key) >> std::quoted(w.label) >> w.axis >> w.plane;
            for (auto* v : {&w.low, &w.high}) for (double& x : *v) line >> x;
            line >> w.sign >> w.forward >> w.inward >> opening;
            if (!line || (w.axis != 0 && w.axis != 2) || (w.sign != 1 && w.sign != -1) || w.forward < 0. || w.inward < 0.)
                throw std::runtime_error("Invalid wall press target " + w.key);
        } else if (kind == "wall_press_soil") {
            auto& w = wall();
            line >> w.speed >> w.soil_start >> w.cavity >> w.saved_heave >> w.area;
            for (double& x : w.lawn) line >> x;
            if (!line || !(w.speed > 0.)) throw std::runtime_error("Invalid wall press soil of " + w.key);
        } else if (kind == "wall_press_member") {
            WallPressMember m;
            if (!(line >> m.pose >> m.mode >> m.anchor) || m.pose <= 0 || m.mode < 0 || m.mode > 2)
                throw std::runtime_error("Invalid part of the wall " + wall().key);
            wall().members.push_back(m);
        } else if (kind == "wall_press_tile") {
            std::int32_t pose{};
            if (!(line >> pose) || pose <= 0) throw std::runtime_error("Invalid wall press tile");
            press.tiles.push_back(pose);
        }
    }
    std::int64_t item = 0;
    for (auto& row : h.lines_of("inventory_part")) {
        std::string identity, name;
        if (row >> std::quoted(identity) >> std::quoted(name) && name == "Room editor") {
            if (press.tool >= 0) throw std::runtime_error("The house has two Room editors");
            press.tool = item;
        }
        ++item;
    }
    if (press.tool < 0) throw std::runtime_error("The Room editor is not among the inventory's parts");
    std::string walker;
    h.lines_of("map_walk_board").front() >> std::quoted(walker);
    const int table = h.table(h.house, kWallPress);
    h.table_class(h.house, table, std::string("nodus.table-class.v1\nclass WallPress\n") + kPowerBoardFields);
    h.power_board(h.house, table, always_on(), {});
    h.row(h.house, table, "wall_press", saved(press));
    const std::string at = std::string("@") + kWallPress + ".wall_press:";
    h.split(walker, "walk_collide", {"control aim"}, sizeof(InventoryPickupRay), false, true);
    h.cable("@" + walker + ".walk_collide:control aim > " + at + "aim", "bytes " + std::to_string(sizeof(InventoryPickupRay)) + " slots 8 empty skip");
    h.cable(at + "walker edits > @" + walker + ".walk_collide:edits", "bytes " + std::to_string(sizeof(WalkEdit)) + " slots 64 empty skip");
    cable_occupants(h, at + "occupants");
    NodusHeadlessGraph* ground = nullptr;
    if (nodus_headless_find_place(h.top, "@Pond ground", &ground) >= 0)
        h.cable(at + "ground order > @Pond ground.pond_ground:orders", "bytes " + std::to_string(sizeof(GroundOrder)) + " slots 64 empty skip");
}

void lay_control_desk(HouseBuild& h) {
    const auto controls_id = h.tool_id("board_controls");
    if (controls_id.empty()) throw std::runtime_error("The row board_controls did not build");
    std::vector<ControlTarget> targets;
    find_controls(h.top, controls_id, targets);
    // One use ray has one receiver. When there are physical face controls, the control desk takes it first and
    // passes unmatched rays to the inventory. Otherwise the inventory takes it directly.
    std::string walker, inventory;
    if (auto lines=h.lines_of("map_walk_board"); !lines.empty()) lines.front() >> std::quoted(walker);
    if (auto lines=h.lines_of("map_inventory_board"); !lines.empty()) lines.front() >> std::quoted(inventory);
    const auto ray_contract="bytes " + std::to_string(sizeof(studio::machines::InventoryPickupRay)) + " slots 8";
    const auto from_walker="@"+walker+".walk_collide:pickup ray";
    const auto to_inventory="@"+inventory+".inventory:aimed pickup";
    const auto to_walker="@"+walker+".walk_collide:unclaimed use";
    const bool actor_uses = ((h.pather_installed() && h.has("map_video_lab_vcr")) ||
        h.has("map_avatar_learning") || h.has("map_player_journeys") || actors_use_controls(h)) && h.has("map_occupancy") && !walker.empty();
    const auto actor_contract="bytes "+std::to_string(sizeof(studio::machines::ActorUseRay))+" slots 8 empty skip";
    const auto actor_from="@"+walker+".walk_collide:actor use ray";
    const auto actor_inventory="@"+inventory+".inventory:actor pickup";
    const auto actor_return="@"+walker+".walk_collide:actor unclaimed use";
    // The ground is the hand's last taker before the walker's doors: with the shovel held, a use aimed at soil, at
    // turf or at the pond's liner is the ground's, and any other goes on. The inventory tells it what each player holds,
    // and passes it a pull of the trigger that fired nothing (the shovel's trigger fills). A use of a browser player's
    // goes the same way on its own cable, which says whose it is.
    NodusHeadlessGraph* ground_canvas = nullptr;
    const bool ground = !walker.empty() && !inventory.empty() &&
                        nodus_headless_find_place(h.top, "@Pond ground", &ground_canvas) >= 0;
    // The wall press comes before it: with the Room editor held, a use or a pull aimed at a wall is the wall's.
    const auto fire_contract="bytes "+std::to_string(sizeof(studio::machines::AdmittedFire))+" slots 8 empty skip";
    const auto hands_contract="bytes "+std::to_string(sizeof(studio::machines::ActorHand))+" slots 64 empty skip";
    std::string hand="@"+inventory+".inventory:";
    const bool wall_press = lays_wall_press(h);
    const bool handheld = !inventory.empty() && h.has("map_inventory_camera") &&
                          h.has("map_studio_spectral_photo") && !photo_desk_board(h).empty();
    const auto cable_stocks = h.lines_of("map_bnc_stock");
    const auto triggers = std::ranges::count_if(h.inventory_readers, [](const auto& reader) { return reader.port == "unclaimed fire"; });
    const bool triggered = triggers > 0;
    if ((wall_press && ground) || (handheld && (wall_press || ground)) ||
        (!cable_stocks.empty() && (wall_press || ground || handheld || cable_stocks.size() > 1)))
        h.split(inventory,"inventory",{"hands"},sizeof(studio::machines::ActorHand),false,false);
    for (const auto& stock : cable_stocks) {
        auto fields = std::istringstream(stock.str());
        std::string bench;
        if (inventory.empty() || !(fields >> std::quoted(bench))) throw std::runtime_error("Cable stock needs inventory");
        h.cable(hand+"hands > @"+bench+"/Cable stock.bench_cable_stock:hands",
                "bytes "+std::to_string(sizeof(studio::machines::ActorHand))+" slots 64 empty "+(h.has("map_bnc_mesh")?"skip":"any"));
        h.cable("@"+bench+"/Cable stock.bench_cable_stock:stock remaining > "+hand+"edits",
                "bytes "+std::to_string(sizeof(studio::machines::InventoryEdit))+" slots 8 empty skip");
    }
    if (handheld) {
        if (wall_press || ground || triggered)
            h.split(inventory,"inventory",{"unclaimed fire"},sizeof(studio::machines::AdmittedFire),false,false);
        const auto desk = "@" + photo_desk_board(h) + ".photo_desk:";
        h.cable(hand+"hands > "+desk+"player hands",hands_contract);
        h.cable(hand+"unclaimed fire > "+desk+"camera use",fire_contract);
    }
    if (wall_press) {
        const std::string press=std::string("@")+kWallPress+".wall_press:";
        h.cable(hand+"hands > "+press+"hands",hands_contract);
        h.cable(hand+"unclaimed use > "+press+"use ray",ray_contract+" empty skip");
        h.cable(hand+"unclaimed fire > "+press+"trigger",fire_contract);
        if(actor_uses)h.cable(hand+"actor unclaimed use > "+press+"actor use ray",actor_contract);
        hand=press;
    }
    // What a machine of the level works by the trigger (build_chips) hears it once the wall has not taken it. A port feeds one cable,
    // so each of several gets its own from a split.
    if (triggers > 1 && (wall_press || !handheld))
        h.split(wall_press ? std::string(kWallPress) : inventory, wall_press ? "wall_press" : "inventory", {"unclaimed fire"},
                sizeof(studio::machines::AdmittedFire), false, false);
    for (const auto& reader : h.inventory_readers) {
        if (reader.port != "unclaimed fire") continue;
        if (ground) throw std::runtime_error("Two take the trigger after the wall press: the ground and "+reader.to);
        h.cable(hand+"unclaimed fire > "+reader.to,reader.contract);
    }
    if (ground) {
        h.cable(hand+"unclaimed use > @Pond ground.pond_ground:use ray",ray_contract+" empty skip");
        h.cable("@Pond ground.pond_ground:unclaimed use > "+to_walker,ray_contract);
        h.cable("@"+inventory+".inventory:hands > @Pond ground.pond_ground:hands",hands_contract);
        h.cable(hand+"unclaimed fire > @Pond ground.pond_ground:trigger",fire_contract);
        if(actor_uses)h.cable(hand+"actor unclaimed use > @Pond ground.pond_ground:actor use ray",actor_contract);
        cable_occupants(h,"@Pond ground.pond_ground:occupants");
        hand="@Pond ground.pond_ground:";
    } else if (!walker.empty() && !inventory.empty())
        h.cable(hand+"unclaimed use > "+to_walker,ray_contract);
    if(actor_uses&&!inventory.empty())
        h.cable(hand+"actor unclaimed use > "+actor_return,actor_contract);
    // A pull of the trigger goes from the walker through the map, which admits it, to the hand: for the pistols, and for the
    // tools that work by it (the wall press, the ground), so also in a house with no projectile trigger board.
    if(!inventory.empty()&&!walker.empty()&&h.has("map_occupancy")) {
        std::string circuit,board,chip;
        auto map=h.lines_of("map_machine");
        if(map.size()!=1||!(map.front()>>std::quoted(circuit)>>std::quoted(board)>>std::quoted(chip)))
            throw std::runtime_error("Invalid fire admission map machine");
        h.cable("@"+circuit+"/"+chip+".house_map:admitted fire > @"+inventory+".inventory:admitted fire",fire_contract);
        h.cable("@"+walker+".walk_collide:live fire > @"+circuit+"/"+chip+".house_map:live fire",
                "bytes "+std::to_string(sizeof(studio::machines::LiveFireIntent))+" slots 8 empty skip");
    }
    // A level whose own machine takes the shot has the trigger board alone, without the house's flight boards.
    if(!inventory.empty()&&(h.has("map_projectile_trigger")||h.has("map_projectile_trigger_board"))) {
        auto triggers=h.lines_of(h.has("map_projectile_trigger")?"map_projectile_trigger":"map_projectile_trigger_board");
        std::string destination;
        if(triggers.size()!=1||!(triggers.front()>>std::quoted(destination))||destination.empty())
            throw std::runtime_error("Invalid projectile trigger board");
        h.cable("@"+inventory+".inventory:shot request > @"+destination+".projectile_trigger:actor shot request",
                "bytes "+std::to_string(sizeof(studio::machines::ActorShotRequest))+" slots 64 empty skip");
    }
    studio::machines::ControlDeskSettings desk{static_cast<int>(targets.size())};
    std::uint64_t occupant{};
    for (auto& line:h.lines_of("map_occupant")) {
        std::string identity, room;
        bool local{};
        if (line>>std::quoted(identity)>>std::quoted(room)>>local && local) desk.local_actor=occupant;
        ++occupant;
    }
    // The sheet machines' own momentary buttons are face_control records on their physical panel.
    std::map<std::string,int> sheet_boards;
    for (auto& line : h.lines_of("map_sheet_motion")) {
        std::string board;
        line >> std::quoted(board);
        const auto it=std::ranges::find_if(targets,[&](const auto& t){return t.name==board;});
        if (it!=targets.end()) sheet_boards.emplace(board.substr(0,board.rfind('/')),int(it-targets.begin()));
    }
    // The dyno console's controls are pulsed fields of its card's table, as the sheet machines' buttons are.
    int dyno_board=-1;
    for (auto& line : h.lines_of("map_dyno_cell")) {
        std::string board;
        line >> std::quoted(board);
        const auto it=std::ranges::find_if(targets,[&](const auto& t){return t.name==board;});
        if (it==targets.end()) throw std::runtime_error("The dyno cell's card "+board+" has no controls row");
        dyno_board=int(it-targets.begin());
    }
    using namespace studio::machines;
    std::map<std::string,std::string> compute;
    for (auto& line:h.lines_of("map_compute_board")) {
        std::string board,chip;
        if (line>>std::quoted(board)>>std::quoted(chip)) compute[chip]=board;
    }
    std::string camera,filter,blueprint,matrix,map_circuit,map_board,map_chip;
    if (auto lines=h.lines_of("map_view_rack");!lines.empty()) lines.front()>>std::quoted(camera)>>std::quoted(filter);
    if (auto lines=h.lines_of("map_blueprint");!lines.empty()) lines.front()>>std::quoted(blueprint);
    if (auto lines=h.lines_of("map_video_matrix");!lines.empty()) lines.front()>>std::quoted(matrix);
    std::string joystick, recorder;
    if (auto readers=h.lines_of("map_joystick_reader"); readers.size()==1) readers.front()>>std::quoted(joystick);
    if (auto lines=h.lines_of("map_video_lab_vcr"); lines.size()==1) lines.front()>>std::quoted(recorder);
    std::vector<std::string> camera_heads;
    if (std::ifstream input(h.package/"camera-heads.txt");input)
        for (std::string owner,board;input>>std::quoted(owner)>>std::quoted(board);) {
            std::array<double,6> pose{};
            for(auto& value:pose) input>>value;
            if(!input)throw std::runtime_error("Invalid placed camera head");
            camera_heads.push_back(owner);
        }
    if (auto lines=h.lines_of("map_machine");!lines.empty()) lines.front()>>std::quoted(map_circuit)>>std::quoted(map_board)>>std::quoted(map_chip);
    const auto photo_desk=photo_desk_board(h), photo_rack=photo_rack_board(h);
    const auto photo_seats=h.has("map_studio_spectral_photo") && !photo_desk.empty() ? camera_seats(h) : std::vector<CameraSeat>{};
    std::vector<std::string> native_targets;
    const auto route=[&](ControlFace& face,const std::string& target,const auto& packet,bool tensor=false) {
        const int size=tensor?-1:int(sizeof(packet));
        const auto found=std::ranges::find(native_targets,target);
        if (found==native_targets.end()) {
            face.native_output=int(native_targets.size());
            native_targets.push_back(target);
            desk.native_outputs.push_back(size);
        } else {
            face.native_output=int(found-native_targets.begin());
            if (desk.native_outputs[face.native_output]!=size)
                throw std::runtime_error("Inconsistent native control packet at "+target);
        }
        const auto* bytes=reinterpret_cast<const std::uint8_t*>(&packet);
        face.native_packet.assign(bytes,bytes+sizeof(packet));
    };
    const auto circuits=rocker_circuits(h);
    const auto chips=chip_controls(h);
    // A latch that lets go of what someone carries: it goes back to where it is kept. Of actor -1 it takes it from whoever presses.
    std::map<std::string,studio::machines::InventoryOrder> releases;
    for (auto& line : h.lines_of("map_item_release")) {
        std::string control;
        std::int64_t item{}, actor{};
        if (!(line >> std::quoted(control) >> item >> actor) || inventory.empty() || !releases.try_emplace(control,studio::machines::InventoryOrder{0,actor,7,item}).second)
            throw std::runtime_error("Invalid item release "+control);
    }
    const auto action_index=[](const auto& names,const std::string& action) {
        const auto found=std::ranges::find(names,action);
        return found==names.end()?-1:int(found-names.begin());
    };
    std::map<std::string,std::pair<std::string,BoardControl>> bench_controls;
    for (auto& line : h.lines_of("map_bench_scalar")) {
        std::string target, physical, field;
        BoardControl control;
        std::string kind;
        if (!(line >> std::quoted(target) >> std::quoted(physical) >> std::quoted(field) >> control.lo >> kind) ||
            field.size() >= control.field.size()) continue;
        NodusHeadlessGraph* where = nullptr;
        const auto module = nodus_headless_find_place(h.top, ("@" + target).c_str(), &where);
        std::uint64_t count{};
        const char* storage{};
        if (module < 0 || !where ||
            !nodus_headless_module_object_field(where, module, field.c_str(), &count, &storage) ||
            count != 1 || !storage || std::string_view(storage) != "float64") continue;
        std::ranges::copy(field, control.field.begin());
        control.op = kind == "scale" ? BoardControl::detent_scale :
                     kind == "switch" ? BoardControl::detent_cycle :
                     kind == "sign" ? BoardControl::detent_sign : BoardControl::detent_add;
        // Older bench records used 1 as the step for their two-position switches.
        control.hi = kind == "switch" ? std::max(2., control.lo) : 0.;
        bench_controls.emplace(physical, std::pair{target, control});
    }
    const std::array<std::string,5> camera_actions{"lens","focus","iris","back","finder"};
    std::vector<std::string> adjustments;
    for (auto& line : h.lines_of("map_compute_light_adjustable"))
        line >> std::quoted(adjustments.emplace_back());
    const std::array<std::string,6> light_source_actions{"source_select","source_adjust","source_falloff","source_priority","source_group","source_all"};
    const std::array<std::string,6> blueprint_actions{"map","reference","previous","next","publish","wall"};
    const PlayerPermissions permissions(h.lines_of("map_player_rack"),h.lines_of("map_player_permission"));
    for (auto& line : h.lines_of("face_control")) {
        std::string owner,identity,label,machine,action;
        bool drag{};
        if (!(line >> std::quoted(owner) >> std::quoted(identity) >> std::quoted(label) >>
              std::quoted(machine) >> std::quoted(action) >> drag)) continue;
        const auto found=sheet_boards.find(owner);
        ControlFace face;
        face.field=action; face.board=-1; face.identity=identity;
        face.guest_allowed=!permissions.fitted(owner)&&permissions.permits(identity,action);
        const auto detents=[&](ControlSteps type,std::uint16_t offset) {
            if (drag) { face.steps=type; face.steps_offset=offset; }
        };
        if (const auto bench = bench_controls.find(identity); bench != bench_controls.end()) {
            const auto board = std::ranges::find(targets, bench->second.first, &ControlTarget::name);
            if (board == targets.end()) continue;
            face.board = int(board - targets.begin());
            face.field = bench->second.second.field.data();
            const auto* packet = reinterpret_cast<const std::uint8_t*>(&bench->second.second);
            face.native_packet.assign(packet, packet + sizeof(BoardControl));
            detents(ControlSteps::real, offsetof(BoardControl, value));
        } else if (machine=="nodus.studio.photo_settings") {
            throw std::runtime_error("The photo control "+identity+" has no record on the control engine (map_bench_scalar)");
        } else if ((machine=="nodus.studio.joystick_reader" || machine=="joystick") && (action=="select" || action=="pad_select") &&
                   !joystick.empty() && joystick.substr(0,joystick.rfind('/'))==owner) {
            route(face,"@"+joystick+".joystick_reader:pad selector",std::int32_t{});
            detents(ControlSteps::integer,0);
        } else if (machine=="bench_cable_stock" && !drag) {
            CableJackPress press;
            std::istringstream jack(action);
            if (!(jack >> press.jack)) throw std::runtime_error("Invalid BNC face control " + identity);
            route(face, "@"+owner.substr(0, owner.find('/'))+"/Cable stock.bench_cable_stock:plug", press);
            face.actor_offset=offsetof(CableJackPress, actor);
        } else if (found!=sheet_boards.end() && !drag && (action=="start" || action=="pause" || action=="select"))
            face.board=found->second;
        else if (machine=="dyno_cell_chip:dyno_cell" && dyno_board>=0) {
            const auto& card = targets.at(dyno_board);
            if (card.name.substr(0,card.name.rfind('/')) != owner) continue;
            face.board=dyno_board;
            std::uint64_t count{};
            const char* storage{};
            if (drag && nodus_headless_module_object_field(card.graph, card.table, action.c_str(), &count, &storage)
                    && count == 1 && storage && std::string_view(storage) == "float64") {
                // Older cell cards carry only boolean contacts. Keep their single click.
                BoardControl turn{};
                if (action.size() >= turn.field.size()) throw std::runtime_error("Invalid dyno pin " + action);
                std::ranges::copy(action, turn.field.begin());
                turn.op = BoardControl::turn;
                turn.value = 1.;
                const auto* bytes = reinterpret_cast<const std::uint8_t*>(&turn);
                face.native_packet.assign(bytes, bytes + sizeof(turn));
                detents(ControlSteps::real, offsetof(BoardControl, value));
            }
        }
        else if (const auto release=releases.find(identity); release!=releases.end()) {
            if(drag)continue;
            face.field="release";
            route(face,"@"+inventory+".inventory:inventory_order",release->second);
            if (!release->second.actor.valid()) face.actor_offset=offsetof(studio::machines::InventoryOrder,actor);
        }
        else if (const auto chip=chips.find(identity); chip!=chips.end()) {
            BoardControl press{};
            std::memcpy(&press,chip->second.press.data(),sizeof(press));
            face.field=press.field.data();
            route(face,"@"+chip->second.board+".board_controls:0",press);
        }
        else if (machine=="nodus.studio.phong.panel" && compute.contains("nodus.studio.phong.raster")) {
            const int code=action_index(phong_actions,action);
            if(code<0)continue;
            route(face,"@"+compute.at("nodus.studio.phong.raster")+".phong_panel:controls",PhongControl{code,0});
            detents(ControlSteps::integer, offsetof(PhongControl, steps));
        } else if (machine=="nodus.studio.hdr" && compute.contains("nodus.studio.hdr") && (action=="manual" || action=="trim_ev")) {
            route(face,"@"+compute.at("nodus.studio.hdr")+".hdr_normalizer:controls",HdrControl{action=="manual"?HdrControl::manual:HdrControl::trim,0});
            detents(ControlSteps::integer, offsetof(HdrControl, steps));
        } else if (machine=="nodus.studio.geometry.camera" && !camera.empty()) {
            const int code=action_index(camera_actions,action);
            if(code<0)continue;
            route(face,"@"+camera+".rack_camera:13",std::array<double,3>{double(camera_order::detent),double(code),0.},true);
            detents(ControlSteps::real, 2*sizeof(double));
        } else if (machine=="nodus.studio.geometry.filter" && !camera.empty() && (action=="mesh_detail" || action=="sampled_visibility")) {
            route(face,"@"+camera+".rack_camera:13",std::array<double,2>{double(action=="mesh_detail"?camera_order::detail:camera_order::sampled),0.},true);
            detents(ControlSteps::real, sizeof(double));
        } else if (machine=="nodus.studio.camera.head" && !camera.empty()) {
            // Every photographing camera takes direct MIS at its own head's board, the carried one too. The House geometry
            // has no authored manifold boundaries, so MANIFOLD is not routed.
            const auto seat=std::ranges::find(photo_seats,owner,&CameraSeat::owner);
            if (action=="direct_mis" && seat!=photo_seats.end()) {
                route(face,"@"+seat->board+".camera_head:direct MIS",std::int32_t(1));
            } else {
                const int code=action_index(camera_heads,owner);
                if(code<0)continue;
                if (action=="view" || action=="finder")
                    route(face,"@"+camera+".rack_camera:13",std::array<double,2>{double(camera_order::head),double(code)},true);
                else continue;
            }
        } else if (machine=="nodus.studio.vcr" && action=="codec" && recorder.starts_with(owner+"/") && !matrix.empty()) {
            route(face,"@"+recorder+"/Capture.vcr_capture:codec",std::int32_t{});
            detents(ControlSteps::integer, 0);
        } else if (machine=="nodus.studio.video.matrix" && !matrix.empty()) {
            const std::string pin=action=="shell_source"?"shell_selector":action=="projector_source"?"projector_selector":action=="tv_source"?"tv_selector":"";
            if(pin.empty() || (action=="tv_source" && !h.has("map_video_lab_tv")))continue;
            route(face,"@"+matrix+"/Video matrix board.video_switch:"+pin,std::int64_t(1));
            detents(ControlSteps::integer64, 0);
        } else if (machine=="creature_view" && h.has("map_creature_view") && !drag) {
            // The menu's buttons: "automatic", "eyes", "face", "next", "kind <k>" for the next of the k-th kind, "choose <k>" for the k-th.
            const std::array<std::string,4> menu{"automatic","eyes","face","next"};
            std::string rack,board;
            h.lines_of("map_creature_view").front()>>std::quoted(rack)>>std::quoted(board);
            std::int64_t press=action_index(menu,action);
            if(action.starts_with("kind "))press=std::int64_t(CreatureMenu::kind)+std::stoi(action.substr(5));
            if(action.starts_with("choose "))press=std::int64_t(CreatureMenu::choose)+std::stoi(action.substr(7));
            if(press<0)throw std::runtime_error("The creature view has no control "+action);
            route(face,"@"+board+".creature_eyes:menu",press);
        } else if ((machine=="nodus.studio.light.panel" || machine=="nodus.studio.light") &&
                   compute.contains("nodus.studio.light.panel") && action_index(adjustments,action)>=0) {
            route(face,"@"+compute.at("nodus.studio.light.panel")+".light_panel_in:detents",
                  LightPanelTurn{action_index(adjustments,action),0});
            detents(ControlSteps::integer, offsetof(LightPanelTurn, steps));
        } else if (machine=="nodus.studio.light.panel" && compute.contains("nodus.studio.light.panel")) {
            const int code=action_index(light_source_actions,action);
            if(code<0)continue;
            route(face,"@"+compute.at("nodus.studio.light.panel")+".light_panel_out:"+std::to_string(2+code),std::int64_t(1));
            detents(ControlSteps::integer64, 0);
        } else if (machine=="power") {
            // A rear rocker: a press moves the contact on its machine's power board.
            const auto board=rocker_board(h,owner);
            const bool circuit=std::ranges::find(circuits,owner,&RockerCircuit::owner)!=circuits.end();
            if((board.empty() && !circuit) || drag)continue;
            // Some boards of a circuit are laid later: wire_rocker_circuits runs its cable.
            route(face,circuit ? "rocker "+owner : "@"+board+".power_switch:paddle",std::int32_t(1));
        } else if (machine=="ups" && !drag) {
            // A button of the UPS is an input of its simulation board's firmware: the column the board's program gives that name.
            const auto board=std::ranges::find(targets,owner+"/Simulation board",&ControlTarget::name);
            std::string floor,ups,program;
            auto power=h.lines_of("map_blank_power");
            if(board==targets.end()||power.size()!=1||!(power.front()>>std::quoted(floor)>>std::quoted(ups)>>std::quoted(program))||ups!=owner)continue;
            BoardControl press{};
            press.index=-1;
            std::ifstream columns(h.packaged(program));
            for(std::string text;std::getline(columns,text);) {
                std::istringstream words(text);
                std::string key,name;
                if(int column{};words>>key>>name>>column&&key=="field"&&name==action)press.index=column;
            }
            if(press.index<0)throw std::runtime_error("The UPS program has no input "+action);
            std::ranges::copy(std::string_view("firmware_state"),press.field.begin());
            press.op=action=="test"?BoardControl::pulse:BoardControl::cycle;
            press.value=1.;press.hi=2.;
            face.board=int(board-targets.begin());
            face.field="firmware_state";
            const auto* packet=reinterpret_cast<const std::uint8_t*>(&press);
            face.native_packet.assign(packet,packet+sizeof(press));
        } else if (machine=="blueprint" && !blueprint.empty()) {
            const int code=action_index(blueprint_actions,action);
            if(code<0)continue;
            route(face,"@"+blueprint+".blueprint_publish:presses",std::int64_t(code+1));
        } else if (machine=="nodus.studio.light" && compute.contains("nodus.studio.light")) {
            const auto address="@"+compute.at("nodus.studio.light")+".light_in:";
            if(action=="light_limit" || action=="exposure_limit") {
                route(face,address+"limits",LightLimitControl{action=="light_limit"?0:1,0});
                detents(ControlSteps::integer, offsetof(LightLimitControl, steps));
            }
            else if(action=="hold" || action=="link")route(face,address+action,std::uint8_t(1));
            else continue;
        } else if (machine=="photo_desk" && !photo_desk.empty() && !drag && action.size()<sizeof(PhotoCommand)) {
            PhotoCommand words{};
            std::ranges::copy(action,words.text.begin());
            route(face,"@"+photo_desk+".photo_desk:commands",words);
        } else if (machine=="photo_rack" && !photo_rack.empty() && !drag) {
            const auto number=action.rfind('_')==std::string::npos?0:std::atoi(action.c_str()+action.rfind('_')+1);
            PhotoRackPress press{PhotoRackPress::test,0};
            if (action.starts_with("lamp_")) press={PhotoRackPress::lamp,number-1};
            else if (action.starts_with("out_")) press={PhotoRackPress::output,number-1};
            else if (action!="test") throw std::runtime_error("The photo rack has no control "+action);
            route(face,"@"+photo_rack+".photo_sync:controls",press);
        } else if (machine=="studio_lights" && !photo_desk.empty()) {
            int lamp=0;
            bool known=false;
            for (auto& entry : h.lines_of("studio_lamp")) {
                std::string group;
                if ((known=bool(entry>>std::quoted(group)) && group==action)) break;
                ++lamp;
            }
            if (!known) throw std::runtime_error("The dial of no studio lamp: "+action);
            face.field="lamp "+std::to_string(lamp);
            route(face,"@"+photo_desk+".studio_lights:dials",StudioLampOrder{lamp,0});
            detents(ControlSteps::integer, offsetof(StudioLampOrder, step));
        } else if (machine=="game" && action=="reload" && !inventory.empty() && !drag) {
            route(face,"@"+inventory+".inventory:reload",std::uint64_t{});
            face.actor_offset=0;
        } else if (machine=="nodus.studio.map_console" && !map_circuit.empty() && !map_chip.empty()) {
            const auto pin=std::find_if(std::begin(kConsolePins),std::end(kConsolePins),[&](const char* name){return action==name;});
            if(pin==std::end(kConsolePins))continue;
            route(face,"@"+map_circuit+"/"+map_chip+".house_map:"+std::to_string(pin-std::begin(kConsolePins)),std::int64_t(drag && action!="follow"));
            detents(ControlSteps::integer64, 0);
        } else continue;
        for (auto* axis : {&face.center,&face.right,&face.up,&face.normal})
            for (double& value : *axis) line >> value;
        for (double& value : face.half) line >> value;
        line >> face.pose;
        if (!line || face.pose<0 || face.half[0]<=0. || face.half[1]<=0.) throw std::runtime_error("Invalid sheet machine button "+identity);
        desk.faces.push_back(std::move(face));
    }
    std::string automator;
    if (auto rack = h.lines_of("map_blank_service_rack"); !rack.empty()) {
        std::string server;
        if (rack.size() != 1 || !(rack.front() >> std::quoted(server) >> std::quoted(automator)) || automator.empty())
            throw std::runtime_error("The minimum rack needs its Automator");
    }
    const bool aimed = !desk.faces.empty() || !automator.empty();
    desk.local_hand=h.has("map_wired_head") && aimed && !walker.empty() && h.has("map_native_head_peer") && h.has("map_joystick_reader");
    desk.photo_input=!h.has("map_wired_head") && aimed && !walker.empty() && h.has("map_native_head_peer") && h.has("map_joystick_reader");
    if (targets.empty() && !aimed) {
        if (!walker.empty() && !inventory.empty()) h.cable(from_walker+" > "+to_inventory,ray_contract+" empty skip");
        if (actor_uses && !inventory.empty()) h.cable(actor_from+" > "+actor_inventory,actor_contract);
        wire_native_head_hand(h, {});
        return;
    }
    auto* canvas = automator.empty() ? h.house : h.machine(h.house, automator);
    const std::string control_board = automator.empty() ? "Control desk" : automator + "/Aim board";
    const std::string endpoint = "@" + control_board + ".control_desk:";
    const int table = h.table(canvas, control_board);
    h.table_class(canvas, table, std::string("nodus.table-class.v1\nclass ControlDesk\n") + kPowerBoardFields);
    h.power_board(canvas, table, always_on(), {});
    const int row = h.row(canvas, table, "control_desk",
                          saved(desk));
    if (aimed) {
        const int contacts = desk.boards + (desk.local_hand ? 13 : desk.photo_input ? 9 : 8) + int(native_targets.size());
        const int rows = nodus_headless_get_module_row_count(canvas, table);
        if (gp_canvas_row_port_span(row, rows, contacts) != contacts)
            throw std::runtime_error("The control desk has insufficient contacts for its aimed controls");
    }
    port_in(canvas, "board_controls", table, row, 0,
            packets(static_cast<std::int32_t>(sizeof(studio::machines::BoardControlOrder)), 256));
    const auto controls = packets(static_cast<std::int32_t>(sizeof(studio::machines::BoardControl)), 32);
    char error[256]{};
    for (std::size_t k = 0; k < targets.size(); ++k) {
        const auto& target = targets[k];
        if (nodus_headless_connect_across(canvas, table, board_port(row, 1 + int(k)), target.graph, target.table,
                                          board_port(target.row, 0), ("controls_" + target.name).c_str(), &controls,
                                          error, sizeof(error)) < 0)
            throw std::runtime_error(target.name + ": cannot wire its controls: " + error);
        if (!nodus_headless_set_port_empty(target.graph, target.table, board_port(target.row, 0), nodus::kPortEmptySkip))
            throw std::runtime_error(target.name + ": its controls must be optional between hand gestures");
    }
    for (std::size_t k=0;k<native_targets.size();++k) {
        const int size=desk.native_outputs[k];
        const auto output=endpoint+std::to_string(desk.boards+3+int(k));
        if (native_targets[k].starts_with("rocker ")) { h.paddles[native_targets[k].substr(7)]=output; continue; }
        auto wire=size<0 ? "bytes 8 slots 8 type abstract-tensor dtype 16" : "bytes "+std::to_string(size)+" slots 8";
        // A rear or front rocker keeps its position between hand actions.
        if (native_targets[k].ends_with(".power_switch:paddle") ||
            native_targets[k].ends_with(".joystick_reader:pad selector") ||
            native_targets[k].ends_with(".camera_head:direct MIS")) wire += " empty skip";
        if (native_targets[k].ends_with(".light_panel_in:detents") || native_targets[k].ends_with(".vcr_capture:codec")) wire += " empty skip";
        if (native_targets[k].ends_with(".bench_cable_stock:plug")) wire += h.has("map_bnc_mesh") ? " empty skip" : " empty any";
        h.cable(output+" > "+native_targets[k],wire);
    }
    if (!walker.empty()) {
        if (aimed) {
            h.cable(from_walker+" > "+endpoint+"aimed controls",ray_contract+" empty skip");
            if(actor_uses) {
                h.cable(actor_from+" > "+endpoint+"actor controls",actor_contract);
                h.cable(endpoint+"actor pickup ray > "+(inventory.empty()?actor_return:actor_inventory),actor_contract);
            }
            h.split(walker,"walk_collide",{"control aim"},sizeof(studio::machines::InventoryPickupRay),false,true);
            h.cable("@"+walker+".walk_collide:control aim > "+endpoint+"control aim",ray_contract+" empty skip");
            if(h.has("map_native_head_peer"))
                h.cable(endpoint+"display pointer > @Native head pointer.tcp_byte_stream:send",
                        "bytes "+std::to_string(sizeof(NodusShellPointer))+" slots 2 empty skip");
            else port_out(canvas,nodus_shell_pointer,table,row,desk.boards+4+int(native_targets.size()),
                          packets(sizeof(NodusShellPointer),2));
            if (desk.photo_input)
                h.cable("@Native head photo controls.tcp_byte_stream:receive > "+endpoint+"photo controls",
                        "bytes "+std::to_string(sizeof(studio::machines::PhotoControlUse))+" slots 8 empty skip");
            // A control on a stand that the photo desk moves is pressed where the stand now is.
            if (!photo_desk.empty() && std::ranges::any_of(desk.faces,[](const auto& face) { return face.pose>0; }))
                h.cable("@"+photo_desk+".photo_desk:stands > "+endpoint+"moved parts",
                        "bytes "+std::to_string(sizeof(WalkEdit))+" slots 64 empty skip");
            for (const auto& poses : h.desk_poses)
                h.cable(poses+" > "+endpoint+"moved parts","bytes "+std::to_string(sizeof(WalkEdit))+" slots 256 empty skip");
            if (!inventory.empty())
                h.cable(endpoint+"pickup ray > "+to_inventory,ray_contract);
            else h.cable(endpoint+"pickup ray > "+to_walker,ray_contract);
        } else if (!inventory.empty()) {
            h.cable(from_walker+" > "+to_inventory,ray_contract);
            if(actor_uses)h.cable(actor_from+" > "+actor_inventory,actor_contract);
        }
    }
    wire_native_head_hand(h, desk.local_hand ? control_board : std::string{});
}

// The creature view's machine (map_creature_view): its board looks through the eyes of the living things the map names (map_living),
// as the Player Camera's own head. The walker's cable tells it where every body is; the video matrix tells it what is on screen.
void lay_creature_view(HouseBuild& h) {
    for (auto& line : h.lines_of("map_creature_view")) {
        using namespace studio::machines;
        std::string rack, board, medium, camera, walker, matrix;
        CreatureEyesSettings eyes;
        line >> std::quoted(rack) >> std::quoted(board) >> std::quoted(medium) >> eyes.idle_s >> eyes.stay_least_s >> eyes.stay_most_s >> eyes.head >> eyes.screen;
        for (auto& body : h.lines_of("map_living")) {
            LivingThing a;
            body >> std::quoted(a.name) >> a.kind >> a.pose;
            for (auto* v : {&a.eye, &a.forward}) for (double& x : *v) body >> x;
            body >> a.face_distance;
            if (!body) throw std::runtime_error("Invalid living thing " + a.name);
            eyes.living.push_back(std::move(a));
        }
        if (auto l = h.lines_of("map_view_rack"); !l.empty()) l.front() >> std::quoted(camera);
        if (auto l = h.lines_of("map_walk_board"); !l.empty()) l.front() >> std::quoted(walker);
        if (auto l = h.lines_of("map_video_matrix"); !l.empty()) l.front() >> std::quoted(matrix);
        if (!line || !eyes.valid() || camera.empty() || walker.empty() || matrix.empty())
            throw std::runtime_error("The creature view " + board + " is incomplete");
        auto* canvas = h.machine(h.top, rack);
        const int table = h.table(canvas, board);
        h.table_class(canvas, table, std::string("nodus.table-class.v1\nclass CreatureView\n") + kPowerBoardFields);
        // Its rack's battery is on the switch's line side, so the switch is the only thing that turns it off.
        auto contact = switch_settings(true);
        const double battery_volts = 120.;
        std::memcpy(contact.data() + contact.size() - sizeof(double), &battery_volts, sizeof(double));
        h.row(canvas, table, "power_switch", contact);
        h.power_board(canvas, table, on_mains(), {});
        h.cable("@" + board + ".power_switch:load > @" + board + ".power_latch:supply", "bytes 8 slots 2 keep 2 empty skip");
        h.row(canvas, table, "board_controls");
        h.row(canvas, table, "creature_eyes", saved(eyes));
        const std::string at = "@" + board + ".creature_eyes:", tensor = "bytes 8 slots 4 type abstract-tensor dtype 16 empty skip";
        const auto by = medium.empty() ? std::string{} : " medium " + medium;
        h.split(walker, "walk_collide", {"walker"}, 8, true, true);
        h.cable("@" + walker + ".walk_collide:walker > " + at + "walker", tensor + by);
        h.cable("@" + matrix + ".*:video_status > " + at + "screens",
                "bytes " + std::to_string(sizeof(VideoSwitchStatus)) + " slots 1 keep 1 empty skip" + by);
        h.cable(at + "eyes > @" + camera + ".rack_camera:4", tensor + by);
        h.split(board, "creature_eyes", {"faces"}, 8, true, true);   // every face's telemetry, for whoever wants it
        h.cable(at + "shell selector > @" + matrix + ".*:shell_selector", "bytes 8 slots 4 empty skip" + by);
    }
}

void lay_edit_asker(HouseBuild& h) {
    if (!h.has("map_edit_clearance")) return;
    std::string clearance;
    for (auto& row : h.lines_of("map_edit_clearance")) row >> std::quoted(clearance);
    if (clearance.empty()) return;
    // The Room edit card: a socketed board; its design is its product's machine table.
    std::string product;
    for (auto& row : h.lines_of("map_socketed_board")) {
        std::string board, file;
        row >> std::quoted(board) >> std::quoted(file);
        if (board == clearance) product = file;
    }
    if (product.empty()) throw std::runtime_error("The Room edit card " + clearance + " is not a socketed board");
    nodus::machine::MachineTable design;
    std::string why;
    if (!nodus::machine::read_machine_table(h.packaged(product).string(), design, &why))
        throw std::runtime_error("Cannot read the Room edit card's table: " + why);
    const int inputs = static_cast<int>(design.inputs.size()), outputs = static_cast<int>(design.outputs.size());
    if (inputs > int(studio::machines::CardAsk::capacity) || outputs > int(studio::machines::CardAsk::capacity))
        throw std::runtime_error("The Room edit card has more contacts than its asker");
    NodusHeadlessGraph* card_graph = nullptr;
    const int card = nodus_headless_find_place(h.top, ("@" + clearance).c_str(), &card_graph);
    if (card < 0 || !card_graph) throw std::runtime_error("The Room edit card " + clearance + " is not laid in the house");

    const int table = h.table(h.house, "Room edit asker");
    h.table_class(h.house, table, std::string("nodus.table-class.v1\nclass RoomEditAsker\n") + kPowerBoardFields);
    h.power_board(h.house, table, always_on(), {});
    const int row = h.row(h.house, table, "card_asker", saved(studio::machines::CardAskerSettings{inputs, outputs}));
    // A card on its machine's rear rocker tells the asker when it is on: a question waits for it, and is not lost.
    if (rocker_circuit(h, clearance))
        h.cable("@" + clearance + " mains.power_latch:power_good > @Room edit asker.card_asker:card power",
                "bytes " + std::to_string(sizeof(std::int32_t)) + " slots 2 keep 2 empty skip");
    if (lays_wall_press(h)) {
        // The wall press asks it. Its numbers go to the card by place, so the card's contacts must be the ones it means.
        constexpr const char* asks[]{"previous", "direction", "speed", "elapsed", "inward", "forward", "soil_start", "cavity",
                                     "saved_heave", "area", "margin"};
        constexpr const char* answers[]{"distance", "frontier", "heave", "allowed"};
        const auto begins = [](const auto& contacts, const auto& names) {
            return contacts.size() >= std::size(names) &&
                   std::equal(std::begin(names), std::end(names), contacts.begin(), [](const char* name, const auto& c) { return c.first == name; });
        };
        if (!begins(design.inputs, asks) || !begins(design.outputs, answers))
            throw std::runtime_error("The Room edit card's contacts are not the wall press's");
        const std::string press = std::string("@") + kWallPress + ".wall_press:", asker = "@Room edit asker.card_asker:";
        h.cable(press + "ask > " + asker + "ask", "bytes " + std::to_string(sizeof(studio::machines::CardAsk)) + " slots 2 empty skip");
        h.cable(asker + "answer > " + press + "answer", "bytes " + std::to_string(sizeof(studio::machines::CardAnswer)) + " slots 2 empty skip");
    } else {
        port_in(h.house, "edit_ask", table, row, 0, packets(static_cast<std::int32_t>(sizeof(studio::machines::CardAsk)), 16));
        port_out(h.house, "edit_answer", table, row, 1, packets(static_cast<std::int32_t>(sizeof(studio::machines::CardAnswer)), 16));
    }
    const auto fifo = tensors(8);
    char error[256]{};
    int pin = 2;
    for (const auto& [name, _] : design.inputs) {
        const auto contact = nodus::machine::machine_contact(design, name);
        if (contact < 0 || nodus_headless_connect_across(h.house, table, board_port(row, pin++), card_graph, card, contact,
                                                         ("edit_" + name).c_str(), &fifo, error, sizeof(error)) < 0)
            throw std::runtime_error(std::string("Cannot cable the Room edit card: ") + error);
    }
    for (const auto& [name, _] : design.outputs) {
        const auto contact = nodus::machine::machine_contact(design, name);
        if (contact < 0 || nodus_headless_connect_across(card_graph, card, contact, h.house, table, board_port(row, pin++),
                                                         ("edit_" + name).c_str(), &fifo, error, sizeof(error)) < 0)
            throw std::runtime_error(std::string("Cannot cable the Room edit card: ") + error);
    }
}

}  // namespace

// Which other services are running, for a machine of the map (map_running_services; build_chips "graph services"): asked of the map's own
// graph, on a hook port of its own (house/running_services.cpp).
void build_running_services(HouseBuild& h) {
    if (!h.has("map_running_services")) return;
    const std::string name = "Running services";
    const int table = h.table(h.top,name);
    h.row(h.top,table,"running_services",{});
    const int port = nodus_headless_declare_canvas_port(h.top,"running_services",GP_CANVAS_PORT_HOOK,0), root = nodus_headless_canvas_root_module(h.top);
    if (port < 0 || root < 0) throw std::runtime_error("The map has no hook to ask for its services");
    lay_cable(h.top,{table,row_contact(0,1),root,port},tensors(8));
    lay_cable(h.top,{root,port,table,row_contact(0,0)},tensors(8));
    h.own_clocks.push_back(name);
}

// A door between two levels (house/seat_door.h). map_portal_door lays its switch, which a body's pilot and this level's walker are cabled to as
// "door" (map_chip_cable); map_visitor_seat "OCCUPANT" brings a free seat's three cables to the walker out to the top canvas, for a door in
// another level. Which link each goes over is said when the levels are started (--cross-records).
void build_portal_door(HouseBuild& h) {
    if (h.has("map_portal_door")) {
        const int table = h.table(h.top, "Portal door");
        h.row(h.top, table, "seat_door");
        if (!nodus_headless_set_module_empty_input(h.top, table, 1)) throw std::runtime_error("Cannot clock the portal door");
    }
    std::string walker;
    for (auto& line : h.lines_of("map_walk_board")) line >> std::quoted(walker);
    for (auto& line : h.lines_of("map_visitor_seat")) {
        std::string seat;
        if (!(line >> std::quoted(seat)) || seat.empty() || walker.empty()) throw std::runtime_error("Invalid visitor seat");
        const std::string name = "Visitor seat " + seat, walk = "@" + walker + ".walk_collide:" + seat;
        const int table = h.table(h.top, name);
        const auto relay = [&](std::size_t bytes) {
            return "@" + name + "." + std::to_string(h.row(h.top, table, "port_split", saved(PortSplitSettings{std::uint32_t(bytes), 1, false, false}))) + ":";
        };
        const auto orders = relay(sizeof(studio::WalkOrder)), receipts = relay(sizeof(studio::WalkReceipt)), seen = relay(sizeof(studio::ActorWalkObservation));
        if (!nodus_headless_set_module_empty_input(h.top, table, 1)) throw std::runtime_error("Cannot clock " + name);
        h.cable(orders + "1 > " + walk + " order", "bytes " + std::to_string(sizeof(studio::WalkOrder)) + " slots 16 empty skip");
        h.cable(walk + " receipt > " + receipts + "0", "bytes " + std::to_string(sizeof(studio::WalkReceipt)) + " slots 16 empty skip");
        h.cable(walk + " observation > " + seen + "0", "bytes " + std::to_string(sizeof(studio::ActorWalkObservation)) + " slots 2 keep 2 empty skip");
    }
}

void build_blank_inventory(HouseBuild& h) {
    lay_objects(h);
    lay_inventory(h);
}

void build_creature_view(HouseBuild& h) {
    if (h.has("map_creature_view")) lay_creature_view(h);
    if (h.has("map_dyno_cell") || h.has("map_bench")) lay_panel_screens(h);
    lay_graph_light(h);
    lay_level_camera(h);
    if (!h.has("map_player_journeys")) lay_control_desk(h);
}

void restore_raster_job_rows(HouseBuild& h) {
    // Checkpoint restores have the saved GPU work rows but no in-process
    // job_rows index. Recover the raster's catalogue job from its row state.
    if (const auto raster=h.raster_board(); !raster.empty()) {
        NodusHeadlessGraph* canvas=nullptr;
        const int table=nodus_headless_find_place(h.top,("@"+raster).c_str(),&canvas);
        if (table>=0 && canvas && !h.job_rows.contains({canvas,table,"phong_raster"})) {
            for (int row=0;row<nodus_headless_get_module_row_count(canvas,table);++row) {
                GP_CanvasModuleRowInfo info{};
                char id[512]{};
                if (!nodus_headless_get_module_row(canvas,table,row,&info,id,sizeof(id)) ||
                    !std::string_view(id).starts_with("nodus.volunteer.work")) continue;
                size_t size{};
                nodus_headless_get_row_state(canvas,table,row,nullptr,0,&size);
                if (size<sizeof(std::uint32_t)+5*sizeof(std::uint64_t)) continue;
                std::vector<std::uint8_t> state(size);
                if (!nodus_headless_get_row_state(canvas,table,row,state.data(),state.size(),&size)) continue;
                MemoryInputArchive input(state);
                std::uint32_t version{};
                std::array<std::uint64_t,4> settings{};
                std::uint64_t length{};
                if (!input.read(&version,sizeof(version)) || version!=1 ||
                    !input.read(settings.data(),sizeof(settings)) || !input.read(&length,sizeof(length)) ||
                    length!=std::string_view("phong_raster").size()) continue;
                std::string job(length,'\0');
                if (input.read(job.data(),job.size()) && job=="phong_raster") {
                    h.job_rows[{canvas,table,job}]=row;
                    break;
                }
            }
        }
    }
}

void cable_avatar_learning(HouseBuild& h) {
    auto declarations = h.lines_of("map_avatar_learning");
    if (declarations.empty()) return;
    auto walkers = h.lines_of("map_walk_board"), maps = h.lines_of("map_machine");
    if (walkers.size() != 1 || maps.size() != 1)
        throw std::runtime_error("Avatar learning needs the native walker and map");
    std::string walker, map, map_board, map_chip;
    walkers.front() >> std::quoted(walker);
    maps.front() >> std::quoted(map) >> std::quoted(map_board) >> std::quoted(map_chip);
    const auto walk = "@" + walker + ".walk_collide:";
    for (auto& declaration : declarations) {
        std::string identity, owner, product;
        declaration >> std::quoted(identity) >> std::quoted(owner) >> std::quoted(product);
        if (!declaration || identity.empty() || owner.empty() || product.empty())
            throw std::runtime_error("Invalid avatar learning carrier");
        const auto control = "@" + owner + "/game controls.avatar_policy:";
        const auto register_port = "@" + map + "/" + map_chip + ".house_map:" + identity;
        // Each keeps its newest: a player that is switched off takes nothing, and must not hold up the map's hits.
        h.cable(register_port + " map observation > " + control + "map observation",
                "bytes 8 slots 4 keep 4 type abstract-tensor dtype 2 empty skip");
        h.cable(register_port + " hit feedback > " + control + "avatar hit feedback",
                "bytes " + std::to_string(sizeof(studio::machines::AvatarHitFeedback)) + " slots 8 keep 8 empty skip");
        h.cable(walk + identity + " observation > " + control + "walker observation",
                "bytes " + std::to_string(sizeof(studio::ActorWalkObservation)) + " slots 2 keep 2 empty skip");
        h.cable(control + "actor order > " + walk + identity + " order",
                "bytes " + std::to_string(sizeof(studio::WalkOrder)) + " slots 1 empty skip");
        h.cable(walk + identity + " receipt > " + control + "actor receipt",
                "bytes " + std::to_string(sizeof(studio::WalkReceipt)) + " slots 1 empty skip");
    }
}

void build_player_state(HouseBuild& h) {
    lay_house_map(h);
    lay_objects(h);
    lay_inventory(h);
    lay_control_desk(h);
}

void build_objects(HouseBuild& h) {
    restore_raster_job_rows(h);
    lay_house_map(h);
    cable_avatar_learning(h);
    lay_objects(h);
    lay_inventory(h);
    lay_photo_desk(h);
    // The settings cards stand with the photo desk, after the A/V transport.
    if (h.has("map_native_head_peer")) cable_equipment_poses(h);
    lay_panel_screens(h);
    lay_graph_light(h);
    lay_wall_press(h);
    lay_control_desk(h);
    lay_edit_asker(h);
}

}  // namespace house_build
