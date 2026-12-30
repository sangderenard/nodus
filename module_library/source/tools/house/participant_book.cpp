// Native book for the shared Safe. Settlement packets describe a proposal,
// never a change of custody. Only a matching durable Safe acknowledgement
// can publish a new book. No clock, randomness, external prices or liquidity.
#include "participant_book.h"
#include "row_settings.h"

#include <algorithm>
#include <optional>
#include <vector>

namespace studio::machines {
namespace participant {
namespace {
constexpr auto tag = house::magic("PBOK");
constexpr Amount max_orders = 65536;

bool valid_owner(const Owner& key) {
    const auto end = std::find(key.begin(), key.end(), '\0');
    return end != key.begin() && end != key.end() &&
           std::all_of(end, key.end(), [](char c){ return c == 0; });
}

bool valid_limit(const Order& o) {
    return o.sequence && valid_owner(o.owner) && (o.side == bid || o.side == ask) &&
           !o.target && o.lots && o.cents_per_lot && o.lots <= max_amount / o.cents_per_lot &&
           o.hold == (o.side == bid ? o.lots * o.cents_per_lot : o.lots);
}

Event receipt(const Order& o, Amount kind) {
    Event e{};
    e.sequence = o.sequence;
    e.owner = o.owner;
    e.kind = kind;
    return e;
}

struct Proposal {
    Order order;
    std::vector<Order> after;
    std::vector<Event> events;
    std::size_t sent{};
};

// A single owner crossing their own resting price would leave a crossed
// book if skipped. Refuse the whole incoming order before publishing fills.
Amount prepare(Proposal& p) {
    const auto& o = p.order;
    if (!o.sequence || !valid_owner(o.owner)) return invalid;
    if (o.side == cancel) {
        if (!o.target || o.lots || o.cents_per_lot || o.hold) return invalid;
        const auto found = std::find_if(p.after.begin(), p.after.end(),
            [&](const Order& maker){ return maker.sequence == o.target && maker.owner == o.owner; });
        if (found == p.after.end()) return not_owned;
        p.events.push_back({o.sequence, cancelled, found->sequence, found->lots,
                            found->cents_per_lot, 0, found->hold, 0, o.owner, found->owner});
        p.after.erase(found);
        return ready;
    }
    if (!valid_limit(o)) return invalid;
    const bool buying = o.side == bid;
    std::vector<Order*> makers;
    for (auto& maker : p.after)
        if (maker.side != o.side && (buying ? maker.cents_per_lot <= o.cents_per_lot
                                            : maker.cents_per_lot >= o.cents_per_lot))
            makers.push_back(&maker);
    std::sort(makers.begin(), makers.end(), [buying](const Order* a, const Order* b){
        if (a->cents_per_lot == b->cents_per_lot) return a->sequence < b->sequence;
        return buying ? a->cents_per_lot < b->cents_per_lot : a->cents_per_lot > b->cents_per_lot;
    });
    Amount lots = o.lots, total = 0;
    for (auto* maker : makers) {
        if (!lots) break;
        if (maker->owner == o.owner) return self_trade;
        const auto count = std::min(lots, maker->lots);
        const auto cash = maker->cents_per_lot * count; // bounded by valid_limit
        if (total > max_amount - cash) return overflow;
        total += cash;
        const auto savings = buying ? (o.cents_per_lot - maker->cents_per_lot) * count : 0;
        maker->lots -= count;
        maker->hold -= buying ? count : cash;
        lots -= count;
        p.events.push_back({o.sequence, fill, maker->sequence, count, maker->cents_per_lot,
                            cash, savings, maker->lots, o.owner, maker->owner});
    }
    std::erase_if(p.after, [](const Order& maker){ return !maker.lots; });
    if (lots) {
        if (p.after.size() == max_orders) return capacity;
        auto remainder = o;
        remainder.lots = lots;
        remainder.hold = buying ? lots * o.cents_per_lot : lots;
        p.after.push_back(remainder);
    }
    p.events.push_back({o.sequence, ready, 0, o.lots - lots, o.cents_per_lot, total, 0, lots, o.owner});
    return ready;
}

class ParticipantBook final : public ITool {
    // The committed order vector keeps arrival order across save/load.
    std::vector<Order> orders_;
    Amount high_{};
    std::optional<Proposal> pending_;
    std::optional<Event> reply_;
public:
    const char* id_cstr() const noexcept override { return "participant_book"; }
    const char* name_cstr() const noexcept override { return "Participant limit book"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 3; }
    ToolRowPort row_port(int32_t pin) const override {
        switch(pin) {
        case 0: return {ToolPortKind::Argument,0.f,.25f,"Safe reservation",sizeof(Order)};
        case 1: return {ToolPortKind::Return,1.f,.5f,"settlement",sizeof(Event)};
        case 2: return {ToolPortKind::Argument,0.f,.75f,"Safe decision",sizeof(Decision)};
        default: return {};
        }
    }
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        if (!house::open_settings(w, tag, 1)) return false;
        w(high_)(orders_)(Amount(pending_.has_value()))(Amount(reply_.has_value()));
        if (pending_) w(pending_->order)(Amount(pending_->sent));
        if (reply_) w(*reply_);
        return w.ok;
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        Amount high{}, count{}, pending{}, reply{};
        if (!house::open_settings(r, tag, 1) || !r(high)(count).ok || count > max_orders) return false;
        std::vector<Order> orders(count);
        Amount previous = 0, highest_bid = 0, lowest_ask = max_amount + 1;
        for (auto& o : orders) {
            if (!r(o).ok || !valid_limit(o) || o.sequence <= previous || o.sequence > high) return false;
            previous = o.sequence;
            if (o.side == bid) highest_bid = std::max(highest_bid, o.cents_per_lot);
            else lowest_ask = std::min(lowest_ask, o.cents_per_lot);
        }
        if (highest_bid >= lowest_ask || !r(pending)(reply).ok || pending > 1 || reply > 1 || (reply && pending))
            return false;
        std::optional<Proposal> work;
        std::optional<Event> answer;
        if (pending) {
            auto& p = work.emplace();
            Amount sent{};
            if (!r(p.order)(sent).ok || p.order.sequence != high || previous >= high) return false;
            p.after = orders;
            if (prepare(p) != ready || sent > p.events.size()) return false;
            p.sent = static_cast<std::size_t>(sent);
        }
        if (reply) {
            auto& e = answer.emplace();
            if (!r(e).ok || e.kind < committed || e.kind > overflow) return false;
        }
        high_ = high;
        orders_ = std::move(orders);
        reply_ = answer;
        pending_ = std::move(work);
        return true;
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        const auto send = [&](const Event& e) {
            return ports.can_publish(ports.host,1,1) && ports.publish(ports.host,1,&e,sizeof(e));
        };
        std::size_t size{};
        if (!pending_ && !reply_) {
            Order o{};
            if (!ports.consume(ports.host,0,&o,sizeof(o),&size)) return;
            if (size != sizeof(o)) { context.succeeded = false; return; }
            if (o.sequence <= high_) {
                reply_ = receipt(o, stale);
            } else {
                high_ = o.sequence;
                Proposal work{o,orders_};
                const auto result = prepare(work);
                if (result == ready) pending_ = std::move(work);
                else reply_ = receipt(o, result);
            }
        }
        if (pending_) {
            auto& p = *pending_;
            if (p.sent == p.events.size()) {
                Decision d{};
                if (!ports.consume(ports.host,2,&d,sizeof(d),&size)) return;
                if (size != sizeof(d) || d.sequence != p.order.sequence || d.commit > 2) return;
                if (d.commit == 2) p.sent = 0;
                else {
                    if (d.commit) orders_ = std::move(p.after);
                    reply_ = receipt(p.order, d.commit ? committed : aborted);
                    pending_.reset();
                }
            }
            // One packet per scheduled turn, including during a deep sweep.
            if (pending_ && send(p.events[p.sent])) ++p.sent;
        }
        if (reply_ && send(*reply_)) reply_.reset();
    }
};
}  // namespace
}  // namespace participant
ITool* make_participant_book() { return new participant::ParticipantBook; }
}  // namespace studio::machines
