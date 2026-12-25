#pragma once
// The ground under the pond: its water and soil cells, the spill from the pond, the wet slumps, the structure cards'
// verdicts, the aquarium's airlock. Built in the machine target: it reads only its pins and writes only its wires.
//
// The simulation is the one the shell used to step, unchanged; only where its inputs come from and where its results
// go changed:
//   - its time is the pond room's clock, on a wire from the house clock, through its own water and soil clocks;
//   - the pond's level comes on a wire from the fountain, and what the spill and the airlock take or return goes back
//     to the fountain on a wire;
//   - the walker's position and the doors' openings come on wires from Walk / Collide; a failed aquarium hatch is
//     opened by an order on a wire to it;
//   - each region's geometry goes on a wire to the Geometry board, and the pond and soil receivers' deliveries come
//     back on wires: a region is simulated only once both receivers hold its current revision;
//   - the desk's structural and breakage timers send their turns on wires;
//   - the structure cards are cabled sockets, asked on one cable per value and answered on one per result, the
//     answer applied when it arrives;
//   - the hand's digs, settings and the saved ground arrive as orders; everything it knows goes out as one state.
//
// The ground is the whole lot's, not only the pond's: it starts as the survey its settings carry (GroundSurvey), its
// leaves are added on demand anywhere inside the lot and down to its lowest level, and the house's own volumes are
// kept out of it (no soil stands in a room; the soil ends at the room's walls). It needs nobody's restore order to
// exist, and it saves itself with its settings.
//   - the hand is in the canvas: the use ray Walk / Collide aims arrives on a wire (after the control desk and the
//     inventory have had it), with the item in the hand from the inventory. With the digging item (the shovel) in
//     the hand a use takes the aimed soil cell out, or cuts the turf it is aimed at, and the trigger puts soil from
//     the spoil into the empty cell in front of the aimed soil face (the trigger arrives from the inventory, which
//     passes on a pull that fired nothing). A use that is not the ground's goes on to its next taker;
//   - it shows itself and is stood on through the boxes Walk / Collide holds for it (GroundFace): each exposed cell
//     takes a box of the pool, placed by a pose edit on a wire to the walker, and the turf is laid around the cuts.
#include "terrain.h"
#include "pond_fountain.h"
#include "inventory.h"
#include "walk_signals.h"

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {

struct GroundModel {
    using Address = std::array<int,3>;
    using Point = std::array<double,3>;
    static constexpr std::size_t absent = std::size_t(-1);
    static constexpr std::array<Address,6> directions{{{0,-1,0},{-1,0,0},{1,0,0},{0,0,-1},{0,0,1},{0,1,0}}};
    struct Cell {
        double mass{1.}, height{1.}, pore{}, standing{};
        Address at{};
        std::size_t region{};
        std::uint8_t material{};          // what the cell is made of: an index into the strata's materials
    };
    // A volume of the house (a room, a shaft, a stair): no soil stands in it, and nothing crosses its faces.
    struct Keep { Point low{}, high{}; };
    // The ground by depth: from `depth` metres below the survey's top down to the next stratum, the cells are
    // `material`, but for a fraction `vein_fraction` of them, scattered, which are `vein` (an ore, a pocket).
    struct Stratum {
        double depth{};
        std::uint8_t material{}, vein{};
        double vein_fraction{};
    };
    struct Region {
        Address base{};
        std::size_t first{};
        TerrainGeometry packet{};
        bool dirty{true};
    };
    struct Stack {
        double radius{}, height{}, tank{}, depth{}, collar{}, piston{}, stroke{}, aperture{}, seal{}, grate{};
        std::array<int,2> doors{-1,-1};   // the walker's door indices of the top and bottom gates
        double lock_l{}, tank_l{}, extension{}, target{};
        // Defined here, not in the row: the house builder sizes the tank from them and does not link the row.
        double area() const { return 3.14159265358979323846 * tank * tank; }
        double displacement() const { return 3.14159265358979323846 * piston * piston * extension; }
        double capacity() const { return 1000. * area() * depth; }
    };
    struct Aquarium {
        bool installed{};
        double allowable{}, clearance_y{};
        Point anchor{};
        int hatch_door{-1};               // the walker's door index of the lateral hatch
        std::optional<Stack> stack;
        bool intersects(const Point& center, double half) const;
    };
    struct Shore { Address foot{}; int span{-1}; Address other() const { auto at = foot; ++at[span]; return at; } };

    TerrainGeometry geometry;
    int leaf_side{};                      // the quadtree leaf's side, 0 for the survey's own width
    std::vector<Cell> cells;
    std::vector<Region> regions;
    std::map<Address,std::size_t> leaves;
    std::set<std::size_t> frontier;
    std::size_t publish_cursor{}, water_cursor{}, soil_cursor{};
    int spill_steps{};
    Point center{};
    std::array<TerrainClock,2> clocks;
    std::optional<Aquarium> aquarium;
    std::vector<Shore> shores;
    std::vector<Keep> kept;
    std::vector<Stratum> strata;          // shallowest first; none: every cell is material 0
    std::array<double,4> lot{};           // x low, z low, x high, z high: no leaf stands outside it (no area: no end)
    double lowest{-1e30};                 // and none below this height
    std::set<std::array<int,2>> cuts;     // the columns (x, z) whose turf has been cut
    std::vector<double> yield;            // per material, the cells' worth dug out so far
    double intake_radius{}, porosity{}, strength{}, spoil{}, damage{}, shell_damage{}, structural_elapsed{};
    double pond_area{1.};
    std::optional<double> ground_utilization, shell_utilization;
    bool open{}, pending{true}, cut{};    // cut: the grade has been cut (the shell's excavation of the yard)

    std::size_t index(std::size_t x, std::size_t y, std::size_t z) const;
    Address leaf_base(Address at) const;
    std::size_t find(Address at) const;
    std::size_t ensure(Address at);
    std::size_t neighbor(std::size_t i, int face) const;
    bool sealed(std::size_t i) const;
    void mark(std::size_t i);
    void expose(std::size_t i);
    Point cell_center(std::size_t i) const;
    bool bearing(const Shore& frame) const;
    bool supported(const Address& at) const;
    bool kept_out(const Point& center, double half) const;
    bool within(const Address& at) const;
    std::uint8_t material_at(const Address& at) const;
    void start_cell(std::size_t i);       // a new cell's material, and its place in the house or the aquarium
};

// The ground as it is first: the surveyed region and what the lot's ground is made of. The row's model is this until
// it has been dug, filled or wetted; then it is the model the row saves with its settings.
struct GroundSurvey {
    bool present{};
    std::uint64_t site{};
    GroundModel::Point origin{}, center{};
    std::array<std::uint32_t,3> dimensions{};
    double spacing{}, intake_radius{}, porosity{}, strength{}, pond_area{1.};
    int leaf_side{}, spill_steps{}, shores{};
    std::array<TerrainClock,2> clocks;
    std::optional<GroundModel::Aquarium> aquarium;
    std::vector<GroundModel::Keep> kept;
    std::vector<GroundModel::Stratum> strata;
    std::array<double,4> lot{};
    double lowest{-1e30};
};
GroundModel survey_model(const GroundSurvey& survey);

// Strata as saved: field by field, the gap after the two materials as zeros. Written whole, the gap would carry
// whatever memory held, and the same ground would save to different bytes. The layout is the record's own.
template <class W> void write_strata(W& w, const std::vector<GroundModel::Stratum>& strata) {
    w(std::uint64_t(strata.size()));
    for (const auto& s : strata) w(s.depth)(s.material)(s.vein)(std::array<std::uint8_t,6>{})(s.vein_fraction);
}
static_assert(sizeof(GroundModel::Stratum) == 24);

// How the ground is seen and stood on: boxes of Walk / Collide's world, each placed by its pose.
struct GroundFace {
    struct Slab { int pose{}, grass{}; GroundModel::Point center{}, half{}; };
    int floor_pose{};                             // the pond's liner floor, taken away when the liner is opened
    std::vector<std::array<int,2>> cells;         // the pool: a soil box and a water box for one shown cell
    std::vector<Slab> slabs;                      // the lot's turf and the subsoil under it
    std::vector<std::array<int,2>> pieces;        // the pool the cut turf and subsoil are laid from
    double reach{2.7};
    std::int64_t dig_item{-1};                    // the inventory item (from 0) that digs and fills; -1: none
};

// The grid's row width: mass, height, pore, standing, x, y, z, region, material.
inline constexpr std::size_t kGroundCellValues = 9;
std::vector<double> pack_ground_cells(const GroundModel& model);
std::vector<std::uint8_t> pack_ground_model(const GroundModel& model);
bool unpack_ground_model(const std::vector<double>& grid, const std::vector<std::uint8_t>& blob, GroundModel& out);

// The ground's state wire: what happened since the last state. The cells and the model themselves leave as tensors
// (see the pins): the cell grid, and the rest of the model.
struct GroundState {
    std::uint64_t changed{};              // cells whose water or soil moved since the last state (their indices on pin 17)
    std::uint8_t visibility{};            // a cell entered or left the exposed frontier
    std::uint8_t airlock{};               // the airlock's water or piston moved
    std::uint8_t caved{}, hatch_failed{}, save_due{};
    std::uint64_t answered{};             // the newest order applied
    std::uint64_t aquarium_check{};       // the order whose aquarium check was answered
    double aquarium_utilization{};        // and its answer
};

struct GroundOrder {
    enum Kind : int { restore, open_liner, dig, spill, clock, piston, shore, cut, fitted, aquarium_check, fill };
    // restore: adopt the cell grid and the model waiting on pins 15 and 16; dig: cell; spill: steps; clock: which, interval, step;
    // piston: target; shore: which, foot, span; cut: on; fitted: card, on; aquarium_check: the five inputs;
    // fill: cell (soil from the spoil into an empty or slumped cell, as far as the spoil goes).
    int kind{}, which{}, steps{};
    std::array<int,3> foot{};
    std::array<double,5> value{};
    std::size_t cell{};
    std::uint64_t ticket{};
};

using GroundLevel = PondLevel;
struct WalkerPlace { double x{}, y{}, z{}, height{}; };

// The three laws run as their own CPU law rows (object mode) in the ground's table, on the table object's fields. A
// ground step is a coroutine that awaits each law call; it completes inside ONE tick, because the table loops: the row
// sits at the top of a flow_loop whose body is
//   pond_ground | flow_break (pond_ground_busy, expect 0) | flow_if pond_ground_balance_ask | balance law | flow_end |
//   flow_if pond_ground_collapse_ask | collapse law | flow_end | flow_if pond_ground_port_ask | port law | flow_end
// Each pass the row reads the answer of the law that ran after it in the previous pass, resumes the step, which writes
// its next call's inputs, raises that law's ask flag and "pond_ground_busy" (all float64, 1). When the queue of steps
// is empty (or a step is abandoned) busy and the ask flags go to 0 and the break leaves the loop: no call, and no step,
// waits for another tick. A table without a law's fields has no step.
struct GroundLaw {
    std::vector<std::string> inputs, outputs;           // the law's column names, in the call's value order
};
struct GroundSetup {
    std::array<int,2> card_inputs{}, card_outputs{};   // the integrity and breakage cards' contacts, 0 without a card
    bool gated_turns{};                                 // the desk's timers send the structure turns
    double walker_radius{};
    std::array<GroundLaw,3> laws;                       // pore exchange (7 in, 4 out), slump (9, 3), airlock flow (8, 2)
    std::string busy = "pond_ground_busy";              // 1 while a step awaits a law's answer
    GroundSurvey survey;                                // the ground as it is first
    GroundFace face;                                    // the boxes it is seen and stood on through
    std::vector<double> saved_cells;                    // the ground as last saved (pack_ground_cells, _model);
    std::vector<std::uint8_t> saved_model;              // empty: the survey
    // The row's settings as it saves them (magic 'PGRD'): the one definition, used by the row and by the house build.
    // Version 1 ends after the laws; version 2 adds the survey, the face and the saved ground.
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("PGRD"), 2)) return false;
        w(std::int32_t(card_inputs[0]))(std::int32_t(card_inputs[1]))(std::int32_t(card_outputs[0]))(
            std::int32_t(card_outputs[1]))(std::uint8_t(gated_turns))(walker_radius)(busy);
        for (const auto& law : laws) w(law.inputs)(law.outputs);
        const auto& s = survey;
        w(std::uint8_t(s.present))(s.site)(s.origin)(s.center)(s.dimensions)(s.spacing)(s.intake_radius)(s.porosity)(
            s.strength)(s.pond_area)(std::int32_t(s.leaf_side))(std::int32_t(s.spill_steps))(std::int32_t(s.shores))(
            s.clocks)(s.kept);
        write_strata(w, s.strata);
        w(s.lot)(s.lowest);
        w(std::uint8_t(s.aquarium.has_value()));
        if (s.aquarium) {
            const auto& a = *s.aquarium;
            w(std::uint8_t(a.installed))(a.allowable)(a.clearance_y)(a.anchor)(std::int32_t(a.hatch_door));
            w(std::uint8_t(a.stack.has_value()));
            if (a.stack) w(*a.stack);
        }
        w(std::int32_t(face.floor_pose))(face.cells)(face.slabs)(face.pieces)(face.reach)(face.dig_item);
        w(saved_cells)(saved_model);
        return w.ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t tag{}, version{};
        if (!r(tag)(version).ok || tag != house::magic("PGRD") || (version != 1 && version != 2)) return false;
        std::int32_t card_in[2]{}, card_out[2]{};
        std::uint8_t gated{};
        r(card_in[0])(card_in[1])(card_out[0])(card_out[1])(gated)(walker_radius)(busy);
        for (auto& law : laws) r(law.inputs)(law.outputs);
        for (int c = 0; c < 2; ++c) {
            if (card_in[c] < 0 || card_in[c] > 16 || card_out[c] < 0 || card_out[c] > 16) return false;
            card_inputs[c] = card_in[c];
            card_outputs[c] = card_out[c];
        }
        gated_turns = gated != 0;
        if (version < 2) return r.ok;
        auto& s = survey;
        std::uint8_t present{}, has_aquarium{};
        std::int32_t leaf_side{}, spill_steps{}, shores{}, floor_pose{};
        r(present)(s.site)(s.origin)(s.center)(s.dimensions)(s.spacing)(s.intake_radius)(s.porosity)(s.strength)(
            s.pond_area)(leaf_side)(spill_steps)(shores)(s.clocks)(s.kept)(s.strata)(s.lot)(s.lowest);
        s.present = present != 0;
        s.leaf_side = leaf_side;
        s.spill_steps = spill_steps;
        s.shores = shores;
        r(has_aquarium);
        if (has_aquarium) {
            auto& a = s.aquarium.emplace();
            std::uint8_t installed{}, has_stack{};
            std::int32_t hatch_door{};
            r(installed)(a.allowable)(a.clearance_y)(a.anchor)(hatch_door)(has_stack);
            a.installed = installed != 0;
            a.hatch_door = hatch_door;
            if (has_stack) r(a.stack.emplace());
        }
        r(floor_pose)(face.cells)(face.slabs)(face.pieces)(face.reach)(face.dig_item);
        face.floor_pose = floor_pose;
        r(saved_cells)(saved_model);
        return r.ok;
    }
};

// Row "pond_ground": no arguments; settings (magic PGRD) are the GroundSetup.
// Pins: 0 room clock, 1 orders, 2 state (GroundState), 3 pond level (GroundLevel), 4 pond draw
// (double litres, negative taken), 5 walker (WalkerPlace), 6 door openings (f64 tensor), 7 geometry out, 8 pond
// receiver, 9 soil receiver (TerrainGeometry), 10 integrity turn, 11 breakage turn (uint8), 12 hatch (int32 door to
// open), 13 cells out (f64 tensor [N,8]: mass, height, pore, standing, x, y, z, region: the ground's grid, for a
// tensor library feed), 14 model out (u8 tensor: everything else of the model), 15 cells in, 16 model in (the same two,
// for a restore order), 17 changed cells out (u64 tensor of cell indices), then per structure card its inputs out and
// its results in (one-value f64 tensors), then the hand and the face: use ray in (InventoryPickupRay), unclaimed use out
// (the same ray, when it was not the ground's), hand item in (int64: the item in the hand, from 1; 0 none), walker
// edits out (WalkEdit: the poses of the ground's boxes, and the ground's lowest level), trigger in (AdmittedFire: a
// pull that fired nothing).
ITool* make_pond_ground();

}
