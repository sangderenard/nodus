#pragma once
// The carousel a machine's cards stand in: the drone's (engine_toy/drone_carousel.py), 24 bays round a deck with two seats each. Each card is a
// board of its own, with its own numbers, and stays as it is while another one is turned to. One worker serves them all:
//
//   orders     the work of the card that is turned to goes on to the worker; the others' waits on their cables
//   answers    an answer goes back to the card that ordered it, whichever is turned to by then
//   lanes      what the cards have to show: the card's that is turned to goes on, the others' is thrown away
//
// An order's number has its seat put into its top six bits on the way out and taken out on the way back (nodus_work_records.h: both records
// have the number behind their four first bytes), so nothing is remembered here. A card's answer cable must hold as many as the card has out.
#include "nodus_work_records.h"
#include "row_settings.h"
#include "tool_api.h"
#include "value_types.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <initializer_list>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace studio::machines {

struct CardCarouselSettings {
    static constexpr std::uint32_t kBays = 24, kSeats = 2 * kBays;   // seat s, from 1: bay (s + 1) / 2, its front when s is odd
    static constexpr int kSeatAt = 58;                               // the bit of an order's number its seat begins at
    struct Card { std::uint32_t seat{}; std::string name; };
    struct Lane { std::string name; std::int32_t follows{-1}; };     // `follows`: an earlier lane whose tensors these belong to, one to one
    std::vector<Card> cards;
    std::vector<Lane> lanes;

    bool valid() const {
        if (cards.empty() || cards.size() > kSeats || lanes.size() > 8) return false;
        for (std::size_t i = 0; i < cards.size(); ++i) {
            if (!cards[i].seat || cards[i].seat > kSeats) return false;
            for (std::size_t j = 0; j < i; ++j) if (cards[j].seat == cards[i].seat) return false;
        }
        for (std::size_t i = 0; i < lanes.size(); ++i)
            if (lanes[i].name.empty() || lanes[i].follows < -1 || lanes[i].follows >= std::int32_t(i) || (lanes[i].follows >= 0 && lanes[std::size_t(lanes[i].follows)].follows >= 0)) return false;
        return true;
    }
    // The pins, in and then out.
    int cards_() const { return int(cards.size()); }
    int lanes_() const { return int(lanes.size()); }
    int answers_in() const { return 0; }
    int orders_in(int card) const { return 1 + card; }
    int lane_in(int lane, int card) const { return 1 + cards_() * (1 + lane) + card; }
    int orders_out() const { return 1 + cards_() * (1 + lanes_()); }
    int answers_out(int card) const { return orders_out() + 1 + card; }
    int lane_out(int lane) const { return orders_out() + 1 + cards_() + lane; }
    int turned_out() const { return orders_out() + 1 + cards_() + lanes_(); }   // [the seat turned to, then 1 for every seat with a card in it]
    int pins() const { return turned_out() + 1; }

    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("CCAR"), 1)) return false;
        w(std::uint32_t(cards.size()));
        for (const auto& c : cards) w(c.seat)(c.name);
        w(std::uint32_t(lanes.size()));
        for (const auto& l : lanes) w(l.name)(l.follows);
        return w.ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t magic{}, version{}, n{};
        r(magic)(version)(n);
        if (!r.ok || magic != house::magic("CCAR") || version != 1 || n > kSeats) return false;
        cards.resize(n);
        for (auto& c : cards) r(c.seat)(c.name);
        r(n);
        if (!r.ok || n > 8) return false;
        lanes.resize(n);
        for (auto& l : lanes) r(l.name)(l.follows);
        return r.ok && valid();
    }
};

// Its table's fields: carousel_seat [1], the seat to turn to; carousel_orders and carousel_answers [48], how many went out and came back by seat.
class CardCarousel final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "card_carousel"; }
    const char* name_cstr() const noexcept override { return "Card carousel"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {
        for (const auto& [pin, tensor] : held_) nodus_tensor_destroy(tensor);
        held_.clear(); gone_.clear(); shown_ = -1.;
    }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        CardCarouselSettings next;
        if (!next.deserialize(in)) return false;
        shutdown();
        s_ = std::move(next);
        names_.clear();
        names_.push_back("answers");
        for (const auto& c : s_.cards) names_.push_back("orders_" + std::to_string(c.seat));
        for (const auto& l : s_.lanes) for (const auto& c : s_.cards) names_.push_back(l.name + "_" + std::to_string(c.seat));
        names_.push_back("orders");
        for (const auto& c : s_.cards) names_.push_back("answers_" + std::to_string(c.seat));
        for (const auto& l : s_.lanes) names_.push_back(l.name);
        names_.push_back("turned");
        return true;
    }
    int32_t row_port_count() const override { return int32_t(names_.size()); }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin < 0 || pin >= row_port_count()) return {};
        const bool in = pin < s_.orders_out();
        const int first = in ? 0 : s_.orders_out(), many = in ? s_.orders_out() : s_.pins() - first;
        return {in ? ToolPortKind::Argument : ToolPortKind::Return, in ? 0.f : 1.f, float(pin - first + 1) / float(many + 1), names_[std::size_t(pin)].c_str(), sizeof(std::uint64_t)};
    }

    void execute_stack(ToolStackContext& ctx) override {
        if (!ctx.object || !ctx.row_ports || !s_.valid()) { ctx.succeeded = false; return; }
        const auto& ports = *ctx.row_ports;
        const auto turned = field(ctx, "carousel_seat", 1), out = field(ctx, "carousel_orders", CardCarouselSettings::kSeats), back = field(ctx, "carousel_answers", CardCarouselSettings::kSeats);
        if (turned.empty() || out.empty() || back.empty()) { ctx.succeeded = false; return; }
        int card = -1;
        for (int c = 0; c < s_.cards_(); ++c) if (double(seat(c)) == turned[0]) card = c;

        // Answers, home.
        for (;;) {
            while (!held_.empty() && ports.publish(ports.host, held_.front().first, &held_.front().second, sizeof(std::uint64_t))) held_.pop_front();
            if (!held_.empty()) break;
            const auto answer = next(ports, s_.answers_in());
            if (!answer) break;
            std::uint64_t number{};
            int home = -1;
            if (read(answer, nodus::link::kWorkOutputsMagic, number))
                for (int c = 0; c < s_.cards_(); ++c) if (seat(c) == number >> CardCarouselSettings::kSeatAt) home = c;
            if (home < 0 || !write(answer, number & kOwn)) { nodus_tensor_destroy(answer); continue; }
            back[seat(home) - 1] += 1.;
            held_.emplace_back(s_.answers_out(home), answer);
        }
        // Which card it is goes ahead of anything that card has to show.
        if (shown_ != turned[0] && ports.can_publish(ports.host, s_.turned_out(), 1)) {
            std::vector<double> said(1 + CardCarouselSettings::kSeats);
            said[0] = turned[0];
            for (const auto& c : s_.cards) said[c.seat] = 1.;
            const std::uint64_t shape[1] = {said.size()};
            const auto made = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
            if (made) {
                nodus_tensor_write(made, 0, said.data(), std::int64_t(said.size() * 8));
                if (ports.publish(ports.host, s_.turned_out(), &made, sizeof(made))) shown_ = turned[0]; else nodus_tensor_destroy(made);
            }
        }
        // Orders, out.
        while (card >= 0 && ports.can_publish(ports.host, s_.orders_out(), 1)) {
            const auto order = next(ports, s_.orders_in(card));
            if (!order) break;
            std::uint64_t number{};
            const bool whole = read(order, kOrder, number);
            if (!whole || number & ~kOwn || !write(order, number | std::uint64_t(seat(card)) << CardCarouselSettings::kSeatAt)) {
                // No order, or one whose number leaves no room for a seat: whoever sent it hears at once that it was not done.
                nodus_tensor_destroy(order);
                if (!whole) continue;
                nodus::link::WorkOutputs refused;
                refused.id = number;
                refused.status = 1;
                nodus::link::TensorBytes bytes{NODUS_DTYPE_U8, {}, nodus::link::encode_outputs(refused)};
                bytes.shape = {bytes.bytes.size()};
                held_.emplace_back(s_.answers_out(card), nodus::link::handle_of(bytes));
                continue;
            }
            if (!ports.publish(ports.host, s_.orders_out(), &order, sizeof(order))) { nodus_tensor_destroy(order); break; }
            out[seat(card) - 1] += 1.;
        }
        // What the cards show. A tensor of a following lane goes where the one it belongs to went.
        gone_.resize(s_.lanes.size() * s_.cards.size());
        for (int l = 0; l < s_.lanes_(); ++l) {
            const int lead = s_.lanes[std::size_t(l)].follows;
            for (int c = 0; c < s_.cards_(); ++c) for (;;) {
                auto& way = gone_[std::size_t(l * s_.cards_() + c)];          // where the lane this one follows sent its own
                if (lead >= 0 && way.empty()) break;
                const bool on = lead >= 0 ? way.front() : c == card && shown_ == turned[0];
                if (on && !ports.can_publish(ports.host, s_.lane_out(l), 1)) break;
                const auto tensor = next(ports, s_.lane_in(l, c));
                if (!tensor) break;
                if (!on || !ports.publish(ports.host, s_.lane_out(l), &tensor, sizeof(tensor))) nodus_tensor_destroy(tensor);
                if (lead >= 0) way.pop_front();
                else for (int f = l + 1; f < s_.lanes_(); ++f) if (s_.lanes[std::size_t(f)].follows == l) gone_[std::size_t(f * s_.cards_() + c)].push_back(on);
            }
        }
    }

private:
    static constexpr std::uint32_t kOrder = 0x314B5257;              // encode_work's first four bytes
    static constexpr std::uint64_t kOwn = (std::uint64_t(1) << CardCarouselSettings::kSeatAt) - 1;
    std::uint32_t seat(int card) const { return s_.cards[std::size_t(card)].seat; }
    static std::span<double> field(const ToolStackContext& ctx, const char* name, std::size_t length) {
        std::uint64_t count{}; const char* storage{};
        auto* data = ctx.object->field(ctx.object->host, name, &count, &storage);
        if (!data || count != length || !storage || std::strcmp(storage, "float64")) return {};
        return {static_cast<double*>(data), length};
    }
    static std::uint64_t next(const ToolRowPortAccess& ports, int pin) {
        std::uint64_t tensor{}; std::size_t got{};
        return ports.consume(ports.host, pin, &tensor, sizeof(tensor), &got) && got == sizeof(tensor) ? tensor : 0;
    }
    static bool read(std::uint64_t record, std::uint32_t magic, std::uint64_t& number) {
        NodusTensorDesc d{};
        std::uint8_t head[12];
        if (nodus_tensor_describe(record, &d) != NODUS_OK || d.dtype != NODUS_DTYPE_U8 || d.total_bytes < sizeof(head) || nodus_tensor_read(record, 0, head, sizeof(head)) != std::int64_t(sizeof(head))) return false;
        number = nodus::link::get_le(head + 4, 8);
        return nodus::link::get_le(head, 4) == magic;
    }
    static bool write(std::uint64_t record, std::uint64_t number) {
        std::uint8_t b[8];
        nodus::link::put_le(b, number, 8);
        return nodus_tensor_write(record, 4, b, sizeof(b)) == std::int64_t(sizeof(b));
    }

    CardCarouselSettings s_;
    std::vector<std::string> names_;
    std::deque<std::pair<int, std::uint64_t>> held_;                // answers whose card's cable is full
    std::vector<std::deque<bool>> gone_;
    double shown_{-1.};
};

}  // namespace studio::machines
