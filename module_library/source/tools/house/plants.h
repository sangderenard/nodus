#pragma once
// Plants as an object table: each lane of the table's object is one segment of a plant (a stem and the leaf at its end), and the
// law between these two rows (engine_toy plant_law.py, compiled by Turing) advances every lane: growth at the tips, sap, withering,
// wounds. plant_in gathers what a segment meets (its parent's stem and sap, the light and warmth, the plant's store, what was bitten
// or cut); plant_out keeps the result, adds up each plant's store, and poses the bodies.
//
// A plant lives from one of two things. By its own leaves: its store is what they made less what growing cost, and its soil
// holds rain. Or from a stock another table counts (the coop's food chain): then its stems and leaves follow that weight, so what
// an insect ate is missing from its leaves, and the plant stands where its agent stands.
#include "heavens_ephemeris.h"
#include "pose_change.h"
#include "row_settings.h"
#include "tool_api.h"
#include "walk_signals.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <numbers>
#include <span>
#include <stdexcept>
#include <vector>

namespace studio::machines {

// A bite out of a segment's leaf (the share eaten) and harm to its stem (1 severs it), for the port "harm".
struct PlantHarm { std::int32_t plant{}, segment{}; double bite{}, cut{}; };

struct PlantSettings {
    static constexpr std::size_t lanes = 16;            // the law's compiled batch
    static constexpr std::array<const char*, 5> state{"stem", "leaf", "harm", "sap", "income"};
    struct Segment {
        std::int32_t parent{-1};                        // within its plant; -1: from the root
        std::int32_t stem_pose{}, leaf_pose{};          // 0: no such body
        std::int32_t reserved{};
        std::array<double, 3> base{}, tip{}, droop{};   // as modelled; droop: the level axis a dry leaf hangs about
        double vigor{1.}, stem{}, leaf{};               // how it does beside others; how grown it starts
    };
    struct Plant { std::uint64_t first{}, count{}; std::int64_t agent{-1}; };   // agent: its row of the stock's world
    double interval{.5};             // seconds between two steps
    double days_per_second{.01};     // days of growth in a second
    double shade{};                  // the share of the light that something over them takes
    double tended{};                 // the soil water a gardener never lets it fall under, 0 to 1
    // When the plants follow a stock: numbers in the world, kg of a grown plant and of the least that lives, the origin the
    // agents' places are measured from, how far under it the bodies are modelled, and past yard_z the yard's drop.
    std::uint64_t world{};
    double grown{}, least{}, buried{}, yard_z{}, yard_drop{};
    std::array<double, 3> origin{};
    std::vector<Plant> plants;
    std::vector<Segment> segments;
    // As they were when saved (empty: as they start): the four values of each segment, each plant's store and soil water.
    std::vector<double> kept, store, water;

    std::size_t size() const { return (segments.size() + lanes - 1) / lanes * lanes; }
    bool valid() const {
        if (plants.empty() || segments.empty() || !(interval > 0.) || !(days_per_second > 0.) || (world && !(grown > least && least > 0.))) return false;
        std::size_t at = 0;
        for (const auto& p : plants) {
            if (p.first != at || !p.count || (world && (p.agent < 0 || std::uint64_t(p.agent + 1) * 7 > world))) return false;
            for (std::size_t k = 0; k < p.count; ++k) if (at + k >= segments.size() || segments[at + k].parent >= std::int32_t(k)) return false;
            at += std::size_t(p.count);
        }
        return at == segments.size() && (kept.empty() || (kept.size() == 4 * segments.size() && store.size() == plants.size() && water.size() == plants.size()));
    }
    template <class Archive> bool pass(Archive& a) {
        a(interval)(days_per_second)(shade)(tended)(world)(grown)(least)(buried)(yard_z)(yard_drop);
        for (auto& v : origin) a(v);
        return a(plants)(segments)(kept)(store)(water).ok;
    }
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        auto copy = *this;
        return house::open_settings(w, house::magic("HPLT"), 1) && copy.pass(w);
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        return house::open_settings(r, house::magic("HPLT"), 1) && pass(r) && valid();
    }
    // The table's object: what the law reads and writes, and what the two rows keep between ticks.
    std::string fields() const {
        const auto n = std::to_string(size());
        std::string text;
        for (const char* name : {"stem", "leaf", "harm", "sap", "parent_stem", "parent_sap", "store", "bite", "cut", "vigor",
                                 "stem_next", "leaf_next", "harm_next", "sap_next", "income"})
            text += "field " + std::string(name) + " float64 " + n + "\n";
        for (const char* name : {"dt", "light", "warmth"}) text += "field " + std::string(name) + " float64 " + std::to_string(lanes) + "\n";
        for (const char* name : {"plant_store", "plant_water"}) text += "field " + std::string(name) + " float64 " + std::to_string(plants.size()) + "\n";
        for (const char* name : {"plant_x", "plant_z", "plant_turn", "plant_alive"})
            text += "field " + std::string(name) + " float64 " + std::to_string(plants.size()) + "\n";
        for (const char* name : {"plant_cycle", "plant_started", "plant_elapsed"}) text += "field " + std::string(name) + " float64 1\n";
        return text;
    }
};

template <bool Input> class PlantRow final : public ITool {
public:
    const char* id_cstr() const noexcept override { return Input ? "plant_in" : "plant_out"; }
    const char* name_cstr() const noexcept override { return Input ? "Weather, stock and harm" : "Plant bodies"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override {
        if constexpr (Input) return settings_.serialize(out);
        auto now = settings_;
        if (!now_.empty()) { now.kept = now_; now.store = store_; now.water = water_; }
        return now.serialize(out);
    }
    bool deserialize(InputArchive& in) override { shown_.clear(); now_.clear(); return settings_.deserialize(in); }
    int32_t row_port_count() const override { return Input ? 3 : 2; }
    ToolRowPort row_port(int32_t pin) const override {
        if constexpr (Input) {
            if (pin == 0) return {ToolPortKind::Argument, 0.f, .25f, "environment", sizeof(EnvironmentReading)};
            if (pin == 1) return {ToolPortKind::Argument, 0.f, .5f, "world", sizeof(std::uint64_t)};
            return {ToolPortKind::Argument, 0.f, .75f, "harm", sizeof(PlantHarm)};
        }
        if (pin == 0) return {ToolPortKind::Return, 1.f, .35f, "plant poses", sizeof(WalkEdit)};
        return {ToolPortKind::Return, 1.f, .65f, "segments", sizeof(std::uint64_t)};      // stem, leaf, harm and sap of each, [4, n] f64
    }
    void execute_stack(ToolStackContext& ctx) override {
        if (!ctx.object || !ctx.row_ports || !settings_.valid()) { ctx.succeeded = false; return; }
        object_ = ctx.object;
        if constexpr (Input) gather(ctx, *ctx.row_ports); else show(*ctx.row_ports);
    }

private:
    std::span<double> field(const char* name, std::size_t length) const {
        std::uint64_t count{};
        const char* storage{};
        auto* data = object_->field(object_->host, name, &count, &storage);
        if (!data || count != length || !storage || std::strcmp(storage, "float64")) throw std::runtime_error(name);
        return {static_cast<double*>(data), length};
    }

    void gather(ToolStackContext& ctx, const ToolRowPortAccess& ports) {
        const auto n = settings_.size(), count = settings_.segments.size(), plants = settings_.plants.size();
        auto& cycle = field("plant_cycle", 1)[0];
        cycle = 0.;
        std::size_t size{};
        for (EnvironmentReading now; ports.consume(ports.host, 0, &now, sizeof(now), &size);)
            if (size == sizeof(now) && std::isfinite(now.sky.sun_elevation_deg) && std::isfinite(now.sky.rain_mm_h)) {
                light_ = std::clamp((now.sky.sun_elevation_deg + 4.) / 34., 0., 1.) * (1. - .7 * std::clamp(now.sky.cloud_cover, 0., 1.));
                rain_ = std::max(0., now.sky.rain_mm_h);
            }
        for (std::uint64_t tensor{}; ports.consume(ports.host, 1, &tensor, sizeof(tensor), &size);) {
            NodusTensorDesc desc{};
            std::vector<double> world(std::size_t(settings_.world));
            const auto bytes = std::int64_t(world.size() * sizeof(double));
            if (size == sizeof(tensor) && tensor && bytes && nodus_tensor_describe(tensor, &desc) == NODUS_OK && desc.dtype == NODUS_DTYPE_F64 &&
                std::int64_t(desc.total_bytes) == bytes && nodus_tensor_read(tensor, 0, world.data(), bytes) == bytes) world_ = std::move(world);
            if (tensor) nodus_tensor_destroy(tensor);
        }
        const auto bite = field("bite", n), cut = field("cut", n);
        for (PlantHarm harm; ports.consume(ports.host, 2, &harm, sizeof(harm), &size);)
            if (size == sizeof(harm) && harm.plant >= 0 && std::size_t(harm.plant) < plants && harm.segment >= 0 &&
                std::size_t(harm.segment) < settings_.plants[std::size_t(harm.plant)].count) {
                const auto at = std::size_t(settings_.plants[std::size_t(harm.plant)].first) + std::size_t(harm.segment);
                bite[at] = std::clamp(bite[at] + harm.bite, 0., 1.);
                cut[at] = std::clamp(cut[at] + harm.cut, 0., 1.);
            }
        if (field("plant_started", 1)[0] == 0.) { cycle = 1.; return; }      // plant_out lays the first state down
        auto& elapsed = field("plant_elapsed", 1)[0];
        if (std::isfinite(ctx.dt) && ctx.dt > 0.) elapsed = std::min(settings_.interval, elapsed + ctx.dt);
        if (elapsed < settings_.interval || (settings_.world && world_.empty())) return;

        const auto stem = field("stem", n), leaf = field("leaf", n), harm = field("harm", n), sap = field("sap", n);
        const auto over = field("parent_stem", n), from = field("parent_sap", n), store = field("store", n);
        const auto water = field("plant_water", plants), pool = field("plant_store", plants);
        const auto x = field("plant_x", plants), z = field("plant_z", plants), turn = field("plant_turn", plants), alive = field("plant_alive", plants);
        const double days = elapsed * settings_.days_per_second;
        std::ranges::fill(field("dt", settings_.lanes), days);
        std::ranges::fill(field("light", settings_.lanes), light_ * (1. - settings_.shade));
        std::ranges::fill(field("warmth", settings_.lanes), 1.);
        for (std::size_t p = 0; p < plants; ++p) {
            const auto& plant = settings_.plants[p];
            const auto first = std::size_t(plant.first), end = first + std::size_t(plant.count);
            double share{};
            if (settings_.world) {
                const std::span<const double, 7> row{world_.data() + 7 * plant.agent, 7};
                const bool lives = row[2] >= settings_.least;
                if (!lives || alive[p] == 0.)        // gone, or a new one in its place: it starts from a sprout
                    for (auto k = first; k < end; ++k) {
                        stem[k] = leaf[k] = lives && settings_.segments[k].parent < 0 ? .25 : 0.;
                        harm[k] = 0.;
                        sap[k] = lives ? 1. : 0.;
                    }
                alive[p] = lives;
                x[p] = row[0]; z[p] = row[1]; turn[p] = row[5];
                water[p] = lives ? 1. : 0.;
                double held{}, leaves{};
                for (auto k = first; k < end; ++k) { held += stem_cost * stem[k] + leaf_cost * leaf[k]; leaves += leaf_cost * leaf[k]; }
                const double wanted = std::min(1., row[2] / settings_.grown) * double(plant.count);
                share = lives ? std::clamp(wanted - held, 0., 1.) : 0.;
                if (const double eaten = held - wanted - .02 * double(plant.count); eaten > 0. && leaves > 1e-6)
                    for (auto k = first; k < end; ++k) bite[k] = std::max(bite[k], std::min(.9, eaten / leaves));
            } else {
                alive[p] = 1.;
                double grown{};
                for (auto k = first; k < end; ++k) grown += stem[k];
                const double most = 1. + .15 * grown;
                pool[p] = std::clamp(pool[p], 0., most);
                share = pool[p] / most;
                // The root's soil: 40 mm of rain fills it, a day of growing takes a tenth of it.
                water[p] = std::clamp(water[p] + rain_ * elapsed / 3600. / 40. - .1 * days, settings_.tended, 1.);
            }
            for (auto k = first; k < end; ++k) {
                const auto parent = settings_.segments[k].parent;
                over[k] = parent < 0 ? 1. : stem[first + std::size_t(parent)];
                from[k] = parent < 0 ? std::min(1., water[p] / .3) : sap[first + std::size_t(parent)];
                store[k] = share;
            }
        }
        for (auto k = count; k < n; ++k) over[k] = from[k] = store[k] = 0.;
        elapsed = 0.;
        cycle = 1.;
    }

    void show(const ToolRowPortAccess& ports) {
        const auto n = settings_.size(), count = settings_.segments.size(), plants = settings_.plants.size();
        const auto stem = field("stem", n), leaf = field("leaf", n), harm = field("harm", n), sap = field("sap", n);
        const auto water = field("plant_water", plants), pool = field("plant_store", plants);
        const std::array state{stem, leaf, harm, sap};
        auto& started = field("plant_started", 1)[0];
        if (started == 0.) {
            const auto vigor = field("vigor", n);
            for (std::size_t k = 0; k < count; ++k) {
                const auto& s = settings_.segments[k];
                vigor[k] = s.vigor;
                if (settings_.kept.empty()) { stem[k] = s.stem; leaf[k] = s.leaf; sap[k] = 1.; }
                else for (std::size_t c = 0; c < 4; ++c) state[c][k] = settings_.kept[c * count + k];
            }
            for (std::size_t p = 0; p < plants; ++p) {
                pool[p] = settings_.kept.empty() ? .5 : settings_.store[p];
                water[p] = settings_.kept.empty() ? .8 : settings_.water[p];
            }
            started = 1.;
        } else if (field("plant_cycle", 1)[0] != 0.) {
            const std::array next{field("stem_next", n), field("leaf_next", n), field("harm_next", n), field("sap_next", n)};
            const auto income = field("income", n);
            for (std::size_t c = 0; c < 4; ++c) for (std::size_t k = 0; k < count; ++k)
                state[c][k] = std::isfinite(next[c][k]) ? std::clamp(next[c][k], 0., 1.) : 0.;
            for (std::size_t p = 0; p < plants && !settings_.world; ++p)
                for (std::size_t k = 0; k < settings_.plants[p].count; ++k) pool[p] += income[std::size_t(settings_.plants[p].first) + k];
            std::ranges::fill(field("bite", n), 0.);
            std::ranges::fill(field("cut", n), 0.);
            tell(ports, state, count);
        } else if (next_ >= 2 * count) return;     // nothing new, and all shown
        if (field("plant_cycle", 1)[0] != 0.) {
            now_.resize(4 * count);
            for (std::size_t c = 0; c < 4; ++c) std::copy_n(state[c].begin(), count, now_.begin() + std::ptrdiff_t(c * count));
            store_.assign(pool.begin(), pool.end());
            water_.assign(water.begin(), water.end());
            next_ = 0;
        }
        pose(ports, stem, leaf, harm, sap);
    }

    void tell(const ToolRowPortAccess& ports, const auto& state, std::size_t count) {
        if (!ports.can_publish(ports.host, 1, 1)) return;
        const std::array<std::uint64_t, 2> shape{4, count};
        const auto tensor = nodus_tensor_create(NODUS_DTYPE_F64, 2, shape.data());
        if (!tensor) return;
        const auto bytes = std::int64_t(count * sizeof(double));
        bool ok = true;
        for (std::size_t c = 0; c < 4; ++c) ok = ok && nodus_tensor_write(tensor, std::int64_t(c) * bytes, state[c].data(), bytes) == bytes;
        if (!ok || !ports.publish(ports.host, 1, &tensor, sizeof(tensor))) nodus_tensor_destroy(tensor);
    }

    // The bodies that changed enough to see, from where the last tick stopped.
    void pose(const ToolRowPortAccess& ports, std::span<const double> stem, std::span<const double> leaf, std::span<const double> harm,
              std::span<const double> sap) {
        const auto count = settings_.segments.size(), plants = settings_.plants.size();
        const auto x = field("plant_x", plants), z = field("plant_z", plants), turn = field("plant_turn", plants), alive = field("plant_alive", plants);
        shown_.resize(2 * count, Shown{-1., 0., 0., 0.});
        std::size_t p = 0;
        for (; next_ < 2 * count; ++next_) {
            const auto k = next_ / 2;
            const bool blade = next_ % 2;
            while (k >= std::size_t(settings_.plants[p].first + settings_.plants[p].count)) ++p;
            const auto& s = settings_.segments[k];
            const auto index = blade ? s.leaf_pose : s.stem_pose;
            if (index <= 0) continue;
            const double grown = std::clamp(stem[k], 0., 1.);
            Shown now{blade ? std::sqrt(std::clamp(leaf[k], 0., 1.)) : grown, blade ? 1.15 * (1. - sap[k]) + .35 * harm[k] : 0., blade ? grown : 0.,
                      settings_.world ? x[p] + 64. * z[p] + 4096. * turn[p] : 0.};
            if (grown < .03 || now.size < .03 || alive[p] == 0.) now = {0., 0., 0., 0.};
            auto& last = shown_[next_];
            if (std::abs(now.size - last.size) < .006 && std::abs(now.hang - last.hang) < .015 && std::abs(now.reach - last.reach) < .006 &&
                now.place == last.place && last.size >= 0.) continue;
            if (!ports.can_publish(ports.host, 0, 1)) return;
            WalkEdit edit{WalkEdit::pose, index, 0, {}};
            const auto matrix = body(s, now, blade, p, x, z, turn);
            std::ranges::copy(matrix, edit.values.begin());
            if (!ports.publish(ports.host, 0, &edit, sizeof(edit))) return;
            last = now;
        }
    }
    struct Shown { double size{}, hang{}, reach{}, place{}; };

    std::array<float, 16> body(const PlantSettings::Segment& s, const Shown& now, bool blade, std::size_t p, std::span<const double> x,
                               std::span<const double> z, std::span<const double> turn) const {
        // As big as it has grown, from its foot; a leaf hangs from its stem's end, wherever that has come to.
        const auto& foot = blade ? s.tip : s.base;
        std::array<double, 3> at = foot;
        if (blade) for (int i = 0; i < 3; ++i) at[std::size_t(i)] = s.base[std::size_t(i)] + now.reach * (s.tip[std::size_t(i)] - s.base[std::size_t(i)]);
        const auto size = float(std::max(now.size, .0005));
        std::array<float, 16> grow{};
        grow[0] = grow[5] = grow[10] = size;
        grow[15] = 1.f;
        for (std::size_t i = 0; i < 3; ++i) grow[12 + i] = float(foot[i]) * (1.f - size);
        auto m = pose_product(pose_rigid(s.droop, now.hang, foot, at), grow);
        if (!settings_.world || now.size == 0.) return m;
        const auto& o = settings_.origin;
        const std::array<double, 3> model{o[0], o[1] - settings_.buried, o[2]},
            stands{o[0] + x[p], o[1] - (z[p] > settings_.yard_z ? settings_.yard_drop : 0.), o[2] + z[p]};
        return pose_product(pose_rigid({0., 1., 0.}, turn[p], model, stands), m);
    }

    static constexpr double stem_cost = .35, leaf_cost = .65;      // plant_law.py's STEM_COST and LEAF_COST
    PlantSettings settings_;
    const ToolTableObject* object_ = nullptr;
    double light_{.6}, rain_{};                                    // until the heavens speak
    std::vector<double> world_, now_, store_, water_;
    std::vector<Shown> shown_;
    std::size_t next_ = 0;
};

}  // namespace studio::machines
