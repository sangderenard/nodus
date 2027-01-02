#pragma once
// What the day care tells its window, and how: no picture crosses, only what there is to draw. The window's own canvas draws it (creature_boxes and
// creature_overlay, house/creature_boxes.h), so nothing here can hold a picture or the pointer back.
//
//   creature_news    in 0 film, 1 told (creature_trainer_out), 2 turned (card_carousel), 3 knobs (creature_panel), 4 connected (tcp_byte_stream); out 5 news
//
// A piece of news is a U8 tensor: its kind, how many numbers, the numbers (float64), and for a try its film (float32, whole frames). They go in the order
// they happened. A window that opens is first told `begin` and then everything this row still has: the tries of this run with the films of the newest, which
// card was turned to between them, and the knobs. While no window is there nothing waits and nothing piles up.
#include "house/creature_controls.h"

#include <deque>
#include <memory>
#include <span>

namespace studio::machines {

struct CreatureNews {
    enum Kind : std::uint32_t { none, begin, tried, turned, knobs };
    std::uint32_t kind{none};
    std::vector<double> numbers;
    std::vector<float> film;

    using Bytes = std::shared_ptr<const std::vector<std::uint8_t>>;
    static Bytes pack(Kind kind, std::span<const double> numbers, std::span<const double> film = {}) {
        auto b = std::make_shared<std::vector<std::uint8_t>>(8 + numbers.size() * 8 + film.size() * 4);
        const std::uint32_t head[2] = {kind, std::uint32_t(numbers.size())};
        std::memcpy(b->data(), head, 8);
        if (!numbers.empty()) std::memcpy(b->data() + 8, numbers.data(), numbers.size() * 8);
        auto* to = b->data() + 8 + numbers.size() * 8;
        for (const double v : film) { const float f = float(v); std::memcpy(to, &f, 4); to += 4; }
        return b;
    }
    static std::uint64_t tensor(const Bytes& b) {
        const std::uint64_t shape[1] = {b->size()};
        const auto t = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
        if (t && nodus_tensor_write(t, 0, b->data(), std::int64_t(b->size())) != std::int64_t(b->size())) { nodus_tensor_destroy(t); return 0; }
        return t;
    }
    // The next piece of news on a cable, which is used up by it. One that is not whole is kind none.
    static bool next(const ToolRowPortAccess& ports, int pin, CreatureNews& n) {
        const auto t = creature_next(ports, pin);
        if (!t) return false;
        n = {};
        NodusTensorDesc d{};
        std::vector<std::uint8_t> b;
        if (nodus_tensor_describe(t, &d) == NODUS_OK && d.dtype == NODUS_DTYPE_U8 && d.rank == 1) {
            b.resize(std::size_t(d.total_bytes));
            if (nodus_tensor_read(t, 0, b.data(), std::int64_t(b.size())) != std::int64_t(b.size())) b.clear();
        }
        nodus_tensor_destroy(t);
        std::uint32_t head[2]{};
        if (b.size() < 8) return true;
        std::memcpy(head, b.data(), 8);
        const std::size_t from = 8 + std::size_t(head[1]) * 8;
        if (head[0] < begin || head[0] > knobs || b.size() < from || (b.size() - from) % 4) return true;
        n.numbers.resize(head[1]); n.film.resize((b.size() - from) / 4);
        if (head[1]) std::memcpy(n.numbers.data(), b.data() + 8, n.numbers.size() * 8);
        if (!n.film.empty()) std::memcpy(n.film.data(), b.data() + from, n.film.size() * 4);
        n.kind = head[0];
        return true;
    }
};

class CreatureNewsRow final : public ITool {
public:
    static constexpr std::size_t most_films = 12, most_kept = 4000;
    const char* id_cstr() const noexcept override { return "creature_news"; }
    const char* name_cstr() const noexcept override { return "Creature day care's news"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override { *this = CreatureNewsRow(s_); }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override { CreatureScreenSettings next; if (!next.deserialize(in)) return false; *this = CreatureNewsRow(next); return true; }
    CreatureNewsRow() = default;
    explicit CreatureNewsRow(CreatureScreenSettings s) : s_(std::move(s)) {}
    int32_t row_port_count() const override { return 6; }
    ToolRowPort row_port(int32_t pin) const override {
        constexpr const char* names[] = {"film", "told", "turned", "knobs", "connected", "news"};
        if (pin < 0 || pin > 5) return {};
        if (pin == 5) return {ToolPortKind::Return, 1.f, .5f, names[5], sizeof(std::uint64_t)};
        return {ToolPortKind::Argument, 0.f, .18f * float(pin + 1), names[pin], pin == 4 ? std::uint32_t(sizeof(std::int32_t)) : std::uint32_t(sizeof(std::uint64_t))};
    }
    void execute_stack(ToolStackContext& ctx) override {
        if (!ctx.row_ports || !s_.valid()) { ctx.succeeded = false; return; }
        const auto& ports = *ctx.row_ports;
        std::int32_t on{}; std::size_t got{};
        while (ports.consume(ports.host, 4, &on, sizeof(on), &got)) if (got == sizeof(on)) { here_ = on != 0; waiting_.clear(); if (here_) everything(); }
        while (const auto t = creature_next(ports, 2)) if (const auto v = creature_numbers(t, 49); !v.empty()) happened({CreatureNews::pack(CreatureNews::turned, v), {}, true});
        // A film and what is told of it come in pairs, each on its own cable.
        while (const auto t = creature_next(ports, 0)) films_.push_back(creature_numbers(t, s_.frames * s_.wide));
        while (const auto t = creature_next(ports, 1)) lines_.push_back(creature_numbers(t, s_.told));
        for (; !films_.empty() && !lines_.empty(); films_.pop_front(), lines_.pop_front()) {
            const auto& film = films_.front(); const auto& line = lines_.front();
            if (line.empty()) continue;
            const double frames = line[creature_told::first + 14];
            const auto whole = film.empty() || !(frames >= 2.) ? 0 : std::size_t(std::min(frames, double(s_.frames)));      // it flew apart, and left no film
            Item item{CreatureNews::pack(CreatureNews::tried, line), {}, false};
            if (whole) item.with_film = CreatureNews::pack(CreatureNews::tried, line, std::span(film).first(whole * s_.wide));
            happened(std::move(item));
        }
        while (const auto t = creature_next(ports, 3)) if (const auto v = creature_numbers(t, creature_knob::numbers); !v.empty()) { knobs_ = CreatureNews::pack(CreatureNews::knobs, v); if (here_) waiting_.push_back(knobs_); }
        while (!waiting_.empty() && ports.can_publish(ports.host, 5, 1)) { if (!creature_send(ports, 5, CreatureNews::tensor(waiting_.front()))) break; waiting_.pop_front(); }
    }

private:
    struct Item { CreatureNews::Bytes alone, with_film; bool turned{}; const CreatureNews::Bytes& best() const { return with_film ? with_film : alone; } };
    void happened(Item item) {
        kept_.push_back(std::move(item));
        if (here_) waiting_.push_back(kept_.back().best());
        if (kept_.back().with_film && ++films_kept_ > most_films) { std::ranges::find_if(kept_, [](const Item& i) { return bool(i.with_film); })->with_film.reset(); --films_kept_; }
        if (kept_.size() > most_kept) { if (kept_.front().turned) before_ = kept_.front().alone; kept_.pop_front(); }
    }
    void everything() {
        waiting_.push_back(CreatureNews::pack(CreatureNews::begin, {}));
        if (before_) waiting_.push_back(before_);
        for (const auto& i : kept_) waiting_.push_back(i.best());
        if (knobs_) waiting_.push_back(knobs_);
    }

    CreatureScreenSettings s_;
    std::deque<std::vector<double>> films_, lines_;
    std::deque<Item> kept_;
    std::deque<CreatureNews::Bytes> waiting_;            // for the window that is there
    CreatureNews::Bytes before_, knobs_;                 // the card that was turned to before the oldest kept; the knobs as they stand
    std::size_t films_kept_{};
    bool here_{};
};

}  // namespace studio::machines
