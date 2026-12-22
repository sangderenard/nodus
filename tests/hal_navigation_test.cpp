#include "house/hal_navigation.h"
#include "house/journey_follow.h"
#include "house/pather.h"
#include "house_row_test_ports.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include <iostream>
#include <memory>

using namespace studio;
using namespace studio::machines;
using namespace studio::navigation;
using house_test::Ports;
#define CHECK(c) do {if(!(c)){std::cerr<<"Failed line "<<__LINE__<<": "<<#c<<'\n';return 1;}}while(0)

int main() {
    std::unique_ptr<ITool> supply(make_hal_supply()), text(make_hal_navigation());
    Ports supply_ports, text_ports;
    supply_ports.available.fill(true);text_ports.available.fill(true);
    for(int i=0;i<3;++i)supply_ports.send(i,std::int32_t{1});
    // A native inventory roster with two items; the first is the socket,
    // and its installed entry points at the second item.
    std::array<std::int64_t,7> roster{2,1,1,0,0,2,0};
    const std::uint64_t count=roster.size();
    const auto handle=nodus_tensor_create(NODUS_DTYPE_I64,1,&count);
    CHECK(handle && nodus_tensor_write(handle,0,roster.data(),sizeof(roster))==sizeof(roster));
    supply_ports.send(3,handle);supply_ports.run(*supply);
    CHECK(!supply_ports.outputs[4].empty());
    auto actual_supply=supply_ports.take<HalSupply>(4);
    CHECK(actual_supply.powered&&actual_supply.connected&&actual_supply.socket);

    Card map;
    map.rooms={{"west",{{{-2,0,-2},{2,0,0},{0,0,4}}}},
               {"east",{{{0,0,-2},{2,0,0},{0,0,4}}}}};
    map.doors={{0,1,{0,0,0}}};
    Routes routes;routes.install(map);
    const ActorNavigation resident{{-1,WalkActor::eye_height,0,WalkActor::eye_height},0,0,true};
    text_ports.send(1,resident);text_ports.send(2,routes.decisions_at(resident.room,resident.position));
    text_ports.send(6,actual_supply);
    const auto command=[&](std::uint64_t ticket,std::string_view value) {
        HalNavigationOrder order{ticket};std::copy(value.begin(),value.end(),order.command.begin());
        text_ports.send(0,order);text_ports.run(*text);text_ports.run(*text);
    };
    command(1,"inspect");
    CHECK(!text_ports.outputs[5].empty());
    const auto overview=text_ports.take<HalNavigationReply>(5);
    CHECK(overview.status==HalNavigationStatus::observed&&overview.room==0&&std::string(overview.text.data()).find("east")!=std::string::npos);
    command(2,"go east");
    CHECK(!text_ports.outputs[4].empty());
    const auto request=text_ports.take<JourneyRequest>(4);
    CHECK(request.ticket==2&&request.room==0&&request.portal==0&&text_ports.outputs[5].empty());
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
    text_ports.send(3,*result);text_ports.run(*text);
    CHECK(!text_ports.outputs[5].empty());
    const auto arrival=text_ports.take<HalNavigationReply>(5);
    CHECK(arrival.status==HalNavigationStatus::arrived&&arrival.ticket==2&&arrival.room==1&&arrival.eye==result->eye);
    supply_ports.send(0,std::int32_t{0});supply_ports.run(*supply);
    CHECK(!supply_ports.outputs[4].empty());
    actual_supply=supply_ports.take<HalSupply>(4);
    CHECK(!actual_supply.powered&&actual_supply.connected&&actual_supply.socket);
    text_ports.send(6,actual_supply);command(3,"go east");
    CHECK(!text_ports.outputs[5].empty());
    CHECK(text_ports.take<HalNavigationReply>(5).status==HalNavigationStatus::refused&&text_ports.outputs[4].empty());
    std::cout<<"HAL native supplies, admitted text portal request, actual continuous walker arrival and power-off refusal passed\n";
}
