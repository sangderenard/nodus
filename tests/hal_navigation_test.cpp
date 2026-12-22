#include "house/hal_navigation.h"
#include "house/journey_follow.h"
#include "house/pather.h"
#include "house/pose_change.h"
#include "house/walk_collide.h"
#include "canvas_abi.h"
#include "house_row_test_ports.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include <iostream>
#include <memory>

using namespace studio;
using namespace studio::machines;
using namespace studio::navigation;
using house_test::Ports;
#define CHECK(c) do {if(!(c)){std::cerr<<"Failed line "<<__LINE__<<": "<<#c<<'\n';return 1;}}while(0)
extern "C" ITool* NODUS_PLUGIN_FACTORY_NAME();

int main() {
    std::unique_ptr<ITool> supply(make_hal_supply()), text(make_hal_navigation());
    Ports supply_ports, text_ports;
    supply_ports.available.fill(true);text_ports.available.fill(true);
    for(int i=0;i<3;++i)supply_ports.send(i,std::int32_t{1});
    // The authored HAL socket holds its own chip identity in the inventory.
    std::array<std::int64_t,7> roster{2,1,1,0,0,1,0};
    const std::uint64_t count=roster.size();
    const auto handle=nodus_tensor_create(NODUS_DTYPE_I64,1,&count);
    CHECK(handle && nodus_tensor_write(handle,0,roster.data(),sizeof(roster))==sizeof(roster));
    supply_ports.send(3,handle);supply_ports.available[6]=false;supply_ports.run(*supply);
    for(int pin=4;pin<9;++pin)CHECK(supply_ports.outputs[pin].empty());
    supply_ports.available[6]=true;supply_ports.run(*supply);
    CHECK(!supply_ports.outputs[4].empty());
    auto actual_supply=supply_ports.take<HalSupply>(4);
    CHECK(actual_supply.powered&&actual_supply.connected&&actual_supply.socket);
    for(int pin=5;pin<9;++pin)CHECK(supply_ports.take<HalSupply>(pin)==actual_supply);

    Card map;
    map.rooms={{"west",{{{-2,0,-2},{2,0,0},{0,0,4}}}},
               {"east",{{{0,0,-2},{2,0,0},{0,0,4}}}}};
    map.doors={{0,1,{0,0,0}}};
    map.door_opening_count=1;
    Door physical_door;physical_door.pose=1;physical_door.panels=1;physical_door.axis={0,1,0};physical_door.hinge={0.,0.,-.45};physical_door.open=90.;
    Collider leaf;leaf.pose=1;leaf.center={0,1.,0};leaf.radius={.03,1.,.45};leaf.axes={Vec{1,0,0},Vec{0,1,0},Vec{0,0,1}};
    map.moving_leaves.push_back({0,0,physical_door,{leaf}});
    Routes routes;routes.install(map);
    const ActorNavigation resident{{-1,WalkActor::eye_height,0,WalkActor::eye_height},0,0,true};
    text_ports.send(1,ResidentNavigationReport{resident});text_ports.send(2,routes.decisions_at(resident.room,resident.position));
    text_ports.send(5,actual_supply);
    const auto command=[&](std::uint64_t ticket,std::string_view value) {
        HalNavigationOrder order{ticket};std::copy(value.begin(),value.end(),order.command.begin());
        text_ports.send(0,order);text_ports.run(*text);text_ports.run(*text);
    };
    command(1,"inspect");
    CHECK(!text_ports.outputs[4].empty());
    const auto overview=text_ports.take<HalNavigationReply>(4);
    CHECK(overview.status==HalNavigationStatus::observed&&overview.room==0&&std::string(overview.text.data()).find("east")!=std::string::npos);
    command(2,"go east");
    CHECK(!text_ports.outputs[3].empty());
    const auto request=text_ports.take<JourneyRequest>(3);
    CHECK(request.ticket==2&&request.room==0&&request.portal==0&&text_ports.outputs[4].empty());
    // The actual Pather row sends power before its plan even if both arrive
    // on the same turn. Both messages share one native tensor FIFO.
    std::unique_ptr<ITool> pather(NODUS_PLUGIN_FACTORY_NAME());
    MemoryOutputArchive map_bytes;CHECK(map.serialize(map_bytes));
    MemoryInputArchive map_source(map_bytes.bytes);CHECK(pather->deserialize(map_source));
    Ports plan_ports;plan_ports.available.fill(true);
    plan_ports.send(11,ResidentNavigationReport{resident});plan_ports.send(15,actual_supply);plan_ports.send(12,request);
    plan_ports.available[13]=false;plan_ports.available[16]=false;plan_ports.run(*pather);
    CHECK(plan_ports.outputs[13].empty()&&plan_ports.outputs[16].empty());
    CHECK(plan_ports.inputs[12].size()==1); // wait for the actual Walker opening sample
    const std::uint64_t door_count=1;
    const auto openings_handle=nodus_tensor_create(NODUS_DTYPE_F64,1,&door_count);
    const double observed_opening=0.;
    CHECK(openings_handle&&nodus_tensor_write(openings_handle,0,&observed_opening,sizeof(observed_opening))==sizeof(observed_opening));
    plan_ports.send(17,openings_handle);
    plan_ports.available[18]=false;plan_ports.run(*pather);
    CHECK(plan_ports.inputs[17].size()==1&&plan_ports.inputs[12].size()==1);
    plan_ports.available[18]=true;
    plan_ports.available[16]=true;
    plan_ports.available[13]=true;plan_ports.run(*pather);
    CHECK(plan_ports.outputs[13].size()==1);
    CHECK(plan_ports.take<std::uint64_t>(18)==openings_handle);
    nodus_tensor_destroy(openings_handle);
    CHECK(plan_ports.take<ResidentNavigationReport>(16).actor.room==resident.room);
    auto supply_handle=plan_ports.take<std::uint64_t>(13);
    ResidentJourneyKind kind{};
    HalSupply forwarded{};
    CHECK(nodus_tensor_read(supply_handle,0,&kind,sizeof(kind))==sizeof(kind)&&kind==ResidentJourneyKind::supply);
    CHECK(nodus_tensor_read(supply_handle,sizeof(kind),&forwarded,sizeof(forwarded))==sizeof(forwarded)&&forwarded==actual_supply);
    for(int i=0;i<1000&&plan_ports.outputs[13].empty();++i)plan_ports.run(*pather);
    CHECK(!plan_ports.outputs[13].empty());
    const auto plan_handle=plan_ports.take<std::uint64_t>(13);
    CHECK(nodus_tensor_read(plan_handle,0,&kind,sizeof(kind))==sizeof(kind)&&kind==ResidentJourneyKind::plan);

    // Match the authored house: one driven curtain, one independent bake
    // walker and five neural actors. Their original contacts all survive.
    WalkCollideSettings config;config.resident=true;config.player=true;config.separate_bake=true;
    config.driven={0};config.world.curtains.resize(1);config.world.curtains[0].socket=0;config.world.poses={identity};
    config.eye={-1,WalkActor::eye_height,0};config.target={0,WalkActor::eye_height,0};
    config.world.minimum={-2.,0.,-2.};config.world.maximum={2.,4.,2.};
    config.world.sensitivity=.0025;config.world.move_speed=2.;config.local_room=0;
    for(int i=0;i<5;++i)config.actors.push_back({"NN-"+std::to_string(i+1),config.eye,0});
    for(const auto& room:map.rooms)config.places.push_back({room.name,room.floor});
    MemoryOutputArchive walk_bytes;CHECK(config.serialize(walk_bytes));
    MemoryInputArchive walk_source(walk_bytes.bytes);WalkCollideTool walker;CHECK(walker.deserialize(walk_source));
    CHECK(walker.row_port_count()==GP_CANVAS_ROW_PORT_STRIDE&&walker.row_port_count()==WalkCollideTool::configured_port_count(config));
    CHECK(walker.resident_navigation_pin()==62&&std::string(walker.row_port(62).name)=="Resident navigation"&&
          std::string(walker.row_port(63).name)=="Resident journey plan");
    for(int i=0;i<5;++i)CHECK(std::string(walker.row_port(walker.actor_observation_pin()+i).name)=="NN-"+std::to_string(i+1)+" observation");
    Ports walker_ports;walker_ports.available.fill(true);
    ToolTableObject object{};object.field=[](void*,const char*,std::uint64_t* n,const char** storage)->void*{*n=0;*storage=nullptr;return nullptr;};
    walker_ports.send(WalkCollideTool::resident_place_pin,ResidentPlace{1.,0.,0.,{-1,0,0},0.});
    walker_ports.send(63,supply_handle);walker_ports.run(walker,&object);
    walker_ports.send(63,plan_handle);walker_ports.run(walker,&object);
    while(!walker_ports.outputs[62].empty())CHECK(!walker_ports.take<ResidentNavigationReport>(62).completed);
    // Turn power off while the route is active, hold the terminal report
    // under backpressure, and publish it exactly once when the edge opens.
    plan_ports.send(15,HalSupply{0,1,1});plan_ports.run(*pather);
    CHECK(!plan_ports.outputs[13].empty());
    walker_ports.send(63,plan_ports.take<std::uint64_t>(13));
    walker_ports.available[62]=false;walker_ports.run(walker,&object);
    walker_ports.available[62]=true;walker_ports.run(walker,&object);walker_ports.run(walker,&object);
    int completions=0;
    while(!walker_ports.outputs[62].empty()) {
        const auto report=walker_ports.take<ResidentNavigationReport>(62);
        if(report.completed){++completions;CHECK(report.result.ticket==request.ticket&&report.result.status==0&&report.result.action==JourneyAction::cancelled);}
    }
    CHECK(completions==1);
    // Pather must preserve terminal delivery while a following observation
    // waits in the input FIFO, without duplicating either report.
    const JourneyResult terminal{request.ticket,0,0,0,JourneyAction::cancelled,{-1,WalkActor::eye_height,0},0};
    plan_ports.available[16]=false;
    plan_ports.send(11,ResidentNavigationReport{resident,terminal,true});
    plan_ports.send(11,ResidentNavigationReport{resident});
    plan_ports.run(*pather);plan_ports.run(*pather);
    CHECK(plan_ports.inputs[11].size()==1&&plan_ports.outputs[16].empty());
    plan_ports.available[16]=true;plan_ports.run(*pather);plan_ports.run(*pather);
    CHECK(plan_ports.outputs[16].size()==2);
    const auto completed=plan_ports.take<ResidentNavigationReport>(16);
    CHECK(completed.completed&&completed.result.ticket==terminal.ticket&&!plan_ports.take<ResidentNavigationReport>(16).completed);
    RoomSearch search;
    const auto plan=routes.begin_actor_journey(request,search,resident.position,resident.room);
    CHECK(plan.action==JourneyAction::approach_portal);
    for(int i=0;i<1000&&!search.step(map,64);++i){}
    auto waypoints=routes.complete_actor_journey(plan,search,resident.room);
    CHECK(!waypoints.empty()&&waypoints.back()[0]>.25);
    WalkWorld world;
    world.minimum={-2.,0.,-2.};world.maximum={2.,4.,2.};world.move_speed=2.;world.sensitivity=.0025;
    for(auto name:{"dt","position_x","position_y","position_z","velocity_y","minimum_y"})
        world.physics_in[name]=world.inputs.size(),world.inputs.push_back(0.);
    for(const auto& room:map.rooms)for(const auto& floor:room.floor)world.surfaces.push_back({floor.origin,floor.u,floor.v});
    WalkActor actor;actor.position={resident.position.x,resident.position.y,resident.position.z};
    JourneyFollower follower;follower.start(plan,std::move(waypoints));
    std::optional<JourneyResult> result;
    for(int i=0;i<2000&&!result;++i)result=follower.tick(world,actor,.02);
    CHECK(result&&result->status&&result->arrival_room==1&&result->eye[0]>.25);
    text_ports.send(1,ResidentNavigationReport{resident,*result,true});text_ports.run(*text);
    CHECK(!text_ports.outputs[4].empty());
    const auto arrival=text_ports.take<HalNavigationReply>(4);
    CHECK(arrival.status==HalNavigationStatus::arrived&&arrival.ticket==2&&arrival.room==1&&arrival.eye==result->eye);
    supply_ports.send(0,std::int32_t{0});supply_ports.run(*supply);
    CHECK(!supply_ports.outputs[4].empty());
    actual_supply=supply_ports.take<HalSupply>(4);
    CHECK(!actual_supply.powered&&actual_supply.connected&&actual_supply.socket);
    for(int pin=5;pin<9;++pin)CHECK(supply_ports.take<HalSupply>(pin)==actual_supply);
    text_ports.send(5,actual_supply);command(3,"go east");
    CHECK(!text_ports.outputs[4].empty());
    CHECK(text_ports.take<HalNavigationReply>(4).status==HalNavigationStatus::refused&&text_ports.outputs[3].empty());
    // The actual native Pather refuses to consume a route until its initial
    // geometry backup arrives, then replaces a moved non-door obstacle from
    // the latest pose on that same FIFO.
    Card movable;
    movable.rooms=map.rooms;movable.doors=map.doors;movable.live_pose_backup=true;
    Collider partition;partition.pose=1;partition.center={0,1.5,0};partition.radius={.1,1.5,2.};
    partition.axes={Vec{1,0,0},Vec{0,1,0},Vec{0,0,1}};partition.update(identity);
    movable.solids={partition};
    MemoryOutputArchive moved_bytes;CHECK(movable.serialize(moved_bytes));
    MemoryInputArchive moved_source(moved_bytes.bytes);
    std::unique_ptr<ITool> moving_path(NODUS_PLUGIN_FACTORY_NAME());CHECK(moving_path->deserialize(moved_source));
    Ports moving_ports;moving_ports.available[6]=true;
    moving_ports.send(0,resident.position);moving_ports.send(5,JourneyRequest{101,0,0});moving_ports.run(*moving_path);
    CHECK(moving_ports.inputs[5].size()==1&&moving_ports.outputs[6].empty());
    auto distant=identity;distant[12]=10.f;
    moving_ports.send(19,pose_changes_tensor({{1,pose_replace,distant}}));
    for(int i=0;i<1000&&moving_ports.outputs[6].empty();++i)moving_ports.run(*moving_path);
    CHECK(!moving_ports.outputs[6].empty());
    auto path=moving_ports.take<std::uint64_t>(6);JourneyHeader moving_plan{};
    CHECK(nodus_tensor_read(path,0,&moving_plan,sizeof(moving_plan))==sizeof(moving_plan));nodus_tensor_destroy(path);
    CHECK(moving_plan.ticket==101&&moving_plan.action==JourneyAction::approach_portal&&moving_plan.count>1);
    moving_ports.send(19,pose_changes_tensor({{1,pose_replace,identity}}));
    moving_ports.send(5,JourneyRequest{102,0,0});
    for(int i=0;i<1000&&moving_ports.outputs[6].empty();++i)moving_ports.run(*moving_path);
    CHECK(!moving_ports.outputs[6].empty());path=moving_ports.take<std::uint64_t>(6);
    CHECK(nodus_tensor_read(path,0,&moving_plan,sizeof(moving_plan))==sizeof(moving_plan));nodus_tensor_destroy(path);
    CHECK(moving_plan.ticket==102&&moving_plan.action==JourneyAction::blocked&&moving_plan.count==0);
    std::cout<<"HAL native supplies, admitted text portal request, actual continuous walker arrival and power-off refusal passed\n";
}
