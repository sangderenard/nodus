// A seat's door between two levels (seat_door.h). Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "seat_door.h"
#include "confine_claim.h"

#include "row_settings.h"
#include "tool_api.h"
#include "walk_world.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace studio::machines {
namespace {
class SeatDoor final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "seat_door"; }
    const char* name_cstr() const noexcept override { return "Seat door"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HSDR"), 1) && w(side_).ok;
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::uint32_t side{};
        if (!house::open_settings(r, house::magic("HSDR"), 1) || !r(side).ok || side > 1) return false;
        *this = {};
        side_ = side;
        return true;
    }
    int32_t row_port_count() const override { return 11; }
    ToolRowPort row_port(int32_t pin) const override {
        constexpr auto in = ToolPortKind::Argument, out = ToolPortKind::Return;
        switch (pin) {
        case seat_door_orders: return {in, 0.f, .1f, "seat orders", sizeof(WalkOrder)};
        case seat_door_orders_out: return {out, 1.f, .1f, "orders here", sizeof(WalkOrder)};
        case seat_door_orders_out + 1: return {out, 1.f, .2f, "orders there", sizeof(WalkOrder)};
        case seat_door_receipts_in: return {in, 0.f, .2f, "receipts here", sizeof(WalkReceipt)};
        case seat_door_receipts_in + 1: return {in, 0.f, .3f, "receipts there", sizeof(WalkReceipt)};
        case seat_door_observation_in: return {in, 0.f, .4f, "observation here", sizeof(ActorWalkObservation)};
        case seat_door_observation_in + 1: return {in, 0.f, .5f, "observation there", sizeof(ActorWalkObservation)};
        case seat_door_receipts: return {out, 1.f, .3f, "seat receipts", sizeof(WalkReceipt)};
        case seat_door_observation: return {out, 1.f, .4f, "seat observation", sizeof(ActorWalkObservation)};
        case seat_door_crossing: return {in, 0.f, .7f, "crossing", 8};
        case seat_door_side: return {out, 1.f, .7f, "side", 8};
        default: return {};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& port = *context.row_ports;
        std::size_t used{};
        for (std::uint64_t handle{}; port.consume(port.host, seat_door_crossing, &handle, sizeof(handle), &used);) {
            if (used != sizeof(handle) || !handle) continue;
            const auto asked = claim_numbers(handle);
            if (asked.size() != 7 || !std::ranges::all_of(asked, [](double v) { return std::isfinite(v); })) continue;
            const auto to = std::uint32_t(asked[0] > .5);
            if (to == side_) { crossing_.reset(); continue; }
            if (crossing_) continue;                         // one at a time; it goes on until it is answered or taken back
            leaves_.reset();
            --ticket_;
            crossing_ = Crossing{to, ticket_, place(ticket_, {asked[1], asked[2], asked[3]}), place(ticket_, {asked[4], asked[5], asked[6]})};
        }
        if (crossing_ && !crossing_->sent)
            crossing_->sent = port.publish(port.host, seat_door_orders_out + int(crossing_->to), &crossing_->arrive, sizeof(WalkOrder)) != 0;
        if (leaves_ && port.publish(port.host, seat_door_orders_out + int(1 - side_), &*leaves_, sizeof(WalkOrder))) leaves_.reset();
        for (std::uint32_t from = 0; from < 2; ++from)
            while (waits_ || port.consume(port.host, seat_door_receipts_in + int(from), &receipt_, sizeof(receipt_), &used)) {
                if (!waits_ && used != sizeof(receipt_)) continue;
                if (!waits_ && receipt_.ticket < 0) {        // the door's own
                    if (crossing_ && from == crossing_->to && receipt_.ticket == crossing_->ticket) {
                        if (receipt_.result == 0) {
                            side_ = crossing_->to;
                            leaves_ = crossing_->leave;
                            observed_.reset();
                        }                                    // refused there: it stays, and may ask again
                        crossing_.reset();
                    }
                    continue;
                }
                waits_ = !port.publish(port.host, seat_door_receipts, &receipt_, sizeof(receipt_));
                if (waits_) break;
            }
        for (std::uint32_t from = 0; from < 2; ++from)
            for (ActorWalkObservation seen{}; port.consume(port.host, seat_door_observation_in + int(from), &seen, sizeof(seen), &used);)
                if (used == sizeof(seen) && from == side_) observed_ = seen;      // the newest of the level it is in; the other's body is nobody's
        if (observed_ && port.publish(port.host, seat_door_observation, &*observed_, sizeof(*observed_))) observed_.reset();
        // While a crossing is under way the seat's orders wait on their own cable: none is walked twice, none is lost.
        while (!crossing_ && (order_ || port.consume(port.host, seat_door_orders, &held_, sizeof(held_), &used))) {
            if (!order_ && used != sizeof(held_)) continue;
            order_ = !port.publish(port.host, seat_door_orders_out + int(side_), &held_, sizeof(held_));
            if (order_) break;
        }
        if (told_ != int(side_)) {
            const double side = side_;
            const std::uint64_t shape[1]{1}, handle = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
            if (!handle) return;
            nodus_tensor_write(handle, 0, &side, sizeof(side));
            if (port.publish(port.host, seat_door_side, &handle, sizeof(handle))) told_ = int(side_);
            else nodus_tensor_destroy(handle);
        }
    }

private:
    static WalkOrder place(std::int64_t ticket, std::array<double, 3> eye) {
        return {ticket, {WalkOperation::place, {eye[0], eye[1], eye[2], 1.}}};
    }
    struct Crossing { std::uint32_t to{}; std::int64_t ticket{}; WalkOrder arrive{}, leave{}; bool sent{}; };
    std::uint32_t side_{};
    int told_{-1};
    std::int64_t ticket_{};                                  // the door's own count down from zero, a seat's go up
    std::optional<Crossing> crossing_;
    std::optional<WalkOrder> leaves_;                        // for the body on the side just left
    std::optional<ActorWalkObservation> observed_;
    WalkReceipt receipt_{};
    WalkOrder held_{};
    bool waits_{}, order_{};
};
}
ITool* make_seat_door() { return new SeatDoor; }
}
