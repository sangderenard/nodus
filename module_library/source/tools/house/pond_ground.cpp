// The ground under the pond. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "pond_ground.h"
#include "board_timing_card.h"

#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <limits>
#include <numbers>
#include <tuple>
#include <utility>

namespace studio::machines {

using Address = GroundModel::Address;
using Point = GroundModel::Point;

void GroundModel::Law::evaluate(std::span<const double> input, std::span<double> output) const {
    std::array<double,9> fields{}, result{};
    for (std::size_t pin = 0; pin < input.size(); ++pin) fields[inputs[pin]] = input[pin];
    run(fields.data(), result.data());
    for (std::size_t pin = 0; pin < output.size(); ++pin) output[pin] = result[outputs[pin]];
}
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

constexpr int kFixedPins = 13;
enum Ask : int { ask_ground, ask_shell, ask_check };

class PondGround final : public ITool {
public:
    PondGround(std::string id, GroundSetup setup) : id_(std::move(id)), setup_(setup) {
        int pin = kFixedPins;
        for (int c = 0; c < 2; ++c) {
            first_[c] = pin;
            pin += setup_.card_inputs[c] + setup_.card_outputs[c];
        }
        pins_ = pin;
    }
    const char* id_cstr() const noexcept override { return id_.c_str(); }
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
        case 2: return out("state", sizeof(GroundState*));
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
        for (GroundOrder order{}; ports.consume(ports.host, 1, &order, sizeof(order), &used);) {
            if (used != sizeof(order)) continue;
            obey(order);
            answered_ = std::max(answered_, order.ticket);
            changed_state = true;
        }
        for (GroundLevel level{}; ports.consume(ports.host, 3, &level, sizeof(level), &used);)
            if (used == sizeof(level) && std::isfinite(level.liters)) level_ = level.liters - (sent_ - level.drawn);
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
        if (have_model_) {
            publish_regions();
            for (ClockSample sample{}; ports.consume(ports.host, 0, &sample, sizeof(sample), &used);) {
                if (used != sizeof(sample) || !std::isfinite(sample.seconds)) continue;
                const double elapsed = have_clock_ ? std::max(0., sample.seconds - last_clock_) : 0.;
                last_clock_ = sample.seconds;
                have_clock_ = true;
                if (elapsed > 0. && step(std::min(elapsed, 1.))) changed_state = true;
            }
        } else for (ClockSample sample{}; ports.consume(ports.host, 0, &sample, sizeof(sample), &used);) {}
        if (changed_state || events_) publish_state();
    }

private:
    void obey(const GroundOrder& order) {
        auto& m = model_;
        switch (order.kind) {
        case GroundOrder::restore:
            if (order.model) {
                model_ = std::move(*order.model);
                delete order.model;
                have_model_ = true;
                received_[0].clear();
                received_[1].clear();
            }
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
    bool step_airlock(double dt, double& reservoir) {
        auto& t = model_;
        if (!(dt > 0.) || !t.aquarium) return false;
        auto& a = *t.aquarium;
        if (!a.installed || !a.stack) return false;
        auto& s = *a.stack;
        const auto opening = [&](int door) {
            return door >= 0 && std::size_t(door) < doors_.size() ? std::clamp(doors_[std::size_t(door)], 0., 1.) : 0.;
        };
        const auto before = std::array{s.tank_l, s.lock_l, s.extension};
        const double pi = std::numbers::pi, area = pi * s.aperture * s.aperture;
        const double lock_area = pi * s.radius * s.radius, capacity = 1000. * lock_area * s.height;
        const auto flow = [&](double source, double space, double head, double aperture, double fraction, double backing) {
            std::array<double,2> out{};
            t.laws[2].evaluate(std::array{source, std::max(0., space), std::max(0., head), aperture, dt, fraction, s.seal, backing}, out);
            return out[0];
        };
        const auto fill = flow(reservoir, capacity - s.lock_l, reservoir / (1000. * t.pond_area), area, opening(s.doors[0]), 1.);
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
            const auto lift = flow(std::min(excess, s.tank_l), capacity - s.lock_l, excess / (1000. * s.area()), area, bottom, s.grate);
            s.tank_l -= lift;
            s.lock_l += lift;
            s.extension += std::min(wanted, std::max(0., available + lift)) / stroke_l;
        }
        const auto down = flow(s.lock_l, s.capacity() - s.tank_l - 1000. * s.displacement(),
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
                const auto spill = head > 0. ? flow(s.lock_l, 1000. * side * side * side - cell.standing, head, side * side, lateral, 1.) :
                    -flow(cell.standing, capacity - s.lock_l, -head, side * side, lateral, 1.);
                cell.standing += spill;
                s.lock_l -= spill;
                if (spill != 0.) changed_.insert(seat);
            }
        }
        if (before == std::array{s.tank_l, s.lock_l, s.extension}) return false;
        airlock_ = true;
        return true;
    }

    // The shell's step, unchanged but for its inputs: the receivers' deliveries, the pond level, the walker's place.
    bool step(double elapsed) {
        auto& terrain = model_;
        auto& frame = terrain.geometry;
        if (!terrain.open && !terrain.cut && !terrain.spoil && terrain.frontier.empty()) return false;
        const auto water_dt = terrain.clocks[0].advance(elapsed);
        const auto soil_dt = terrain.clocks[1].advance(elapsed);
        if (water_dt == 0. && soil_dt == 0.) return false;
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
        const auto accept = [&](std::size_t i, double incoming) {
            auto& cell = terrain.cells[i];
            std::array<double,4> result{};
            terrain.laws[0].evaluate(std::array{cell.pore, cell.standing, cell.mass * terrain.porosity * volume,
                incoming, water_dt * 8., 0., (1. - cell.height) * volume}, result);
            if (cell.pore != result[0] || cell.standing != result[1]) changed.insert(i);
            cell.pore = result[0];
            cell.standing = result[1];
            return result[2] + result[3];
        };
        double reservoir = level_;
        const bool active_stack = terrain.aquarium && terrain.aquarium->installed && terrain.aquarium->stack;
        const bool chamber_changed = step_airlock(water_dt, reservoir);
        if (water_dt > 0. && terrain.spill_steps) {
            for (std::size_t x = 0; x < nx; ++x) for (std::size_t z = 0; z < nz; ++z) {
                if (!terrain.open || !water[0] || (active_stack && terrain.shell_damage < 1.)) continue;
                const auto i = terrain.index(x, ny - 1, z);
                const auto c = terrain.cell_center(i);
                const double dx = c[0] - terrain.center[0], dz = c[2] - terrain.center[2];
                if (dx * dx + dz * dz > terrain.intake_radius * terrain.intake_radius || !accessible(water, i)) continue;
                const auto inlet = TerrainGeometry::contains(water[0]->solid, i) ? .35 : 55.;
                const auto offered = std::min(reservoir, water_dt * inlet);
                if (offered > 0.) reservoir += accept(i, offered) - offered;
            }
            int steps{};
            const auto transfer = [&](std::size_t from, std::size_t to, bool downward) {
                if (steps >= terrain.spill_steps || !accessible(water, to)) return;
                auto& source = terrain.cells[from];
                if (!downward && source.standing <= terrain.cells[to].standing + 1e-6) return;
                const auto offered = std::min(source.standing, water_dt * (downward ? 55. : 18.));
                if (offered <= 1e-6) return;
                const auto accepted = offered - accept(to, offered);
                if (std::abs(accepted) > 1e-6) {
                    source.standing -= accepted;
                    changed.insert(from);
                    ++steps;
                }
            };
            std::vector<std::size_t> sources;
            for (const auto i : terrain.frontier)
                if (terrain.cells[i].standing > 1e-6 && accessible(water, i)) sources.push_back(i);
            // Include water just admitted through the liner in this solve.
            for (auto i : changed) if (!terrain.frontier.contains(i) && terrain.cells[i].standing > 1e-6) sources.push_back(i);
            std::ranges::sort(sources, order);
            for (std::size_t n = 0; n < sources.size() && steps < terrain.spill_steps; ++n) {
                const auto i = sources[terrain.water_cursor++ % sources.size()];
                for (int face = 0; face < 5; ++face) transfer(i, terrain.neighbor(i, face), face == 0);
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
            return chamber_changed || !changed.empty();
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

        const auto collapse = [&](std::size_t from, std::size_t to, bool vertical) {
            if (!accessible(soil, from) || !accessible(soil, to)) return false;
            const auto page = terrain.cells[from].region;
            if (!TerrainGeometry::contains(soil[page]->solid, from - terrain.regions[page].first)) return false;
            auto& donor = terrain.cells[from];
            auto& receiver = terrain.cells[to];
            if (receiver.mass >= 1. - 1e-6 || (vertical && receiver.mass > 1e-6) || donor.mass <= 1e-6) return false;
            const auto c = terrain.cell_center(to);
            const double dx = walker_.x - c[0], dy = walker_.y - c[1], dz = walker_.z - c[2];
            if (std::abs(dx) < side * .5 + setup_.walker_radius && std::abs(dz) < side * .5 + setup_.walker_radius &&
                dy > -side * .5 && dy < side * .5 + walker_.height) return false;
            std::array<double,3> result{};
            // The cap carries only this overhead face. Horizontal wet slumps and water exchange retain their ordinary
            // paths through the bay.
            const bool braced = vertical && terrain.supported(receiver.at);
            terrain.laws[1].evaluate(std::array{donor.mass, donor.pore, donor.mass * terrain.porosity * volume,
                receiver.mass, double(vertical && !braced), double(!braced), .70 - .32 * terrain.damage,
                (.52 + terrain.damage * .80) * soil_dt, .18}, result);
            if (result[0] <= 1e-6) return false;
            donor.height *= (donor.mass - result[0]) / donor.mass;
            donor.mass -= result[0];
            donor.pore = std::max(0., donor.pore - result[1]);
            receiver.mass += result[0];
            receiver.height += result[2];
            receiver.pore += result[1];
            receiver.standing += accept(to, 0.);
            changed.insert(from);
            changed.insert(to);
            terrain.regions[donor.region].dirty = true;
            terrain.regions[receiver.region].dirty = true;
            caved_ = true;
            events_ = true;
            return true;
        };
        // Visit exposed receivers instead of sweeping every untouched rock column.
        std::vector<std::size_t> sinks;
        for (auto i : terrain.frontier) if (terrain.cells[i].mass < 1. - 1e-6) sinks.push_back(i);
        std::ranges::sort(sinks, order);
        bool moved = false;
        for (std::size_t n = 0; n < sinks.size() && !moved; ++n) {
            const auto to = sinks[terrain.soil_cursor++ % sinks.size()];
            for (int face : {5, 1, 2, 3, 4}) if (collapse(terrain.neighbor(to, face), to, face == 5)) {
                moved = true;
                break;
            }
        }
        finish();
        save_elapsed_ += elapsed;
        return chamber_changed || !changed.empty();
    }

    void publish_state() {
        const auto& ports = *ports_;
        if (!ports.can_publish(ports.host, 2, 1)) return;
        auto state = std::make_unique<GroundState>();
        state->model = model_;
        state->changed.assign(changed_.begin(), changed_.end());
        state->visibility = visibility_;
        state->airlock = airlock_;
        state->caved = caved_;
        state->hatch_failed = hatch_failed_;
        if (save_elapsed_ >= 5.) { save_ = true; save_elapsed_ = 0.; }
        state->save_due = save_;
        state->answered = answered_;
        state->aquarium_check = aquarium_check_.first;
        state->aquarium_utilization = aquarium_check_.second;
        auto* pointer = state.get();
        if (!ports.publish(ports.host, 2, &pointer, sizeof(pointer))) return;
        state.release();
        changed_.clear();
        visibility_ = airlock_ = caved_ = hatch_failed_ = save_ = events_ = false;
        aquarium_check_ = {};
    }

    std::string id_;
    GroundSetup setup_;
    GroundModel model_;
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

ITool* make_pond_ground(std::string id, GroundSetup setup) { return new PondGround(std::move(id), setup); }

}
