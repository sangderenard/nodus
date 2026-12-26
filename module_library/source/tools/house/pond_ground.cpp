// The ground under the pond. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "pond_ground.h"
#include "board_timing_card.h"
#include "occupant_places.h"
#include "row_settings.h"

#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <coroutine>
#include <exception>
#include <cmath>
#include <deque>
#include <initializer_list>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string_view>
#include <cstring>
#include <tuple>
#include <utility>

namespace studio::machines {

using Address = GroundModel::Address;
using Point = GroundModel::Point;

bool GroundModel::Aquarium::intersects(const Point& center, double half) const {
    if (stack && center[1] - half < anchor[1] - stack->collar && center[1] + half > anchor[1] - stack->collar - stack->depth) {
        const double x = std::max(0., std::abs(center[0] - anchor[0]) - half);
        const double z = std::max(0., std::abs(center[2] - anchor[2]) - half);
        if (x * x + z * z < std::pow(stack->tank + .065, 2.)) return true;
    }
    return false;
}

std::size_t GroundModel::index(std::size_t x, std::size_t y, std::size_t z) const {
    return (x * geometry.dimensions[2] + z) * geometry.dimensions[1] + y;
}

Address GroundModel::leaf_base(Address at) const {
    const int side = leaf_side ? leaf_side : int(geometry.dimensions[0]);
    for (int axis = 0; axis < 3; ++axis) {
        const int period = axis == 1 ? int(geometry.dimensions[1]) : side;
        at[axis] -= (at[axis] % period + period) % period;   // floor division on the negative side of every seam
    }
    return at;
}

std::size_t GroundModel::find(Address at) const {
    const auto [x, y, z] = at;
    const auto [nx, ny, nz] = geometry.dimensions;
    if (y >= int(ny)) return absent;
    if (x >= 0 && y >= 0 && z >= 0 && x < int(nx) && z < int(nz)) return index(x, y, z);
    const auto key = leaf_base(at);
    const auto found = leaves.find(key);
    if (found == leaves.end()) return absent;
    const auto& region = regions[found->second];
    return region.first + ((x - key[0]) * region.packet.dimensions[2] + z - key[2]) * ny + (y - key[1]);
}

std::size_t GroundModel::ensure(Address at) {
    const auto known = find(at);
    if (known != absent || at[1] >= int(geometry.dimensions[1]) || !within(at)) return known;
    const auto base = leaf_base(at);
    const int side = leaf_side ? leaf_side : int(geometry.dimensions[0]);
    const auto page = regions.size();
    auto& region = regions.emplace_back();
    leaves.emplace(base, page);
    region.base = base;
    region.first = cells.size();
    auto& frame = region.packet;
    frame.site = geometry.site;
    for (int axis = 0; axis < 3; ++axis) frame.origin[axis] = geometry.origin[axis] + double(base[axis]) * geometry.spacing;
    frame.spacing = geometry.spacing;
    frame.dimensions = {std::uint32_t(side), geometry.dimensions[1], std::uint32_t(side)};
    cells.resize(region.first + frame.cells());
    std::size_t n = 0;
    for (int x = 0; x < side; ++x) for (int z = 0; z < side; ++z) for (int y = 0; y < int(frame.dimensions[1]); ++y) {
        const auto i = region.first + n++;
        auto& cell = cells[i];
        cell.at = {base[0] + x, base[1] + y, base[2] + z};
        cell.region = page;
        start_cell(i);
    }
    return find(at);
}

bool GroundModel::kept_out(const Point& center, double half) const {
    for (const auto& k : kept) {
        bool overlap = true;
        for (int axis = 0; axis < 3 && overlap; ++axis)
            overlap = center[axis] + half > k.low[axis] + 1e-9 && center[axis] - half < k.high[axis] - 1e-9;
        if (overlap) return true;
    }
    return false;
}

bool GroundModel::within(const Address& at) const {
    const double side = geometry.spacing;
    if (geometry.origin[1] + (at[1] + 1) * side <= lowest) return false;
    if (!(lot[0] < lot[2] && lot[1] < lot[3])) return true;
    const double x = geometry.origin[0] + at[0] * side, z = geometry.origin[2] + at[2] * side;
    return x + side > lot[0] && x < lot[2] && z + side > lot[1] && z < lot[3];
}

std::uint8_t GroundModel::material_at(const Address& at) const {
    if (strata.empty()) return 0;
    const double depth = (double(geometry.dimensions[1]) - (at[1] + .5)) * geometry.spacing;
    const Stratum* layer = &strata.front();
    for (const auto& s : strata) if (s.depth <= depth) layer = &s;
    if (!(layer->vein_fraction > 0.)) return layer->material;
    // A vein is a pocket two cells wide, the same every time the ground is made: the pocket's own address decides.
    const auto part = [](int v) { return std::uint64_t(std::uint32_t(v >> 1)); };
    std::uint64_t h = part(at[0]) * 0x9E3779B97F4A7C15ull ^ part(at[1]) * 0xC2B2AE3D27D4EB4Full ^
                      part(at[2]) * 0x165667B19E3779F9ull;
    h ^= h >> 29;
    h *= 0xBF58476D1CE4E5B9ull;
    h ^= h >> 32;
    return double(h >> 11) / 9007199254740992. < layer->vein_fraction ? layer->vein : layer->material;
}

GroundModel::Soil GroundModel::soil(std::uint8_t material) const {
    if (material < soils.size()) return soils[material];
    Soil plain;                                   // the ground's one porosity, and nothing that packs or swells
    plain.void_ratio = plain.densest = porosity / (1. - porosity);
    return plain;
}

double GroundModel::pores(const Cell& cell) const {
    return std::max(0., cell.volume() - cell.mass / (1. + soil(cell.material).void_ratio)) * cell_litres();
}

double GroundModel::space_left(const Address& at) const {
    const double side = geometry.spacing;
    double left = 1.;
    for (const auto& w : walls) {
        const double y = geometry.origin[1] + (at[1] + .5) * side;
        if (y <= w.low[1] || y >= w.high[1]) continue;
        double share = 1.;
        for (int axis : {0, 2}) {
            const double low = geometry.origin[axis] + at[axis] * side;
            share *= std::clamp((std::min(low + side, w.high[axis]) - std::max(low, w.low[axis])) / side, 0., 1.);
        }
        left -= share;
    }
    return left > 1e-9 ? left : 0.;
}

// A cell as it is before anything is done to it: what it is made of, and whether it is ground at all. A cell in a room of
// the house, or in the installed aquarium, is empty and closed. A cell past the lot's edge or below its lowest level is
// solid and closed: it stands, and nothing is taken from it. A cell beside a deep room is loose fill.
GroundModel::Cell GroundModel::first(const Address& at, bool& closed) const {
    Cell cell;
    cell.at = at;
    cell.material = material_at(at);
    const double side = geometry.spacing, half = side * .5;
    Point center{};
    for (int axis = 0; axis < 3; ++axis) center[axis] = geometry.origin[axis] + (at[axis] + .5) * side;
    const bool tank = aquarium && aquarium->installed && shell_damage < 1. && aquarium->intersects(center, half);
    closed = tank || kept_out(center, half);
    if (closed) {
        cell.mass = 0.;
        return cell;
    }
    closed = !within(at);
    if (closed) return cell;
    if (backfill.least_depth > 0.) {
        const double top = geometry.origin[1] + geometry.dimensions[1] * side;
        const auto beside = [&](const Keep& k) {
            if (k.low[1] > top - backfill.least_depth + 1e-9 || center[1] + half <= k.low[1] + 1e-9 ||
                center[1] - half >= k.high[1] - 1e-9) return false;
            for (int axis : {0, 2}) {
                const int other = 2 - axis;
                if (center[axis] + side + half > k.low[axis] + 1e-9 && center[axis] - side - half < k.high[axis] - 1e-9 &&
                    center[other] + half > k.low[other] + 1e-9 && center[other] - half < k.high[other] - 1e-9) return true;
            }
            return false;
        };
        if (std::ranges::any_of(kept, beside)) {
            if (!(soil(cell.material).index > 0.)) cell.material = std::uint8_t(backfill.material);
            cell.mass = cell.packing = soil(cell.material).loose;
        }
    }
    if (!walls.empty()) {
        cell.space = space_left(at);
        cell.mass = cell.packing * cell.space;
        closed = cell.space <= 0.;
    }
    return cell;
}

void GroundModel::start_cell(std::size_t i) {
    const auto page = cells[i].region;
    bool closed{};
    cells[i] = first(cells[i].at, closed);
    cells[i].region = page;
    if (closed) TerrainGeometry::set(regions[page].packet.sealed, i - regions[page].first);
}

std::array<Point,2> GroundModel::span(std::size_t i) const {
    const auto center = cell_center(i);
    const double half = geometry.spacing * .5;
    std::array<Point,2> box{center, center};
    for (int axis = 0; axis < 3; ++axis) { box[0][axis] -= half; box[1][axis] += half; }
    if (cells[i].space >= 1.) return box;
    for (const auto& w : walls) {
        bool meets = true;
        for (int axis = 0; axis < 3; ++axis)
            meets = meets && w.low[axis] < box[1][axis] - 1e-9 && w.high[axis] > box[0][axis] + 1e-9;
        if (!meets) continue;
        for (int axis : {0, 2}) {
            if (w.high[axis] < box[1][axis] - 1e-9) box[0][axis] = w.high[axis];
            else if (w.low[axis] > box[0][axis] + 1e-9) box[1][axis] = w.low[axis];
        }
    }
    return box;
}

GroundModel survey_model(const GroundSurvey& s) {
    GroundModel m;
    m.geometry.site = s.site;
    m.geometry.origin = s.origin;
    m.geometry.spacing = s.spacing;
    m.geometry.dimensions = s.dimensions;
    m.leaf_side = s.leaf_side;
    m.center = s.center;
    m.intake_radius = s.intake_radius;
    m.porosity = s.porosity;
    m.strength = s.strength;
    m.pond_area = s.pond_area;
    m.spill_steps = s.spill_steps;
    m.clocks = s.clocks;
    m.aquarium = s.aquarium;
    m.shores.resize(std::size_t(std::max(0, s.shores)));
    m.kept = s.kept;
    m.strata = s.strata;
    m.soils = s.soils;
    m.backfill = s.backfill;
    m.lot = s.lot;
    m.lowest = s.lowest;
    // The survey is the first region, whole; the leaves added around and under it are the survey's quadrants' size.
    m.regions.push_back({{}, 0, m.geometry});
    m.cells.resize(m.geometry.cells());
    const auto [nx, ny, nz] = m.geometry.dimensions;
    for (std::uint32_t x = 0; x < nx; ++x) for (std::uint32_t z = 0; z < nz; ++z) for (std::uint32_t y = 0; y < ny; ++y) {
        const auto i = m.index(x, y, z);
        m.cells[i].at = {int(x), int(y), int(z)};
        m.cells[i].region = 0;
        m.start_cell(i);
    }
    return m;
}

std::size_t GroundModel::neighbor(std::size_t i, int face) const {
    auto at = cells[i].at;
    for (int d = 0; d < 3; ++d) at[d] += directions[face][d];
    return find(at);
}

bool GroundModel::sealed(std::size_t i) const {
    const auto& region = regions[cells[i].region];
    return TerrainGeometry::contains(region.packet.sealed, i - region.first);
}

void GroundModel::mark(std::size_t i) {
    const auto& c = cells[i];
    if (c.height() < 1. - 1e-8 || c.standing > 1e-8) frontier.insert(i);
    else frontier.erase(i);
}

void GroundModel::expose(std::size_t i) {
    mark(i);
    if (!frontier.contains(i) || sealed(i)) return;
    const auto at = cells[i].at;
    for (const auto& d : directions) ensure({at[0] + d[0], at[1] + d[1], at[2] + d[2]});
}

Point GroundModel::cell_center(std::size_t i) const {
    const auto& at = cells[i].at;
    Point p{};
    for (int axis = 0; axis < 3; ++axis) p[axis] = geometry.origin[axis] + (at[axis] + .5) * geometry.spacing;
    return p;
}

bool GroundModel::bearing(const Shore& frame) const {
    for (auto at : {frame.foot, frame.other()}) {
        const auto i = find(at);
        if (i == absent || sealed(i) || cells[i].height() < 1. - 1e-6) return false;
    }
    return true;
}

bool GroundModel::supported(const Address& at) const {
    auto base = at;
    base[1] -= 4;
    for (const auto& frame : shores)
        if (frame.span >= 0 && (base == frame.foot || base == frame.other()) && bearing(frame)) return true;
    return false;
}

namespace {

// A step of the ground waits on its laws' answers, which come from law rows run after the ground's row. The step is
// written as it always was, a coroutine that awaits each law call; the ground's row resumes it as the answers arrive.
template<class T>
class Task {
public:
    struct promise_type {
        T value{};
        std::exception_ptr error;
        std::coroutine_handle<> continuation;
        Task get_return_object() { return Task{std::coroutine_handle<promise_type>::from_promise(*this)}; }
        std::suspend_always initial_suspend() noexcept { return {}; }
        struct Final {
            bool await_ready() const noexcept { return false; }
            std::coroutine_handle<> await_suspend(std::coroutine_handle<promise_type> h) const noexcept {
                return h.promise().continuation ? h.promise().continuation : std::noop_coroutine();
            }
            void await_resume() const noexcept {}
        };
        Final final_suspend() noexcept { return {}; }
        void return_value(T v) { value = std::move(v); }
        void unhandled_exception() { error = std::current_exception(); }
    };
    using Handle = std::coroutine_handle<promise_type>;
    explicit Task(Handle h = {}) : handle_(h) {}
    Task(Task&& other) noexcept : handle_(std::exchange(other.handle_, {})) {}
    Task& operator=(Task&& other) noexcept {
        if (this != &other) { reset(); handle_ = std::exchange(other.handle_, {}); }
        return *this;
    }
    ~Task() { reset(); }
    void reset() { if (handle_) handle_.destroy(); handle_ = {}; }
    Handle handle() const { return handle_; }
    bool done() const { return !handle_ || handle_.done(); }
    T result() {
        if (handle_.promise().error) std::rethrow_exception(handle_.promise().error);
        return std::move(handle_.promise().value);
    }
    bool await_ready() const noexcept { return false; }
    std::coroutine_handle<> await_suspend(std::coroutine_handle<> caller) noexcept {
        handle_.promise().continuation = caller;
        return handle_;
    }
    T await_resume() { return result(); }
private:
    Handle handle_;
};

// The model's bytes: everything of it the cell grid does not carry.
struct Bytes final : OutputArchive, InputArchive {
    std::vector<std::uint8_t> data;
    std::size_t at = 0;
    bool write(const void* p, std::size_t n) override {
        const auto* b = static_cast<const std::uint8_t*>(p);
        data.insert(data.end(), b, b + n);
        return true;
    }
    bool read(void* p, std::size_t n) override {
        if (n > data.size() - at) return false;
        std::memcpy(p, data.data() + at, n);
        at += n;
        return true;
    }
};

constexpr std::uint32_t kModelMagic = house::magic("PGMD");

template<class W, class T> void put_optional(W& w, const std::optional<T>& v) {
    w(std::uint8_t(v.has_value()));
    if (v) w(*v);
}

}  // namespace

// The cell grid [N,9] and the rest of the model as bytes. The model's first version had eight values a cell (no
// material) and none of the lot, the kept volumes, the strata, the cuts or the yield; the second had each cell's height
// where its packing is now, and no soils, backfill or moved walls. Both are still read: packing is mass / height.
std::vector<double> pack_ground_cells(const GroundModel& m) {
    std::vector<double> grid(m.cells.size() * kGroundCellValues);
    for (std::size_t i = 0; i < m.cells.size(); ++i) {
        const auto& c = m.cells[i];
        const double row[kGroundCellValues]{c.mass, c.packing, c.pore, c.standing, double(c.at[0]), double(c.at[1]),
                                            double(c.at[2]), double(c.region), double(c.material)};
        std::memcpy(grid.data() + i * kGroundCellValues, row, sizeof(row));
    }
    return grid;
}

std::vector<std::uint8_t> pack_ground_model(const GroundModel& m) {
    Bytes bytes;
    house::Writer w{bytes};
    house::open_settings(w, kModelMagic, 3);
    w(m.geometry)(std::int32_t(m.leaf_side))(std::uint64_t(m.regions.size()));
    static_assert(sizeof(GroundModel::Region) == 32 + sizeof(TerrainGeometry));
    for (const auto& region : m.regions)      // the record's own layout, its gaps as zeros
        w(region.base)(std::uint32_t(0))(std::uint64_t(region.first))(region.packet)(std::uint8_t(region.dirty))(std::array<std::uint8_t,7>{});
    w(std::vector<std::uint64_t>(m.frontier.begin(), m.frontier.end()));
    w(std::uint64_t(m.publish_cursor))(std::uint64_t(m.water_cursor))(std::uint64_t(m.soil_cursor))
        (std::int32_t(m.spill_steps))(m.center)(m.clocks);
    w(std::uint8_t(m.aquarium.has_value()));
    if (m.aquarium) {
        const auto& a = *m.aquarium;
        w(std::uint8_t(a.installed))(a.allowable)(a.clearance_y)(a.anchor)(std::int32_t(a.hatch_door));
        w(std::uint8_t(a.stack.has_value()));
        if (a.stack) w(*a.stack);
    }
    w(m.shores)(m.intake_radius)(m.porosity)(m.strength)(m.spoil)(m.damage)(m.shell_damage)(m.structural_elapsed)(m.pond_area);
    put_optional(w, m.ground_utilization);
    put_optional(w, m.shell_utilization);
    w(std::uint8_t(m.open))(std::uint8_t(m.pending))(std::uint8_t(m.cut));
    w(m.kept);
    write_strata(w, m.strata);
    w(m.lot)(m.lowest)(std::vector<std::array<int,2>>(m.cuts.begin(), m.cuts.end()))(m.yield);
    w(m.soils)(m.backfill.least_depth)(m.backfill.material)(m.walls);
    return std::move(bytes.data);
}

bool unpack_ground_model(const std::vector<double>& grid, const std::vector<std::uint8_t>& blob, GroundModel& out) {
    Bytes bytes;
    bytes.data = blob;
    house::Reader r{bytes};
    std::uint32_t tag{}, version{};
    if (!r(tag)(version).ok || tag != kModelMagic || version < 1 || version > 3) return false;
    const std::size_t stride = version >= 2 ? kGroundCellValues : kGroundCellValues - 1;
    if (grid.size() % stride) return false;
    GroundModel m;
    std::int32_t leaf_side{}, spill_steps{}, hatch_door{};
    std::vector<std::uint64_t> frontier;
    std::uint64_t publish{}, water{}, soil{};
    r(m.geometry)(leaf_side)(m.regions)(frontier)(publish)(water)(soil)(spill_steps)(m.center)(m.clocks);
    std::uint8_t has_aquarium{};
    r(has_aquarium);
    if (has_aquarium) {
        auto& a = m.aquarium.emplace();
        std::uint8_t installed{}, has_stack{};
        r(installed)(a.allowable)(a.clearance_y)(a.anchor)(hatch_door)(has_stack);
        a.installed = installed != 0;
        a.hatch_door = hatch_door;
        if (has_stack) r(a.stack.emplace());
    }
    r(m.shores)(m.intake_radius)(m.porosity)(m.strength)(m.spoil)(m.damage)(m.shell_damage)(m.structural_elapsed)(m.pond_area);
    for (auto* v : {&m.ground_utilization, &m.shell_utilization}) {
        std::uint8_t has{};
        r(has);
        if (has) r(v->emplace());
    }
    std::uint8_t open{}, pending{}, cut{};
    r(open)(pending)(cut);
    if (version >= 2) {
        std::vector<std::array<int,2>> cuts;
        r(m.kept)(m.strata)(m.lot)(m.lowest)(cuts)(m.yield);
        m.cuts.insert(cuts.begin(), cuts.end());
    }
    if (version >= 3) r(m.soils)(m.backfill.least_depth)(m.backfill.material)(m.walls);
    if (!r.ok || bytes.at != blob.size()) return false;
    m.leaf_side = leaf_side;
    m.spill_steps = spill_steps;
    m.publish_cursor = std::size_t(publish);
    m.water_cursor = std::size_t(water);
    m.soil_cursor = std::size_t(soil);
    m.open = open != 0;
    m.pending = pending != 0;
    m.cut = cut != 0;
    const std::size_t count = grid.size() / stride;
    m.cells.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        const double* row = grid.data() + i * stride;
        auto& c = m.cells[i];
        c.mass = row[0]; c.pore = row[2]; c.standing = row[3];
        c.packing = version >= 3 ? row[1] : c.mass > 0. && row[1] > 1e-12 ? c.mass / row[1] : 1.;
        if (!(c.packing > 0.) || !(c.mass >= 0.)) return false;
        c.at = {int(row[4]), int(row[5]), int(row[6])};
        if (!m.walls.empty()) c.space = m.space_left(c.at);
        if (!(row[7] >= 0.) || std::size_t(row[7]) >= m.regions.size()) return false;
        c.region = std::size_t(row[7]);
        if (stride > 8) {
            if (!(row[8] >= 0. && row[8] <= 255.)) return false;
            c.material = std::uint8_t(row[8]);
        }
    }
    for (std::size_t page = 0; page < m.regions.size(); ++page) {
        const auto& region = m.regions[page];
        if (region.first > count || region.packet.cells() > count - region.first) return false;
        m.leaves.emplace(region.base, page);
    }
    for (auto i : frontier) {
        if (i >= count) return false;
        m.frontier.insert(std::size_t(i));
    }
    out = std::move(m);
    return true;
}

namespace {

constexpr int kFixedPins = 18;
enum Ask : int { ask_ground, ask_shell, ask_check };

class PondGround final : public ITool {
public:
    PondGround() {
        constexpr const char* names[3]{"balance", "collapse", "port"};
        constexpr std::size_t in[3]{7, 9, 8}, out[3]{4, 3, 2};
        for (std::size_t i = 0; i < GroundSetup::kPressInputs; ++i)
            setup_.press.inputs.push_back("pond_ground_press_in" + std::to_string(i));
        for (std::size_t i = 0; i < GroundSetup::kPressOutputs; ++i)
            setup_.press.outputs.push_back("pond_ground_press_out" + std::to_string(i));
        for (std::size_t k = 0; k < 3; ++k) {
            for (std::size_t i = 0; i < in[k]; ++i)
                setup_.laws[k].inputs.push_back(std::string("pond_ground_") + names[k] + "_in" + std::to_string(i));
            for (std::size_t i = 0; i < out[k]; ++i)
                setup_.laws[k].outputs.push_back(std::string("pond_ground_") + names[k] + "_out" + std::to_string(i));
        }
        layout();
    }
    void layout() {
        int pin = kFixedPins;
        for (int c = 0; c < 2; ++c) {
            first_[c] = pin;
            pin += setup_.card_inputs[c] + setup_.card_outputs[c];
        }
        // The hand and the face, after the cards: use ray in, unclaimed use out, hands in, walker edits out, trigger in,
        // actor use ray in, actor unclaimed use out, occupants in.
        hand_ = pin;
        pins_ = pin + 8;
    }
    // The ground saves itself with its settings: the model as it stands, beside the survey it began as.
    bool serialize(OutputArchive& out) const override {
        if (!have_model_) return setup_.serialize(out);
        GroundSetup saved = setup_;
        saved.saved_cells = pack_ground_cells(model_);
        saved.saved_model = pack_ground_model(model_);
        return saved.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        GroundSetup next;
        if (!next.deserialize(in) || !std::isfinite(next.walker_radius) || next.walker_radius < 0.) return false;
        constexpr std::size_t in_count[3]{7, 9, 8}, out_count[3]{4, 3, 2};
        for (std::size_t k = 0; k < 3; ++k)
            if (next.laws[k].inputs.size() != in_count[k] || next.laws[k].outputs.size() != out_count[k]) return false;
        const auto packs = [&](std::size_t n, std::size_t want) { return n == 0 || n == want; };
        if (!packs(next.press.inputs.size(), GroundSetup::kPressInputs) ||
            !packs(next.press.outputs.size(), GroundSetup::kPressOutputs) || next.press_lanes < 1 || next.press_lanes > 4096)
            return false;
        const auto& survey = next.survey;
        for (const auto& s : survey.soils)
            if (!(s.density > 0. && s.void_ratio >= 0. && s.index >= 0. && s.past > 0. && s.densest >= 0. && s.friction >= 0. &&
                  s.friction < 1.5 && s.cohesion >= 0. && s.loose > 0. && s.loose <= 1.)) return false;
        if (survey.backfill.least_depth > 0. &&
            (survey.backfill.material < 0 || std::size_t(survey.backfill.material) >= survey.soils.size())) return false;
        if (survey.present &&
            (!(survey.spacing >= .1 && survey.spacing <= 2.) ||
             !std::ranges::all_of(survey.dimensions, [](auto n) { return n > 0 && n <= TerrainGeometry::max_cells; }) ||
             std::size_t(survey.dimensions[0]) * survey.dimensions[1] * survey.dimensions[2] > TerrainGeometry::max_cells ||
             survey.leaf_side < 0 || std::size_t(survey.leaf_side) * survey.leaf_side * survey.dimensions[1] >
                 TerrainGeometry::max_cells || !(survey.porosity > 0. && survey.porosity < 1.) || !(survey.strength > 0.)))
            return false;
        // The ground as it was saved, or else as it was surveyed. Settings with neither leave the ground to a
        // restore order, as before.
        GroundModel model;
        bool have = false;
        if (!next.saved_model.empty()) have = unpack_ground_model(next.saved_cells, next.saved_model, model);
        if (!have && survey.present) {
            model = survey_model(survey);
            have = true;
        }
        next.saved_cells.clear();
        next.saved_model.clear();
        if (model.soils.empty()) model.soils = survey.soils;     // a ground saved before its soils had numbers
        setup_ = std::move(next);
        layout();
        if (have) {
            step_.reset();
            running_ = false;
            request_ = nullptr;
            steps_.clear();
            presses_.clear();
            model_ = std::move(model);
            have_model_ = true;
            received_[0].clear();
            received_[1].clear();
        }
        face_new_ = true;
        return true;
    }
    const char* id_cstr() const noexcept override { return "pond_ground"; }
    const char* name_cstr() const noexcept override { return "Pond ground"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return pins_; }
    ToolRowPort row_port(int32_t pin) const override {
        const float y = (float(pin) + .5f) / float(pins_);
        const auto in = [&](const char* name, std::size_t bytes) {
            return ToolRowPort{ToolPortKind::Argument, 0.f, y, name, std::uint32_t(bytes)};
        };
        const auto out = [&](const char* name, std::size_t bytes) {
            return ToolRowPort{ToolPortKind::Return, 1.f, y, name, std::uint32_t(bytes)};
        };
        switch (pin) {
        case 0: return in("room clock", sizeof(ClockSample));
        case 1: return in("orders", sizeof(GroundOrder));
        case 2: return out("state", sizeof(GroundState));
        case 3: return in("pond level", sizeof(GroundLevel));
        case 4: return out("pond draw", sizeof(double));
        case 5: return in("walker", sizeof(WalkerPlace));
        case 6: return in("doors", sizeof(std::uint64_t));
        case 7: return out("geometry", sizeof(TerrainGeometry));
        case 8: return in("pond receiver", sizeof(TerrainGeometry));
        case 9: return in("soil receiver", sizeof(TerrainGeometry));
        case 10: return in("integrity turn", 1);
        case 11: return in("breakage turn", 1);
        case 12: return out("hatch", sizeof(std::int32_t));
        case 13: return out("cells", sizeof(std::uint64_t));
        case 14: return out("model", sizeof(std::uint64_t));
        case 15: return in("cells in", sizeof(std::uint64_t));
        case 16: return in("model in", sizeof(std::uint64_t));
        case 17: return out("changed cells", sizeof(std::uint64_t));
        default: break;
        }
        for (int c = 0; c < 2; ++c) {
            const int k = pin - first_[c];
            if (k < 0 || k >= setup_.card_inputs[c] + setup_.card_outputs[c]) continue;
            return k < setup_.card_inputs[c] ? out("card input", sizeof(std::uint64_t)) : in("card result", sizeof(std::uint64_t));
        }
        if (pin == hand_) return in("use ray", sizeof(InventoryPickupRay));
        if (pin == hand_ + 1) return out("unclaimed use", sizeof(InventoryPickupRay));
        if (pin == hand_ + 2) return in("hands", sizeof(ActorHand));
        if (pin == hand_ + 3) return out("walker edits", sizeof(WalkEdit));
        if (pin == hand_ + 4) return in("trigger", sizeof(AdmittedFire));
        if (pin == hand_ + 5) return in("actor use ray", sizeof(ActorUseRay));
        if (pin == hand_ + 6) return out("actor unclaimed use", sizeof(ActorUseRay));
        if (pin == hand_ + 7) return in("occupants", sizeof(std::uint64_t));
        return in("unused", 8);
    }
    ~PondGround() override = default;

    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        ports_ = &ports;
        std::size_t used{};
        bool changed_state = false;
        // A step in flight holds the model and the pond's level: orders and levels wait on their wires until it is done.
        if (!running_) {
            for (GroundOrder order{}; ports.consume(ports.host, 1, &order, sizeof(order), &used);) {
                if (used != sizeof(order)) continue;
                obey(order);
                answered_ = std::max(answered_, order.ticket);
                changed_state = true;
            }
            for (GroundLevel level{}; ports.consume(ports.host, 3, &level, sizeof(level), &used);)
                if (used == sizeof(level) && std::isfinite(level.liters)) level_ = level.liters - (sent_ - level.drawn);
        }
        for (WalkerPlace place{}; ports.consume(ports.host, 5, &place, sizeof(place), &used);)
            if (used == sizeof(place)) walker_ = place;
        for (std::uint64_t state{}; ports.consume(ports.host, hand_ + 7, &state, sizeof(state), &used);) {
            if (used != sizeof(state)) continue;
            if (auto places = occupant_places(state)) {
                people_.clear();
                for (const auto& at : *places)
                    people_.push_back({at[0], at[1] + WalkActor::eye_height, at[2], WalkActor::eye_height});
            }
            if (state) nodus_tensor_destroy(state);
        }
        // The hands: what is in each, then each use aimed while it was held. A use that is not the ground's goes on.
        for (ActorHand hand{}; ports.consume(ports.host, hand_ + 2, &hand, sizeof(hand), &used);)
            if (used == sizeof(hand)) hands_.hear(hand);
        if (!running_)
            for (InventoryPickupRay ray{}; ports.consume(ports.host, hand_, &ray, sizeof(ray), &used);) {
                if (used != sizeof(ray)) continue;
                if (use(ray, hands_.mine())) changed_state = true;
                else if (!ports.connected || ports.connected(ports.host, hand_ + 1)) unclaimed_.push_back(ray);
            }
        if (!running_)
            for (AdmittedFire pull{}; ports.consume(ports.host, hand_ + 4, &pull, sizeof(pull), &used);)
                if (used == sizeof(pull) && fill(pull.eye, pull.direction, hands_.of(pull.actor))) changed_state = true;
        if (!running_)
            for (ActorUseRay event{}; ports.consume(ports.host, hand_ + 5, &event, sizeof(event), &used);) {
                if (used != sizeof(event)) continue;
                if (use(event.ray, hands_.of(event.actor))) changed_state = true;
                else if (!ports.connected || ports.connected(ports.host, hand_ + 6)) actor_unclaimed_.push_back(event);
            }
        while (!unclaimed_.empty() && ports.can_publish(ports.host, hand_ + 1, 1) &&
               ports.publish(ports.host, hand_ + 1, &unclaimed_.front(), sizeof(InventoryPickupRay)))
            unclaimed_.pop_front();
        while (!actor_unclaimed_.empty() && ports.can_publish(ports.host, hand_ + 6, 1) &&
               ports.publish(ports.host, hand_ + 6, &actor_unclaimed_.front(), sizeof(ActorUseRay)))
            actor_unclaimed_.pop_front();
        for (std::uint64_t packet{}; ports.consume(ports.host, 6, &packet, sizeof(packet), &used);) {
            if (used != sizeof(packet) || !packet) continue;
            NodusTensorDesc d{};
            if (nodus_tensor_describe(packet, &d) == NODUS_OK && d.dtype == NODUS_DTYPE_F64 && d.rank == 1) {
                doors_.resize(std::size_t(d.shape[0]));
                nodus_tensor_read(packet, 0, doors_.data(), int64_t(doors_.size() * sizeof(double)));
            }
            nodus_tensor_destroy(packet);
        }
        for (int role = 0; role < 2; ++role)
            for (TerrainGeometry frame{}; ports.consume(ports.host, 8 + role, &frame, sizeof(frame), &used);) {
                if (used != sizeof(frame)) continue;
                auto& region = received_[role][frame.origin];
                if (region.revision < frame.revision) region = frame;
            }
        for (int turn = 0; turn < 2; ++turn)
            for (std::uint8_t pulse{}; ports.consume(ports.host, 10 + turn, &pulse, sizeof(pulse), &used);)
                if (used == sizeof(pulse)) turns_[turn] = true;
        collect_answers(changed_state);
        if (restore_due_ && !running_ && take_restore(ports)) changed_state = true;
        if (have_model_) {
            publish_regions();
            for (ClockSample sample{}; ports.consume(ports.host, 0, &sample, sizeof(sample), &used);) {
                if (used != sizeof(sample) || !std::isfinite(sample.seconds)) continue;
                const double elapsed = have_clock_ ? std::max(0., sample.seconds - last_clock_) : 0.;
                last_clock_ = sample.seconds;
                have_clock_ = true;
                if (elapsed > 0. && steps_.size() < 64) steps_.push_back(std::min(elapsed, 1.));
            }
            try { run_steps(context.object, changed_state); }
            catch (const std::exception&) {
                step_.reset();
                running_ = false;
                request_ = nullptr;
                busy(context.object, false);
                context.succeeded = false;
            }
        } else for (ClockSample sample{}; ports.consume(ports.host, 0, &sample, sizeof(sample), &used);) {}
        if (have_model_ && !running_) show();
        // The boxes' poses go to the walker as its wire takes them; with no wire there is no face to keep.
        if (ports.connected && !ports.connected(ports.host, hand_ + 3)) edits_.clear();
        while (!edits_.empty() && ports.can_publish(ports.host, hand_ + 3, 1) &&
               ports.publish(ports.host, hand_ + 3, &edits_.front(), sizeof(WalkEdit)))
            edits_.pop_front();
        if (changed_state || events_) publish_state();
    }

private:
    void obey(const GroundOrder& order) {
        auto& m = model_;
        switch (order.kind) {
        case GroundOrder::restore:
            restore_due_ = true;
            break;
        case GroundOrder::open_liner:
            m.open = true;
            m.pending = true;
            save_ = true;
            face_dirty_ = true;
            break;
        case GroundOrder::dig:
            // A sealed cell is the house's, the aquarium's or past the lot's edge: it is not dug.
            if (order.cell < m.cells.size() && !m.sealed(order.cell)) {
                auto& cell = m.cells[order.cell];
                m.spoil += cell.mass;
                if (m.yield.size() <= cell.material) m.yield.resize(std::size_t(cell.material) + 1);
                m.yield[cell.material] += cell.mass;
                cell.standing += std::exchange(cell.pore, 0.);
                cell.mass = 0.;
                cell.packing = 1.;
                m.regions[cell.region].dirty = true;
                m.expose(order.cell);
                visibility_ = face_dirty_ = true;
                touch(order.cell);
                save_ = true;
            }
            break;
        case GroundOrder::fill:
            // Soil from the spoil into an empty or slumped cell, as far as the spoil goes. It lies loose, so it stands
            // higher than it did in the ground and a hole's own soil is more than fills it. Standing water is not
            // buried, and a cell the walker stands in is not filled.
            if (order.cell < m.cells.size() && !m.sealed(order.cell)) {
                auto& cell = m.cells[order.cell];
                const double loose = m.soil(cell.material).loose;
                const double room = std::max(0., cell.space - cell.volume());
                const double put = std::min(room * loose, m.spoil);
                if (put > 1e-9 && cell.standing <= 1e-6 && !walker_in(order.cell)) {
                    m.spoil -= put;
                    const double volume = cell.volume() + put / loose;
                    cell.mass += put;
                    cell.packing = cell.mass / volume;
                    m.regions[cell.region].dirty = true;
                    m.mark(order.cell);
                    // A top cell made whole takes its turf back.
                    if (cell.height() >= 1. - 1e-9 && cell.at[1] == int(m.geometry.dimensions[1]) - 1 &&
                        m.cuts.erase(std::array<int,2>{cell.at[0], cell.at[2]})) {
                        m.cut = !m.cuts.empty();
                        grade_dirty_ = true;
                    }
                    visibility_ = face_dirty_ = true;
                    touch(order.cell);
                    save_ = true;
                }
            }
            break;
        case GroundOrder::press_wall:
        case GroundOrder::press:
            if (have_model_) presses_.push_back(order);
            break;
        case GroundOrder::spill:
            m.spill_steps = order.steps;
            save_ = true;
            break;
        case GroundOrder::clock:
            if (order.which == 0 || order.which == 1) {
                auto& clock = m.clocks[std::size_t(order.which)];
                const auto previous = clock;
                clock.interval = order.value[0];
                clock.step = order.value[1];
                clock.elapsed = previous.interval > 0. ? previous.elapsed * clock.interval / previous.interval : 0.;
                save_ = true;
            }
            break;
        case GroundOrder::piston:
            if (m.aquarium && m.aquarium->stack) {
                m.aquarium->stack->target = order.value[0];
                save_ = true;
            }
            break;
        case GroundOrder::shore:
            if (order.which >= 0 && std::size_t(order.which) < m.shores.size()) {
                m.shores[std::size_t(order.which)] = {order.foot, order.steps};
                save_ = true;
            }
            break;
        case GroundOrder::cut:
            m.cut = order.steps != 0;
            break;
        case GroundOrder::fitted:
            if (order.which == 0 || order.which == 1) {
                fitted_[std::size_t(order.which)] = order.steps != 0;
                asked_[std::size_t(order.which)].clear();
            }
            break;
        case GroundOrder::aquarium_check:
            if (!fitted_[0] || !setup_.card_inputs[0]) {
                aquarium_check_ = {order.ticket, std::numeric_limits<double>::quiet_NaN()};
                events_ = true;
            } else ask(0, {order.value.begin(), order.value.end()}, ask_check, order.ticket);
            break;
        default:
            break;
        }
    }

    // A cell whose soil or water changed: for the state wire, and for the box that shows it.
    void touch(std::size_t i) {
        changed_.insert(i);
        face_cells_.insert(i);
    }

    // Somebody stands in the cell: the walker of this house's window, or anyone the map shows.
    bool walker_in(std::size_t i) const {
        const auto c = model_.cell_center(i);
        const double half = model_.geometry.spacing * .5, reach = half + setup_.walker_radius;
        const auto stands = [&](const WalkerPlace& who) {
            const double dy = who.y - c[1];
            return std::abs(who.x - c[0]) < reach && std::abs(who.z - c[2]) < reach && dy > -half && dy < half + who.height;
        };
        return stands(walker_) || std::ranges::any_of(people_, stands);
    }

    // ---- the hand ---------------------------------------------------------------------------------------------
    // A use aimed by the walker. Walk / Collide has already bounded the ray by its colliders and named the box that
    // stopped it, and the ground's boxes are its colliders: the box says which cell, turf or liner was aimed at.
    // True when the use was the ground's (whether or not anything could be done), false to pass it on.
    bool use(const InventoryPickupRay& ray, std::int64_t held) {
        auto& t = model_;
        const auto& f = setup_.face;
        const bool digs = f.dig_item >= 0 && held == f.dig_item + 1;
        if (!have_model_ || !digs || ray.blocked_pose <= 0 || !(ray.reach > 0. && ray.reach <= f.reach + .1))
            return false;
        const auto& grid = t.geometry;
        const double side = grid.spacing;
        const auto along = [&](double distance) {
            Point p{};
            for (int axis = 0; axis < 3; ++axis) p[axis] = ray.eye[axis] + ray.direction[axis] * distance;
            return p;
        };
        const auto address = [&](const Point& p) {
            Address at{};
            for (int axis = 0; axis < 3; ++axis) at[axis] = int(std::floor((p[axis] - grid.origin[axis]) / side));
            return at;
        };
        GroundOrder order{};
        if (const auto found = soil_of_.find(ray.blocked_pose); found != soil_of_.end()) {
            order.kind = GroundOrder::dig;
            order.cell = found->second;
            obey(order);
            return true;
        }
        if (grass_.contains(ray.blocked_pose)) {
            // Cutting the turf: the column under the aimed point is opened, and its top cell shows.
            const auto at = address(along(ray.reach + 1e-4));
            const Address top{at[0], int(grid.dimensions[1]) - 1, at[2]};
            if (t.cuts.contains(std::array<int,2>{top[0], top[2]})) return true;
            const auto i = t.ensure(top);
            if (i == t.absent || t.sealed(i)) return true;   // the house stands there, or the lot ends
            t.cuts.insert(std::array<int,2>{top[0], top[2]});
            t.cut = true;
            visibility_ = face_dirty_ = grade_dirty_ = save_ = true;
            return true;
        }
        if (ray.blocked_pose == f.floor_pose && !t.open) {
            order.kind = GroundOrder::open_liner;
            obey(order);
            return true;
        }
        return false;
    }

    // The trigger pulled with the digging item in the hand: soil from the spoil into the empty cell in front of the
    // aimed soil face. The pull carries no reach, so the ray is met with the shown soil itself: the nearest shown
    // cell's soil within the hand's reach. The cell filled is where the ray was just before that soil.
    bool fill(const std::array<double,3>& eye, const std::array<double,3>& direction, std::int64_t held) {
        auto& t = model_;
        const auto& f = setup_.face;
        if (!have_model_ || f.dig_item < 0 || held != f.dig_item + 1) return false;
        const double side = t.geometry.spacing;
        double nearest = f.reach;
        bool hit = false;
        for (const auto& [i, slot] : shown_) {
            const auto& cell = t.cells[i];
            const double height = cell.height();
            if (height <= 1e-6) continue;
            auto [low, high] = t.span(i);
            high[1] = low[1] + height * side;
            Point center{}, half{};
            for (int axis = 0; axis < 3; ++axis) {
                center[axis] = (low[axis] + high[axis]) * .5;
                half[axis] = (high[axis] - low[axis]) * .5;
            }
            double enter = .02, leave = nearest;
            for (int axis = 0; axis < 3 && enter <= leave; ++axis) {
                const double offset = eye[axis] - center[axis];
                if (std::abs(direction[axis]) < 1e-8) {
                    if (std::abs(offset) > half[axis]) leave = -1.;
                    continue;
                }
                const auto [first, last] = std::minmax({(-half[axis] - offset) / direction[axis],
                                                        (half[axis] - offset) / direction[axis]});
                enter = std::max(enter, first);
                leave = std::min(leave, last);
            }
            if (enter <= leave && enter < nearest) {
                nearest = enter;
                hit = true;
            }
        }
        if (!hit) return false;
        Address at{};
        for (int axis = 0; axis < 3; ++axis)
            at[axis] = int(std::floor((eye[axis] + direction[axis] * (nearest - .02) - t.geometry.origin[axis]) / side));
        const auto i = t.find(at);
        if (i == t.absent) return false;
        GroundOrder order{};
        order.kind = GroundOrder::fill;
        order.cell = i;
        obey(order);
        return true;
    }

    // ---- the face ---------------------------------------------------------------------------------------------
    using Pose = std::array<double,16>;
    static Pose box(const Point& center, const Point& size) {
        Pose m{};
        for (int axis = 0; axis < 3; ++axis) {
            m[std::size_t(axis) * 5] = size[axis];
            m[std::size_t(12 + axis)] = center[axis];
        }
        m[15] = 1.;
        return m;
    }
    static Pose whole() { return box({}, {1., 1., 1.}); }
    // A box out of the world: where it stands, high above the lot, nothing meets it.
    static Pose buried() { return box({0., 1024., 0.}, {1., 1., 1.}); }
    void place(int pose, const Pose& matrix) {
        if (pose <= 0) return;
        const auto found = placed_.find(pose);
        if (found != placed_.end() && found->second == matrix) return;
        placed_[pose] = matrix;
        WalkEdit edit{};
        edit.kind = WalkEdit::pose;
        edit.index = pose;
        edit.values = matrix;
        edits_.push_back(edit);
    }

    // What changed since the last pass goes to the boxes: which cells show, each shown cell's soil and water, the
    // turf around the cuts.
    void show() {
        const auto& f = setup_.face;
        auto& t = model_;
        if (face_new_) {
            face_new_ = false;
            shown_.clear();
            soil_of_.clear();
            placed_.clear();
            edits_.clear();
            free_.clear();
            for (std::size_t slot = f.cells.size(); slot-- > 0;) {
                free_.push_back(slot);
                for (int pose : f.cells[slot]) place(pose, buried());
            }
            grass_.clear();
            for (const auto& slab : f.slabs) if (slab.grass) grass_.insert(slab.pose);
            for (const auto& piece : f.pieces) grass_.insert(piece[0]);
            bottom_sent_ = std::numeric_limits<double>::infinity();
            face_cells_.clear();
            face_dirty_ = grade_dirty_ = true;
        }
        // While more shows than there are boxes, the boxes follow the walker.
        const Point here{walker_.x, walker_.y, walker_.z};
        const auto moved = [&](const Point& from) {
            double d2{};
            for (int axis = 0; axis < 3; ++axis) d2 += (here[axis] - from[axis]) * (here[axis] - from[axis]);
            return d2 > 1.44;
        };
        if (clipped_ && moved(focus_)) face_dirty_ = true;
        if (grade_clipped_ && moved(grade_focus_)) grade_dirty_ = true;
        if (face_dirty_) {
            face_dirty_ = false;
            show_cells(here);
        }
        for (const auto i : face_cells_) show_cell(i);
        face_cells_.clear();
        if (grade_dirty_) {
            grade_dirty_ = false;
            lay_grade(here);
        }
        if (t.open) place(f.floor_pose, buried());
    }

    // Which cells show: the top cells under the cuts and round the pond, each exposed cell that holds soil or water,
    // and the soil faces round each exposed cell. Each takes a box of the pool; the nearest when there are too few.
    void show_cells(const Point& focus) {
        auto& t = model_;
        const auto& f = setup_.face;
        const auto& grid = t.geometry;
        if (f.cells.empty() || t.regions.empty()) return;
        const int top = int(grid.dimensions[1]) - 1;
        std::set<std::size_t> visible;
        for (const auto& xz : t.cuts) {
            const auto i = t.find({xz[0], top, xz[1]});
            if (i != t.absent) visible.insert(i);
        }
        for (std::size_t x = 0; x < grid.dimensions[0]; ++x) for (std::size_t z = 0; z < grid.dimensions[2]; ++z) {
            const auto i = t.index(x, std::size_t(top), z);
            const auto c = t.cell_center(i);
            const double dx = c[0] - t.center[0], dz = c[2] - t.center[2];
            if (dx * dx + dz * dz <= std::pow(t.intake_radius + grid.spacing, 2.)) visible.insert(i);
        }
        for (const auto i : t.frontier) {
            const auto& cell = t.cells[i];
            if (cell.height() > 1e-6 || cell.standing > 1e-6) visible.insert(i);
            for (int face = 0; face < 6; ++face) {
                const auto j = t.neighbor(i, face);
                if (j != t.absent && t.cells[j].height() > 1e-6) visible.insert(j);
            }
        }
        const auto capacity = f.cells.size();
        clipped_ = visible.size() > capacity;
        if (clipped_) {
            std::vector<std::pair<double,std::size_t>> nearest;
            for (const auto i : visible) {
                const auto c = t.cell_center(i);
                double d2{};
                for (int axis = 0; axis < 3; ++axis) d2 += (c[axis] - focus[axis]) * (c[axis] - focus[axis]);
                nearest.emplace_back(d2, i);
            }
            std::nth_element(nearest.begin(), nearest.begin() + std::ptrdiff_t(capacity), nearest.end());
            visible.clear();
            for (std::size_t n = 0; n < capacity; ++n) visible.insert(nearest[n].second);
        }
        focus_ = focus;
        for (auto shown = shown_.begin(); shown != shown_.end();) {
            if (visible.contains(shown->first)) { ++shown; continue; }
            const auto slot = shown->second;
            for (int pose : f.cells[slot]) place(pose, buried());
            soil_of_.erase(f.cells[slot][0]);
            free_.push_back(slot);
            shown = shown_.erase(shown);
        }
        for (const auto i : visible) {
            if (shown_.contains(i) || free_.empty()) continue;
            const auto slot = free_.back();
            free_.pop_back();
            shown_[i] = slot;
            soil_of_[f.cells[slot][0]] = i;
            show_cell(i);
        }
        // The walker's world goes as deep as the ground does.
        double bottom = grid.origin[1];
        for (const auto& region : t.regions) bottom = std::min(bottom, region.packet.origin[1]);
        if (bottom - grid.spacing < bottom_sent_) {
            bottom_sent_ = bottom - grid.spacing;
            WalkEdit edit{};
            edit.kind = WalkEdit::terrain_bottom;
            edit.values[0] = bottom_sent_;
            edits_.push_back(edit);
        }
    }

    // A shown cell's boxes: its soil from its floor up, its standing water on the soil.
    void show_cell(std::size_t i) {
        const auto found = shown_.find(i);
        if (found == shown_.end()) return;
        const auto& t = model_;
        const auto& pair = setup_.face.cells[found->second];
        const auto& cell = t.cells[i];
        const double side = t.geometry.spacing;
        const auto [low, high] = t.span(i);
        const double x = (low[0] + high[0]) * .5, z = (low[2] + high[2]) * .5, wide = high[0] - low[0], deep = high[2] - low[2];
        const double soil = cell.height() * side;
        const double water = cell.space > 0. ? std::min(side - soil, cell.standing / (1000. * side * side * cell.space)) : 0.;
        place(pair[0], soil > 1e-6 ? box({x, low[1] + soil * .5, z}, {wide, soil, deep}) : buried());
        place(pair[1], water > 1e-5 ? box({x, low[1] + soil + water * .5, z}, {wide, water, deep}) : buried());
    }

    // The turf and the subsoil under it, laid round the cuts: a slab no cut touches stays whole; a touched slab is
    // taken away and what is left of it is laid from the pieces. Cuts side by side are one hole. With too few pieces
    // the nearest cuts are shown.
    void lay_grade(const Point& focus) {
        const auto& t = model_;
        const auto& f = setup_.face;
        const auto& grid = t.geometry;
        const double side = grid.spacing;
        if (f.slabs.empty()) return;
        struct Patch { double x, u, z, v; };
        std::vector<std::pair<double,std::array<int,2>>> cuts;
        for (const auto& at : t.cuts) {
            const double dx = grid.origin[0] + (at[0] + .5) * side - focus[0];
            const double dz = grid.origin[2] + (at[1] + .5) * side - focus[2];
            cuts.emplace_back(dx * dx + dz * dz, at);
        }
        std::vector<std::pair<int,Pose>> updates;
        std::array<std::size_t,2> used{};
        const auto fit = [&](std::size_t count) {
            updates.clear();
            used = {};
            std::map<int,std::vector<int>> rows;
            for (std::size_t i = 0; i < count; ++i) rows[cuts[i].second[1]].push_back(cuts[i].second[0]);
            std::vector<Patch> holes;
            std::map<std::pair<int,int>,std::size_t> previous;
            for (auto& [z, xs] : rows) {
                std::ranges::sort(xs);
                std::map<std::pair<int,int>,std::size_t> next;
                for (std::size_t i = 0; i < xs.size();) {
                    int x = xs[i++], u = x + 1;
                    while (i < xs.size() && xs[i] == u) { ++i; ++u; }
                    const auto id = std::pair{x, u};
                    const auto last = previous.find(id);
                    const double near_z = grid.origin[2] + z * side, far_z = grid.origin[2] + (z + 1) * side;
                    if (last != previous.end() && holes[last->second].v == near_z) {
                        holes[last->second].v = far_z;
                        next[id] = last->second;
                    } else {
                        next[id] = holes.size();
                        holes.push_back({grid.origin[0] + x * side, grid.origin[0] + u * side, near_z, far_z});
                    }
                }
                previous.swap(next);
            }
            for (const auto& slab : f.slabs) {
                const Point lo{slab.center[0] - slab.half[0], slab.center[1] - slab.half[1], slab.center[2] - slab.half[2]};
                const Point hi{slab.center[0] + slab.half[0], slab.center[1] + slab.half[1], slab.center[2] + slab.half[2]};
                std::vector<Patch> patches{{lo[0], hi[0], lo[2], hi[2]}};
                bool touched = false;
                for (const auto& hole : holes) {
                    if (hole.x >= hi[0] || hole.u <= lo[0] || hole.z >= hi[2] || hole.v <= lo[2]) continue;
                    touched = true;
                    std::vector<Patch> next;
                    for (const auto& p : patches) {
                        const double left = std::max(p.x, hole.x), right = std::min(p.u, hole.u);
                        const double back = std::max(p.z, hole.z), front = std::min(p.v, hole.v);
                        if (right <= left || front <= back) { next.push_back(p); continue; }
                        if (p.x < left) next.push_back({p.x, left, p.z, p.v});
                        if (p.u > right) next.push_back({right, p.u, p.z, p.v});
                        if (p.z < back) next.push_back({left, right, p.z, back});
                        if (p.v > front) next.push_back({left, right, front, p.v});
                    }
                    patches.swap(next);
                }
                updates.emplace_back(slab.pose, touched ? buried() : whole());
                if (!touched) continue;
                const std::size_t lane = slab.grass ? 0 : 1;
                for (const auto& p : patches) {
                    if (p.u - p.x < 1e-6 || p.v - p.z < 1e-6) continue;
                    if (used[lane] >= f.pieces.size()) return false;
                    updates.emplace_back(f.pieces[used[lane]++][lane],
                                         box({(p.x + p.u) * .5, slab.center[1], (p.z + p.v) * .5},
                                             {p.u - p.x, slab.half[1] * 2., p.v - p.z}));
                }
            }
            return true;
        };
        std::size_t count = cuts.size();
        if (!fit(count)) {
            std::ranges::sort(cuts);
            do {
                count /= 2;
            } while (count && !fit(count));
            if (!count) fit(0);
        }
        grade_focus_ = focus;
        grade_clipped_ = count < cuts.size();
        for (std::size_t lane = 0; lane < 2; ++lane)
            for (auto n = used[lane]; n < f.pieces.size(); ++n) updates.emplace_back(f.pieces[n][lane], buried());
        for (const auto& [pose, matrix] : updates) place(pose, matrix);
    }

    // A question to a structure card: its values on its input cables, its kind remembered for the answer.
    void ask(int card, std::vector<double> values, int kind, std::uint64_t ticket = 0) {
        const auto& ports = *ports_;
        const int inputs = setup_.card_inputs[card];
        if (!inputs || int(values.size()) != inputs) return;
        for (int i = 0; i < inputs; ++i) {
            const std::uint64_t shape[1]{1};
            const auto packet = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
            const double v = values[std::size_t(i)];
            if (!packet || nodus_tensor_write(packet, 0, &v, sizeof(v)) != int64_t(sizeof(v)) ||
                !ports.publish(ports.host, first_[card] + i, &packet, sizeof(packet))) {
                if (packet) nodus_tensor_destroy(packet);
                return;
            }
        }
        asked_[card].push_back({kind, ticket});
    }

    void collect_answers(bool& changed_state) {
        const auto& ports = *ports_;
        std::size_t used{};
        for (int c = 0; c < 2; ++c) {
            const int outputs = setup_.card_outputs[c];
            results_[c].resize(std::size_t(outputs));
            for (int r = 0; r < outputs; ++r) {
                const int pin = first_[c] + setup_.card_inputs[c] + r;
                for (std::uint64_t packet{}; ports.consume(ports.host, pin, &packet, sizeof(packet), &used);) {
                    if (used != sizeof(packet) || !packet) continue;
                    double value{};
                    const bool read = nodus_tensor_read(packet, 0, &value, sizeof(value)) == int64_t(sizeof(value));
                    nodus_tensor_destroy(packet);
                    if (read) results_[c][std::size_t(r)].push_back(value);
                }
            }
            while (outputs && std::ranges::all_of(results_[c], [](const auto& q) { return !q.empty(); })) {
                std::vector<double> answer;
                for (auto& q : results_[c]) { answer.push_back(q.front()); q.pop_front(); }
                if (asked_[c].empty()) continue;
                const auto [kind, ticket] = asked_[c].front();
                asked_[c].pop_front();
                apply_answer(c, kind, ticket, answer);
                changed_state = true;
            }
        }
    }

    void apply_answer(int card, int kind, std::uint64_t ticket, const std::vector<double>& answer) {
        auto& m = model_;
        if (card == 0) {
            const double utilization = answer.size() > 2 ? answer[2] : std::numeric_limits<double>::quiet_NaN();
            if (kind == ask_ground) m.ground_utilization = utilization;
            else if (kind == ask_shell) m.shell_utilization = utilization;
            else { aquarium_check_ = {ticket, utilization}; events_ = true; }
            return;
        }
        if (answer.empty()) return;
        if (kind == ask_ground) m.damage = std::clamp(answer[0], m.damage, 1.);
        else if (kind == ask_shell && m.aquarium && m.shell_damage < 1.) {
            m.shell_damage = std::clamp(answer[0], m.shell_damage, 1.);
            if (m.shell_damage >= 1.) {
                // The failed tank seals nothing; the house's rooms and the lot's edge still do.
                m.geometry.sealed = {};
                for (auto& r : m.regions) { r.packet.sealed = {}; r.dirty = true; }
                for (std::size_t i = 0; i < m.cells.size(); ++i) {
                    const auto& region = m.regions[m.cells[i].region];
                    if (m.kept_out(m.cell_center(i), m.geometry.spacing * .5) || !m.within(m.cells[i].at) ||
                        m.cells[i].space <= 0.)
                        TerrainGeometry::set(m.regions[m.cells[i].region].packet.sealed, i - region.first);
                }
                const std::int32_t door = m.aquarium->hatch_door;
                if (door >= 0) ports_->publish(ports_->host, 12, &door, sizeof(door));
                hatch_failed_ = true;
                events_ = true;
            }
        }
    }

    // The placed fibers are latest-only, one record deep. Send at most one complete region per tick, retrying
    // revisions the receivers have not acknowledged in rotation. A late region only holds exchanges of its own cells.
    void publish_regions() {
        auto& t = model_;
        const auto& ports = *ports_;
        if (t.regions.empty()) return;   // no ground opened yet
        if (t.pending) { t.regions[0].dirty = true; t.pending = false; }
        for (std::size_t n = 0; n < t.regions.size(); ++n) {
            const auto page = t.publish_cursor++ % t.regions.size();
            auto& region = t.regions[page];
            auto& packet = region.packet;
            if (region.dirty) {
                packet.revision = ++t.geometry.revision;
                packet.solid = {};
                packet.flags = t.open ? 1 : 0;
                for (std::size_t k = 0; k < packet.cells(); ++k)
                    if (t.cells[region.first + k].mass > 1e-6) TerrainGeometry::set(packet.solid, k);
                if (!page) { t.geometry.solid = packet.solid; t.geometry.flags = packet.flags; }
                region.dirty = false;
            } else {
                const auto water = received_[0].find(packet.origin);
                const auto soil = received_[1].find(packet.origin);
                if (water != received_[0].end() && soil != received_[1].end() &&
                    water->second.revision == packet.revision && soil->second.revision == packet.revision) continue;
            }
            if (ports.can_publish(ports.host, 7, 1)) ports.publish(ports.host, 7, &packet, sizeof(packet));
            return;
        }
    }

    const TerrainGeometry* delivered(int role, const GroundModel::Region& region) const {
        if (region.dirty) return nullptr;
        const auto found = received_[role].find(region.packet.origin);
        return found != received_[role].end() && found->second.revision == region.packet.revision ? &found->second : nullptr;
    }

    // The airlock between the aquarium's lock and the pond and the dug landing: the shell's step, unchanged.
    Task<bool> step_airlock(double dt, double& reservoir) {
        auto& t = model_;
        if (!(dt > 0.) || !t.aquarium) co_return false;
        auto& a = *t.aquarium;
        if (!a.installed || !a.stack) co_return false;
        auto& s = *a.stack;
        const auto opening = [&](int door) {
            return door >= 0 && std::size_t(door) < doors_.size() ? std::clamp(doors_[std::size_t(door)], 0., 1.) : 0.;
        };
        const auto before = std::array{s.tank_l, s.lock_l, s.extension};
        const double pi = std::numbers::pi, area = pi * s.aperture * s.aperture;
        const double lock_area = pi * s.radius * s.radius, capacity = 1000. * lock_area * s.height;
        const auto flow = [&](double source, double space, double head, double aperture, double fraction,
                              double backing) -> Task<double> {
            const auto out = co_await law(2, {source, std::max(0., space), std::max(0., head), aperture, dt, fraction,
                                              s.seal, backing});
            co_return out[0];
        };
        const auto fill = co_await flow(reservoir, capacity - s.lock_l, reservoir / (1000. * t.pond_area), area, opening(s.doors[0]), 1.);
        reservoir -= fill;
        s.lock_l += fill;
        // The piston enters from the sump. A shut outlet hydraulically limits its travel.
        const auto available = s.capacity() - s.tank_l - 1000. * s.displacement();
        const auto bottom = opening(s.doors[1]);
        const double stroke_l = 1000. * pi * s.piston * s.piston;
        if (s.target < s.extension) s.extension = std::max(s.target, s.extension - dt * .4);
        else if (s.extension < s.target) {
            const auto wanted = std::min(s.target - s.extension, dt * .4) * stroke_l;
            const auto excess = std::max(0., wanted - available);
            const auto lift = co_await flow(std::min(excess, s.tank_l), capacity - s.lock_l, excess / (1000. * s.area()), area, bottom, s.grate);
            s.tank_l -= lift;
            s.lock_l += lift;
            s.extension += std::min(wanted, std::max(0., available + lift)) / stroke_l;
        }
        const auto down = co_await flow(s.lock_l, s.capacity() - s.tank_l - 1000. * s.displacement(),
                               s.lock_l / (1000. * lock_area), area, bottom, s.grate);
        s.tank_l += down;
        s.lock_l -= down;
        // The lateral bulkhead opens onto the excavated landing. Exchange with its free water.
        const auto lateral = opening(a.hatch_door);
        if (lateral > 0. || s.seal > 0.) {
            const auto side = t.geometry.spacing;
            const Point target{a.anchor[0], a.anchor[1] + side * .5, a.anchor[2] + s.radius + side};
            double nearest = side * side * 2.;
            std::size_t seat = t.cells.size();
            for (std::size_t i = 0; i < t.cells.size(); ++i) {
                const auto c = t.cell_center(i);
                const double d2 = (c[0] - target[0]) * (c[0] - target[0]) + (c[1] - target[1]) * (c[1] - target[1]) +
                                  (c[2] - target[2]) * (c[2] - target[2]);
                if (t.cells[i].height() > 1e-6 || d2 >= nearest) continue;
                nearest = d2;
                seat = i;
            }
            if (seat < t.cells.size()) {
                auto& cell = t.cells[seat];
                const double head = s.lock_l / (1000. * lock_area) - cell.standing / (1000. * side * side);
                const auto spill = head > 0. ?
                    co_await flow(s.lock_l, 1000. * side * side * side - cell.standing, head, side * side, lateral, 1.) :
                    -co_await flow(cell.standing, capacity - s.lock_l, -head, side * side, lateral, 1.);
                cell.standing += spill;
                s.lock_l -= spill;
                if (spill != 0.) touch(seat);
            }
        }
        if (before == std::array{s.tank_l, s.lock_l, s.extension}) co_return false;
        airlock_ = true;
        co_return true;
    }

    // The shell's step, unchanged but for its inputs: the receivers' deliveries, the pond level, the walker's place.
    Task<bool> step(double elapsed) {
        auto& terrain = model_;
        auto& frame = terrain.geometry;
        if (!terrain.open && !terrain.cut && !terrain.spoil && terrain.frontier.empty()) co_return false;
        const auto water_dt = terrain.clocks[0].advance(elapsed);
        const auto soil_dt = terrain.clocks[1].advance(elapsed);
        if (water_dt == 0. && soil_dt == 0.) co_return false;
        const auto [nx, ny, nz] = frame.dimensions;
        const auto side = frame.spacing;
        std::vector<const TerrainGeometry*> water, soil;
        for (const auto& region : terrain.regions) {
            water.push_back(delivered(0, region));
            soil.push_back(delivered(1, region));
        }
        const auto accessible = [&](const auto& received, std::size_t i) {
            if (i == terrain.absent) return false;
            const auto page = terrain.cells[i].region;
            return received[page] && !TerrainGeometry::contains(received[page]->sealed, i - terrain.regions[page].first);
        };
        const auto order = [&](std::size_t a, std::size_t b) {
            const auto& x = terrain.cells[a].at;
            const auto& y = terrain.cells[b].at;
            return std::tie(x[1], x[0], x[2]) < std::tie(y[1], y[0], y[2]);
        };
        std::set<std::size_t> changed;
        const auto finish = [&] {
            for (auto i : changed) {
                const bool before = terrain.frontier.contains(i);
                terrain.expose(i);
                if (before != terrain.frontier.contains(i)) visibility_ = face_dirty_ = true;
                touch(i);
            }
        };
        const auto accept = [&](std::size_t i, double incoming) -> Task<double> {
            auto& cell = terrain.cells[i];
            const auto result = co_await law(0, {cell.pore, cell.standing, terrain.pores(cell),
                incoming, water_dt * 8., 0., terrain.open_litres(cell)});
            if (cell.pore != result[0] || cell.standing != result[1]) changed.insert(i);
            cell.pore = result[0];
            cell.standing = result[1];
            co_return result[2] + result[3];
        };
        double reservoir = level_;
        const bool active_stack = terrain.aquarium && terrain.aquarium->installed && terrain.aquarium->stack;
        const bool chamber_changed = co_await step_airlock(water_dt, reservoir);
        if (water_dt > 0. && terrain.spill_steps) {
            for (std::size_t x = 0; x < nx; ++x) for (std::size_t z = 0; z < nz; ++z) {
                if (!terrain.open || !water[0] || (active_stack && terrain.shell_damage < 1.)) continue;
                const auto i = terrain.index(x, ny - 1, z);
                const auto c = terrain.cell_center(i);
                const double dx = c[0] - terrain.center[0], dz = c[2] - terrain.center[2];
                if (dx * dx + dz * dz > terrain.intake_radius * terrain.intake_radius || !accessible(water, i)) continue;
                const auto inlet = TerrainGeometry::contains(water[0]->solid, i) ? .35 : 55.;
                const auto offered = std::min(reservoir, water_dt * inlet);
                if (offered > 0.) reservoir += co_await accept(i, offered) - offered;
            }
            int steps{};
            const auto transfer = [&](std::size_t from, std::size_t to, bool downward) -> Task<bool> {
                if (steps >= terrain.spill_steps || !accessible(water, to)) co_return false;
                auto& source = terrain.cells[from];
                if (!downward && source.standing <= terrain.cells[to].standing + 1e-6) co_return false;
                const auto offered = std::min(source.standing, water_dt * (downward ? 55. : 18.));
                if (offered <= 1e-6) co_return false;
                const auto accepted = offered - co_await accept(to, offered);
                if (std::abs(accepted) > 1e-6) {
                    source.standing -= accepted;
                    changed.insert(from);
                    ++steps;
                }
                co_return true;
            };
            std::vector<std::size_t> sources;
            for (const auto i : terrain.frontier)
                if (terrain.cells[i].standing > 1e-6 && accessible(water, i)) sources.push_back(i);
            // Include water just admitted through the liner in this solve.
            for (auto i : changed) if (!terrain.frontier.contains(i) && terrain.cells[i].standing > 1e-6) sources.push_back(i);
            std::ranges::sort(sources, order);
            for (std::size_t n = 0; n < sources.size() && steps < terrain.spill_steps; ++n) {
                const auto i = sources[terrain.water_cursor++ % sources.size()];
                for (int face = 0; face < 5; ++face) co_await transfer(i, terrain.neighbor(i, face), face == 0);
            }
        }
        // What the airlock and the spill took from the pond, or returned to it, goes to the fountain.
        if (reservoir != level_) {
            const double draw = reservoir - level_;
            if (ports_->publish(ports_->host, 4, &draw, sizeof(draw))) sent_ += draw;
            level_ = reservoir;
        }
        if (soil_dt == 0.) {
            finish();
            co_return chamber_changed || !changed.empty();
        }
        double head{}, overburden{};
        const auto surface = terrain.center[1] + reservoir / (1000. * terrain.pond_area);
        for (auto i : terrain.frontier) {
            const auto& cell = terrain.cells[i];
            if (cell.standing <= 1e-5) continue;
            head = std::max(head, surface - terrain.cell_center(i)[1]);
            double column_load{};
            auto at = cell.at;
            while (++at[1] < int(ny)) {
                const auto above = terrain.find(at);
                if (above == terrain.absent) {
                    column_load += 1600. * side * 9.81;
                    continue;
                }
                const auto& layer = terrain.cells[above];
                column_load += (layer.mass * 1600. * side * side * side + layer.pore + layer.standing) * 9.81 / (side * side);
            }
            overburden = std::max(overburden, column_load);
        }
        double utilization = (head * 9810. + overburden) / terrain.strength;
        const bool analyze = !setup_.gated_turns || std::exchange(turns_[0], false);
        const bool evaluate_breakage = !setup_.gated_turns || std::exchange(turns_[1], false);
        if (!fitted_[0]) {
            terrain.ground_utilization.reset();
            terrain.shell_utilization.reset();
        } else if (analyze) ask(0, {0., head * 9810., overburden, terrain.strength, 1. - terrain.damage}, ask_ground);
        utilization = terrain.ground_utilization.value_or(utilization);
        if (fitted_[1]) terrain.structural_elapsed += soil_dt;
        else terrain.structural_elapsed = 0.;
        const auto damage_window = evaluate_breakage ? std::exchange(terrain.structural_elapsed, 0.) : 0.;
        if (damage_window > 0.) ask(1, {utilization, terrain.damage, damage_window, 6.}, ask_ground);
        if (terrain.aquarium && terrain.aquarium->installed && terrain.shell_damage < 1.) {
            const auto& aquarium = *terrain.aquarium;
            const auto load = std::max(0., surface - aquarium.clearance_y) * 9810.;
            if (analyze && fitted_[0])
                ask(0, {0., load, overburden, aquarium.allowable, 1. - terrain.shell_damage}, ask_shell);
            if (terrain.shell_utilization && damage_window > 0.)
                ask(1, {*terrain.shell_utilization, terrain.shell_damage, damage_window, 8.}, ask_shell);
        }

        const auto collapse = [&](std::size_t from, std::size_t to, bool vertical) -> Task<bool> {
            if (!accessible(soil, from) || !accessible(soil, to)) co_return false;
            const auto page = terrain.cells[from].region;
            if (!TerrainGeometry::contains(soil[page]->solid, from - terrain.regions[page].first)) co_return false;
            auto& donor = terrain.cells[from];
            auto& receiver = terrain.cells[to];
            if (receiver.height() >= 1. - 1e-6 || donor.mass <= 1e-6) co_return false;
            if (walker_in(to)) co_return false;
            // The cap carries only this overhead face. Horizontal wet slumps and water exchange retain their ordinary
            // paths through the bay.
            const bool braced = vertical && terrain.supported(receiver.at);
            // Soil that falls lands loose, 1 / loose as high as it lay, and less so when it is wet: the law's height is
            // moved * (1 - its packing number), and the room it asks for is given as what loose soil the receiver takes.
            const double limit = .70 - .32 * terrain.damage;
            if (!vertical && donor.pore <= limit * terrain.pores(donor)) co_return false;    // too dry to slump: no call
            const double loose = terrain.soil(donor.material).loose;
            const double room = std::max(0., receiver.space - receiver.volume()) * loose;
            const auto result = co_await law(1, {donor.mass, donor.pore, terrain.pores(donor),
                1. - room, double(vertical && !braced), double(!braced), limit,
                (.52 + terrain.damage * .80) * soil_dt, 1. - 1. / loose});
            if (result[0] <= 1e-6) co_return false;
            const double fallen = receiver.volume() + result[2];
            donor.mass -= result[0];
            donor.pore = std::max(0., donor.pore - result[1]);
            receiver.mass += result[0];
            receiver.packing = receiver.mass / fallen;
            receiver.pore += result[1];
            receiver.standing += co_await accept(to, 0.);
            changed.insert(from);
            changed.insert(to);
            terrain.regions[donor.region].dirty = true;
            terrain.regions[receiver.region].dirty = true;
            caved_ = true;
            events_ = true;
            co_return true;
        };
        // Visit exposed receivers instead of sweeping every untouched rock column.
        std::vector<std::size_t> sinks;
        for (auto i : terrain.frontier) if (terrain.cells[i].height() < 1. - 1e-6) sinks.push_back(i);
        std::ranges::sort(sinks, order);
        bool moved = false;
        for (std::size_t n = 0; n < sinks.size() && !moved; ++n) {
            const auto to = sinks[terrain.soil_cursor++ % sinks.size()];
            for (int face : {5, 1, 2, 3, 4}) if (co_await collapse(terrain.neighbor(to, face), to, face == 5)) {
                moved = true;
                break;
            }
        }
        finish();
        save_elapsed_ += elapsed;
        co_return chamber_changed || !changed.empty();
    }

    // ---- what presses the soil ---------------------------------------------------------------------------------
    // The cell at an address, or the cell it would be: ground nothing has touched is not made just to be looked at.
    struct Look { GroundModel::Cell cell; bool closed{}; };
    Look look(const Address& at) const {
        const auto i = model_.find(at);
        if (i != GroundModel::absent) return {model_.cells[i], model_.sealed(i)};
        Look seen;
        seen.cell = model_.first(at, seen.closed);
        return seen;
    }
    // Pascals of a cell's own soil and water on what is under it.
    double weight(const GroundModel::Cell& cell) const {
        const double side = model_.geometry.spacing;
        return 9.81 * (cell.mass * model_.soil(cell.material).density * side +
                       (cell.pore + cell.standing) / (side * side));
    }
    // The weight of the ground on a cell's middle.
    double resting(Address at) const {
        double load = weight(look(at).cell) * .5;
        while (++at[1] < int(model_.geometry.dimensions[1])) load += weight(look(at).cell);
        return load;
    }
    // Cells a press has changed: what the geometry and the boxes are told, and the frontier.
    void pressed(const std::set<std::size_t>& cells) {
        auto& t = model_;
        for (const auto i : cells) {
            auto& region = t.regions[t.cells[i].region];
            if (TerrainGeometry::contains(region.packet.solid, i - region.first) != (t.cells[i].mass > 1e-6)) region.dirty = true;
            if (t.cells[i].space > 0.) t.expose(i);
            else t.frontier.erase(i);
            touch(i);
        }
        if (!cells.empty()) visibility_ = face_dirty_ = save_ = true;
    }

    // Wheels: each contact patch presses the column under it. Every cell is packed by the pressure that reaches it, the
    // column comes down onto what sank, and the water its pores no longer hold stands on top. Patches waiting together
    // are one call of the law; a second patch on a column waits for the first.
    Task<bool> press_patches() {
        auto& t = model_;
        const double side = t.geometry.spacing;
        const int top = int(t.geometry.dimensions[1]) - 1;
        struct Place { Address at; std::size_t column; };
        std::vector<PressLane> lanes;
        std::vector<Place> places;
        std::map<std::array<int,2>,std::pair<int,double>> columns;      // the surface cell's level, the water squeezed out
        while (!presses_.empty() && presses_.front().kind == GroundOrder::press) {
            const auto [x, y, z, contact, radius] = presses_.front().value;
            const bool sound = std::ranges::all_of(presses_.front().value, [](double v) { return std::isfinite(v); }) &&
                               contact > 0. && radius > 0.;
            Address at{};
            if (sound) for (int axis = 0; axis < 3; ++axis)
                at[axis] = int(std::floor((presses_.front().value[std::size_t(axis)] - t.geometry.origin[axis]) / side));
            const std::array<int,2> column{at[0], at[2]};
            if (sound && columns.contains(column)) break;
            presses_.pop_front();
            if (!sound) continue;
            // The soil the wheel stands on: at its height, or at most a cell under it.
            at[1] = std::min(at[1], top);
            auto seen = look(at);
            if (!seen.closed && seen.cell.mass <= 1e-6 && seen.cell.standing <= 1e-6) { --at[1]; seen = look(at); }
            if (seen.closed || seen.cell.mass <= 1e-6) continue;
            const double surface = t.geometry.origin[1] + (at[1] + seen.cell.height()) * side;
            if (std::abs(surface - y) > side) continue;
            columns[column] = {at[1], 0.};
            double load = 0.;                                           // of the ground over the cell
            for (bool first = true;; --at[1], seen = look(at), first = false) {
                if (seen.closed || seen.cell.mass <= 1e-6) break;
                const double depth = surface - (t.geometry.origin[1] + (at[1] + seen.cell.height() * .5) * side);
                const double own = weight(seen.cell), rest = load + own * .5;
                const double r = depth * depth / (depth * depth + radius * radius);
                if (!first && contact * (1. - r * std::sqrt(r)) < .05 * rest) break;      // the wheel is not felt here
                PressLane lane;
                lane.solid = seen.cell.mass;
                lane.packing = seen.cell.packing;
                lane.room = seen.cell.space;
                lane.settle = 1.;
                lane.resting = rest;
                lane.water = seen.cell.pore;
                lane.contact = contact;
                lane.radius = radius;
                lane.depth = depth;
                lane.soil = t.soil(seen.cell.material);
                lanes.push_back(lane);
                places.push_back({at, 0});
                load += own;
                if (seen.cell.height() < 1. - 1e-6 && !first) break;     // it bridges a gap: nothing under it is pressed
            }
        }
        if (lanes.empty()) co_return false;
        co_await press_law(lanes);
        std::set<std::size_t> changed;
        std::map<std::array<int,2>,int> lowest;
        for (std::size_t k = 0; k < lanes.size(); ++k) {
            const auto& lane = lanes[k];
            if (!(lane.packed > lane.packing * (1. + 1e-9))) continue;
            const auto& at = places[k].at;
            const auto i = t.ensure(at);
            auto& cell = t.cells[i];
            cell.packing = lane.packed;
            cell.pore = lane.held;
            const std::array<int,2> column{at[0], at[2]};
            columns[column].second += lane.water_on;
            const auto [found, fresh] = lowest.try_emplace(column, at[1]);
            if (!fresh) found->second = std::min(found->second, at[1]);
            changed.insert(i);
        }
        for (const auto& [column, low] : lowest) {
            const auto [high, water] = columns[column];
            for (int y = low; y < high; ++y) for (int from = y + 1; from <= high; ++from) {
                const auto a = t.ensure({column[0], from, column[1]}), b = t.ensure({column[0], y, column[1]});
                auto& upper = t.cells[a];
                auto& lower = t.cells[b];
                const double gap = lower.space - lower.volume(), whole = upper.volume();
                if (gap <= 1e-12) break;
                if (whole <= 0.) continue;
                const bool all = whole <= gap;
                const double solid = all ? upper.mass : gap * upper.packing;
                const double wet = all ? upper.pore : upper.pore * solid / upper.mass;
                const double volume = lower.volume() + (all ? whole : gap);
                lower.mass += solid;
                lower.packing = lower.mass / volume;
                lower.pore += wet;
                upper.mass -= solid;
                upper.pore -= wet;
                if (all) { upper.mass = upper.pore = 0.; upper.packing = 1.; }
                changed.insert(a);
                changed.insert(b);
            }
            double risen = water;                                       // and what the mixed cells cannot hold
            for (int y = low; y <= high; ++y) {
                auto& cell = t.cells[t.ensure({column[0], y, column[1]})];
                const double over = std::max(0., cell.pore - t.pores(cell));
                cell.pore -= over;
                risen += over;
            }
            const auto i = t.ensure({column[0], high, column[1]});
            t.cells[i].standing += risen;
            changed.insert(i);
            // Turf over soil that has sunk is worn away: the slab cannot follow it down.
            if (high == top && t.cells[i].height() < 1. - 1e-3 && t.cuts.insert(column).second) t.cut = grade_dirty_ = true;
        }
        pressed(changed);
        co_return !changed.empty();
    }

    // A wall's face moves out into the ground. Every row of cells in front of it is pressed at once, cell after cell
    // outward: what a cell cannot take goes on to the next, to the edge of the wedge the wall can press. What is left
    // is pushed out at the surface, onto the spoil, and its water stands on the ground there. A face that moves back gives the
    // room back, and the soil stays as packed as it was.
    Task<bool> press_wall() {
        const GroundOrder order = presses_.front();
        presses_.pop_front();
        auto& t = model_;
        const double side = t.geometry.spacing;
        const auto [from, to, low, high, foot] = order.value;
        if (!std::ranges::all_of(order.value, [](double v) { return std::isfinite(v); }) || order.which < 0 || order.which > 3 ||
            !(high > low) || from == to || std::abs(to - from) > 8. * side) co_return false;
        const int axis = order.which / 2 * 2, cross = 2 - axis, sign = order.which % 2 ? -1 : 1;
        const auto cell_of = [&](double v, int a) { return (v - t.geometry.origin[std::size_t(a)]) / side; };
        const int c0 = int(std::ceil(cell_of(low, cross) - .5)), c1 = int(std::floor(cell_of(high, cross) - .5));
        const int y0 = int(std::ceil(cell_of(foot, 1) - .5)), top = int(t.geometry.dimensions[1]) - 1;
        if (c0 > c1 || y0 > top) co_return false;
        const auto cell_at = [&](int k, int y, int c) {
            Address at{};
            at[std::size_t(axis)] = k;
            at[1] = y;
            at[std::size_t(cross)] = c;
            return at;
        };
        // The cell just outward of a face, and the last one it has entered.
        const auto outward = [&](double face) {
            return sign > 0 ? int(std::floor(cell_of(face, axis) + 1e-9)) : int(std::ceil(cell_of(face, axis) - 1e-9)) - 1;
        };
        const auto entered = [&](double face) {
            return sign > 0 ? int(std::ceil(cell_of(face, axis) - 1e-9)) - 1 : int(std::floor(cell_of(face, axis) + 1e-9));
        };
        GroundModel::Keep swept;
        swept.low[std::size_t(axis)] = std::min(from, to);
        swept.high[std::size_t(axis)] = std::max(from, to);
        swept.low[1] = t.geometry.origin[1] + y0 * side;
        swept.high[1] = t.geometry.origin[1] + (top + 1) * side;
        swept.low[std::size_t(cross)] = t.geometry.origin[std::size_t(cross)] + c0 * side;
        swept.high[std::size_t(cross)] = t.geometry.origin[std::size_t(cross)] + (c1 + 1) * side;
        const auto face = [&](GroundModel::Keep& w) -> double& { return (sign > 0 ? w.high : w.low)[std::size_t(axis)]; };
        const auto known = std::ranges::find_if(t.walls, [&](GroundModel::Keep& w) {
            return std::abs(face(w) - from) < 1e-6 && std::abs(w.low[1] - swept.low[1]) < 1e-6 &&
                   std::abs(w.low[std::size_t(cross)] - swept.low[std::size_t(cross)]) < 1e-6 &&
                   std::abs(w.high[std::size_t(cross)] - swept.high[std::size_t(cross)]) < 1e-6;
        });
        std::set<std::size_t> changed;
        if (sign * (to - from) < 0.) {
            if (known == t.walls.end()) co_return false;                // it never moved out: the room behind it is the house's
            face(*known) = to;
            if (known->high[std::size_t(axis)] - known->low[std::size_t(axis)] < 1e-9) t.walls.erase(known);
            for (int k = entered(from); sign * (k - outward(to)) >= 0; k -= sign)
                for (int y = y0; y <= top; ++y) for (int c = c0; c <= c1; ++c) {
                    const auto at = cell_at(k, y, c);
                    const auto i = t.find(at);
                    if (i == t.absent) continue;
                    auto& cell = t.cells[i];
                    auto& region = t.regions[cell.region];
                    const bool taken = cell.space <= 0.;
                    if (t.sealed(i) && !taken) continue;
                    cell.space = t.space_left(at);
                    if (taken && cell.space > 0.) {
                        const auto n = i - region.first;
                        region.packet.sealed[n / 64] &= ~(std::uint64_t{1} << (n % 64));
                        region.dirty = true;
                    }
                    changed.insert(i);
                }
            pressed(changed);
            co_return !changed.empty();
        }
        // The ground in the wall's way is made before the wall takes its room: its soil is what gets pressed.
        const int first = outward(from), last = entered(to);
        for (int k = first; sign * (last - k) >= 0; k += sign)
            for (int y = y0; y <= top; ++y) for (int c = c0; c <= c1; ++c) t.ensure(cell_at(k, y, c));
        if (known != t.walls.end()) face(*known) = to;
        else t.walls.push_back(swept);

        struct Row { int y, c; double solid{}, volume{}, water{}; bool on{true}; Address reached{}; };
        std::vector<Row> rows;
        for (int y = y0; y <= top; ++y) for (int c = c0; c <= c1; ++c) rows.push_back({y, c});
        for (int k = first; std::ranges::any_of(rows, &Row::on); k += sign) {
            const bool under = sign * (last - k) >= 0;                  // the wall has entered this cell
            std::vector<PressLane> lanes;
            std::vector<std::pair<std::size_t,std::size_t>> asked;      // the lane's row and cell
            for (std::size_t n = 0; n < rows.size(); ++n) {
                auto& row = rows[n];
                if (!row.on) continue;
                const auto at = cell_at(k, row.y, row.c);
                const bool carries = row.solid > 1e-12 || row.water > 1e-9;
                if (!under && !carries) { row.on = false; continue; }
                if (look(at).closed) {                                  // the house stands there, or the lot ends
                    if (!under || carries) row.on = false;
                    continue;
                }
                const auto i = t.ensure(at);
                const auto& cell = t.cells[i];
                PressLane lane;
                lane.solid = cell.mass + row.solid;
                lane.room = under ? t.space_left(at) : cell.space;
                if (walker_in(i)) lane.room = std::min(lane.room, cell.volume());      // nothing is pushed in on the walker
                // What was handed on fills the cell's empty room as it is; a cell without room stays as packed as it was.
                const double carried = row.volume > 0. ? row.solid / row.volume : 1.;
                const double enters = std::clamp(lane.room - cell.volume(), 0., row.volume);
                const double volume = cell.volume() + enters;
                lane.packing = volume > 0. ? (cell.mass + enters * carried) / volume : carried;
                lane.resting = resting(at);
                lane.water = cell.pore + row.water;
                lane.distance = std::max(0., sign * (t.cell_center(i)[std::size_t(axis)] - to));
                lane.rise = t.cell_center(i)[1] - foot;
                lane.soil = t.soil(cell.material);
                lanes.push_back(lane);
                asked.emplace_back(n, i);
            }
            co_await press_law(lanes);
            for (std::size_t n = 0; n < lanes.size(); ++n) {
                const auto& lane = lanes[n];
                auto& row = rows[asked[n].first];
                const auto i = asked[n].second;
                auto& cell = t.cells[i];
                cell.space = under ? t.space_left(cell.at) : cell.space;
                cell.mass = lane.kept;
                cell.packing = lane.kept > 0. ? lane.packed : 1.;
                cell.pore = lane.held;
                row.solid = lane.pushed;
                row.volume = lane.pushed / lane.packed;
                row.water = lane.water_on;
                const double over = std::max(0., cell.standing - t.open_litres(cell));
                cell.standing -= over;
                row.water += over;
                row.reached = cell.at;
                changed.insert(i);
                if (cell.space <= 0.) {
                    auto& region = t.regions[cell.region];
                    TerrainGeometry::set(region.packet.sealed, i - region.first);
                    region.dirty = true;
                } else if (!under && lane.reach <= 0.) row.on = false;
            }
        }
        for (const auto& row : rows) {
            t.spoil += row.solid;
            if (row.water <= 0.) continue;
            auto at = row.reached;
            at[1] = top;
            auto i = t.ensure(at);
            if (i == t.absent || t.sealed(i)) i = t.find(row.reached);
            t.cells[i].standing += row.water;
            changed.insert(i);
        }
        pressed(changed);
        co_return true;
    }

    // The newest cell grid and model waiting on the restore pins; the order stays due until both are there.
    bool take_restore(const ToolRowPortAccess& ports) {
        const auto newest = [&](int pin, std::uint64_t& handle) {
            std::size_t used{};
            for (std::uint64_t packet{}; ports.consume(ports.host, pin, &packet, sizeof(packet), &used);) {
                if (used != sizeof(packet) || !packet) continue;
                if (handle) nodus_tensor_destroy(handle);
                handle = packet;
            }
        };
        newest(15, restore_cells_);
        newest(16, restore_model_);
        if (!restore_cells_ || !restore_model_) return false;
        std::vector<double> grid;
        std::vector<std::uint8_t> blob;
        NodusTensorDesc d{};
        if (nodus_tensor_describe(restore_cells_, &d) == NODUS_OK && d.dtype == NODUS_DTYPE_F64) {
            grid.resize(std::size_t(d.element_count));
            if (nodus_tensor_read(restore_cells_, 0, grid.data(), int64_t(grid.size() * sizeof(double))) !=
                int64_t(grid.size() * sizeof(double))) grid.clear();
        }
        if (nodus_tensor_describe(restore_model_, &d) == NODUS_OK && d.dtype == NODUS_DTYPE_U8) {
            blob.resize(std::size_t(d.element_count));
            if (nodus_tensor_read(restore_model_, 0, blob.data(), int64_t(blob.size())) != int64_t(blob.size()))
                blob.clear();
        }
        nodus_tensor_destroy(restore_cells_);
        nodus_tensor_destroy(restore_model_);
        restore_cells_ = restore_model_ = 0;
        restore_due_ = false;
        GroundModel model;
        if (!unpack_ground_model(grid, blob, model)) return false;
        if (model.soils.empty()) model.soils = setup_.survey.soils;
        model_ = std::move(model);
        have_model_ = true;
        received_[0].clear();
        received_[1].clear();
        face_new_ = true;
        return true;
    }

    template<class T> static std::uint64_t make_tensor(int dtype, const std::vector<T>& values) {
        const std::uint64_t shape[1]{values.size()};
        const auto packet = nodus_tensor_create(dtype, 1, shape);
        const auto bytes = int64_t(values.size() * sizeof(T));
        if (packet && (!bytes || nodus_tensor_write(packet, 0, values.data(), bytes) == bytes)) return packet;
        if (packet) nodus_tensor_destroy(packet);
        return 0;
    }

    void publish_state() {
        const auto& ports = *ports_;
        if (!ports.can_publish(ports.host, 2, 1) || !ports.can_publish(ports.host, 13, 1) ||
            !ports.can_publish(ports.host, 14, 1) || !ports.can_publish(ports.host, 17, 1)) return;
        // The model leaves as tensors for a library feed: the cell grid, the rest of the model, the changed cells.
        auto cells = make_tensor(NODUS_DTYPE_F64, pack_ground_cells(model_));
        auto model = make_tensor(NODUS_DTYPE_U8, pack_ground_model(model_));
        auto changed = make_tensor(NODUS_DTYPE_U64, std::vector<std::uint64_t>(changed_.begin(), changed_.end()));
        const auto release = [&] { for (auto handle : {cells, model, changed}) if (handle) nodus_tensor_destroy(handle); };
        if (!cells || !model || !changed) { release(); return; }
        GroundState state{};
        state.changed = changed_.size();
        state.visibility = visibility_;
        state.airlock = airlock_;
        state.caved = caved_;
        state.hatch_failed = hatch_failed_;
        if (save_elapsed_ >= 5.) { save_ = true; save_elapsed_ = 0.; }
        state.save_due = save_;
        state.answered = answered_;
        state.aquarium_check = aquarium_check_.first;
        state.aquarium_utilization = aquarium_check_.second;
        if (!ports.publish(ports.host, 13, &cells, sizeof(cells))) { release(); return; }
        cells = 0;
        if (!ports.publish(ports.host, 14, &model, sizeof(model))) { release(); return; }
        model = 0;
        if (!ports.publish(ports.host, 17, &changed, sizeof(changed))) { release(); return; }
        changed = 0;
        if (!ports.publish(ports.host, 2, &state, sizeof(state))) return;
        changed_.clear();
        visibility_ = airlock_ = caved_ = hatch_failed_ = save_ = events_ = false;
        aquarium_check_ = {};
    }

    // What a step asks of a law row: its columns, `lanes` values each, and where the answer goes. Law 3 is the packing law.
    struct Request { int which{}; std::size_t lanes{1}, inputs{}, outputs{}; const double* in{}; double* out{}; };
    // A law call of the step: its values out to the law row's fields, its answer back from them on the next run.
    struct LawCall {
        PondGround* ground;
        int which;
        std::array<double,9> values{};
        std::size_t count{};
        std::array<double,4> out{};
        Request request{};
        bool await_ready() const noexcept { return false; }
        void await_suspend(std::coroutine_handle<> caller) noexcept {
            request = {which, 1, count, out.size(), values.data(), out.data()};
            ground->request_ = &request;
            ground->leaf_ = caller;
        }
        std::array<double,4> await_resume() const noexcept { return out; }
    };
    // The packing law over any number of cells: `lanes` of them a call, the last call's empty lanes given an empty cell.
    struct PressLane {
        double solid{}, packing{1.}, room{1.}, settle{}, resting{}, water{}, distance{}, rise{}, contact{}, radius{1.}, depth{};
        GroundModel::Soil soil{};
        double kept{}, packed{1.}, pushed{}, held{}, water_on{}, height{}, reach{};      // the answer
    };
    struct PressCall {
        PondGround* ground;
        Request request{};
        bool await_ready() const noexcept { return false; }
        void await_suspend(std::coroutine_handle<> caller) noexcept {
            ground->request_ = &request;
            ground->leaf_ = caller;
        }
        void await_resume() const noexcept {}
    };
    Task<bool> press_law(std::vector<PressLane>& cells) {
        constexpr auto ins = GroundSetup::kPressInputs, outs = GroundSetup::kPressOutputs;
        const auto lanes = std::size_t(setup_.press_lanes);
        const double side = model_.geometry.spacing, litres = model_.cell_litres();
        const PressLane none{};
        std::vector<double> in(ins * lanes), out(outs * lanes);
        for (std::size_t first = 0; first < cells.size(); first += lanes) {
            for (std::size_t k = 0; k < lanes; ++k) {
                const PressLane& c = first + k < cells.size() ? cells[first + k] : none;
                const double row[ins]{c.solid, c.packing, c.room, c.settle, c.resting, c.soil.past, c.soil.void_ratio,
                    c.soil.index, c.soil.densest, c.soil.loose, c.water, litres, c.soil.friction,
                    c.soil.cohesion, c.distance, c.rise, side, c.contact, c.radius, c.depth};
                for (std::size_t i = 0; i < ins; ++i) in[i * lanes + k] = row[i];
            }
            co_await PressCall{this, {3, lanes, ins, outs, in.data(), out.data()}};
            for (std::size_t k = 0; k < lanes && first + k < cells.size(); ++k) {
                auto& c = cells[first + k];
                double* const value[outs]{&c.kept, &c.packed, &c.pushed, &c.held, &c.water_on, &c.height, &c.reach};
                for (std::size_t i = 0; i < outs; ++i) *value[i] = out[i * lanes + k];
            }
        }
        co_return true;
    }
    LawCall law(int which, std::initializer_list<double> values) {
        LawCall call{this, which};
        for (const auto v : values) call.values[call.count++] = v;
        return call;
    }
    static double* field(const ToolTableObject* object, const std::string& name, std::size_t lanes = 1) {
        if (!object || !object->field) return nullptr;
        std::uint64_t count{};
        const char* storage{};
        auto* data = object->field(object->host, name.c_str(), &count, &storage);
        return data && count >= lanes && storage && std::string_view(storage) == "float64" ? static_cast<double*>(data) : nullptr;
    }
    bool laws_wired(const ToolTableObject* object) const {
        for (const auto& law : setup_.laws) {
            for (const auto& name : law.inputs) if (!field(object, name)) return false;
            for (const auto& name : law.outputs) if (!field(object, name)) return false;
        }
        return true;
    }
    bool press_wired(const ToolTableObject* object) const {
        const auto lanes = std::size_t(setup_.press_lanes);
        if (setup_.press.inputs.empty() || setup_.press.outputs.empty()) return false;
        for (const auto* names : {&setup_.press.inputs, &setup_.press.outputs})
            for (const auto& name : *names) if (!field(object, name, lanes)) return false;
        return true;
    }
    const GroundLaw& law_of(int which) const { return which == 3 ? setup_.press : setup_.laws[std::size_t(which)]; }
    void busy(const ToolTableObject* object, bool value) {
        if (auto* flag = field(object, setup_.busy)) *flag = value ? 1. : 0.;
        if (!value) ask_flags(object, -1);
    }
    // The gate of each law row (flow_if on pond_ground_balance_ask, _collapse_ask, _port_ask, _press_ask): only the law the step
    // is waiting on runs in a pass of the loop. which -1 lowers all of them.
    void ask_flags(const ToolTableObject* object, int which) {
        constexpr const char* names[4]{"balance", "collapse", "port", "press"};
        for (int k = 0; k < 4; ++k)
            if (auto* flag = field(object, std::string("pond_ground_") + names[k] + "_ask")) *flag = k == which ? 1. : 0.;
    }
    // Runs the steps as far as the laws' answers allow: a step that needs a law writes its call and waits for the law
    // row to run; the call's answer is read here on the next run, and the step goes on to its next call.
    void run_steps(const ToolTableObject* object, bool& changed_state) {
        for (;;) {
            if (!running_) {
                if (!presses_.empty() && !press_wired(object)) presses_.clear();
                if (!presses_.empty()) step_ = presses_.front().kind == GroundOrder::press ? press_patches() : press_wall();
                else {
                    if (steps_.empty()) { busy(object, false); return; }
                    if (!laws_wired(object)) { steps_.clear(); busy(object, false); return; }
                    step_ = step(steps_.front());
                    steps_.pop_front();
                }
                running_ = true;
                request_ = nullptr;
                step_.handle().resume();
            } else {
                if (!request_) return;
                const auto& law = law_of(request_->which);
                for (std::size_t i = 0; i < law.outputs.size() && i < request_->outputs; ++i) {
                    const auto* out = field(object, law.outputs[i], request_->lanes);
                    if (!out) return;
                    std::copy_n(out, request_->lanes, request_->out + i * request_->lanes);
                }
                request_ = nullptr;
                leaf_.resume();
            }
            if (step_.done()) {
                const bool changed = step_.result();
                step_.reset();
                running_ = false;
                changed_state |= changed;
                continue;
            }
            if (!request_) throw std::runtime_error("The ground's step stopped without a law call");
            const auto& law = law_of(request_->which);
            if (law.inputs.size() != request_->inputs) throw std::runtime_error("The ground's law call is not the law's width");
            for (std::size_t i = 0; i < law.inputs.size(); ++i) {
                auto* in = field(object, law.inputs[i], request_->lanes);
                if (!in) { request_ = nullptr; step_.reset(); running_ = false; busy(object, false); return; }
                std::copy_n(request_->in + i * request_->lanes, request_->lanes, in);
            }
            busy(object, true);
            ask_flags(object, request_->which);
            return;
        }
    }

    GroundSetup setup_;
    GroundModel model_;
    Task<bool> step_;
    bool running_{}, restore_due_{};
    Request* request_{};
    std::coroutine_handle<> leaf_;
    std::deque<double> steps_;
    std::deque<GroundOrder> presses_;                 // what presses the soil, not yet done; done before the next step
    std::uint64_t restore_cells_{}, restore_model_{};
    bool have_model_{};
    const ToolRowPortAccess* ports_{};
    int pins_{kFixedPins};
    std::array<int,2> first_{};
    std::array<bool,2> fitted_{}, turns_{};
    std::array<std::deque<std::pair<int,std::uint64_t>>,2> asked_;
    std::array<std::vector<std::deque<double>>,2> results_;
    std::array<std::map<std::array<double,3>,TerrainGeometry>,2> received_;
    std::vector<double> doors_;
    WalkerPlace walker_{};
    double level_{}, sent_{}, last_clock_{}, save_elapsed_{};
    bool have_clock_{};
    std::set<std::size_t> changed_;
    bool visibility_{}, airlock_{}, caved_{}, hatch_failed_{}, save_{}, events_{};
    // The hand and the face.
    int hand_{kFixedPins};                            // the first of their four pins
    ActorHands hands_;                                // what each player has in the hand
    std::vector<WalkerPlace> people_;                 // everybody in the house, by the map
    std::deque<ActorUseRay> actor_unclaimed_;
    std::deque<InventoryPickupRay> unclaimed_;
    std::deque<WalkEdit> edits_;                      // pose edits the walker's wire has not taken yet
    std::map<std::size_t,std::size_t> shown_;         // a shown cell -> its box of the pool
    std::vector<std::size_t> free_;                   // the pool's boxes that show nothing
    std::map<int,std::size_t> soil_of_;               // a soil box's pose -> the cell it shows
    std::set<int> grass_;                             // the poses of the turf: its slabs and its pieces
    std::map<int,Pose> placed_;                       // each box's pose as last sent
    std::set<std::size_t> face_cells_;                // cells whose soil or water changed since the boxes last followed
    bool face_new_{true}, face_dirty_{true}, grade_dirty_{true}, clipped_{}, grade_clipped_{};
    Point focus_{}, grade_focus_{};
    double bottom_sent_{std::numeric_limits<double>::infinity()};
    std::pair<std::uint64_t,double> aquarium_check_{};
    std::uint64_t answered_{};
};

}

ITool* make_pond_ground() { return new PondGround(); }

}
