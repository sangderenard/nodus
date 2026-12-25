// The ground (module_library/source/tools/house/pond_ground.cpp) dug, filled, saved and loaded again, through the row's
// own pins: by orders, and by the hand (a use ray, a trigger pull) as Walk / Collide and the inventory send them. Its water
// and slump laws are not run here: they are rows of the ground's table.
#include "module_library/source/tools/house/pond_ground.h"
#include "module_library/source/tools/house/house_map.h"
#include "house_row_test_ports.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>

using namespace studio::machines;

namespace {
int failures = 0;
#define CHECK(x) do { if (!(x)) { ++failures; std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } } while (0)

constexpr double side = .6;
constexpr int top = 2;                              // the survey is 4 x 3 x 4 cells from the origin, its top at 1.8 m
constexpr int use_pin = 18, passed_pin = 19, hand_pin = 20, edit_pin = 21, trigger_pin = 22;   // no structure cards
constexpr int first_box = 100;
constexpr std::int64_t shovel = 5;                  // the inventory item; the hand's wire counts from 1

GroundSetup ground() {
    GroundSetup s;
    constexpr const char* names[3]{"balance", "collapse", "port"};
    constexpr int in[3]{7, 9, 8}, out[3]{4, 3, 2};
    for (std::size_t k = 0; k < 3; ++k) {
        for (int i = 0; i < in[k]; ++i) s.laws[k].inputs.push_back(std::string(names[k]) + "_in" + std::to_string(i));
        for (int i = 0; i < out[k]; ++i) s.laws[k].outputs.push_back(std::string(names[k]) + "_out" + std::to_string(i));
    }
    s.walker_radius = .25;
    auto& v = s.survey;
    v.present = true;
    v.site = 7;
    v.center = {100., 0., 100.};                    // no pond here
    v.dimensions = {4, 3, 4};
    v.spacing = side;
    v.intake_radius = .1;
    v.porosity = .3;
    v.strength = 1e5;
    v.kept = {{{1.8, 0., 0.}, {2.4, 1.8, .6}}};     // a room of the house in the column (3, 0)
    v.strata = {{0., 1, 0, 0.}, {1.2, 2, 0, 0.}};   // material 1, then 2 from 1.2 m down
    v.lot = {-3., -3., 6., 6.};
    v.lowest = -1.2;
    auto& f = s.face;
    f.dig_item = shovel;
    f.slabs = {{1, 1, {1.2, 1.85, 1.2}, {4., .05, 4.}}, {2, 0, {1.2, 1.79, 1.2}, {4., .01, 4.}}};
    for (int i = 0; i < 16; ++i) f.pieces.push_back({10 + 2 * i, 11 + 2 * i});
    for (int i = 0; i < 128; ++i) f.cells.push_back({first_box + 2 * i, first_box + 1 + 2 * i});
    return s;
}

// The row with its wires: the walker's boxes are kept as its edits place them.
struct Ground {
    std::unique_ptr<ITool> row{make_pond_ground()};
    house_test::Ports ports;
    std::map<int, std::array<double,16>> boxes;
    bool loaded{};
    explicit Ground(const std::vector<std::uint8_t>& saved) {
        MemoryInputArchive in(saved);
        loaded = row->deserialize(in);
        ports.available[passed_pin] = ports.available[edit_pin] = true;
        ports.send(5, WalkerPlace{-2., 1.8, -2., 1.8});
        ports.send(hand_pin, std::int64_t(shovel + 1));
        run();
    }
    void run() {
        ports.run(*row);
        while (!ports.outputs[edit_pin].empty()) {
            const auto e = ports.take<WalkEdit>(edit_pin);
            if (e.kind == WalkEdit::pose) boxes[e.index] = e.values;
        }
    }
    std::vector<std::uint8_t> save() const {
        MemoryOutputArchive out;
        CHECK(row->serialize(out));
        return out.bytes;
    }
    GroundModel model() const {
        const auto bytes = save();
        MemoryInputArchive in(bytes);
        GroundSetup s;
        GroundModel m;
        CHECK(s.deserialize(in));
        CHECK(unpack_ground_model(s.saved_cells, s.saved_model, m));
        return m;
    }
    void order(int kind, std::size_t cell) {
        GroundOrder o{};
        o.kind = kind;
        o.cell = cell;
        ports.send(1, o);
        run();
    }
    // The soil box that shows the cell at (x, y, z), or 0.
    int box(int x, int y, int z) const {
        for (const auto& [pose, m] : boxes)
            if (pose >= first_box && (pose - first_box) % 2 == 0 && std::abs(m[12] - (x + .5) * side) < 1e-6 &&
                std::abs(m[14] - (z + .5) * side) < 1e-6 && m[13] > y * side && m[13] < (y + 1) * side) return pose;
        return 0;
    }
    // The hand, straight down from `height` at the column (x, z).
    void use(int x, int z, double height, double reach, int pose) {
        ports.send(use_pin, InventoryPickupRay{{(x + .5) * side, height, (z + .5) * side}, {0., -1., 0.}, reach, pose});
        run();
    }
    void pull(int x, int z, double height) {
        ports.send(trigger_pin, AdmittedFire{0, {(x + .5) * side, height, (z + .5) * side}, {0., -1., 0.}});
        run();
    }
    std::size_t passed() { const auto n = ports.outputs[passed_pin].size(); ports.outputs[passed_pin].clear(); return n; }
};

std::vector<std::uint8_t> bytes_of(const GroundSetup& s) {
    MemoryOutputArchive out;
    CHECK(s.serialize(out));
    return out.bytes;
}
double mass(const GroundModel& m, int x, int y, int z) {
    const auto i = m.find({x, y, z});
    return i == m.absent ? -1. : m.cells[i].mass;
}
// Every cell that is ground starts with a mass of 1: what stands in the ground and what lies in the spoil add up to it.
bool conserved(const GroundModel& m) {
    double soil = m.spoil, ground = 0.;
    for (std::size_t i = 0; i < m.cells.size(); ++i) {
        soil += m.cells[i].mass;
        ground += !m.kept_out(m.cell_center(i), side * .5);
    }
    return std::abs(soil - ground) < 1e-9;
}
// The same ground. What the state wire has sent of it so far (its cursor, revisions and the packets it made) moves on
// every pass and is not the ground.
bool same(GroundModel a, GroundModel b) {
    for (auto* m : {&a, &b}) {
        m->publish_cursor = 0;
        m->geometry.revision = 0;
        m->geometry.solid = {};
        for (auto& region : m->regions) {
            region.dirty = false;
            region.packet.revision = 0;
            region.packet.solid = {};
        }
    }
    return pack_ground_cells(a) == pack_ground_cells(b) && pack_ground_model(a) == pack_ground_model(b);
}
}  // namespace

int main() {
    const auto start = bytes_of(ground());

    {   // By order: a cell out and back; the house's room and a cell with no spoil to fill it are left as they are.
        Ground g(start);
        CHECK(g.loaded);
        auto m = g.model();
        const auto cell = m.find({1, top, 1}), room = m.find({3, top, 0});
        g.order(GroundOrder::fill, cell);
        CHECK(same(m, g.model()));
        g.order(GroundOrder::dig, room);
        CHECK(g.model().spoil == 0.);
        g.order(GroundOrder::dig, cell);
        m = g.model();
        CHECK(mass(m, 1, top, 1) == 0. && m.spoil == 1. && conserved(m));
        CHECK(m.yield.size() == 2 && m.yield[1] == 1.);
        g.order(GroundOrder::fill, room);
        CHECK(g.model().spoil == 1.);
        g.order(GroundOrder::fill, cell);
        m = g.model();
        CHECK(mass(m, 1, top, 1) == 1. && m.spoil == 0. && conserved(m) && !m.frontier.contains(cell));
    }

    {   // By hand: the turf, then a shaft down past the survey to the lot's lowest level, and all of it back.
        Ground g(start);
        const auto turf = g.boxes;
        CHECK(g.boxes[1][13] == 0. && g.box(1, top, 1) == 0);           // whole turf, no soil showing
        g.ports.send(hand_pin, std::int64_t(1));                        // another item in the hand: the use goes on
        g.use(1, 1, 3.4, 1.5, 1);
        CHECK(g.passed() == 1 && g.model().cuts.empty());
        g.ports.send(hand_pin, std::int64_t(shovel + 1));
        g.use(1, 1, 3.4, 1.5, 1);
        CHECK(g.passed() == 0 && g.model().cuts.size() == 1 && g.model().spoil == 0.);
        CHECK(g.boxes[1][13] > 1000.);                                  // the cut turf is laid from the pieces
        for (int y = top; y >= -2; --y) {
            const int pose = g.box(1, y, 1);
            CHECK(pose != 0);
            g.use(1, 1, (y + 1) * side + 1., 1., pose);
            CHECK(mass(g.model(), 1, y, 1) == 0.);
            CHECK(g.box(1, y, 1) == 0);
        }
        auto m = g.model();
        CHECK(m.spoil == 5. && conserved(m) && m.regions.size() > 1);
        CHECK(m.yield.size() == 3 && m.yield[1] == 2. && m.yield[2] == 3.);
        const int floor = g.box(1, -3, 1);                              // the lot's end shows, and is not dug
        CHECK(floor != 0);
        g.use(1, 1, -2 * side + 1., 1., floor);
        CHECK(g.model().spoil == 5.);

        // The half-dug ground saved twice is the same bytes; loaded into a new row it is the same ground and boxes.
        const auto saved = g.save();
        CHECK(g.save() == saved);
        Ground again(saved);
        CHECK(again.loaded && same(m, again.model()));
        const auto shown = [](const Ground& a) {
            std::vector<std::array<double,16>> soil;
            for (const auto& [pose, matrix] : a.boxes) if (matrix[13] < 1000.) soil.push_back(matrix);
            std::ranges::sort(soil);
            return soil;
        };
        CHECK(shown(g) == shown(again));

        // The reloaded ground is filled from the bottom; the last cell takes its turf back.
        again.ports.send(5, WalkerPlace{1.5 * side, -2 * side + 1.8, 1.5 * side, 1.8});   // the walker's y is the eye
        again.pull(1, 1, -1.5 * side);
        CHECK(again.model().spoil == 5.);                               // the walker stands there
        again.ports.send(5, WalkerPlace{-2., 1.8, -2., 1.8});
        for (int y = -2; y <= top; ++y) {
            again.pull(1, 1, (y + .5) * side);
            m = again.model();
            CHECK(mass(m, 1, y, 1) == 1. && conserved(m));
        }
        CHECK(m.spoil == 0. && m.cuts.empty() && !m.cut && m.frontier.empty());
        CHECK(again.boxes[1] == turf.at(1) && again.boxes[2] == turf.at(2));
        again.pull(1, 1, 3.);
        CHECK(same(m, again.model()));                                  // nothing left to put down
    }

    {   // A wet cell: its water stays in the hole, and standing water is not buried.
        Ground g(start);
        auto m = g.model();
        const auto cell = m.find({2, top, 2});
        m.cells[cell].pore = 12.;
        auto wet = ground();
        wet.saved_cells = pack_ground_cells(m);
        wet.saved_model = pack_ground_model(m);
        Ground h(bytes_of(wet));
        CHECK(h.loaded);
        h.order(GroundOrder::dig, cell);
        m = h.model();
        CHECK(m.cells[cell].standing == 12. && m.cells[cell].pore == 0. && m.spoil == 1.);
        h.order(GroundOrder::fill, cell);
        CHECK(h.model().spoil == 1. && h.model().cells[cell].mass == 0.);
    }

    std::printf(failures ? "%d FAILED\n" : "pond_ground_dig_test: 0 failures\n", failures);
    return failures != 0;
}
