#include "house/fps_route.h"
#include "house/row_settings.h"
#undef HOUSE_ROW_PLUGIN
#define HOUSE_ROW_PLUGIN(EXPR)
#include "go_to.cpp"
#include "go_to_view.cpp"
#include "house_row_test_ports.h"
#include "house/pixel_frame.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>

using namespace studio::navigation;
using namespace studio::machines;
using house_test::Ports;

static NodusShellInputV2 key(int code=0) {
    NodusShellInputV2 event{};
    event.devices.mouse_captured=1;
    if (code) event.devices.keys[code/64]|=std::uint64_t(1)<<(code%64);
    return event;
}

int main() {
    GoToView view;
    GoTo pcb;
    GoToViewSettings catalog{{"Clinical lab","Phong machine"},{{3,-1},{3,10}}};
    MemoryOutputArchive output;
    assert(catalog.serialize(output));
    MemoryInputArchive input(output.bytes);
    assert(view.deserialize(input));
    Ports head, machine;
    for (const int pin:{6,7,8,9,10,11}) head.available[pin]=true;
    for (const int pin:{1,3,5,7}) machine.available[pin]=true;
    head.send(12,std::int32_t(1));
    head.send(0,key(26));
    head.run(view);
    assert(head.take<NodusShellInputV2>(6).devices.keys[0]==(std::uint64_t(1)<<26));

    for (const int object:{-1,10}) {
        head.send(0,key(10));                                // G
        head.run(view);
        assert(head.take<NodusShellInputV2>(6).devices.keys[0]==0);
        auto frame=head.take<std::uint64_t>(9);
        assert(pixel_frame_valid(frame));
        nodus_tensor_destroy(frame);
        if (object>=0) head.send(0,key(43));                // Tab to objects
        head.send(0,key(40));
        head.run(view);
        const auto selected=head.take<FpsDestination>(11);
        assert(selected.room==3 && selected.object==object && selected.ticket);
        machine.send(0,selected);
        machine.run(pcb);
        const auto planned=machine.take<FpsDestination>(1);
        assert(planned.ticket==selected.ticket && planned.room==3 && planned.object==object);

        machine.send(4,Position{1,2,3,1.65});
        const auto route=pack_fps_route({{JourneyHeader{planned.ticket,3,-1,3,JourneyAction::approach_node},{{1,0,1}}}});
        machine.send(6,route);
        machine.run(pcb);
        assert(machine.take<Position>(5).z==3);
        const auto relayed=take_fps_route(machine.take<std::uint64_t>(7),sizeof(route));
        assert(relayed.size()==1 && relayed.front().plan.ticket==planned.ticket);

        machine.send(2,JourneyResult{planned.ticket+1,3,-1,1,JourneyAction::approach_node});
        machine.run(pcb);
        assert(machine.outputs[3].empty());
        machine.send(2,JourneyResult{planned.ticket,3,-1,1,JourneyAction::approach_node});
        machine.run(pcb);
        head.send(5,machine.take<JourneyResult>(3));
        head.send(0,key());
        head.run(view);
        assert(head.take<NodusShellInputV2>(6).devices.keys[0]==0);
    }
}
