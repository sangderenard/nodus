#pragma once
// A creature trainer's board for a network that learns by descent and not by a gradient: the coop's small graphs (chicken_ecology.py), whose young are their
// parent with one connection switched, bred on the trainer's own tries.
//
//   A heat is a few of the herd given the very same try: the same animal, the same goal, the same shove. The one that lacked the least has a child, and the
//   child takes the place of the one that lacked the most. Nothing is compared across tries that were not the same.
//   A child is its parent, now and then crossed with the heat's second, with a switch or two turned over and a few numbers moved.
//
// It asks the worker for what creature_trainer_in and _out ask, and has their cables: a carousel holds the one as it holds the other. Nothing walks a try back.
#include "house/creature_trainer.h"

namespace studio::machines {

struct CreatureBreederSettings {
    struct Genes { std::uint64_t from{}, many{}; std::uint32_t switches{}; };      // a stretch of the weights: numbers, or connections that are there or not
    CreatureTrainerSettings tries;
    std::vector<Genes> genes;
    std::uint32_t herd{32}, heat{4}, heats{8};                                  // how many live, how many run one try, and how many such may be out at once

    bool valid() const {
        std::uint64_t at = 0; bool sound = true, moves = false;
        for (const auto& g : genes) { sound = sound && g.from == at && g.many && g.switches < 2; at += g.many; moves = true; }
        return tries.valid() && sound && moves && at == tries.weights && heat >= 2 && heat <= 16 && heats && heats <= 16 && herd >= heat * 2 && herd <= 1024;
    }
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("HCBR"), 1)) return false;
        w(herd)(heat)(heats)(std::uint32_t(genes.size()));
        for (const auto& g : genes) w(g.from)(g.many)(g.switches);
        return w.ok && tries.serialize(out);
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t magic{}, version{}, count{};
        r(magic)(version)(herd)(heat)(heats)(count);
        if (!r.ok || magic != house::magic("HCBR") || version != 1 || !count || count > 256) return false;
        genes.assign(count, {});
        for (auto& g : genes) r(g.from)(g.many)(g.switches);
        return r.ok && tries.deserialize(in) && valid();
    }
};

class CreatureBreeder final : public ITool, CreatureTries {
public:
    const char* id_cstr() const noexcept override { return "creature_breeder"; }
    const char* name_cstr() const noexcept override { return "Tries, heats and descent"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override { begun_ = false; told_steps_ = -1.; }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out); }
    bool deserialize(InputArchive& in) override { return settings_.deserialize(in); }
    int32_t row_port_count() const override { return 5; }
    ToolRowPort row_port(int32_t pin) const override {
        constexpr const char* names[] = {"orders", "weights", "film", "told"};
        if (pin == 0) return {ToolPortKind::Argument, 0.f, .5f, "results", sizeof(std::uint64_t)};
        return pin < 0 || pin > 4 ? ToolRowPort{} : ToolRowPort{ToolPortKind::Return, 1.f, .2f * float(pin), names[pin - 1], sizeof(std::uint64_t)};
    }

    void execute_stack(ToolStackContext& ctx) override {
        if (!ctx.object || !ctx.row_ports || !settings_.valid()) { ctx.succeeded = false; return; }
        const auto& ports = *ctx.row_ports;
        found(ctx);
        nodus::link::WorkOutputs answer;
        if (answered(ports, 0, answer)) {
            const bool good = note(ctx, settings_.tries, answer);
            hear(ctx, answer.id >> 24, good);
            if (good) tell(ctx, settings_.tries, ports, 3, 4);
        }
        const auto& steps = one(ctx, "trainer_steps");
        if (told_steps_ != steps && ports.can_publish(ports.host, 2, 1) && send(ports, 2, tensor_of(field(ctx, "w", W()), {settings_.tries.weights}))) told_steps_ = steps;
        run(ctx);
    }

private:
    enum : int { waiting, out, back };                                          // where one of a heat is
    std::size_t W() const { return std::size_t(settings_.tries.weights); }
    std::size_t places() const { return std::size_t(settings_.heats) * settings_.heat; }
    std::span<double> genome(const ToolStackContext& ctx, std::size_t k) const { return field(ctx, "herd_weights", W() * settings_.herd).subspan(k * W(), W()); }
    static double normal(std::mt19937_64& dice) { return std::normal_distribution<double>()(dice); }
    static double unit(std::mt19937_64& dice) { return std::uniform_real_distribution<double>()(dice); }

    // The first of them: one as the network's file has it, and the others each a stranger to it.
    void found(const ToolStackContext& ctx) {
        auto& founded = one(ctx, "herd_founded");
        if (!begun_) { begun_ = true; for (double& x : field(ctx, "heat_at", places())) if (x == double(out)) x = double(waiting); }   // what a stopped host had on order is lost with it
        if (founded != 0.) return;
        const auto w = field(ctx, "w", W());
        for (std::size_t k = 0; k < settings_.herd; ++k) {
            std::mt19937_64 dice(std::uint64_t(one(ctx, "seed")) * 7919u + k);
            const auto to = genome(ctx, k);
            std::ranges::copy(w, to.begin());
            for (const auto& g : settings_.genes) if (g.switches) for (std::size_t i = std::size_t(g.from); i < g.from + g.many; ++i) to[i] = to[i] > .5 ? 1. : 0.;   // a connection is there or it is not
            if (!k) continue;
            for (const auto& g : settings_.genes) for (std::size_t i = std::size_t(g.from); i < g.from + g.many; ++i) {
                if (g.switches) { if (unit(dice) < .03) to[i] = 1. - to[i]; }
                else to[i] += .3 * normal(dice);
            }
        }
        std::ranges::fill(field(ctx, "herd_score", settings_.herd), 0.);
        std::ranges::fill(field(ctx, "heat_number", settings_.heats), 0.);
        founded = 1.;
    }

    // One of a heat has run. When all have, there is a birth.
    void hear(const ToolStackContext& ctx, std::uint64_t turn, bool good) {
        namespace t = creature_try;
        const auto number = double(turn / settings_.heat + 1);                   // heats are counted from one: nought is no heat
        const auto member = std::size_t(turn % settings_.heat);
        const auto numbers = field(ctx, "heat_number", settings_.heats);
        const auto lane = std::size_t(std::ranges::find(numbers, number) - numbers.begin());
        if (lane == settings_.heats) return;
        const auto at = field(ctx, "heat_at", places()).subspan(lane * settings_.heat, settings_.heat), lacked = field(ctx, "heat_lacked", places()).subspan(lane * settings_.heat, settings_.heat);
        const auto who = field(ctx, "heat_who", places()).subspan(lane * settings_.heat, settings_.heat);
        if (at[member] != double(out)) return;
        if (!good) { at[member] = double(waiting); return; }
        const auto told = field(ctx, "trainer_told", t::told);
        lacked[member] = told[t::ran] > .5 && std::isfinite(told[t::loss]) ? told[t::loss] : 1e9;
        at[member] = double(back);
        if (std::ranges::any_of(at, [](double x) { return x != double(back); })) return;
        numbers[lane] = 0.;
        std::vector<std::size_t> order(settings_.heat);
        std::iota(order.begin(), order.end(), std::size_t{});
        std::ranges::stable_sort(order, {}, [&](std::size_t k) { return lacked[k]; });
        if (!(lacked[order.front()] < lacked[order.back()])) return;            // nothing to choose between them
        const auto first = std::size_t(who[order[0]]), second = std::size_t(who[order[1]]), last = std::size_t(who[order.back()]);
        const auto score = field(ctx, "herd_score", settings_.herd);
        for (std::size_t k = 0; k < order.size(); ++k) score[std::size_t(who[order[k]])] = .8 * score[std::size_t(who[order[k]])] + .2 * (1. - double(k) / double(order.size() - 1));
        bear(ctx, std::uint64_t(number), genome(ctx, first), genome(ctx, second), genome(ctx, last));
        score[last] = .5 * score[first];                                        // it has yet to show what it is worth
        std::ranges::copy(genome(ctx, std::size_t(std::ranges::max_element(score) - score.begin())), field(ctx, "w", W()).begin());
        one(ctx, "trainer_steps") += 1.;
    }

    void bear(const ToolStackContext& ctx, std::uint64_t number, std::span<const double> parent, std::span<const double> other, std::span<double> child) const {
        std::mt19937_64 dice(std::uint64_t(one(ctx, "seed")) * 104729u + number);
        const bool crossed = unit(dice) < .25;
        for (std::size_t i = 0; i < child.size(); ++i) child[i] = crossed && dice() % 2 ? other[i] : parent[i];
        const double change = std::clamp(one(ctx, "change"), 0., 1.);
        std::uint64_t switches = 0;
        for (const auto& g : settings_.genes) switches += g.switches ? g.many : 0;
        for (int k = 0, flips = change > 0. && switches ? 1 + int(dice() % 2) : 0; k < flips; ++k) {
            auto nth = dice() % switches;
            for (const auto& g : settings_.genes) if (g.switches) { if (nth < g.many) { child[std::size_t(g.from + nth)] = 1. - child[std::size_t(g.from + nth)]; break; } nth -= g.many; }
        }
        for (const auto& g : settings_.genes) if (!g.switches) for (std::size_t i = std::size_t(g.from); i < g.from + g.many; ++i) if (unit(dice) < .1) child[i] += change * normal(dice);
    }

    void run(const ToolStackContext& ctx) {
        const auto& ports = *ctx.row_ports;
        if (one(ctx, "training") < .5 || one(ctx, "trainer_refused") >= 8.) return;
        const auto numbers = field(ctx, "heat_number", settings_.heats), at = field(ctx, "heat_at", places()), who = field(ctx, "heat_who", places());
        const auto state = std::size_t(settings_.tries.state);
        const auto beds = field(ctx, "heat_beds", settings_.heats * state), lessons = field(ctx, "heat_lesson", settings_.heats * std::size_t(4));
        const auto hands = std::size_t(std::clamp(one(ctx, "hands"), 0., 256.));
        std::size_t away = 0;
        for (std::size_t k = 0; k < places(); ++k) away += numbers[k / settings_.heat] > 0. && at[k] == double(out);
        for (std::size_t lane = 0; lane < settings_.heats && away < hands; ++lane) {
            const auto mine = lane * settings_.heat;
            if (numbers[lane] == 0.) {
                auto& dealt = one(ctx, "trainer_dealt");
                std::vector<std::size_t> idle(settings_.herd);
                std::iota(idle.begin(), idle.end(), std::size_t{});
                for (std::size_t other = 0; other < settings_.heats; ++other) if (numbers[other] > 0.) for (std::size_t k = 0; k < settings_.heat; ++k) std::erase(idle, std::size_t(who[other * settings_.heat + k]));
                if (idle.size() < settings_.heat) return;                       // no one runs in two heats at once
                const auto l = lesson(ctx, settings_.tries, std::uint64_t(dealt));
                std::mt19937_64 dice(std::uint64_t(one(ctx, "seed")) * 6700417u + std::uint64_t(dealt));
                std::ranges::shuffle(idle, dice);
                for (std::size_t k = 0; k < settings_.heat; ++k) { who[mine + k] = double(idle[k]); at[mine + k] = double(waiting); }
                std::ranges::copy(l.bed, beds.subspan(lane * state, state).begin());   // kept: a fall that ends meanwhile may take its place among the beds
                const double kept[4] = {double(l.who), double(l.goal), l.seed, double(l.lain)};
                std::ranges::copy(kept, lessons.subspan(lane * 4, 4).begin());
                dealt += 1.;
                numbers[lane] = dealt;
            }
            for (std::size_t k = 0; k < settings_.heat && away < hands; ++k) {
                if (at[mine + k] != double(waiting)) continue;
                if (!ports.can_publish(ports.host, 1, 1)) return;
                const auto bed = beds.subspan(lane * state, state);
                const auto was = lessons.subspan(lane * 4, 4);
                const Lesson l{std::uint64_t(was[0]), std::int32_t(was[1]), was[2], {bed.begin(), bed.end()}, was[3] > .5};
                if (!order(ports, 1, settings_.tries, std::uint64_t(numbers[lane] - 1.) * settings_.heat + k, genome(ctx, std::size_t(who[mine + k])), l, -1.)) return;
                at[mine + k] = double(out);
                ++away;
            }
        }
    }

    CreatureBreederSettings settings_;
    double told_steps_{-1.};
    bool begun_{};
};

}  // namespace studio::machines
