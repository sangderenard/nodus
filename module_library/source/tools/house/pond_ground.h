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
    struct Law {
        void (*run)(const double*, double*){};
        std::vector<std::size_t> inputs, outputs;
        void evaluate(std::span<const double> input, std::span<double> output) const;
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
    std::array<Law,3> laws;               // pore exchange, slump, airlock flow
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

struct GroundState {
    GroundModel model;
    std::vector<std::size_t> changed;     // cells whose water or soil moved since the last state
    bool visibility{};                    // a cell entered or left the exposed frontier
    bool airlock{};                       // the airlock's water or piston moved
    bool caved{}, hatch_failed{}, save_due{};
    std::uint64_t answered{};             // the newest order applied
    std::uint64_t aquarium_check{};       // the order whose aquarium check was answered
    double aquarium_utilization{};        // and its answer
};

struct GroundOrder {
    enum Kind : int { restore, open_liner, dig, spill, clock, piston, shore, cut, fitted, aquarium_check };
    // restore: model (heap, the machine takes it); dig: cell; spill: steps; clock: which, interval, step;
    // piston: target; shore: which, foot, span; cut: on; fitted: card, on; aquarium_check: the five inputs.
    int kind{}, which{}, steps{};
    std::array<int,3> foot{};
    std::array<double,5> value{};
    std::size_t cell{};
    GroundModel* model{};
    std::uint64_t ticket{};
};

using GroundLevel = PondLevel;
struct WalkerPlace { double x{}, y{}, z{}, height{}; };

struct GroundSetup {
    std::array<int,2> card_inputs{}, card_outputs{};   // the integrity and breakage cards' contacts, 0 without a card
    bool gated_turns{};                                 // the desk's timers send the structure turns
    double walker_radius{};
};

// Pins: 0 room clock, 1 orders, 2 state (GroundState*, the shell owns it), 3 pond level (GroundLevel), 4 pond draw
// (double litres, negative taken), 5 walker (WalkerPlace), 6 door openings (f64 tensor), 7 geometry out, 8 pond
// receiver, 9 soil receiver (TerrainGeometry), 10 integrity turn, 11 breakage turn (uint8), 12 hatch (int32 door to
// open), then per structure card its inputs out and its results in (one-value f64 tensors).
ITool* make_pond_ground(std::string id, GroundSetup setup);

}
