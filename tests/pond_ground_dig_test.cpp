// The ground (module_library/source/tools/house/pond_ground.cpp) dug, filled, saved and loaded again, through the row's
// own pins: by orders, and by the hand (a use ray, a trigger pull) as Walk / Collide and the inventory send them. Then its
// soil as one material: loose when it is put down, filled in or fallen, packed by a wheel or a wall. The law rows of the
// ground's table are not loaded here: the test answers for them with the same laws in plain C++ (soil_laws_reference.h).
#include "module_library/source/tools/house/pond_ground.h"
#include "module_library/source/tools/house/house_map.h"
#include "module_library/source/tools/house/board_timing_card.h"
#include "house_row_test_ports.h"
#include "soil_laws_reference.h"

#include <algorithm>
#include <chrono>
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

// The same ground of real soils (engine_toy excavation_water.ground_soil: topsoil, clay loam, stone), its room 1.8 m deep.
GroundSetup soils() {
    auto s = ground();
    auto& v = s.survey;
    v.soils = {{1300., .9230769230769, .1959230769231, 51573.137, .3020833333333, .5235987755983, 5000., 1. / 1.17},
               {1600., .6666666666667, .119, 76920.528, .3888888888889, .4886921905584, 15000., 1. / 1.17},
               {2672.413793103, 0., 0., 1., .7241379310345, 0., 0., .58}};
    v.strata = {{0., 0, 0, 0.}, {.6, 1, 1, 0.}, {1.2, 2, 2, 0.}};
    v.backfill = {1.5, 1};
    v.spill_steps = 16;
    v.clocks = {studio::TerrainClock{.125, .125, 0.}, studio::TerrainClock{.125, .125, 0.}};
    s.press_lanes = 64;
    for (std::size_t i = 0; i < s.kPressInputs; ++i) s.press.inputs.push_back("press_in" + std::to_string(i));
    for (std::size_t i = 0; i < s.kPressOutputs; ++i) s.press.outputs.push_back("press_out" + std::to_string(i));
    return s;
}

// The ground's table: its fields, and the law rows after it in the loop, answered by the laws in plain C++.
struct Table {
    GroundSetup setup;
    std::map<std::string, std::vector<double>> fields;
    ToolTableObject object{this, nullptr, [](void* host, const char* name, std::uint64_t* count, const char** storage) -> void* {
        auto& f = static_cast<Table*>(host)->fields;
        const auto found = f.find(name);
        if (found == f.end()) return nullptr;
        *count = found->second.size();
        *storage = "float64";
        return found->second.data();
    }};
    std::size_t calls{};
    explicit Table(const GroundSetup& s) : setup(s) {
        for (const auto& law : s.laws) for (const auto* names : {&law.inputs, &law.outputs})
            for (const auto& name : *names) fields[name].resize(1);
        for (const auto* names : {&s.press.inputs, &s.press.outputs})
            for (const auto& name : *names) fields[name].resize(std::size_t(s.press_lanes));
        for (const char* k : {"balance", "collapse", "port", "press"}) fields[std::string("pond_ground_") + k + "_ask"].resize(1);
        fields[s.busy].resize(1);
    }
    void answer(const GroundLaw& law, std::size_t lanes, void (*f)(const double*, double*)) {
        ++calls;
        std::array<double*, 20> in{};
        std::array<double*, 7> out{};
        for (std::size_t i = 0; i < law.inputs.size(); ++i) in[i] = fields[law.inputs[i]].data();
        for (std::size_t i = 0; i < law.outputs.size(); ++i) out[i] = fields[law.outputs[i]].data();
        for (std::size_t k = 0; k < lanes; ++k) {
            double a[20]{}, b[7]{};
            for (std::size_t i = 0; i < law.inputs.size(); ++i) a[i] = in[i][k];
            f(a, b);
            for (std::size_t i = 0; i < law.outputs.size(); ++i) { CHECK(std::isfinite(b[i])); out[i][k] = b[i]; }
        }
    }
    bool busy() { return fields[setup.busy][0] != 0.; }
    void laws() {
        if (fields["pond_ground_balance_ask"][0]) answer(setup.laws[0], 1, soil_laws::balance);
        if (fields["pond_ground_collapse_ask"][0]) answer(setup.laws[1], 1, soil_laws::collapse);
        if (fields["pond_ground_press_ask"][0]) answer(setup.press, std::size_t(setup.press_lanes), soil_laws::press);
    }
};

// The row with its wires: the walker's boxes are kept as its edits place them.
struct Ground {
    std::unique_ptr<ITool> row{make_pond_ground()};
    house_test::Ports ports;
    std::map<int, std::array<double,16>> boxes;
    bool loaded{};
    std::unique_ptr<Table> table;
    double clock{};
    explicit Ground(const std::vector<std::uint8_t>& saved, const GroundSetup* laws = nullptr) {
        if (laws) table = std::make_unique<Table>(*laws);
        MemoryInputArchive in(saved);
        loaded = row->deserialize(in);
        ports.available[passed_pin] = ports.available[edit_pin] = true;
        ports.send(5, WalkerPlace{-2., 1.8, -2., 1.8});
        ports.send(hand_pin, std::int64_t(shovel + 1));
        run();
    }
    // One tick: the row, and the law it asks for, until it asks for none.
    void run() {
        ports.run(*row, table ? &table->object : nullptr);
        while (table && table->busy()) { table->laws(); ports.run(*row, &table->object); }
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
    // Ticks of the room clock, the two receivers holding every region the row has published.
    void ticks(int n) {
        ports.available[7] = true;
        for (; n > 0; --n) {
            ports.send(0, studio::machines::ClockSample{clock += .125, 0.});
            run();
            while (!ports.outputs[7].empty()) {
                const auto packet = ports.take<studio::TerrainGeometry>(7);
                ports.send(8, packet);
                ports.send(9, packet);
            }
        }
    }
    void press(double x, double y, double z, double pascals, double radius) {
        GroundOrder o{};
        o.kind = GroundOrder::press;
        o.value = {x, y, z, pascals, radius};
        ports.send(1, o);
    }
    void wall(int which, double from, double to, double low, double high, double foot) {
        GroundOrder o{};
        o.kind = GroundOrder::press_wall;
        o.which = which;
        o.value = {from, to, low, high, foot};
        ports.send(1, o);
        run();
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
// What stands in the ground and what lies in the spoil add up to what every cell was made with.
bool conserved(const GroundModel& m) {
    double soil = m.spoil, ground = 0.;
    auto before = m;
    before.walls.clear();
    bool closed{};
    for (const auto& cell : m.cells) {
        soil += cell.mass;
        ground += before.first(cell.at, closed).mass;
    }
    return std::abs(soil - ground) < 1e-9;
}
double water(const GroundModel& m) {
    double litres = 0.;
    for (const auto& cell : m.cells) litres += cell.pore + cell.standing;
    return litres;
}
const GroundModel::Cell& at(const GroundModel& m, int x, int y, int z) {
    const auto i = m.find({x, y, z});
    static const GroundModel::Cell none{-1.};
    return i == m.absent ? none : m.cells[i];
}
bool near(double a, double b, double by = 1e-9) { return std::abs(a - b) < by; }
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

    const auto real = soils();
    const auto real_start = bytes_of(real);
    constexpr double loose = 1. / 1.17;

    {   // As it is made: loose fill one cell wide against the room, its stone filled with clay loam; the rest as it lay.
        Ground g(real_start, &real);
        CHECK(g.loaded);
        const auto m = g.model();
        for (int y = 0; y <= top; ++y) {
            CHECK(near(at(m, 2, y, 0).packing, loose) && near(at(m, 2, y, 0).mass, loose) && near(at(m, 2, y, 0).height(), 1.));
            CHECK(near(at(m, 3, y, 1).packing, loose));
            CHECK(at(m, 2, y, 1).packing == 1. && at(m, 1, y, 0).packing == 1.);    // the corner, and the next cell out
        }
        CHECK(at(m, 2, 0, 0).material == 1 && at(m, 1, 0, 0).material == 2 && at(m, 2, top, 0).material == 0);
        CHECK(m.frontier.empty() && m.spoil == 0. && conserved(m));
    }

    {   // A shovelful put back is loose and stands higher: the hole is full with soil left over, and the turf is back.
        Ground g(real_start, &real);
        const auto cell = g.model().find({1, top, 2});
        g.use(1, 2, 3.4, 1.5, 1);
        g.order(GroundOrder::dig, cell);
        CHECK(g.model().spoil == 1. && !g.model().cuts.empty());
        g.order(GroundOrder::fill, cell);
        auto m = g.model();
        CHECK(near(m.cells[cell].mass, loose) && near(m.cells[cell].height(), 1.) && near(m.spoil, 1. - loose) && conserved(m));
        CHECK(m.cuts.empty() && m.frontier.empty());
        // A heap that does not fill its cell: the same soil, 1.17 times as high as it lay.
        g.order(GroundOrder::dig, cell);
        g.order(GroundOrder::dig, m.find({0, top, 0}));
        g.order(GroundOrder::fill, m.find({0, top, 0}));
        g.order(GroundOrder::fill, cell);
        m = g.model();
        CHECK(near(at(m, 0, top, 0).height(), 1.) && near(m.cells[cell].height(), 1.) && conserved(m));
        CHECK(near(m.spoil, 2. - 2. * loose));
        g.order(GroundOrder::dig, m.find({0, 1, 3}));
        CHECK(conserved(g.model()));
    }

    {   // A ground saved with heights (its second version) comes back with their packing.
        Ground g(start);
        const auto cell = g.model().find({1, top, 1});
        auto m = g.model();
        m.cells[cell].mass = .5;
        m.cells[cell].packing = 1.25;
        auto grid = pack_ground_cells(m);
        auto blob = pack_ground_model(m);
        CHECK(m.soils.empty() && m.walls.empty());
        blob.resize(blob.size() - (8 + 8 + 4 + 8));                      // no soils, backfill or walls
        blob[4] = 2;
        for (std::size_t i = 0; i < grid.size(); i += kGroundCellValues) grid[i + 1] = grid[i] / grid[i + 1];
        GroundModel old;
        CHECK(unpack_ground_model(grid, blob, old));
        CHECK(near(old.cells[cell].packing, 1.25) && near(old.cells[cell].height(), .4) && old.cells.size() == m.cells.size());
        bool all = true;
        for (std::size_t i = 0; i < old.cells.size(); ++i) all = all && old.cells[i].mass == m.cells[i].mass;
        CHECK(all);
    }

    {   // A roof over a dug cell falls: it lands loose, fills the cell and chokes, and what is left stands above it.
        Ground g(real_start, &real);
        auto m = g.model();
        const auto low = m.find({1, 1, 1}), roof = m.find({1, top, 1});
        m.cells[roof].pore = 10.;                                       // damp, far from wet enough to slump
        auto damp = real;
        damp.saved_cells = pack_ground_cells(m);
        damp.saved_model = pack_ground_model(m);
        Ground h(bytes_of(damp), &real);
        h.order(GroundOrder::dig, low);
        h.ticks(40);
        m = h.model();
        CHECK(near(m.cells[low].height(), 1., 1e-6) && near(m.cells[low].packing, loose, 1e-6));
        CHECK(near(m.cells[roof].mass, 1. - loose, 1e-6) && m.cells[roof].packing == 1.);
        CHECK(near(m.spoil, 1.) && conserved(m) && near(water(m), 10.));
    }

    {   // A wheel on undisturbed lawn leaves no mark and makes no ground; on loose fill it sinks, and the soil stays packed.
        Ground g(real_start, &real);
        const auto before = g.model();
        g.press(-1.5, 1.8, -1.5, 230e3, .12);                           // outside the survey: ground not made yet
        g.press(.3, 1.8, 1.5, 230e3, .12);
        g.run();
        CHECK(same(before, g.model()) && g.table->calls == 1);          // both wheels in one call
        g.press(1.5, 1.8, .3, 230e3, .12);                              // the fill beside the room
        g.run();
        auto m = g.model();
        const auto rut = at(m, 2, top, 0);
        const double sunk = (1. - rut.height()) * side;
        std::printf("a 230 kPa wheel sinks %.1f cm into the loose fill (packing %.3f, %.3f, %.3f down the column)\n", 100. * sunk,
                    at(m, 2, 2, 0).packing, at(m, 2, 1, 0).packing, at(m, 2, 0, 0).packing);
        CHECK(sunk > .05 && sunk < .2 && rut.packing > loose + .05 && conserved(m));
        CHECK(near(at(m, 2, 1, 0).height(), 1.) && near(at(m, 2, 0, 0).height(), 1.));     // no gap under the soil
        CHECK(m.cuts.contains(std::array<int,2>{2, 0}) && m.frontier.contains(m.find({2, top, 0})));
        g.press(1.5, 1.8, .3, 230e3, .12);
        g.run();
        const auto again = g.model();
        // The second time the wheel stands lower, so nearer the soil under it: it presses a little further, and then less.
        const double more = rut.height() - at(again, 2, top, 0).height();
        g.press(1.5, 1.7, .3, 230e3, .12);
        g.run();
        const double third = at(again, 2, top, 0).height() - at(g.model(), 2, top, 0).height();
        CHECK(more >= 0. && more < .1 * (1. - rut.height()) && third >= 0. && third < .2 * more);
        const auto pressed = g.model();
        g.ticks(40);
        m = g.model();
        CHECK(near(at(m, 2, top, 0).height(), at(pressed, 2, top, 0).height()));              // it does not spring back
        Ground loaded(g.save(), &real);
        CHECK(loaded.loaded && same(m, loaded.model()) && at(loaded.model(), 2, top, 0).packing == at(m, 2, top, 0).packing);
        // Dug out, the packed cell gives all the soil that is in it.
        const double held = at(m, 2, 1, 0).mass;
        loaded.order(GroundOrder::dig, m.find({2, 1, 0}));
        CHECK(near(loaded.model().spoil, held) && held > loose && conserved(loaded.model()));
    }

    {   // Wet fill under a wheel: what its pores no longer hold stands on top.
        Ground g(real_start, &real);
        auto m = g.model();
        for (int y = 0; y <= top; ++y) {
            auto& cell = m.cells[m.find({2, y, 0})];
            cell.pore = m.pores(cell);
        }
        const double litres = water(m);
        auto wet = real;
        wet.saved_cells = pack_ground_cells(m);
        wet.saved_model = pack_ground_model(m);
        Ground h(bytes_of(wet), &real);
        h.press(1.5, 1.8, .3, 230e3, .12);
        h.run();
        m = h.model();
        CHECK(at(m, 2, top, 0).standing > 1. && near(water(m), litres, 1e-6) && conserved(m));
        for (int y = 0; y <= top; ++y) CHECK(at(m, 2, y, 0).pore <= m.pores(at(m, 2, y, 0)) + 1e-6);
        // It fits where the soil went down, but for the little that topsoil held and clay loam does not.
        CHECK(at(m, 2, top, 0).standing <= m.open_litres(at(m, 2, top, 0)) * 1.02);
        h.ticks(80);
        CHECK(near(water(h.model()), litres, 1e-6) && conserved(h.model()));
    }

    {   // The room's wall (its face at x 1.8, outward -x) moves out 10 cm: the loose fill takes nearly all of it. Pushed on, the
        // undisturbed ground behind takes little and the rest comes out as spoil. Moved back, the room is there again and
        // the soil is still packed.
        Ground g(real_start, &real);
        g.wall(1, 1.8, 1.7, 0., .6, 0.);
        auto m = g.model();
        std::printf("a wall 10 cm into the fill: %.3f of a cell pushed out, packing %.3f %.3f %.3f (bottom, middle, top)\n",
                    m.spoil, at(m, 2, 0, 0).packing, at(m, 2, 1, 0).packing, at(m, 2, 2, 0).packing);
        CHECK(conserved(m) && m.walls.size() == 1);
        for (int y = 0; y <= top; ++y) {
            const auto& cell = at(m, 2, y, 0);
            CHECK(near(cell.space, 5. / 6.) && near(cell.height(), 1.) && cell.packing > loose + .03);
            CHECK(at(m, 1, y, 0).packing >= 1. && at(m, 1, y, 0).packing <= cell.packing + .15);
        }
        const double swept = 3. * loose / 6.;
        CHECK(m.spoil < .5 * swept);
        CHECK(at(m, 2, 1, 1).packing == 1.);                            // not in front of the wall
        // The shown soil ends at the wall's face.
        g.order(GroundOrder::dig, m.find({1, top, 0}));
        const auto shown = std::ranges::find_if(g.boxes, [&](const auto& b) {
            return b.first >= first_box && b.second[13] < 1000. && near(b.second[0], .5, 1e-6) && near(b.second[12], 1.45, 1e-6);
        });
        CHECK(shown != g.boxes.end());
        Ground far(real_start, &real);
        far.wall(1, 1.8, 1.7, 0., .6, 0.);
        far.wall(1, 1.7, 1.05, 0., .6, 0.);
        m = far.model();
        CHECK(conserved(m) && m.walls.size() == 1 && m.spoil > swept);
        for (int y = 0; y <= top; ++y) {
            CHECK(at(m, 2, y, 0).mass == 0. && m.sealed(m.find({2, y, 0})));
            CHECK(near(at(m, 1, y, 0).space, .75) && at(m, 1, y, 0).height() <= 1.);
        }
        const double packed = at(m, 1, 1, 0).packing, spoil = m.spoil;
        Ground kept(far.save(), &real);
        CHECK(same(m, kept.model()) && near(at(kept.model(), 1, 1, 0).space, .75));
        kept.wall(1, 1.05, 1.5, 0., .6, 0.);
        m = kept.model();
        CHECK(conserved(m) && m.spoil == spoil && at(m, 1, 1, 0).packing == packed);
        CHECK(near(at(m, 1, 1, 0).space, 1.) && near(at(m, 1, 1, 0).height(), .75, .01));
        CHECK(near(at(m, 2, 1, 0).space, .5) && !m.sealed(m.find({2, 1, 0})) && at(m, 2, 1, 0).mass == 0.);
    }

    {   // A saturated row before a wall: the water goes with the soil, and none is lost.
        Ground g(real_start, &real);
        auto m = g.model();
        for (auto& cell : m.cells) if (cell.mass > 0.) cell.pore = m.pores(cell);
        const double litres = water(m);
        auto wet = real;
        wet.saved_cells = pack_ground_cells(m);
        wet.saved_model = pack_ground_model(m);
        Ground h(bytes_of(wet), &real);
        h.wall(1, 1.8, 1.3, 0., .6, 0.);
        CHECK(near(water(h.model()), litres, 1e-6) && conserved(h.model()));
        h.ticks(80);
        CHECK(near(water(h.model()), litres, 1e-6) && conserved(h.model()));
    }

    {   // A house laid without the packing law: a press does nothing, and the ground goes on.
        auto without = real;
        without.press = {};
        Ground g(bytes_of(without), &without);
        const auto before = g.model();
        g.press(1.5, 1.8, .3, 230e3, .12);
        g.wall(1, 1.8, 1.7, 0., .6, 0.);
        CHECK(same(before, g.model()));
        g.ticks(2);
        CHECK(same(before, g.model()));
    }

    {   // What it costs, the laws answered in plain C++: a lot the size of the house's survey, a room 9.6 m long in it.
        auto big = real;
        auto& v = big.survey;
        v.dimensions = {16, 12, 16};
        v.leaf_side = 4;
        v.kept = {{{0., 4.8, 0.}, {4.8, 7.2, 9.6}}};
        v.lot = {-12., -12., 24., 24.};
        v.lowest = -7.2;
        Ground g(bytes_of(big), &big);
        const auto time = [&](const char* what, int n, auto&& act) {
            const auto calls = g.table->calls;
            double worst = 0., sum = 0.;
            for (int i = 0; i < n; ++i) {
                const auto t0 = std::chrono::steady_clock::now();
                act(i);
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                worst = std::max(worst, ms);
                sum += ms;
            }
            std::printf("%-46s mean %.4f ms, worst %.4f ms, %.1f law calls a tick\n", what, sum / n, worst,
                        double(g.table->calls - calls) / n);
        };
        time("a tick with nothing to do", 200, [&](int) { g.ticks(1); });
        time("four wheels on lawn", 50, [&](int i) {
            for (int w = 0; w < 4; ++w) g.press(7.5 + .1 * i, 7.2, 1.5 + 1.2 * w, 230e3, .12);
            g.run();
        });
        time("four wheels on new loose fill", 4, [&](int i) {
            for (int w = 0; w < 4; ++w) g.press(5.1, 7.2, .3 + .6 * (4 * i + w), 230e3, .12);
            g.run();
        });
        time("the same with the ruts there, a tick", 200, [&](int) { g.ticks(1); });
        double face = 4.8;
        time("a 9.6 m wall moving 1 cm", 40, [&](int) { g.wall(0, face, face + .01, 0., 9.6, 4.8); face += .01; });
        const auto m = g.model();
        CHECK(conserved(m) && m.walls.size() == 1);
        time("a tick after the wall", 200, [&](int) { g.ticks(1); });
        std::printf("%zu cells of %zu bytes\n", m.cells.size(), sizeof(GroundModel::Cell));
    }

    std::printf(failures ? "%d FAILED\n" : "pond_ground_dig_test: 0 failures\n", failures);
    return failures != 0;
}
