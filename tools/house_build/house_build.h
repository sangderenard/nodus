#pragma once
// nodus_house_build: the house, laid once with Nodus's own building calls and saved as a canvas.
//
// The house's declarations (the export's scene file: its map_* lines and the other house lines) say what is built:
// machines (canvas rows holding a machine canvas), tables in them with their identities and classes, catalogue rows
// (module_library/source/tools/<name>.cpp) with their settings, cables (nodus_headless_lay_cable) with their
// contracts. Nothing here runs the house: it lays it, saves it (nodus_headless_save_file) and exits. The canvas is the
// house from then on; it loads with everything it was built with (identities, contracts, wires between canvases).
//
// Every machine's table carries its power board first: power_latch | flow_break(powered, expect 0) | flow_if(boot)
// | <the machine's BIOS rows> | flow_end | <its work rows>. Whatever a machine did once at start (its prep) is its BIOS:
// rows that run on the turn it comes on, never code here.
//
// A row's settings are made by the row's own settings function (house/<row>.h), the format its serialize writes, so
// there is one definition of every format.
#include "nodus_headless_abi.h"
#include "tool_api.h"
#include "house/map_region.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <optional>
#include <tuple>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace studio::machines { struct BoardPhotoSettings; }

namespace house_build {

using Bytes = std::vector<std::uint8_t>;

// The settings bytes of anything with serialize(OutputArchive&) (a row, or a settings struct writing its row's format).
template <class T> Bytes saved(const T& thing) {
    MemoryOutputArchive out;
    if (!thing.serialize(out)) throw std::runtime_error("settings did not write");
    return out.bytes;
}

struct HouseBuild {
    std::filesystem::path package;          // the exported house's folder (its packaged files)
    std::filesystem::path library;          // where catalogue rows are built (module library root)
    std::filesystem::path home;             // the house's home: the laid canvas's folder (its stills)
    std::filesystem::path render_package;   // retained authored raster assets for this lay
    std::string render_package_identity;
    std::multimap<std::string, std::string> lines;   // the scene file: key -> the rest of its line, in file order
    std::vector<std::pair<std::string, std::string>> ordered;   // every scene line (key, rest) in file order
    NodusHeadlessGraph* top = nullptr;      // the map: the top of the tree
    NodusHeadlessGraph* house = nullptr;    // the House canvas, a canvas row in the top
    std::map<std::string, std::string> tool_ids;     // catalogue row name -> its loaded tool id
    // A job held in a work row (gpu_work_row): (canvas, table, the job's catalogue name) -> that work row, so a cable
    // naming the job's row (".phong_raster:") reaches the work row that shows the job's ports.
    std::map<std::tuple<const void*, int, std::string>, int> job_rows;
    // A catalogue row's loaded tool id, built (from the row cache) when this process has not built it yet: a build that
    // resumes from a checkpoint finds the rows earlier stages laid by the same id. Empty when the row does not build.
    std::string tool_id(const std::string& name);

    // Every line of a key, each as a stream over the rest of its line.
    std::vector<std::istringstream> lines_of(const std::string& key) const;
    bool has(const std::string& key) const { return lines.count(key) != 0; }
    // The Phong raster row's board: the first GPU worker board (tool nodus.volunteer.work) when the house has a Phong board
    // among its compute boards, else "". The row on it is "phong_raster": every picture and record the machines own for the
    // draw is a cable to its ports.
    std::string raster_board() const;
    bool pather_installed() const;
    // The compiled traversal nodes own the contents. Resolve against the actual
    // tree each time, including when the builder resumed from a checkpoint.
    void bind_place(NodusHeadlessGraph*, int module, const std::string& identity);
    std::string room_of(const std::string& placement) const;
    NodusHeadlessGraph* place_parent(const std::string& placement) const;
    void check_places() const;
    std::string map_identity;
    std::map<std::string, std::string> placement_rooms;
    studio::machines::MapRegions regions, placement_bounds;
    std::vector<std::string> machine_capsules;
    std::map<std::string, std::string> bounded_placement_rooms;
    void read_places();
    std::filesystem::path packaged(const std::string& relative) const { return package / relative; }
    // Where a library built from a packaged folder lives: under the module library, never in the package. The package
    // is an install's, replaced by the next one; a saved house names its libraries' files, so they must outlast it.
    // module_library/products/house/<the folder's path in the package>.
    std::filesystem::path built(const std::filesystem::path& packaged_folder) const {
        const auto relative = packaged_folder.lexically_relative(package);
        if (relative.empty() || *relative.begin() == "..")
            throw std::runtime_error("Not a packaged folder: " + packaged_folder.string());
        return library / "products" / "house" / relative;
    }

    // A table on a canvas: its label and identity `name`, under the stack contract (row ports). Throws when refused.
    int table(NodusHeadlessGraph* canvas, const std::string& name);
    // The identity a table was given: its name, or "<name>#n" when another table of the house already answers to it.
    std::string identity(NodusHeadlessGraph* canvas, int table) const;
    // A machine: a table holding a canvas row whose canvas is the machine's own (empty, or `canvas_text`, a saved
    // canvas). Returns that canvas. A machine already laid under this identity anywhere in the tree is that machine:
    // every subsystem may ask for the machine it lays into, whoever laid it first.
    NodusHeadlessGraph* machine(NodusHeadlessGraph* parent, const std::string& name, int* out_table = nullptr,
                                int* out_row = nullptr, const std::string& canvas_text = {});
    // A catalogue row by name, appended to the table, its settings set when given. Returns its row index.
    int row(NodusHeadlessGraph* canvas, int table, const std::string& name, const Bytes& settings = {});
    // The table's class (nodus.table-class.v1 text): the fields its rows share.
    void table_class(NodusHeadlessGraph* canvas, int table, const std::string& class_text);
    // A machine's power board at the head of its table, then its BIOS rows (run once each time it comes on) inside
    // flow_if(boot) .. flow_end. Returns the row after flow_end, where the work rows go. bios: catalogue rows with settings.
    int power_board(NodusHeadlessGraph* canvas, int table, const Bytes& latch_settings,
                    const std::vector<std::pair<std::string, Bytes>>& bios);
    // The power board of a table that may be on its machine's rear rocker (rocker_circuits): the switch when the table is
    // the first of them, and a latch with a supply. A table on none has the latch `otherwise`.
    int machine_power_board(NodusHeadlessGraph* canvas, int table, const std::string& name, const Bytes& otherwise,
                            const std::vector<std::pair<std::string, Bytes>>& bios);
    // A flow row (flow_if, flow_break, flow_loop, flow_end ...) on a table-object field: the row's NFLW settings.
    int flow(NodusHeadlessGraph* canvas, int table, const std::string& kind, const std::string& condition = {},
             std::uint32_t expect = 1);
    // A cable: "<place>.<row>:<port> > <place>.<row>:<port>" with its contract text (nodus_headless_lay_cable).
    void cable(const std::string& pair, const std::string& contract);
    // A row port has one cable. A port several rows read is split first: a table of its own beside the source's holds a
    // port_split row, and every cable laid from that port afterwards leaves from the split's next output. `names` are the
    // port's number and name, as cables give it. newest: a reader that is behind gets only the newest packet.
    // Asking again for a port that is split already is harmless.
    void split(const std::string& place, const std::string& row, const std::vector<std::string>& names, std::uint32_t bytes,
               bool tensors, bool newest);
    // The table alone: in at port 0, out at 1 and on.
    static constexpr std::uint32_t split_outputs = 8;
    void split_table(NodusHeadlessGraph* canvas, const std::string& name, std::uint32_t bytes, bool tensors, bool newest);
    struct Split { std::string row, table; std::set<std::string> names; std::uint32_t used{}; };
    std::multimap<std::string, Split> splits;                 // by the source table's identity
    // The control desk's output for each rocker circuit, by its owner: the desk is laid before some of their tables stand.
    std::map<std::string, std::string> paddles;
    std::set<std::string> strip_fed;       // boards whose line comes from their own rack's strip, not from the cabinet's UPS (build_chips)
    std::vector<std::string> own_clocks;   // boards that run once a tick on a thread of their own, whatever has come (build_cables)
    struct InventoryReader { std::string port, to, contract; };
    std::vector<InventoryReader> inventory_readers;           // what machines take from the inventory, which is laid after them (build_chips.cpp)
    std::vector<std::string> desk_poses;       // where moving bodies that carry buttons send their poses (build_chips.cpp)
    // Says which row ports have more than one cable: only the first of them carries anything.
    void report_doubled_cables() const;
};

// A row found in the tree: its canvas, table and row.
struct FoundRow { NodusHeadlessGraph* graph{}; int table{}, row{}; };
// Every row of `tool_id`'s tool in `graph` and the canvases its rows hold.
void find_tool_rows(NodusHeadlessGraph* graph, const std::string& tool_id, std::vector<FoundRow>& out);

// Whether two loaded tool ids are the same row tool: a tool loaded twice (the builder's build, and a checkpoint's canvas
// loading its own copy) gets a version suffix each time, "<tool>_ver_<time>"; the tool is the part before it.
inline bool same_tool(const std::string& a, const std::string& b) {
    const auto base = [](const std::string& id) { return id.substr(0, id.find("_ver_")); };
    return !a.empty() && !b.empty() && base(a) == base(b);
}

// The fields every machine's table class carries for its power board (append the machine's own fields after).
inline constexpr char kPowerBoardFields[] = "field powered int64 1\nfield boot int64 1\n";
// A power latch's settings: mode 0 auto, 1 push-on, 2 restore, 3 always-on; on and off volts; turns of good supply.
// was_on: the latch starts as one that was on when its supply was lost, so in mode 2 it comes on by itself once the
// supply is good; without it a mode 1 or 2 latch stays off until its switch is pressed.
Bytes latch_settings(std::uint32_t mode, double on_volts, double off_volts, std::uint32_t good_turns, bool was_on = false);
Bytes on_mains();                      // a latch with a supply: on at 85 V, off below 60 V, after two turns of good supply
Bytes switch_settings(bool closed, double initial_line = 0.);    // a rear rocker's contact on the power board, above the latch (power_switch.cpp)
// A machine's rear rocker: the face_control records of machine "power" on the placement `owner`, whose action is the
// position the rocker starts in ("on" or "off"). Nothing when the machine has no rocker; else whether it starts ON.
std::optional<bool> rear_rocker(const HouseBuild&, const std::string& owner);
// The board of `owner`'s machine whose power board the rocker is on: a mains-fed board laid under its own identity
// (build_offices), "" when the machine has none. A press of the rocker is a packet to that board's power_latch:switch.
std::string rocker_board(const HouseBuild&, const std::string& owner);
// A machine with a rear rocker whose tables are laid by other stages: the rocker is the contact on the power board of the
// first of its tables that stands, and every one of them has its latch past that contact. `tables` are in laying order;
// not every one need stand. `board` names the machine's supply (HousePowerDelivery), `owner` the machine.
struct RockerCircuit { std::string owner, board; std::vector<std::string> tables; bool closed = true; };
std::vector<RockerCircuit> rocker_circuits(const HouseBuild&);
std::optional<RockerCircuit> rocker_circuit(const HouseBuild&, const std::string& table);
// The switch and the latches of every circuit wired to the mains, and each rocker's face to its paddle. The last stage's.
void wire_rocker_circuits(HouseBuild&);
// The place of the table that holds `board`'s supply outlet: a canvas port of its power machine, "" when it has none.
std::string mains_source(HouseBuild&, const std::string& board);
// Feed a board through its fitted series rocker, latch and boot rows.
void mains_board(HouseBuild&, NodusHeadlessGraph*, int table, const std::string& board,
                 const std::vector<std::pair<std::string, Bytes>>& bios, const std::string& name = {});
// A flow row's settings (flow_row.h 'NFLW' v1) on a table-object field, as HouseBuild::flow lays them.
Bytes flow_state(const std::string& condition, std::uint32_t expect,
                 const std::vector<std::pair<std::string, std::string>>& initial_commits = {});

// A table's own timing card, the standard card a socketed board has (build_timing.cpp): `timed_class` is the table's class
// text with the card's fields and the step field "dt" added; `lay_timing_card` appends the card's rows to the table (after its
// power board and BIOS): field_values | board_timing_clock | flow_if(sample_present) | the law | flow_end | board_timing_card.
// The table then carries clock_seconds and the clock pin is the House Clock's to cable (never wired here). `timing_product`
// is the packaged timing card of the house's map_room_timing line, "" when the house has none (a table is then not timed).
std::string timing_product(const HouseBuild& h);
// The standard timing card for a board with a crystal of its own: the house's, or else the render card's (the same law).
std::string crystal_timing_product(const HouseBuild& h);
// The frequency (Hz) of the crystal fitted on a board (timing_crystal), 0 when it has none.
double board_crystal(const HouseBuild& h, const std::string& board);
// The law id every timing card's law row carries ("nodus.machine.<the card's machine>."), "" when the house has none.
std::string timing_law_prefix(const HouseBuild& h);
// Programming exists only on a chip, and a chip runs only on a powered board (owner, 2026-12-19): after the house is
// laid, lists every row that is not a declared chip (map_chip), its board's power board or timing card, or a canvas
// row, and the chips of a table with no power board. Reports only; each is fixed where it is laid.
void report_non_chips(HouseBuild& h);
std::string timed_class(const HouseBuild& h, const std::string& product, const std::string& class_text);
void lay_timing_card(HouseBuild& h, NodusHeadlessGraph* canvas, int table, const std::string& product,
                     const std::string& step_field = "dt", double crystal_hz = 0.);

// The subsystems, each laying what its declarations name (build_<subsystem>.cpp). Called in this order by main.
// What a stage leaves in memory for later stages (the canvas holds everything else), written with each checkpoint so a
// resumed build has it: one quoted key and value per line.
struct Carry {
    std::map<std::string, std::string> values;
    void put(const std::string& key, const std::string& value) { values[key] = value; }
    void put(const std::string& key, long long value) { values[key] = std::to_string(value); }
    std::string text(const std::string& key) const {
        const auto it = values.find(key);
        return it == values.end() ? std::string{} : it->second;
    }
    long long number(const std::string& key, long long otherwise) const {
        const auto it = values.find(key);
        return it == values.end() || it->second.empty() ? otherwise : std::stoll(it->second);
    }
};
// Each stage with state later stages read: `restore` false writes it into the carry, true reads it back.
void carry_outdoors(HouseBuild&, Carry&, bool restore);
void carry_walk(HouseBuild&, Carry&, bool restore);
void carry_power(HouseBuild&, Carry&, bool restore);
void carry_paddles(HouseBuild&, Carry&, bool restore);

void build_machines(HouseBuild&);       // map_machine / map_place / map_seed / map_read: the map and the House
void build_map_machine(HouseBuild&);    // the authored map machine in the current map root
void build_compute(HouseBuild&);        // map_compute_*, map_resident_*, video matrix, displays, slime, phong
void build_power(HouseBuild&);          // estate backbone (map_mv_*), house power, plant, generator, energy controller
void build_outdoors(HouseBuild&);       // heavens, pond, ground, irrigation, terrain
void build_timing(HouseBuild&);         // room, desk and render timing cards, socketed boards' cards
void build_walk(HouseBuild&);            // Walk / Collide, its vertical law, the curtain cards
void build_offices(HouseBuild&);        // blueprint, programmer, panel order, sheet motion, printers, REST, HAL, game I/O
void build_blank_server_ring(HouseBuild&);
void build_blank_graph_board(HouseBuild&);
void build_geometry_record(HouseBuild&);
void build_blank_power(HouseBuild&);
// One supply's volts to every load (its port, its cable's contract), eight outlets a strip: port_split tables `strip`<from>-<to>.
void distribute_volts(HouseBuild& h, NodusHeadlessGraph* canvas, const std::string& strip, const std::string& source,
                      const std::vector<std::pair<std::string, std::string>>& loads, std::size_t first, std::size_t last);
void wire_blank_power(HouseBuild&);
void build_blank_inventory(HouseBuild&);
void build_device_peer(HouseBuild&,const std::filesystem::path&); // independent local input/display/audio endpoint
void build_benches(HouseBuild&);        // map_bench, map_phosphor: a bench of instruments, each its own table, and its tube's screen
void build_plants(HouseBuild&);         // map_plants: object tables of growing plants, cabled to the walker
void build_creature_view(HouseBuild&);  // a map's camera on its living things, and its menu
void build_running_services(HouseBuild&);  // map_running_services: before the machine that reads it
void build_portal_door(HouseBuild&);       // map_portal_door, map_visitor_seat: before the machines cabled to the door
void build_chip_machines(HouseBuild&);  // map_chip_machine: machines whose tables their package's chip programs spell out
// A control that belongs to a chip machine: the table it is on and what a press does there (map_chip_control).
struct ChipControl { std::string board; std::vector<std::uint8_t> press; };
std::map<std::string, ChipControl> chip_controls(const HouseBuild&);
// The layers of the rack's photograph that show a board's own fields (map_photo_state); `scalar` says a field is one number.
studio::machines::BoardPhotoSettings board_photos(const HouseBuild&, const std::string& board, const std::function<bool(const std::string&)>& scalar);
void wire_native_head_hand(HouseBuild&, const std::string& control_board);
void build_play_boundary(HouseBuild&);  // the map's native player controls and video transport
void cable_equipment_poses(HouseBuild&);  // map_photo_state: the boards the rack's photograph follows
void build_objects(HouseBuild&);        // object classes and store, house map, inventory, occupants
void build_player_state(HouseBuild&);   // map register and inventory for a map with authored player seats
void build_fabricators(HouseBuild&);    // each fabricator's output row: finished jobs become units, cabled to the register and inventory
void build_records(HouseBuild&);        // the records cabinet: units and stock filed in a database of catalogue rows; the register cabled to it
void build_outdoors_cards(HouseBuild&);  // the cables to the outdoor machines' cabled card sockets, once all is laid
void build_cables(HouseBuild&);         // every map_cable / map_edge line, after everything is laid

}  // namespace house_build
