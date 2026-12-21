// Focused tests for the placed sheet boards' existing timing card, face buttons and prepared job memory.
#include "module_library/source/tools/house/board_timing_card.h"
#include "module_library/source/tools/house/board_controls.h"
#include "module_library/source/tools/house/inventory.h"
#include "module_library/source/tools/house/sheet_job_memory.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house_row_test_ports.h"
#include <cassert>
#include <cmath>
#include <map>
#include <memory>
#include <string>

using namespace studio::machines;
using house_test::Ports;

namespace {
struct Table {
    struct Column { void* data; std::uint64_t count; const char* kind; };
    std::map<std::string,Column> columns;
    ToolTableObject object{
        this,[](void*)->const char* {return "test motion board";},
        [](void* host,const char* name,std::uint64_t* count,const char** kind)->void* {
            const auto& columns=static_cast<Table*>(host)->columns;
            const auto found=columns.find(name);
            if (found==columns.end()) return nullptr;
            *count=found->second.count; *kind=found->second.kind;
            return found->second.data;
        }};
};
template<class Settings> void load(ITool& row,const Settings& settings) {
    MemoryOutputArchive out;
    assert(settings.serialize(out));
    MemoryInputArchive in(out.bytes);
    assert(row.deserialize(in));
}
void timing() {
    double seconds{},opportunity{},present{},run{},elapsed{},period{};
    Table table{{{"clock_seconds",{&seconds,1,"float64"}},
                 {"opportunity_index",{&opportunity,1,"float64"}},
                 {"sample_present",{&present,1,"float64"}},
                 {"run",{&run,1,"float64"}},{"elapsed",{&elapsed,1,"float64"}},
                 {"period_s",{&period,1,"float64"}}}};
    auto clock=std::unique_ptr<ITool>(make_board_timing_clock());
    auto gate=std::unique_ptr<ITool>(make_board_timing_card());
    load(*clock,BoardTimingClockSettings{16e6});
    load(*gate,BoardTimingCardSettings{"period_s"});
    // The crystal's tick time comes from the graph, preserving fractional cycles across 120 offered turns.
    ToolStackContext c{};
    c.object=&table.object;
    c.dt=1./120.;
    for (std::uint64_t tick=1;tick<=120;++tick) {
        c.tick_id=tick;
        clock->execute_stack(c);
        assert(c.succeeded && present==1. && opportunity==double(tick));
    }
    assert(std::abs(seconds-1.)<1./16e6+1e-12);
    c.dt=0.;
    clock->execute_stack(c);
    assert(present==0.);
    // The existing law's grant and elapsed output select whether the motion row runs and its exact period.
    present=1.; run=1.; elapsed=.025;
    gate->execute_stack(c);
    assert(c.succeeded && !c.flow_taken && period==elapsed);
    run=0.;
    gate->execute_stack(c);
    assert(c.flow_taken);
    // Version 1 remains an external room clock subscriber, on the same old pin.
    load(*clock,BoardTimingClockSettings{});
    assert(std::string(clock->row_port(0).name)=="room clock");
    Ports p;
    p.send(0,ClockSample{4.25,256.});
    p.run(*clock,&table.object);
    assert(seconds==4.25 && opportunity==256. && present==1.);
    p.run(*clock,&table.object);
    assert(present==0.);
}
void controls() {
    auto desk=std::unique_ptr<ITool>(make_control_desk());
    auto buttons=std::unique_ptr<ITool>(make_board_controls());
    const ControlFace face{0,"start",{1.,0.,0.},{0.,1.,0.},{0.,0.,1.},{-1.,0.,0.},{.03,.02}};
    load(*desk,ControlDeskSettings{1,{face}});
    const InventoryPickupRay ray{{0.,0.,0.},{1.,0.,0.},1.65,-1};
    Ports input,board;
    input.available[3]=true;
    input.send(2,ray);
    input.run(*desk);   // the board's control wire is full
    assert(input.outputs[1].empty() && input.outputs[3].empty());
    input.available[1]=true;
    input.run(*desk);
    const auto order=input.take<BoardControl>(1);
    assert(order.op==BoardControl::pulse && std::string(order.field.data())=="start");
    std::uint8_t start{};
    Table table{{{"start",{&start,1,"uint8"}}}};
    board.send(0,order);
    board.run(*buttons,&table.object);
    assert(start==1);
    board.run(*buttons,&table.object);
    assert(start==0);
    // A ray outside the physical button or blocked by a wall is passed to the pickup owner.
    auto miss=ray;
    miss.eye[1]=.1;
    input.send(2,miss);
    input.run(*desk);
    assert(input.take<InventoryPickupRay>(3).eye==miss.eye);
    auto blocked=ray;
    blocked.reach=.5;
    input.send(2,blocked);
    input.run(*desk);
    assert(input.take<InventoryPickupRay>(3).reach==.5);
}
void memory() {
    std::int32_t recipe{},phase{};
    std::uint8_t start{};
    std::array<char,16> tape{},next{},base{},pos{};
    Table table{{{"recipe",{&recipe,1,"int32"}},{"phase",{&phase,1,"int32"}},
                 {"start",{&start,1,"uint8"}},
                 {"tape",{tape.data(),tape.size(),"uint8"}},{"next_tape",{next.data(),next.size(),"uint8"}},
                 {"base",{base.data(),base.size(),"uint8"}},{"pos",{pos.data(),pos.size(),"uint8"}}}};
    auto memory=std::unique_ptr<ITool>(make_sheet_job_memory());
    const auto bytes=[](double value) { return std::string(reinterpret_cast<const char*>(&value),sizeof(value)); };
    load(*memory,SheetJobMemorySettings{{{bytes(1.),bytes(2.),{0.,0.}},
                                        {bytes(3.),{}, {4.,5.}},{{},{},{0.,0.},true}}});
    Ports p;
    p.run(*memory,&table.object);
    assert(std::memcmp(tape.data(),bytes(1.).data(),8)==0);
    assert(std::memcmp(next.data(),bytes(2.).data(),8)==0);
    recipe=1; phase=1;
    p.run(*memory,&table.object);
    assert(std::memcmp(tape.data(),bytes(1.).data(),8)==0);
    phase=0;
    p.run(*memory,&table.object);
    assert(std::memcmp(tape.data(),bytes(3.).data(),8)==0 && std::memcmp(next.data(),bytes(0.).data(),8)==0);
    assert(std::memcmp(base.data(),bytes(4.).data(),8)==0 && std::memcmp(pos.data(),base.data(),base.size())==0);
    recipe=2; start=1;
    p.run(*memory,&table.object);
    assert(start==0 && std::memcmp(tape.data(),bytes(0.).data(),8)==0);
}
}

int main() {
    timing();
    controls();
    memory();
}
