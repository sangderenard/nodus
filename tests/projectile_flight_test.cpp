// Native flight custody and exact posed crossing/material receipt correlation.
// Geometry and law replies are controlled fixture records, not substitutes for
// the pending actual collision compiler product in the running house.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house/projectile_flight.h"
#include "house/data_dish.h"
#include "house_row_test_ports.h"
#include <fstream>
#include <memory>

using namespace studio::machines;
using house_test::Ports;

template<class T> void configure(ITool& row,const T& settings) {
    MemoryOutputArchive out;assert(settings.serialize(out));MemoryInputArchive in(out.bytes);assert(row.deserialize(in));
}

int main(int argc,char** argv) {
    const BallisticMaterialProfile profile{1.6e9,350e6,1.4e9,7850.,.22,58.,1,0,.008};
    auto owner=std::unique_ptr<ITool>(make_projectile_flight());
    configure(*owner,ProjectileFlightSettings{{{"steel-plate","plate",profile}},2});
    if(argc==2) {
        std::ifstream file(argv[1],std::ios::binary);assert(file);
        const std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(file)),std::istreambuf_iterator<char>());
        MemoryInputArchive input(data);assert(owner->deserialize(input));
    }
    auto trigger=std::unique_ptr<ITool>(make_projectile_trigger());
    ShotCartridge cartridge{};std::strcpy(cartridge.calibre.data(),"fixture");cartridge.mass_kg=.008;
    cartridge.diameter_m=.009;cartridge.length_m=.015;cartridge.muzzle_m_s=100.;cartridge.hardness_pa=.6e9;
    configure(*trigger,ProjectileTriggerSettings{{cartridge},1});
    ShotRequest request{};request.ticket=17;request.direction={1.,0.,0.};request.calibre=cartridge.calibre;
    Ports firing;firing.available[3]=true;firing.send(2,ActorShotRequest{request,4,8});firing.run(*trigger);
    const auto launch=firing.take<ActorShotLaunch>(3);
    assert(launch.launch.status==ShotLaunch::Status::accepted);

    Ports ports;ports.available[10]=true;ports.send(0,launch);ports.run(*owner);
    const auto ready=ports.take<ProjectileFlightProgress>(10);
    assert(ready.actor==4&&ready.item==8&&ready.state.shot==1&&ready.status==ProjectileFlightProgress::Status::ready);
    auto clock=std::unique_ptr<ITool>(make_projectile_clock());
    configure(*clock,ProjectileClockSettings{.01,1.2,.3,9.81,{0.,0.,0.}});
    Ports timing;
    ToolStackContext clock_tick{};
    clock_tick.row_ports=&timing.access;
    clock_tick.dt=.005;
    const auto run_clock=[&](){clock->execute_stack(clock_tick);assert(clock_tick.succeeded);};
    timing.send(0,ready);run_clock();
    timing.send(1,RecordedGeometryReference{13,22});run_clock();
    run_clock();assert(timing.outputs[2].empty()); // FIFO still blocked, preserve credit
    timing.available[2]=true;run_clock();
    const auto scheduled=timing.take<ProjectileFlightTick>(2);
    assert(scheduled.ticket==17&&scheduled.shot==1&&scheduled.dt_s==.01&&
           scheduled.geometry_stream==13&&scheduled.geometry_sequence==22);
    run_clock();assert(timing.outputs[2].empty()); // no duplicate advance while prior completion is pending
    ProjectileFlightTick tick{17,1,{0.,0.,0.},1.2,.3,9.81,.01,0.,13,22};
    ports.send(1,tick);ports.run(*owner);assert(ports.outputs[2].empty());
    ports.available[2]=true;ports.run(*owner);
    const auto advance=ports.take<FlightAdvance>(2);
    assert(advance.state.ticket==17&&advance.state.shot==1&&advance.dt_s==tick.dt_s);
    FlightSegment segment{};segment.start=advance.state.position;segment.end=advance.state;
    segment.end.position={1.,0.,0.};segment.end.flight_s=.01;segment.dt_s=.01;segment.speed_m_s=100.;segment.kinetic_energy_j=40.;
    auto stale=segment;stale.end.ticket=99;ports.send(3,stale);ports.send(3,segment);ports.run(*owner);
    assert(ports.outputs[4].empty());ports.available[4]=true;ports.run(*owner);
    const auto posed_query=ports.take<ProjectileGeometryQuery>(4);
    assert(posed_query.segment.end.position==segment.end.position&&posed_query.geometry_stream==13&&posed_query.geometry_sequence==22);
    ProjectileGeometryResult crossing{};crossing.segment=segment;crossing.geometry_stream=13;crossing.geometry_sequence=22;
    crossing.kind=ProjectileGeometryResult::Kind::crossing;crossing.traversal={17,1,42,0,{.25,0.,0.},{.5,0.,0.},{-1.,0.,0.},.25,.5};
    auto wrong=crossing;wrong.traversal.shot=3;ports.send(5,wrong);
    wrong=crossing;wrong.geometry_sequence=21;ports.send(5,wrong);ports.send(5,crossing);ports.run(*owner);
    assert(ports.outputs[6].empty());ports.available[6]=true;ports.run(*owner);
    const auto query=ports.take<MaterialQuery>(6);assert(query.by==1&&query.instance==42);
    MaterialAnswer answer{};answer.ticket=query.ticket;answer.material=3;answer.assignment.instance=42;
    answer.assignment.material=3;std::strcpy(answer.name,"steel-plate");answer.assignment.worn_depth_m=.001;
    auto old=answer;old.ticket++;ports.send(7,old);ports.send(7,answer);ports.run(*owner);
    assert(ports.outputs[8].empty());ports.available[8]=true;ports.run(*owner);
    const auto bound=ports.take<BoundProjectileImpact>(8);
    assert(bound.actor==4&&bound.item==8&&bound.ordinal==1&&bound.geometry_stream==13&&bound.geometry_sequence==22);
    assert(bound.traversal.instance==42&&bound.material.assignment.worn_depth_m==.001&&bound.terminal.toughness_j_m3==profile.toughness_j_m3);
    assert(bound.segment.end.ticket==17&&ports.outputs[10].empty());
    assert(bound.advance.state.position==advance.state.position&&bound.advance.state.velocity==advance.state.velocity&&
           bound.advance.dt_s==advance.dt_s&&bound.advance.air_density_kg_m3==advance.air_density_kg_m3);
    ProjectileFlightResolution resolution{};resolution.state=segment.end;resolution.state.position={.5,0.,0.};
    resolution.geometry_stream=13;resolution.geometry_sequence=22;resolution.ordinal=2;resolution.continued=1;
    ports.send(9,resolution);ports.run(*owner);assert(ports.outputs[10].empty()); // old or mismatched impact cannot advance the flight
    resolution.ordinal=1;ports.send(9,resolution);ports.run(*owner);
    assert(ports.take<ProjectileFlightProgress>(10).state.position==resolution.state.position);
    // A stale clock packet must not apply a second advance at the new flight time.
    ports.send(1,tick);ports.run(*owner);assert(ports.outputs[2].empty());
    tick.expected_flight_s=.01;tick.geometry_sequence=23;ports.send(1,tick);ports.run(*owner);
    assert(ports.take<FlightAdvance>(2).state.position==resolution.state.position);
    segment.start=resolution.state.position;segment.end=resolution.state;segment.end.position={1.5,0.,0.};segment.end.flight_s=.02;
    ports.send(3,segment);ports.run(*owner);ports.take<ProjectileGeometryQuery>(4);
    crossing.segment=segment;crossing.geometry_sequence=23;crossing.traversal.entry={.75,0.,0.};crossing.traversal.exit={1.,0.,0.};
    ports.send(5,crossing);ports.run(*owner);
    answer.ticket=ports.take<MaterialQuery>(6).ticket;std::strcpy(answer.name,"uncharacterized-material");
    ports.send(7,answer);ports.run(*owner);
    const auto blocked=ports.take<ProjectileFlightProgress>(10);
    assert(blocked.status==ProjectileFlightProgress::Status::material_unavailable&&ports.outputs[8].empty());
    assert(blocked.state.position==resolution.state.position); // no fake crossing consequence or free traversal
    timing.send(0,blocked);run_clock();run_clock();assert(timing.outputs[2].empty());
}
