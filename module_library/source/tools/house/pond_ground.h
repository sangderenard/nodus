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
#include "terrain.h"
#include "pond_fountain.h"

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
        double area() const;
        double displacement() const;
        double capacity() const;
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
};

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
    enum Kind : int { restore, open_liner, dig, spill, clock, piston, shore, cut, fitted, aquarium_check };
    // restore: adopt the cell grid and the model waiting on pins 15 and 16; dig: cell; spill: steps; clock: which, interval, step;
    // piston: target; shore: which, foot, span; cut: on; fitted: card, on; aquarium_check: the five inputs.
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
    // The row's settings as it saves them (magic 'PGRD'): the one definition, used by the row and by the house build.
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("PGRD"), 1)) return false;
        w(std::int32_t(card_inputs[0]))(std::int32_t(card_inputs[1]))(std::int32_t(card_outputs[0]))(
            std::int32_t(card_outputs[1]))(std::uint8_t(gated_turns))(walker_radius)(busy);
        for (const auto& law : laws) w(law.inputs)(law.outputs);
        return w.ok;
    }
};

// Row "pond_ground": no arguments; settings (magic PGRD) are the GroundSetup.
// Pins: 0 room clock, 1 orders, 2 state (GroundState), 3 pond level (GroundLevel), 4 pond draw
// (double litres, negative taken), 5 walker (WalkerPlace), 6 door openings (f64 tensor), 7 geometry out, 8 pond
// receiver, 9 soil receiver (TerrainGeometry), 10 integrity turn, 11 breakage turn (uint8), 12 hatch (int32 door to
// open), 13 cells out (f64 tensor [N,8]: mass, height, pore, standing, x, y, z, region: the ground's grid, for a
// tensor library feed), 14 model out (u8 tensor: everything else of the model), 15 cells in, 16 model in (the same two,
// for a restore order), 17 changed cells out (u64 tensor of cell indices), then per structure card its inputs out and
// its results in (one-value f64 tensors).
ITool* make_pond_ground();

}
