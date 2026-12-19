// The ground under the pond. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "pond_ground.h"
#include "board_timing_card.h"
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

double GroundModel::Stack::area() const { return std::numbers::pi * tank * tank; }
double GroundModel::Stack::displacement() const { return std::numbers::pi * piston * piston * extension; }
double GroundModel::Stack::capacity() const { return 1000. * area() * depth; }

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
    if (known != absent || at[1] >= int(geometry.dimensions[1])) return known;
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
        if (aquarium && aquarium->installed && shell_damage < 1. && aquarium->intersects(cell_center(i), geometry.spacing * .5)) {
            cell.mass = cell.height = 0.;
            TerrainGeometry::set(frame.sealed, i - region.first);
        }
    }
    return find(at);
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
    if (c.height < 1. - 1e-8 || c.standing > 1e-8) frontier.insert(i);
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
        if (i == absent || sealed(i) || cells[i].height < 1. - 1e-6) return false;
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
constexpr std::size_t kCellValues = 8;

template<class W, class T> void put_optional(W& w, const std::optional<T>& v) {
    w(std::uint8_t(v.has_value()));
    if (v) w(*v);
}

// The cell grid [N,8] and the rest of the model as bytes.
std::vector<double> pack_cells(const GroundModel& m) {
    std::vector<double> grid(m.cells.size() * kCellValues);
    for (std::size_t i = 0; i < m.cells.size(); ++i) {
        const auto& c = m.cells[i];
        const double row[kCellValues]{c.mass, c.height, c.pore, c.standing, double(c.at[0]), double(c.at[1]),
                                      double(c.at[2]), double(c.region)};
        std::memcpy(grid.data() + i * kCellValues, row, sizeof(row));
    }
    return grid;
}

std::vector<std::uint8_t> pack_model(const GroundModel& m) {
    Bytes bytes;
    house::Writer w{bytes};
    house::open_settings(w, kModelMagic, 1);
    w(m.geometry)(std::int32_t(m.leaf_side))(m.regions);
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
    return std::move(bytes.data);
}

bool unpack_model(const std::vector<double>& grid, const std::vector<std::uint8_t>& blob, GroundModel& out) {
    if (grid.size() % kCellValues) return false;
    Bytes bytes;
    bytes.data = blob;
    house::Reader r{bytes};
    if (!house::open_settings(r, kModelMagic, 1)) return false;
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
    if (!r.ok || bytes.at != blob.size()) return false;
    m.leaf_side = leaf_side;
    m.spill_steps = spill_steps;
    m.publish_cursor = std::size_t(publish);
    m.water_cursor = std::size_t(water);
    m.soil_cursor = std::size_t(soil);
    m.open = open != 0;
    m.pending = pending != 0;
    m.cut = cut != 0;
    const std::size_t count = grid.size() / kCellValues;
    m.cells.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        const double* row = grid.data() + i * kCellValues;
        auto& c = m.cells[i];
        c.mass = row[0]; c.height = row[1]; c.pore = row[2]; c.standing = row[3];
        c.at = {int(row[4]), int(row[5]), int(row[6])};
        if (!(row[7] >= 0.) || std::size_t(row[7]) >= m.regions.size()) return false;
        c.region = std::size_t(row[7]);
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

constexpr int kFixedPins = 18;
enum Ask : int { ask_ground, ask_shell, ask_check };

class PondGround final : public ITool {
public:
    PondGround() {
        constexpr const char* names[3]{"balance", "collapse", "port"};
        constexpr std::size_t in[3]{7, 9, 8}, out[3]{4, 3, 2};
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
        pins_ = pin;
    }
    static constexpr std::uint32_t kMagic = house::magic("PGRD");
    bool serialize(OutputArchive& out) const override {
        return setup_.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        if (!house::open_settings(r, kMagic, 1)) return false;
        GroundSetup next;
        std::int32_t card_in[2]{}, card_out[2]{};
        std::uint8_t gated{};
        r(card_in[0])(card_in[1])(card_out[0])(card_out[1])(gated)(next.walker_radius)(next.busy);
        for (auto& law : next.laws) r(law.inputs)(law.outputs);
        if (!r.ok || !std::isfinite(next.walker_radius) || next.walker_radius < 0.) return false;
        constexpr std::size_t in_count[3]{7, 9, 8}, out_count[3]{4, 3, 2};
        for (std::size_t k = 0; k < 3; ++k)
            if (next.laws[k].inputs.size() != in_count[k] || next.laws[k].outputs.size() != out_count[k]) return false;
        for (int c = 0; c < 2; ++c) {
            if (card_in[c] < 0 || card_in[c] > 16 || card_out[c] < 0 || card_out[c] > 16) return false;
            next.card_inputs[c] = card_in[c];
            next.card_outputs[c] = card_out[c];
        }
        next.gated_turns = gated != 0;
        setup_ = std::move(next);
        layout();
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
            break;
        case GroundOrder::dig:
            if (order.cell < m.cells.size()) {
                auto& cell = m.cells[order.cell];
                m.spoil += cell.mass;
                cell.standing += std::exchange(cell.pore, 0.);
                cell.mass = cell.height = 0.;
                m.regions[cell.region].dirty = true;
                m.expose(order.cell);
                visibility_ = true;
                changed_.insert(order.cell);
                save_ = true;
            }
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
                m.geometry.sealed = {};
                for (auto& r : m.regions) { r.packet.sealed = {}; r.dirty = true; }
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
                if (t.cells[i].height > 1e-6 || d2 >= nearest) continue;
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
                if (spill != 0.) changed_.insert(seat);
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
        const auto volume = 1000. * side * side * side;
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
                visibility_ |= before != terrain.frontier.contains(i);
                changed_.insert(i);
            }
        };
        const auto accept = [&](std::size_t i, double incoming) -> Task<double> {
            auto& cell = terrain.cells[i];
            const auto result = co_await law(0, {cell.pore, cell.standing, cell.mass * terrain.porosity * volume,
                incoming, water_dt * 8., 0., (1. - cell.height) * volume});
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
            if (receiver.mass >= 1. - 1e-6 || (vertical && receiver.mass > 1e-6) || donor.mass <= 1e-6) co_return false;
            const auto c = terrain.cell_center(to);
            const double dx = walker_.x - c[0], dy = walker_.y - c[1], dz = walker_.z - c[2];
            if (std::abs(dx) < side * .5 + setup_.walker_radius && std::abs(dz) < side * .5 + setup_.walker_radius &&
                dy > -side * .5 && dy < side * .5 + walker_.height) co_return false;
            // The cap carries only this overhead face. Horizontal wet slumps and water exchange retain their ordinary
            // paths through the bay.
            const bool braced = vertical && terrain.supported(receiver.at);
            const auto result = co_await law(1, {donor.mass, donor.pore, donor.mass * terrain.porosity * volume,
                receiver.mass, double(vertical && !braced), double(!braced), .70 - .32 * terrain.damage,
                (.52 + terrain.damage * .80) * soil_dt, .18});
            if (result[0] <= 1e-6) co_return false;
            donor.height *= (donor.mass - result[0]) / donor.mass;
            donor.mass -= result[0];
            donor.pore = std::max(0., donor.pore - result[1]);
            receiver.mass += result[0];
            receiver.height += result[2];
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
        for (auto i : terrain.frontier) if (terrain.cells[i].mass < 1. - 1e-6) sinks.push_back(i);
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
        if (!unpack_model(grid, blob, model)) return false;
        model_ = std::move(model);
        have_model_ = true;
        received_[0].clear();
        received_[1].clear();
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
        auto cells = make_tensor(NODUS_DTYPE_F64, pack_cells(model_));
        auto model = make_tensor(NODUS_DTYPE_U8, pack_model(model_));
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

    // A law call of the step: its values out to the law row's fields, its answer back from them on the next run.
    struct LawCall {
        PondGround* ground;
        int which;
        std::array<double,9> values{};
        std::size_t count{};
        std::array<double,4> out{};
        bool await_ready() const noexcept { return false; }
        void await_suspend(std::coroutine_handle<> caller) noexcept {
            ground->request_ = this;
            ground->leaf_ = caller;
        }
        std::array<double,4> await_resume() const noexcept { return out; }
    };
    LawCall law(int which, std::initializer_list<double> values) {
        LawCall call{this, which};
        for (const auto v : values) call.values[call.count++] = v;
        return call;
    }
    static double* field(const ToolTableObject* object, const std::string& name) {
        if (!object || !object->field) return nullptr;
        std::uint64_t count{};
        const char* storage{};
        auto* data = object->field(object->host, name.c_str(), &count, &storage);
        return data && count >= 1 && storage && std::string_view(storage) == "float64" ? static_cast<double*>(data) : nullptr;
    }
    bool laws_wired(const ToolTableObject* object) const {
        for (const auto& law : setup_.laws) {
            for (const auto& name : law.inputs) if (!field(object, name)) return false;
            for (const auto& name : law.outputs) if (!field(object, name)) return false;
        }
        return true;
    }
    void busy(const ToolTableObject* object, bool value) {
        if (auto* flag = field(object, setup_.busy)) *flag = value ? 1. : 0.;
        if (!value) ask_flags(object, -1);
    }
    // The gate of each law row (flow_if on pond_ground_balance_ask, _collapse_ask, _port_ask): only the law the step
    // is waiting on runs in a pass of the loop. which -1 lowers all of them.
    void ask_flags(const ToolTableObject* object, int which) {
        constexpr const char* names[3]{"balance", "collapse", "port"};
        for (int k = 0; k < 3; ++k)
            if (auto* flag = field(object, std::string("pond_ground_") + names[k] + "_ask")) *flag = k == which ? 1. : 0.;
    }
    // Runs the steps as far as the laws' answers allow: a step that needs a law writes its call and waits for the law
    // row to run; the call's answer is read here on the next run, and the step goes on to its next call.
    void run_steps(const ToolTableObject* object, bool& changed_state) {
        for (;;) {
            if (!running_) {
                if (steps_.empty()) { busy(object, false); return; }
                if (!laws_wired(object)) { steps_.clear(); busy(object, false); return; }
                step_ = step(steps_.front());
                steps_.pop_front();
                running_ = true;
                request_ = nullptr;
                step_.handle().resume();
            } else {
                if (!request_) return;
                const auto& law = setup_.laws[std::size_t(request_->which)];
                for (std::size_t i = 0; i < law.outputs.size() && i < 4; ++i) {
                    const auto* out = field(object, law.outputs[i]);
                    if (!out) return;
                    request_->out[i] = *out;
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
            const auto& law = setup_.laws[std::size_t(request_->which)];
            if (law.inputs.size() < request_->count) throw std::runtime_error("The ground's law call is too wide");
            for (std::size_t i = 0; i < law.inputs.size(); ++i) {
                auto* in = field(object, law.inputs[i]);
                if (!in) { request_ = nullptr; step_.reset(); running_ = false; busy(object, false); return; }
                *in = request_->values[i];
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
    LawCall* request_{};
    std::coroutine_handle<> leaf_;
    std::deque<double> steps_;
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
    std::pair<std::uint64_t,double> aquarium_check_{};
    std::uint64_t answered_{};
};

}

ITool* make_pond_ground() { return new PondGround(); }

}
