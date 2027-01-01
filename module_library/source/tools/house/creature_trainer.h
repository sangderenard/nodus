#pragma once
// The creature trainer's board: two wire rows with the compiled Adam chip between them, as the flock's rows surround its controller.
//
//   creature_trainer_in    takes one finished try from a law worker (nodus.law.worker) and puts its gradient where Adam reads it
//   flow_if trainer_step   only when there is something to learn from
//   <the Adam chip>        w, g, m, v, rate, most, one, two -> w_after, m_after, v_after, size
//   creature_trainer_out   keeps what Adam said, sends the weights and the try's film on, and keeps `hands` tries on order
//
// An order is the whole of a try (engine_toy/creature/trainer/herd/try_law.cpp): the weights as they are now, an animal, a goal and a
// seed. The worker keeps nothing and nothing here waits for it. The program number names the network's own law, so another network is
// another program. Every number the trainer has is a field of the board: a canvas saved is a trainer saved.
#include "nodus_work_records.h"
#include "row_settings.h"
#include "tool_api.h"
#include "value_types.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <numeric>
#include <random>
#include <span>
#include <stdexcept>
#include <vector>

namespace studio::machines {

// Places in what a try is answered with: trainer/herd/try_law.h says the same.
namespace creature_try {
constexpr std::size_t told = 32, ask = 6;
enum : std::size_t { learned, ran, loss, mark, went, up, high, hurt, largest, length, held, ticks, seconds, identity, frames, lacks = 16 };
enum : std::uint64_t { at_gradient = 1, at_told, at_last, at_film };   // the addresses an order asks its answers under
}

struct CreatureTrainerSettings {
    std::uint64_t program{}, weights{}, state{}, frames{}, wide{}, animals{}, goals{5}, beds{24};
    std::uint32_t order_of_goals{0x32104};   // the goals in their turn, a hexadecimal place each, the first lowest: an example, a fall, lying down, getting up, walking
    std::int32_t fall{0}, rise{2};            // a fall's end is where getting up begins
    double cap{30.}, most_ticks{};            // the most one tick may hand the one before it; the longest a try may be (0: the whole action)

    bool valid() const {
        return program && weights && state && frames && wide && animals && goals && goals <= 8 && beds && fall >= 0 && rise >= 0 && std::isfinite(cap) && cap >= 0. && std::isfinite(most_ticks) && most_ticks >= 0.;
    }
    std::int32_t goal(std::uint64_t turn) const { return std::int32_t(order_of_goals >> (4 * (turn % goals)) & 15u); }
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("HCRT"), 1)) return false;
        w(program)(weights)(state)(frames)(wide)(animals)(goals)(beds)(order_of_goals)(fall)(rise)(cap)(most_ticks);
        return w.ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t magic{}, version{};
        r(magic)(version);
        if (!r.ok || magic != house::magic("HCRT") || version != 1) return false;
        r(program)(weights)(state)(frames)(wide)(animals)(goals)(beds)(order_of_goals)(fall)(rise)(cap)(most_ticks);
        return r.ok && valid();
    }
};

template<bool Input> class CreatureTrainerWire final : public ITool {
public:
    const char* id_cstr() const noexcept override { return Input ? "creature_trainer_in" : "creature_trainer_out"; }
    const char* name_cstr() const noexcept override { return Input ? "Finished tries" : "Tries on order, weights and films"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override { sent_ = 0; begun_ = false; }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out); }
    bool deserialize(InputArchive& in) override { return settings_.deserialize(in); }
    int32_t row_port_count() const override { return Input ? 1 : 4; }
    ToolRowPort row_port(int32_t pin) const override {
        if constexpr (Input) return pin ? ToolRowPort{} : ToolRowPort{ToolPortKind::Argument, 0.f, .5f, "results", sizeof(std::uint64_t)};
        constexpr const char* names[] = {"orders", "weights", "film", "told"};
        return pin < 0 || pin > 3 ? ToolRowPort{} : ToolRowPort{ToolPortKind::Return, 1.f, .2f * float(pin + 1), names[pin], sizeof(std::uint64_t)};
    }

    void execute_stack(ToolStackContext& ctx) override {
        if (!ctx.object || !ctx.row_ports || !settings_.valid()) { ctx.succeeded = false; return; }
        if constexpr (Input) take(ctx); else give(ctx);
    }

private:
    static std::span<double> field(const ToolStackContext& ctx, const char* name, std::size_t length) {
        std::uint64_t count{}; const char* storage{};
        auto* data = ctx.object->field(ctx.object->host, name, &count, &storage);
        if (!data || count != length || !storage || std::strcmp(storage, "float64")) throw std::runtime_error(name);
        return {static_cast<double*>(data), length};
    }
    static double& one(const ToolStackContext& ctx, const char* name) { return field(ctx, name, 1)[0]; }
    std::size_t bed_numbers() const { return std::size_t(settings_.animals * settings_.beds * settings_.state); }

    void take(const ToolStackContext& ctx) {
        namespace t = creature_try;
        const auto& ports = *ctx.row_ports;
        auto& step = one(ctx, "trainer_step");
        auto& news = one(ctx, "trainer_news");
        step = 0.;
        if (news != 0.) return;                                 // the last one has not gone out yet
        std::uint64_t tensor{}; std::size_t got{};
        if (!ports.consume(ports.host, 0, &tensor, sizeof(tensor), &got) || got != sizeof(tensor) || !tensor) return;
        NodusTensorDesc desc{};
        std::vector<std::uint8_t> bytes;
        if (nodus_tensor_describe(tensor, &desc) == NODUS_OK && desc.dtype == NODUS_DTYPE_U8) {
            bytes.resize(std::size_t(desc.total_bytes));
            if (nodus_tensor_read(tensor, 0, bytes.data(), std::int64_t(bytes.size())) != std::int64_t(bytes.size())) bytes.clear();
        }
        nodus_tensor_destroy(tensor);
        nodus::link::WorkOutputs answer;
        if (bytes.empty() || !nodus::link::decode_outputs(bytes, answer)) return;
        one(ctx, "trainer_answers") += 1.;                      // an order is no longer out, whatever came of it
        const auto read = [&](std::uint64_t at, std::span<double> to) {
            for (const auto& [address, state] : answer.state)
                if (address == at && state.size() == to.size_bytes()) { std::memcpy(to.data(), state.data(), state.size()); return true; }
            return false;
        };
        auto& refused = one(ctx, "trainer_refused");
        const auto told = field(ctx, "trainer_told", t::told);
        std::vector<double> said(t::told);
        if (answer.status || !read(t::at_told, said)) { refused += 1.; return; }
        refused = 0.;
        std::ranges::copy(said, told.begin());
        // Which animal, which goal and which try it was travel in the order's own number.
        const std::uint64_t who = answer.id & 0xffff, goal = answer.id >> 16 & 0xff;
        if (who >= settings_.animals || goal >= settings_.goals) return;
        const auto was = field(ctx, "trainer_was", 3);
        was[0] = double(who); was[1] = double(goal); was[2] = double(answer.id >> 24);
        read(t::at_film, field(ctx, "trainer_film", std::size_t(settings_.frames * settings_.wide)));
        if (std::int32_t(goal) == settings_.fall && told[t::ran] > .5 && told[t::high] < .6) {
            const auto count = field(ctx, "trainer_bed_count", std::size_t(settings_.animals));
            const auto slot = std::size_t(count[who]) % std::size_t(settings_.beds);
            if (read(t::at_last, field(ctx, "trainer_beds", bed_numbers()).subspan((std::size_t(who * settings_.beds) + slot) * std::size_t(settings_.state), std::size_t(settings_.state)))) count[who] += 1.;
        }
        const auto gradient = field(ctx, "g", std::size_t(settings_.weights));
        if (told[t::learned] > .5 && read(t::at_gradient, gradient) && std::ranges::all_of(gradient, [](double x) { return std::isfinite(x); })) {
            const double next = one(ctx, "trainer_steps") + 1.;
            one(ctx, "one") = std::pow(.9, next);
            one(ctx, "two") = std::pow(.999, next);
            step = 1.;
        }
        news = 1.;
    }

    static std::uint64_t tensor_of(std::span<const double> values, std::initializer_list<std::uint64_t> shape) {
        const auto made = nodus_tensor_create(NODUS_DTYPE_F64, std::int32_t(shape.size()), shape.begin());
        if (made && nodus_tensor_write(made, 0, values.data(), std::int64_t(values.size_bytes())) != std::int64_t(values.size_bytes())) { nodus_tensor_destroy(made); return 0; }
        return made;
    }
    static bool send(const ToolRowPortAccess& ports, int pin, std::uint64_t tensor) {
        if (tensor && ports.publish(ports.host, pin, &tensor, sizeof(tensor))) return true;
        if (tensor) nodus_tensor_destroy(tensor);
        return false;
    }
    static nodus::link::TensorBytes bytes_of(std::span<const double> values) {
        nodus::link::TensorBytes b;
        b.dtype = NODUS_DTYPE_F64;
        b.shape = {std::uint64_t(values.size())};
        b.bytes.resize(values.size_bytes());
        std::memcpy(b.bytes.data(), values.data(), values.size_bytes());
        return b;
    }

    void give(const ToolStackContext& ctx) {
        namespace t = creature_try;
        const auto& ports = *ctx.row_ports;
        const auto W = std::size_t(settings_.weights);
        const auto w = field(ctx, "w", W);
        auto& steps = one(ctx, "trainer_steps");
        auto& news = one(ctx, "trainer_news");
        auto& step = one(ctx, "trainer_step");
        if (step != 0.) {
            const auto after = field(ctx, "w_after", W);
            if (std::ranges::all_of(after, [](double x) { return std::isfinite(x); })) {
                std::ranges::copy(after, w.begin());
                std::ranges::copy(field(ctx, "m_after", W), field(ctx, "m", W).begin());
                std::ranges::copy(field(ctx, "v_after", W), field(ctx, "v", W).begin());
                steps += 1.;
            }
            step = 0.;
        }
        if (news != 0.) {
            // Whoever draws or reads along hears of a try once. One with its cable full misses it; nobody here waits for them.
            const auto told = field(ctx, "trainer_told", t::told);
            const auto was = field(ctx, "trainer_was", 3);
            if (ports.can_publish(ports.host, 2, 1) && ports.can_publish(ports.host, 3, 1)) {
                std::vector<double> line(was.begin(), was.end());
                line.push_back(steps);
                line.insert(line.end(), told.begin(), told.end());
                if (send(ports, 2, tensor_of(field(ctx, "trainer_film", std::size_t(settings_.frames * settings_.wide)), {settings_.frames, settings_.wide})))
                    send(ports, 3, tensor_of(line, {std::uint64_t(line.size())}));
            }
            news = 0.;
        }
        if (told_steps_ != steps && ports.can_publish(ports.host, 1, 1) && send(ports, 1, tensor_of(w, {settings_.weights}))) told_steps_ = steps;
        // How many are out: what this row has sent since it was made, less what has been answered since. What a stopped host had on order
        // is lost with it, and is ordered anew.
        const double answers = one(ctx, "trainer_answers");
        if (!begun_) { begun_ = true; answered_ = answers; sent_ = 0; }
        const double hands = std::floor(std::clamp(one(ctx, "hands"), 0., 256.));
        auto& dealt = one(ctx, "trainer_dealt");
        const double only = one(ctx, "only");
        if (one(ctx, "training") < .5 || one(ctx, "trainer_refused") >= 8.) return;
        while (double(sent_) - (answers - answered_) < hands && ports.can_publish(ports.host, 0, 1)) {
            const auto turn = std::uint64_t(dealt);
            const auto seed = std::uint64_t(one(ctx, "seed"));
            std::vector<std::uint64_t> deck(std::size_t(settings_.animals));
            std::iota(deck.begin(), deck.end(), 0u);
            std::mt19937_64 dice(seed * 1000003u + turn / settings_.animals);      // every animal once before any comes again
            for (std::size_t i = deck.size(); i > 1; --i) std::swap(deck[i - 1], deck[std::size_t(dice() % i)]);
            const auto who = deck[std::size_t(turn % settings_.animals)];
            const auto goal = only >= 1. && only <= double(settings_.goals) ? settings_.goal(std::uint64_t(only) - 1) : settings_.goal(turn);
            const auto state = std::size_t(settings_.state);
            std::vector<double> bed(state);
            const double lain = field(ctx, "trainer_bed_count", std::size_t(settings_.animals))[who];
            if (goal == settings_.rise && lain >= 1.) {
                const auto kept = std::min<std::uint64_t>(std::uint64_t(lain), settings_.beds);
                const auto from = field(ctx, "trainer_beds", bed_numbers()).subspan(std::size_t(who * settings_.beds + dice() % kept) * state, state);
                std::ranges::copy(from, bed.begin());
            }
            const double ask[t::ask] = {double(who), double(goal), double((seed * 65537u + turn) & ((std::uint64_t(1) << 52) - 1)), double(goal == settings_.rise && lain >= 1.), settings_.most_ticks, settings_.cap};
            nodus::link::WorkItem order;
            order.id = turn << 24 | std::uint64_t(goal) << 16 | who;
            order.definition = settings_.program;
            order.inputs = {bytes_of(w), bytes_of(ask), bytes_of(bed)};
            order.outputs = {t::at_gradient, t::at_told, t::at_last, t::at_film};
            const auto bytes = nodus::link::encode_work(order);
            const std::uint64_t shape[1] = {bytes.size()};
            const auto made = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
            if (made && nodus_tensor_write(made, 0, bytes.data(), std::int64_t(bytes.size())) != std::int64_t(bytes.size())) { nodus_tensor_destroy(made); return; }
            if (!send(ports, 0, made)) return;
            ++sent_;
            dealt += 1.;
        }
    }

    CreatureTrainerSettings settings_;
    std::uint64_t sent_{};
    double answered_{}, told_steps_{-1.};
    bool begun_{};
};

}  // namespace studio::machines
