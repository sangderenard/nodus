// Focused tests for the placed sheet boards' existing timing card, face buttons and prepared job memory.
#include "house/studio_set.h"
#include "house/walk_signals.h"
#include "module_library/source/tools/house/board_timing_card.h"
#include "module_library/source/tools/house/board_controls.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "module_library/source/tools/house/inventory.h"
#include "nodus_shell_contract.h"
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
void integer_photo_selector() {
    auto observer = std::unique_ptr<ITool>(make_board_controls());
    BoardPhotoState state;
    std::strcpy(state.field.data(), "layers");
    std::strcpy(state.visual.layer.data(), "lab/compute/phong.knob_layers");
    state.kind = BoardPhotoState::selector;
    state.keys = 4;
    load(*observer, BoardPhotoSettings{{state}});
    std::int64_t setting = 1;
    Table table{{{"layers", {&setting, 1, "int64"}}}};
    Ports ports;
    ports.available[1] = true;
    ports.run(*observer, &table.object);
    assert(ports.take<PhotoVisualState>(1).key == 1);
    setting = 3; // The board's own result after its panel handles a switch command.
    ports.run(*observer, &table.object);
    const auto changed = ports.take<PhotoVisualState>(1);
    assert(changed.key == 3 && std::string_view(changed.layer.data()) == state.visual.layer.data());
}
void measured_turns() {
    auto row = std::unique_ptr<ITool>(make_board_controls());
    BoardPhotoSettings photos;
    auto& layer = photos.states.emplace_back();
    layer.kind = BoardPhotoState::position;
    layer.keys = 31;
    photos.measurement(0, "readings", 1, 0., 3000.);
    load(*row, photos);
    double turns{}, readings[]{3000., 100.};
    Table table{{{"readings", {readings,2,"float64"}}, {"load", {&turns,1,"float64"}}}};
    Ports ports;
    ports.available[1] = true;
    BoardControl movement{};
    std::ranges::copy(std::string_view("load"), movement.field.begin());
    movement.op = BoardControl::turn;
    auto desk = std::unique_ptr<ITool>(make_control_desk());
    ControlFace dial{0,"load",{1.,0.,0.},{0.,1.,0.},{0.,0.,1.},{-1.,0.,0.},{.03,.02}};
    dial.identity = "console/load";
    dial.steps = ControlSteps::real;
    dial.steps_offset = offsetof(BoardControl,value);
    movement.value = 1.;
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(&movement);
    dial.native_packet.assign(bytes, bytes + sizeof(movement));
    load(*desk, ControlDeskSettings{1,{dial},{},0,false,true});
    Ports io;
    io.available[1] = true;
    io.send(4,InventoryPickupRay{{0.,0.,0.},{1.,0.,0.},1.65,-1});
    for (int steps : {-4, 2, 0}) {
        PhotoControlUse use{};
        std::ranges::copy(dial.identity, use.identity.begin());
        use.steps = steps;
        io.send(9, use);
        io.run(*desk);
        const auto command = io.take<BoardControl>(1);
        assert(command.op == BoardControl::turn && command.value == (steps ? steps : 1));
        if (steps) ports.send(0, command);
    }
    ports.run(*row, &table.object);
    assert(turns == -2. && ports.take<PhotoVisualState>(1).key == 1);
    ports.run(*row, &table.object);
    assert(turns == 0. && ports.take<PhotoVisualState>(1).key == 1);
    readings[1] = 2900.;
    ports.run(*row, &table.object);
    assert(ports.take<PhotoVisualState>(1).key == 29);
    layer.keys = 9;
    photos.measurement(0, "readings", 0, .05, 4.);
    load(*row, photos);
    for (auto [value, key] : {std::pair{.05,0}, {2.025,4}, {4.,8}}) {
        readings[0] = value;
        ports.run(*row, &table.object);
        assert(ports.take<PhotoVisualState>(1).key == key);
    }
}
void controls() {
    auto desk=std::unique_ptr<ITool>(make_control_desk());
    auto buttons=std::unique_ptr<ITool>(make_board_controls());
    const ControlFace face{0,"start",{1.,0.,0.},{0.,1.,0.},{0.,0.,1.},{-1.,0.,0.},{.03,.02}};
    load(*desk,ControlDeskSettings{1,{face}});
    const InventoryPickupRay ray{{0.,0.,0.},{1.,0.,0.},1.65,-1};
    Ports input,board;
    {   // The A/V head has the signed V contact but retains its own device path.
        auto av = std::unique_ptr<ITool>(make_control_desk());
        ControlFace dial=face;
        dial.identity="rack/dial";
        dial.native_output=0;
        dial.native_packet.resize(sizeof(std::int64_t));
        dial.steps=ControlSteps::integer64;
        load(*av,ControlDeskSettings{1,{dial},{sizeof(std::int64_t)},0,false,true});
        const int aim=5, photo=aim+5;
        assert(av->row_port_count()==photo+1);
        Ports io;
        io.available[4]=true;
        PhotoControlUse use{};
        std::ranges::copy(dial.identity,use.identity.begin());
        use.steps=-3;
        io.send(photo,use);
        io.run(*av);
        assert(io.outputs[4].empty());
        io.send(aim,ray);
        io.send(photo,use);
        io.run(*av);
        assert(io.take<std::int64_t>(4)==-3);
    }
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

    // Mere targeting uses the same ray but never fires a control or picks up an item.
    input.available[5]=true;
    input.send(4,ray);
    input.run(*desk);
    const auto blue=input.take<NodusShellPointer>(5);
    assert(blue.rgba[2]>blue.rgba[0] && blue.rgba[3]==255);
    assert(input.outputs[1].empty() && input.outputs[3].empty());
    input.send(4,blocked);
    input.run(*desk);
    const auto neutral=input.take<NodusShellPointer>(5);
    assert(neutral.rgba[0]==neutral.rgba[2]);
    assert(input.outputs[1].empty() && input.outputs[3].empty());
    // Two different admitted actors use the identical physical face. A miss retains the custody slot.
    input.send(6,ActorUseRay{ray,2});input.send(6,ActorUseRay{ray,3});
    input.run(*desk);
    assert(input.take<BoardControl>(1).op==BoardControl::pulse&&input.take<BoardControl>(1).op==BoardControl::pulse);
    input.send(6,ActorUseRay{blocked,3});input.run(*desk);
    assert(input.outputs[7].empty());
    input.available[7]=true;input.run(*desk);
    const auto remote_miss=input.take<ActorUseRay>(7);
    assert(remote_miss.actor==3&&remote_miss.ray.reach==blocked.reach);
    input.send(6,ActorUseRay{ray,{2,true}});input.run(*desk);
    assert(input.outputs[1].empty()&&input.outputs[7].empty());
    auto allowed=face;allowed.guest_allowed=true;
    load(*desk,ControlDeskSettings{1,{allowed}});
    input.send(6,ActorUseRay{ray,{2,true}});input.run(*desk);
    assert(input.take<BoardControl>(1).op==BoardControl::pulse);
    input.send(6,ActorUseRay{blocked,{2,true}});input.run(*desk);
    assert(input.take<ActorUseRay>(7).actor.guest==1);

    // A button on a lamp stand that is turned a quarter and carried off is pressed where it now is, and there only.
    {
        auto moved=std::unique_ptr<ITool>(make_control_desk());
        auto knob=face; knob.pose=7;
        load(*moved,ControlDeskSettings{1,{knob}});
        const studio_set::Place built{{1.5,-1.,0.},-90.},now{{4.,-.5,3.},0.};
        const auto pose=studio_set::pose_between(built,now);
        Ports p; p.available[1]=p.available[3]=true;
        p.send(8,WalkEdit{WalkEdit::pose,7,0,pose}); p.send(8,WalkEdit{WalkEdit::pose,6,0,{}});
        p.send(2,ray); p.run(*moved);
        assert(p.outputs[1].empty() && p.take<InventoryPickupRay>(3).eye==ray.eye);
        const auto at=studio_set::moved(pose,face.center);
        p.send(2,InventoryPickupRay{{at[0],at[1],at[2]+1.},{0.,0.,-1.},1.65,-1}); p.run(*moved);
        assert(p.take<BoardControl>(1).op==BoardControl::pulse && p.outputs[3].empty());
    }

    // Existing machine port records use the same aimed surface and backpressure.
    auto mixed=std::unique_ptr<ITool>(make_control_desk());
    ControlFace native=face;
    native.native_output=0;
    const std::array<std::int32_t,2> control{3,-1};
    const auto* bytes=reinterpret_cast<const std::uint8_t*>(control.data());
    native.native_packet.assign(bytes,bytes+sizeof(control));
    load(*mixed,ControlDeskSettings{1,{native},{sizeof(control)}});
    Ports native_ports;
    native_ports.send(2,ray);
    native_ports.run(*mixed);
    assert(native_ports.outputs[4].empty());
    native_ports.available[4]=true;
    native_ports.run(*mixed);
    assert((native_ports.take<std::array<std::int32_t,2>>(4)==control));
    assert(native_ports.outputs[1].empty());

    // An actor-addressed physical control uses the same ray selector and
    // ordinary raw output. Local/remote actions retain distinct custody slots.
    ControlFace reloader=face;
    reloader.field="reload";
    reloader.native_output=0;
    reloader.native_packet.assign(sizeof(std::uint64_t),0);
    reloader.actor_offset=0;
    load(*mixed,ControlDeskSettings{1,{reloader},{sizeof(std::uint64_t)},2});
    Ports reload;
    reload.send(2,ray); reload.send(7,ActorUseRay{ray,5});
    reload.run(*mixed);
    assert(reload.outputs[4].empty());
    reload.available[4]=true; reload.run(*mixed);
    assert(reload.take<std::uint64_t>(4)==2 && reload.take<std::uint64_t>(4)==5);

    auto camera_desk=std::unique_ptr<ITool>(make_control_desk());
    const std::array<double,3> camera_order{9.,2.,0.};
    const auto* tensor_bytes=reinterpret_cast<const std::uint8_t*>(camera_order.data());
    native.native_packet.assign(tensor_bytes,tensor_bytes+sizeof(camera_order));
    load(*camera_desk,ControlDeskSettings{1,{native},{-1}});
    Ports camera_ports;
    camera_ports.send(2,ray);
    camera_ports.available[4]=true;
    camera_ports.run(*camera_desk);
    const auto tensor=camera_ports.take<std::uint64_t>(4);
    std::array<double,3> delivered{};
    assert(nodus_tensor_read(tensor,0,delivered.data(),sizeof(delivered))==sizeof(delivered));
    assert(delivered==camera_order);
    nodus_tensor_destroy(tensor);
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

#include <set>
#include "rack_photo_controls_test.h"

int main(int argc, char** argv) {
    if (argc==5 && std::string_view(argv[1])=="--album")
        return check_album(argv[2],argv[3],argv[4]);
    if (argc==4 && std::string_view(argv[1])=="--rack") {
        return rack_photo(argv[2],argv[3]);
    }
    if (argc!=1) return 2;
    integer_photo_selector();
    measured_turns();
    timing();
    controls();
    memory();
}
