#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house/participant_book.h"
#include "house_row_test_ports.h"
#include <memory>

using namespace studio::machines;
using namespace studio::machines::participant;

int main() {
    house_test::Ports p;
    std::unique_ptr<ITool> row(make_participant_book());
    const auto restore = [&] {
        MemoryOutputArchive saved;
        assert(row->serialize(saved));
        row.reset(make_participant_book());
        MemoryInputArchive input(saved.bytes);
        assert(row->deserialize(input));
    };
    const auto next = [&](Amount kind, Amount sequence) {
        p.run(*row);
        const auto event = p.take<Event>(1);
        assert(event.kind == kind && event.sequence == sequence && p.outputs[1].empty());
        return event;
    };
    const auto decide = [&](Amount seq, Amount commit) {
        p.send(2, Decision{seq,commit});
        next(commit ? committed : aborted, seq);
    };
    Owner a{'a'}, b{'b'}, c{'c'};
    p.send(0, Order{1,ask,3,110,0,3,a});
    p.run(*row);
    assert(p.outputs[1].empty());
    restore();
    p.available[1] = true;
    assert(next(ready,1).remaining == 3);
    decide(1,1);
    p.send(0, Order{2,ask,2,100,0,2,b});
    next(ready,2);
    decide(2,1);
    p.send(0, Order{3,ask,1,100,0,1,a});
    next(ready,3);
    decide(3,1);
    restore();
    // A cross with one's own later order must not settle the earlier fill.
    p.send(0, Order{4,bid,3,100,0,300,a});
    next(self_trade,4);
    p.send(0, Order{5,bid,4,120,0,480,c});
    auto first = next(fill,5);
    assert(first.maker_sequence==2 && first.lots==2 && first.released==40 && first.cents==200);
    restore();
    auto second = next(fill,5);
    assert(second.maker_sequence==3 && second.lots==1 && second.released==20);
    auto third = next(fill,5);
    assert(third.maker_sequence==1 && third.remaining==2 && third.released==10);
    assert(next(ready,5).cents==410);
    restore();
    p.send(2,Decision{5,2});
    assert(next(fill,5)==first);
    assert(next(fill,5)==second);
    assert(next(fill,5)==third);
    next(ready,5);
    decide(5,0);
    p.send(0, Order{6,bid,4,120,0,480,c});
    assert(next(fill,6).maker_sequence==2);
    assert(next(fill,6).maker_sequence==3);
    assert(next(fill,6).remaining==2);
    assert(next(ready,6).cents==410);
    decide(6,1);
    restore();
    p.send(0, Order{6,bid,4,120,0,480,c});
    next(stale,6);
    p.send(0, Order{7,cancel,0,0,1,0,c});
    next(not_owned,7);
    p.send(0, Order{8,cancel,0,0,1,0,a});
    assert(next(cancelled,8).released==2);
    decide(8,1);
    p.send(0, Order{9,bid,4,100,0,399,c});
    next(invalid,9);
    p.send(0, Order{10,bid,4,100,0,400,c});
    assert(next(ready,10).remaining==4);
    decide(10,1);
    p.send(0, Order{11,ask,3,90,0,3,b});
    auto sale=next(fill,11);
    assert(sale.maker==c && sale.cents==300 && sale.remaining==1);
    next(ready,11);
    decide(11,1);
    p.send(0, Order{12,cancel,0,0,10,0,c});
    assert(next(cancelled,12).released==100);
    decide(12,1);
    std::puts("PASS: holds, price/time, partial fills, pause, restore, replay, abort, self-trade and cancellation");
}
