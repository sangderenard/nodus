// A seat's door between two levels (house/seat_door.h): orders, receipts and observations follow the body, and nobody is taken from one level
// before the other has said yes.
#include "house/seat_door.cpp"
#include "house_row_test_ports.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <memory>

using namespace studio;
using namespace studio::machines;
using house_test::Ports;

namespace {
constexpr int here = 0, there = 1;
double side(Ports& p) {
    const auto handle = p.take<std::uint64_t>(seat_door_side);
    double value = -1.;
    nodus_tensor_read(handle, 0, &value, sizeof(value));
    nodus_tensor_destroy(handle);
    return value;
}
void cross(Ports& p, double side) {
    const double asked[7]{side, 10., 1.65, 20., 0., -50., 0.};
    const std::uint64_t shape[]{7};
    const auto handle = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
    nodus_tensor_write(handle, 0, asked, sizeof(asked));
    p.send(seat_door_crossing, handle);
}
WalkOrder step(std::int64_t ticket) { return {ticket, {WalkOperation::walk, {.02, 0., 1., 1.4}}}; }
ActorWalkObservation seen(double x) { ActorWalkObservation o{}; o.eye = {x, 1.65, 0.}; return o; }
}

int main() {
    Ports p;
    for (const int pin : {1, 2, 7, 8, 10}) p.available[pin] = true;
    std::unique_ptr<ITool> row(make_seat_door());

    // Here, with the body at home: everything passes as if the door were a cable.
    p.send(seat_door_orders, step(1)); p.send(seat_door_receipts_in + here, WalkReceipt{1, 0}); p.send(seat_door_observation_in + here, seen(3.));
    p.send(seat_door_observation_in + there, seen(99.));                       // the free body over there is nobody's yet
    p.run(*row);
    assert(side(p) == here && p.take<WalkOrder>(seat_door_orders_out + here).ticket == 1);
    assert(p.take<WalkReceipt>(seat_door_receipts).ticket == 1 && p.take<ActorWalkObservation>(seat_door_observation).eye[0] == 3.);
    assert(p.outputs[2].empty() && p.outputs[8].empty());

    // Asked to cross: the other level is asked first, and the seat's own orders wait.
    cross(p, 1); p.send(seat_door_orders, step(2));
    p.run(*row);
    const auto arrive = p.take<WalkOrder>(seat_door_orders_out + there);
    assert(arrive.ticket < 0 && arrive.command.operation == WalkOperation::place && arrive.command.parameters[0] == 10. && arrive.command.parameters[2] == 20.);
    for (int k = 0; k < 50; ++k) { cross(p, 1); p.run(*row); }                 // no answer, however often it is asked: it stays, and asks once
    assert(p.outputs[1].empty() && p.outputs[2].empty() && p.outputs[seat_door_side].empty());
    p.send(seat_door_observation_in + here, seen(4.));
    p.run(*row);
    assert(p.take<ActorWalkObservation>(seat_door_observation).eye[0] == 4.);  // and still sees where it is

    // A level that does not take it says so, and it may ask again.
    p.send(seat_door_receipts_in + there, WalkReceipt{arrive.ticket, -2});
    p.run(*row); p.run(*row);
    assert(p.outputs[seat_door_side].empty() && p.take<WalkOrder>(seat_door_orders_out + here).ticket == 2);
    cross(p, 1); p.send(seat_door_orders, step(3));
    p.run(*row);
    const auto again = p.take<WalkOrder>(seat_door_orders_out + there);
    assert(again.ticket < arrive.ticket);

    // The receipt: now it walks there, the body here is put away, and the waiting order is the first thing it does there.
    p.send(seat_door_receipts_in + there, WalkReceipt{again.ticket, 0});
    p.run(*row); p.run(*row);
    const auto leave = p.take<WalkOrder>(seat_door_orders_out + here);
    assert(leave.ticket < 0 && leave.command.operation == WalkOperation::place && leave.command.parameters[1] == -50.);
    assert(p.take<WalkOrder>(seat_door_orders_out + there).ticket == 3 && side(p) == there);
    p.send(seat_door_receipts_in + here, WalkReceipt{leave.ticket, 0}); p.send(seat_door_receipts_in + there, WalkReceipt{3, 0});
    p.send(seat_door_observation_in + here, seen(0.)); p.send(seat_door_observation_in + there, seen(11.));
    p.run(*row);
    assert(p.take<WalkReceipt>(seat_door_receipts).ticket == 3 && p.outputs[seat_door_receipts].empty());     // the door's own receipts are its own
    assert(p.take<ActorWalkObservation>(seat_door_observation).eye[0] == 11. && p.outputs[seat_door_observation].empty());

    // A full cable holds what comes and loses none of it.
    p.available[2] = false;
    for (int k = 4; k < 8; ++k) p.send(seat_door_orders, step(k));
    p.run(*row); p.run(*row);
    p.available[2] = true;
    p.run(*row);
    for (int k = 4; k < 8; ++k) assert(p.take<WalkOrder>(seat_door_orders_out + there).ticket == k);

    // The link goes: the way home needs nothing of the other side.
    p.available[2] = false;
    cross(p, 0);
    p.run(*row);
    const auto home = p.take<WalkOrder>(seat_door_orders_out + here);
    p.send(seat_door_receipts_in + here, WalkReceipt{home.ticket, 0}); p.send(seat_door_orders, step(8));
    p.run(*row); p.run(*row);
    assert(p.take<WalkOrder>(seat_door_orders_out + here).ticket == 8 && side(p) == here);

    // And a crossing nobody answers is taken back by asking for this side.
    p.available[2] = true;
    p.run(*row);
    p.outputs[2].clear();
    cross(p, 1); p.run(*row); cross(p, 0); p.send(seat_door_orders, step(9));
    p.run(*row);
    assert(p.take<WalkOrder>(seat_door_orders_out + here).ticket == 9);
    std::puts("seat door: ok");
}
