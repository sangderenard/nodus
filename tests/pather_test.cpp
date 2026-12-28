#include "house/pather.h"
#include "house/journey_follow.h"
#include "house/fps_pather.h"
#include "house/archive_node.h"
#include "house/pose_change.h"
#include <chrono>
#include <fstream>
#include <sstream>
#include <iostream>
using namespace studio;
using namespace studio::navigation;
#define CHECK(c) do { if (!(c)) { std::cerr<<"Failed line "<<__LINE__<<": "<<#c<<"\n"; return 1; } } while(0)

// Optional exported PATH settings fixture for inspecting the actual house.
int main(int argc,char** argv) {
    if (argc==2 || argc==3) {
        FileInputArchive input(argv[1]);
        Card fixture;
        CHECK(fixture.deserialize(input));
        for(auto& b:fixture.solids) b.update(identity);
        if (argc==3) {
            std::ifstream package(argv[2]);
            CHECK(package);
            std::vector<Support> surfaces;
            for (std::string line;std::getline(package,line);) {
                if (!line.starts_with("surface ")) continue;
                std::istringstream row(line.substr(8));
                Support surface{};
                row>>surface.origin[0]>>surface.origin[1]>>surface.origin[2]
                   >>surface.u[0]>>surface.u[1]>>surface.u[2]
                   >>surface.v[0]>>surface.v[1]>>surface.v[2];
                if (!row) continue;
                row>>surface.pose;
                surface.u=surface.u-surface.origin;
                surface.v=surface.v-surface.origin;
                surfaces.push_back(surface);
            }
            fixture.locate_stair_treads(surfaces);
            auto room=[&](const std::string& name) {
                return int(std::ranges::find_if(fixture.rooms,[&](const Room& r){return r.name==name;})-fixture.rooms.begin());
            };
            const int upper=room("entry_gallery"), lower=room("laundry"), rumpus=room("rumpus_room");
            CHECK(upper<int(fixture.rooms.size()) && lower<int(fixture.rooms.size()) && rumpus<int(fixture.rooms.size()));
            auto portal=[&](int a,int b) {
                return int(std::ranges::find_if(fixture.doors,[&](const Portal& p) {
                    return (p.a==a && p.b==b) || (p.a==b && p.b==a);
                })-fixture.doors.begin());
            };
            const auto stairs=portal(upper,lower), onward=portal(lower,rumpus);
            CHECK(stairs<int(fixture.doors.size()) && onward<int(fixture.doors.size()));
            CHECK(std::ranges::count_if(fixture.stair_treads,[&](const StairTread& t){return t.portal==stairs;})>=10);
            const auto landing=fixture.doors[stairs].at(upper);
            fixture.spawn=upper;
            Routes actual;
            actual.install(fixture);
            actual.observe({landing[0]+.5,landing[1]+WalkActor::eye_height,landing[2],WalkActor::eye_height});
            RoomSearch search;
            auto down=actual.begin_journey({101,upper,stairs},search);
            CHECK(down.action==JourneyAction::approach_portal);
            for(int i=0;i<100000&&!search.step(fixture,4096);++i){}
            auto path=actual.complete_journey(down,search);
            CHECK(!path.empty() && path.back()[0]<fixture.doors[stairs].at(lower)[0]);
            auto foot=path.back();
            actual.observe({foot[0],foot[1]+WalkActor::eye_height,foot[2],WalkActor::eye_height});
            CHECK(actual.room()==lower);
            auto next=actual.begin_journey({102,lower,onward},search);
            CHECK(next.action==JourneyAction::approach_portal);
            for(int i=0;i<100000&&!search.step(fixture,4096);++i){}
            path=actual.complete_journey(next,search);
            CHECK(!path.empty());
            for (const auto& point:path) CHECK(!fixture.on_stair(lower,point[0],point[2]));
            std::cout<<"Basement stair treads "<<fixture.stair_treads.size()<<", landing "<<foot[0]<<","<<foot[1]<<","<<foot[2]
                     <<", lower-floor waypoints "<<path.size()<<"\n";
            const int vestibule=room("vestibule"), gallery=room("entry_gallery"), front=room("front_path");
            CHECK(vestibule<int(fixture.rooms.size()) && front<int(fixture.rooms.size()));
            const auto entry=portal(vestibule,gallery), street=portal(vestibule,front);
            CHECK(entry<int(fixture.doors.size()) && street<int(fixture.doors.size()));
            const auto start=fixture.approach(vestibule,street), approach=fixture.approach(vestibule,entry);
            CHECK(std::abs(approach[0]-fixture.doors[entry].threshold[0])<.01);
            CHECK(approach[2]>fixture.doors[entry].threshold[2]+.5);
            fixture.spawn=vestibule;
            actual.install(fixture);
            actual.observe({start[0],start[1]+WalkActor::eye_height+.011,start[2],WalkActor::eye_height});
            const auto across=actual.begin_journey({103,vestibule,entry},search);
            CHECK(across.action==JourneyAction::approach_portal);
            for(int i=0;i<100000&&!search.step(fixture,4096);++i){}
            path=actual.complete_journey(across,search);
            CHECK(!path.empty());
            double length=0.;
            for(size_t i=1;i<path.size();++i) length+=std::hypot(path[i][0]-path[i-1][0],path[i][2]-path[i-1][2]);
            CHECK(length<8.);
            std::cout<<"Vestibule route "<<path.size()<<" waypoints, "<<length<<" metres\n";
            for (const auto& p:path) std::cout<<"  "<<p[0]<<","<<p[1]<<","<<p[2]<<"\n";
            const int rear=room("rear_path"), garden=room("private_garden");
            const auto garden_gate=portal(rear,garden);
            CHECK(rear<int(fixture.rooms.size()) && garden<int(fixture.rooms.size()) && garden_gate<int(fixture.doors.size()));
            fixture.spawn=rear;
            actual.install(fixture);
            WalkWorld world;
            world.position={15.71,4.644,-3.78};
            world.minimum={-100.,-20.,-100.};
            world.maximum={100.,20.,100.};
            world.move_speed=2.;
            world.sensitivity=.0025;
            world.colliders=fixture.solids;
            world.surfaces=surfaces;
            for (auto name:{"dt","position_x","position_y","position_z","velocity_y","minimum_y"})
                world.physics_in[name]=world.inputs.size(),world.inputs.push_back(0.);
            actual.observe({world.position[0],world.position[1],world.position[2],world.height()});
            const auto garden_plan=actual.begin_journey({104,rear,garden_gate},search);
            CHECK(garden_plan.action==JourneyAction::approach_portal);
            for(int i=0;i<100000&&!search.step(fixture,4096);++i){}
            path=actual.complete_journey(garden_plan,search);
            CHECK(!path.empty());
            std::cout<<"Rear path to garden, "<<path.size()<<" waypoints\n";
            for (const auto& p:path) std::cout<<"  "<<p[0]<<","<<p[1]<<","<<p[2]<<"\n";
            JourneyFollower follower;
            follower.start(garden_plan,path);
            std::optional<JourneyResult> outcome;
            for (int tick=0;tick<4000 && !outcome;++tick) outcome=follower.tick(world,.02);
            std::cout<<"Garden arrival: "<<world.position[0]<<","<<world.position[1]<<","<<world.position[2]<<" reached "<<(outcome && outcome->status)<<"\n";
            CHECK(outcome && outcome->status);
            // The freight apron was once isolated from both rear gates.
            // Test the actual previously recorded arrival as the start of
            // each native journey; querying either room must leave it there.
            const Position apron{29.099460195564074,4.65,-5.2817219128491111,WalkActor::eye_height};
            for(const auto* courtyard_name:{"east_courtyard","west_courtyard"}) {
                const auto courtyard=room(courtyard_name);
                const auto gate=portal(garden,courtyard);
                CHECK(courtyard<int(fixture.rooms.size()) && gate<int(fixture.doors.size()));
                fixture.spawn=garden;
                actual.install(fixture);
                actual.observe(apron);
                CHECK(actual.room()==garden);
                const auto choices=actual.decisions_at(courtyard);
                CHECK(choices.room==courtyard && actual.room()==garden);
                const auto approach_gate=actual.begin_journey({105,garden,gate},search);
                CHECK(approach_gate.action==JourneyAction::approach_portal);
                for(int i=0;i<100000&&!search.step(fixture,4096);++i){}
                path=actual.complete_journey(approach_gate,search);
                CHECK(!path.empty());
                std::cout<<"Private garden to "<<courtyard_name<<", "<<path.size()<<" waypoints\n";
            }
            return 0;
        }
        Routes actual;
        actual.install(std::move(fixture));
        for(int i=0;i<100000 && actual.remaining();++i) actual.idle();
        CHECK(!actual.remaining());
        for (int room=0;room<int(actual.card.rooms.size());++room) {
            const auto& doors=actual.card.doors;
            auto belongs=[&](int id) {return !doors[id].locked && (doors[id].a==room || doors[id].b==room);};
            for (int i=0;i<int(doors.size());++i) if (belongs(i))
                for (int j=i+1;j<int(doors.size());++j) if (belongs(j)) {
                    Answer a{};
                    CHECK(actual.service({1,room,i,j},a,0));
                    if (a.metres<0) std::cout<<actual.card.rooms[room].name<<" blocked "<<i<<" to "<<j<<"\n";
                }
        }
        std::cout<<actual.reachable()<<" reachable\n";
        return 0;
    }
    // A decision starts at the actual feet and ends beyond the threshold
    // on the destination room's floor. No place command is involved.
    Card crossing;
    crossing.rooms={{"left",{{{-2,0,-2},{2,0,0},{0,0,4}}}},
                    {"right",{{{0,0,-2},{2,0,0},{0,0,4}}}}};
    crossing.doors={{0,1,{0,0,0}}};
    Collider runner{};
    runner.minimum={-1.8,.003,-.4}; runner.maximum={-.3,.011,.4};
    crossing.solids.push_back(runner);
    Routes crossing_routes;
    crossing_routes.install(crossing);
    crossing_routes.observe({-1,1.65,0,1.65});
    RoomSearch crossing_search;
    auto crossing_plan=crossing_routes.begin_journey({90,0,0},crossing_search);
    CHECK(crossing_plan.action==JourneyAction::approach_portal);
    for (int i=0;i<1000 && !crossing_search.step(crossing,64);++i) {}
    const auto crossing_points=crossing_routes.complete_journey(crossing_plan,crossing_search);
    CHECK(!crossing_points.empty() && crossing_points.front()[0]<-.8 && crossing_points.back()[0]>.25);
    CHECK(crossing.rooms[1].floor[0].contains(crossing_points.back()[0],crossing_points.back()[2]));
    CHECK(std::ranges::any_of(crossing_points,[](const Vec& p){return p[1]>.005 && p[1]<.02;}));
    CHECK(std::ranges::any_of(crossing_points,[](const Vec& p){return std::abs(p[0]+.6)<.001 && std::abs(p[2])<.001;}));
    crossing_routes.card.named_objects.push_back({"machine.front","",1,0,{1.8,1.,0.},{-1.,0.,0.},0.});
    for (const int object:{-1,0}) {
        FpsPather fps(crossing_routes,{91,1,object},{-1,1.65,0,1.65},{},{});
        std::optional<std::vector<FpsRouteLeg>> plan;
        for (int tick=0;tick<100 && !plan;++tick) plan=fps.step(crossing_routes);
        CHECK(plan && plan->size()==2);
        const auto decoded=take_fps_route(pack_fps_route(*plan),sizeof(std::uint64_t));
        CHECK(decoded.size()==2 && decoded[0].plan.action==JourneyAction::approach_portal);
        CHECK(decoded[0].spline.back()[0]>.25);
        CHECK(decoded[1].plan.action==(object<0?JourneyAction::approach_node:JourneyAction::approach_object));
        CHECK(!decoded[1].spline.empty() && decoded[1].plan.room==1);
    }
    crossing.player_journeys=true;
    MemoryOutputArchive player_card;
    CHECK(crossing.serialize(player_card));
    MemoryInputArchive player_card_input(player_card.bytes);
    Card restored_card;
    CHECK(restored_card.deserialize(player_card_input) && restored_card.player_journeys && !restored_card.live_pose_backup);
    Routes player_routes;
    player_routes.install(std::move(restored_card));
    PlayerJourneySeat left_seat{},right_seat{};
    std::ranges::copy(std::string_view("web-left"),left_seat.identity.begin());
    std::ranges::copy(std::string_view("web-right"),right_seat.identity.begin());
    left_seat.session=101;
    right_seat.session=102;
    FpsPather left(player_routes,{92,1,-1},{-1,1.65,0,1.65},{},{});
    FpsPather right(player_routes,{92,0,-1},{1,1.65,0,1.65},{},{});
    std::optional<std::vector<FpsRouteLeg>> left_plan,right_plan;
    for (int tick=0;tick<100 && (!left_plan||!right_plan);++tick) {
        if (!left_plan) left_plan=left.step(player_routes);
        if (!right_plan) right_plan=right.step(player_routes);
    }
    CHECK(left_plan && right_plan && left_plan->size()==2 && right_plan->size()==2);
    PlayerJourneySeat left_reply{},right_reply{};
    const auto left_route=take_fps_route(pack_fps_route(*left_plan,&left_seat),sizeof(std::uint64_t),&left_reply);
    const auto right_route=take_fps_route(pack_fps_route(*right_plan,&right_seat),sizeof(std::uint64_t),&right_reply);
    CHECK(left_route.size()==2 && right_route.size()==2 && left_reply==left_seat && right_reply==right_seat);
    CHECK(left_route.back().plan.room==1 && right_route.back().plan.room==0);
    Collider partition{};
    partition.minimum={-.1,0.,-2.}; partition.maximum={.1,3.,2.};
    crossing.solids.push_back(partition);
    crossing_routes.install(crossing);
    crossing_routes.observe({-1,1.65,0,1.65});
    crossing_plan=crossing_routes.begin_journey({93,0,0},crossing_search);
    for (int i=0;i<1000 && !crossing_search.step(crossing,64);++i) {}
    CHECK(crossing_routes.complete_journey(crossing_plan,crossing_search).empty());
    // Actual clinical_entry and cellar_entry poses from the property. The
    // Resident was stopped at z=.446038908 after leaving the clinical lab:
    // the opened, nonselected clinical door's AABB ends at z=.1960389,
    // exactly one walker radius away.
    Card clinical;
    clinical.rooms={{"rumpus_room",{{{16.86,0,-3.7},{8.91,0,0},{0,0,6.38}},{{16.86,0,2.68},{8.91,0,0},{0,0,1.8}}}},
                    {"clinical_lab",{{{25.77,0,-2.3},{6.9,0,0},{0,0,4.98}}}},
                    {"cellar",{{{25.77,0,-3.7},{6.9,0,0},{0,0,1.54}}}}};
    clinical.doors={{0,1,{25.77,0,.64}},{0,2,{25.77,0,-2.884}}};
    clinical.door_opening_count=2;
    for(int i=0;i<2;++i) {
        const double z=i==0?.64:-2.884;
        Door door;door.pose=18+i;door.panels=1;door.threshold=clinical.doors[i].threshold;
        door.axis={0,-1,0};door.hinge={25.701,0,z-.487};door.width=.982;door.open=102.;
        Collider leaf;leaf.pose=door.pose;leaf.center={25.723,1.0795,z};leaf.radius={.487,1.0675,.022};
        leaf.axes={Vec{0,0,1},Vec{0,1,0},Vec{-1,0,0}};
        clinical.moving_leaves.push_back({i,i,door,{leaf}});
    }
    MemoryOutputArchive clinical_bytes;CHECK(clinical.serialize(clinical_bytes));
    MemoryInputArchive clinical_source(clinical_bytes.bytes);Card clinical_loaded;CHECK(clinical_loaded.deserialize(clinical_source));
    const std::array<double,2> door_openings{1.,0.};
    const auto obstacles=clinical_loaded.posed_leaves(door_openings,1);
    CHECK(obstacles.size()==2&&obstacles[0].pose==18&&obstacles[1].pose==19&&std::abs(obstacles[0].maximum[2]+WalkState::radius-.446038908)<.0001);
    const Position resident_departure{25.38479672055645,1.65,.6400421841649784,1.65};
    Routes clinical_routes;clinical_routes.install(clinical_loaded);
    RoomSearch old_search, corrected_search;
    const auto old_plan=clinical_routes.begin_actor_journey({94,0,1},old_search,resident_departure,0);
    for(int i=0;i<1000&&!old_search.step(clinical_loaded,4096);++i){}
    const auto old_path=clinical_routes.complete_actor_journey(old_plan,old_search,0);
    const auto corrected_plan=clinical_routes.begin_actor_journey({95,0,1},corrected_search,resident_departure,0,obstacles);
    for(int i=0;i<1000&&!corrected_search.step(clinical_loaded,4096);++i){}
    const auto corrected_path=clinical_routes.complete_actor_journey(corrected_plan,corrected_search,0);
    CHECK(!old_path.empty()&&!corrected_path.empty());
    const auto follow=[&](const JourneyHeader& plan,const std::vector<Vec>& waypoints,bool smooth=false) {
        WalkWorld world;world.minimum={16.86,0,-3.7};world.maximum={32.67,3,4.48};world.move_speed=2.;world.sensitivity=.0025;
        world.poses.resize(20,identity);
        for(const auto& room:clinical_loaded.rooms)world.surfaces.insert(world.surfaces.end(),room.floor.begin(),room.floor.end());
        for(const auto& leaf:clinical.moving_leaves) {
            auto door=leaf.motion;door.value=door.target=door.open*door_openings[leaf.ordinal];door.update(0.,world.poses);
            world.doors.push_back(door);
            for(auto box:leaf.colliders){box.update(world.poses[box.pose]);world.colliders.push_back(box);}
        }
        for(auto name:{"dt","position_x","position_y","position_z","velocity_y","minimum_y"})
            world.physics_in[name]=world.inputs.size(),world.inputs.push_back(0.);
        WalkActor actor;actor.position={resident_departure.x,resident_departure.y,resident_departure.z};
        JourneyFollower follower;follower.start(plan,waypoints,smooth);
        std::optional<JourneyResult> result;
        for(int tick=0;tick<4000&&!result;++tick){result=follower.tick(world,actor,.02);world.move_doors(.02);}
        return result;
    };
    const auto blocked_clinical=follow(old_plan,old_path);
    CHECK(blocked_clinical&&!blocked_clinical->status&&std::abs(blocked_clinical->eye[2]-.446038908)<.03);
    const auto reached_cellar=follow(corrected_plan,corrected_path);
    if(!reached_cellar||!reached_cellar->status) {
        for(const auto& p:corrected_path)std::cerr<<"Cellar waypoint "<<p[0]<<','<<p[1]<<','<<p[2]<<'\n';
        if(reached_cellar)std::cerr<<"Cellar stop "<<reached_cellar->eye[0]<<','<<reached_cellar->eye[1]<<','<<reached_cellar->eye[2]<<'\n';
    }
    CHECK(reached_cellar&&reached_cellar->status&&reached_cellar->arrival_room==2&&reached_cellar->eye[0]>25.77);
    FpsPather cellar_fps(clinical_routes,{96,2,-1},resident_departure,{1.,0.},{});
    std::optional<std::vector<FpsRouteLeg>> cellar_route;
    for (int tick=0;tick<100 && !cellar_route;++tick) cellar_route=cellar_fps.step(clinical_routes);
    CHECK(cellar_route && cellar_route->size()==2);
    const auto& door_leg=cellar_route->front();
    const auto fps_crossing=follow(door_leg.plan,door_leg.spline,true);
    CHECK(fps_crossing && fps_crossing->status && fps_crossing->arrival_room==2);
    // The lower room extends beneath a stair flight. An ordinary route
    // across that floor must avoid the treads; a descending stair decision
    // must finish beyond the bottom landing, away from the flight.
    Card levels;
    levels.rooms={{"lower",{{{0,0,0},{6,0,0},{0,0,3}}}},
                  {"upper",{{{4,1,0},{2,0,0},{0,0,3}}}},
                  {"next",{{{6,0,0},{2,0,0},{0,0,3}}}}};
    Portal stairs{0,1,{4,1,1},false,{1,0,1},{4,1,1},3.2};
    levels.doors={stairs,{0,2,{6,0,1}}};
    std::vector<Support> treads;
    for (int i=1;i<6;++i) {
        const double y=double(i)/6.;
        treads.push_back({{1.+3.*y-.25,y,.6},{.5,0,0},{0,0,.8}});
    }
    levels.locate_stair_treads(treads);
    CHECK(levels.stair_treads.size()==5 && levels.on_stair(0,1.5,1.));
    Routes floor_routes;
    floor_routes.install(levels);
    floor_routes.observe({.5,1.65,1.,1.65});
    RoomSearch floor_search;
    auto floor_plan=floor_routes.begin_journey({91,0,1},floor_search);
    for (int i=0;i<1000 && !floor_search.step(levels,64);++i) {}
    auto floor_path=floor_routes.complete_journey(floor_plan,floor_search);
    CHECK(!floor_path.empty());
    for (auto point:floor_path) CHECK(!levels.on_stair(0,point[0],point[2]));
    levels.spawn=1;
    floor_routes.install(levels);
    floor_routes.observe({4.6,2.65,1.,1.65});
    auto down=floor_routes.begin_journey({92,1,0},floor_search);
    CHECK(down.action==JourneyAction::approach_portal);
    for (int i=0;i<1000 && !floor_search.step(levels,64);++i) {}
    auto down_path=floor_routes.complete_journey(down,floor_search);
    CHECK(!down_path.empty() && down_path.back()[0]<1.);
    Collider stair_blocker;stair_blocker.pose=5;stair_blocker.center={8,1.5,1};stair_blocker.radius={.35,1.5,.5};
    stair_blocker.axes={Vec{1,0,0},Vec{0,1,0},Vec{0,0,1}};stair_blocker.update(identity);
    levels.solids.push_back(stair_blocker);floor_routes.install(levels);
    floor_routes.observe({4.6,2.65,1.,1.65});
    auto stair_snapshot=levels.live_obstacles({},0,[](int)->std::optional<Mat>{auto m=identity;m[12]=-5.5f;return m;});
    down=floor_routes.begin_journey({96,1,0},floor_search,std::move(stair_snapshot.dynamic),std::move(stair_snapshot.replaced));
    while(!floor_search.step(levels,4096)){}
    CHECK(floor_routes.complete_journey(down,floor_search).empty());
    stair_snapshot=levels.live_obstacles({},0,[](int)->std::optional<Mat>{return identity;});
    down=floor_routes.begin_journey({97,1,0},floor_search,std::move(stair_snapshot.dynamic),std::move(stair_snapshot.replaced));
    while(!floor_search.step(levels,4096)){}
    down_path=floor_routes.complete_journey(down,floor_search);
    CHECK(!down_path.empty()&&down_path.back()[0]<1.);
    Card c;
    c.rooms={{"west",{{{-1,0,0},{1,0,0},{0,0,4}}}},
             {"hall",{{{0,0,0},{6,0,0},{0,0,4}}}},{"east",{}},{"private",{}}};
    c.doors={{0,1,{0,0,2}},{1,2,{6,0,2}},{1,3,{3,0,0},true}};
    Collider wall{};
    wall.minimum={2,0,1}; wall.maximum={4,3,3};
    c.solids={wall};
    Routes r;
    r.install(c);
    r.idle(1);
    CHECK(r.remaining()==1);
    Answer a{};
    CHECK(!r.service({71,1,0,1},a,1));
    for (int i=0;i<500 && r.remaining();++i) if (r.service({71,1,0,1},a,64)) break;
    CHECK(r.remaining()==0 && r.reachable()==1 && a.ticket==71 && a.metres>6. && a.metres<9.);
    const auto detour=a.metres;
    CHECK(r.service({72,1,1,0},a,0) && a.metres==detour && a.ticket==72);
    CHECK(r.service({73,1,0,2},a) && a.metres<0.);
    CHECK(std::string(r.signs().panels[0].heading)=="EXIT  HALL");
    CHECK(r.observe({2,1.644,.5,1.644}) && !r.observe({2,1.644,.5,1.644}));
    CHECK(r.signs().count==2);
    RoomSearch journey;
    CHECK(r.begin_journey({81,0,1},journey).action==JourneyAction::blocked);
    const auto plan=r.begin_journey({82,1,1},journey);
    CHECK(plan.ticket==82 && plan.action==JourneyAction::approach_portal && plan.destination_room==2);
    for (int i=0;i<1000 && !journey.step(c,64);++i) {}
    const auto path=journey.path(1);
    CHECK(!path.empty() && path.front()[0]<2.2 && path.back()[0]>5.);
    for (const auto& point:path) {
        CHECK(!WalkState::overlaps(wall,point[0],point[2]));
    }
    c.solids[0].minimum[2]=0.; c.solids[0].maximum[2]=4.;
    r.install(c);
    for(int i=0;i<500 && r.remaining();++i) r.idle(64);
    CHECK(!r.remaining() && !r.reachable() && r.service({74,1,0,1},a) && a.metres<0.);
    c.solids[0].maximum[1]=.19;
    r.install(c);
    CHECK(r.service({75,1,0,1},a,100000) && a.metres>6 && a.metres<detour);
    auto beam=c.solids[0];
    beam.minimum[1]=1.94; beam.maximum[1]=2.1;
    c.solids.push_back(beam);
    r.install(c);
    CHECK(r.service({76,1,0,1},a,100000) && a.metres<0);
    c.solids.clear();
    c.buttons.push_back({1,1,{3,0,.4},Button::lower});
    r.install(c);
    CHECK(r.service({77,1,0,1},a) && a.metres<0);
    Position rider{1,1.65,2,1.65};
    rider.live=rider.keyed=true;
    r.observe(rider);
    CHECK(r.begin_journey({83,1,1},journey).action==JourneyAction::approach_button);
    CHECK(r.service({78,1,0,1},a,100000) && a.metres>6.3);
    const double via_station=a.metres;
    CHECK(r.service({79,1,1,0},a,100000) && a.metres>0 && a.metres<via_station);
    rider.bottom=rider.open=true;
    r.observe(rider);
    CHECK(r.service({80,1,0,1},a,0) && a.metres>0 && a.metres<via_station);
    c.buttons.clear();
    c.doors.push_back({0,1,{0,0,2}});
    r.install(c);
    for(int i=0;i<500 && r.remaining();++i) r.idle(64);
    auto signs=r.signs();
    CHECK(!r.remaining() && signs.count==2);
    for(int i=0;i<2;++i) {
        const auto& line=signs.panels[i].onward[0];
        CHECK(std::string(line.name)=="EAST" && line.metres>=6 && line.metres<detour);
        CHECK(!signs.panels[i].onward[1].name[0]);
    }
    // One portal has different landings. The sign uses the local end, and
    // ranking includes travel along the flight before the room segment.
    c.doors[0].start={-.5,0,1};
    c.doors[0].end={0,0,2};
    c.doors[0].travel=4.;
    r.install(c);
    for(int i=0;i<500 && r.remaining();++i) r.idle(64);
    const auto steps=r.signs();
    CHECK(steps.panels[0].threshold==c.doors[0].start);
    CHECK(steps.panels[0].onward[0].metres>10.f && steps.panels[1].onward[0].metres<7.f);
    // A slightly longer destination wins once it has actually been visited.
    c.doors[0].travel=0.;
    c.rooms.push_back({"studio",{{{7,0,0},{1,0,0},{0,0,4}}}});
    c.doors.push_back({1,4,{6,0,3}});
    r.install(c);
    for(int i=0;i<500 && r.remaining();++i) r.idle(64);
    CHECK(std::string(r.signs().panels[0].onward[0].name)=="EAST");
    CHECK(r.observe({7.5,1.65,2,1.65}) && r.observe({-.5,1.65,2,1.65}));
    CHECK(std::string(r.signs().panels[0].onward[0].name)=="STUDIO");
    // An authored rack has independent front/back faces. A click reaches
    // the actual face and the same room grid walks around the chassis.
    {
        Card object_card;
        object_card.rooms.push_back({"lab",{{{0,0,0},{6,0,0},{0,0,6}}}});
        Collider rack{};
        rack.pose=0;rack.center={3,1,3};rack.radius={.5,1.,.5};
        rack.axes={Vec{1,0,0},Vec{0,1,0},Vec{0,0,1}};rack.update(identity);
        object_card.solids={rack};object_card.object_occluders={rack};
        // Inventory-hidden geometry has a zero linear pose. Its collapsed
        // box must never become a universal occluder for actual face rays.
        auto hidden=rack;hidden.pose=3;
        object_card.object_occluders.push_back(hidden);
        object_card.object_faces={{"lab/rack.front_panel","lab/rack",0,1,{3,1.,3.5},{0,0,1},.25},
                                  {"lab/rack.back_panel","lab/rack",0,2,{3,1.,2.5},{0,0,-1},.25}};
        Routes object_routes;object_routes.install(object_card);
        const Vec source{3,WalkActor::eye_height,5.5};
        object_routes.observe({source[0],source[1],source[2],WalkActor::eye_height});
        ObjectJourneyRequest click{99,17,0,ObjectSide::selected,unit(Vec{3,1.,3.5}-source)};
        {
            namespace fs=std::filesystem;
            const auto archive=fs::temp_directory_path()/("pather-old-take-"+std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
            const auto take=archive/"take-17";
            fs::create_directories(take);
            studio::machines::RecordedPanoramaPose old{};
            old.request={17,source,0,640,320};old.render_generation=1;
            const auto file=take/"panorama.pose";
            {std::ofstream out(file,std::ios::binary);out.write(reinterpret_cast<const char*>(&old),sizeof(old));}
            const auto legacy=studio::machines::archived_node(archive,{17,studio::machines::playback_panorama_frame});
            CHECK(legacy && !legacy->geometry);
            CHECK(!studio::machines::object_journey_source(archive,click));
            fs::remove(file);fs::remove(take);fs::remove(archive);
        }
        CHECK(!hidden.ray_hit(studio::machines::pose_hidden(),source,click.direction,10.));
        const auto poses=[](int pose)->std::optional<Mat>{return pose==3?studio::machines::pose_hidden():identity;};
        RoomSearch search;
        {
            // A chair straight before a face: beside the chair and near, not behind it and out of reach.
            auto seated=object_card;
            const auto open=[](const Vec&,const Vec&,double,int){return false;};
            const ObjectFace desk{"lab/desk.front","",0,0,{3,.8,3.5},{0,0,1},0.};
            const auto free_places=seated.standing_places(0,desk,WalkActor::eye_height,open);
            CHECK(!free_places.empty());
            const auto& first=free_places.front();
            Collider chair{};
            chair.minimum={first[0]-.1,first[1],first[2]-.1};chair.maximum={first[0]+.1,first[1]+1.,first[2]+.1};
            const auto beside=seated.standing_places(0,desk,WalkActor::eye_height,open,std::span<const Collider>(&chair,1));
            CHECK(!beside.empty() && std::abs(beside.front()[0]-3.)>.1 && std::hypot(beside.front()[0]-3.,beside.front()[2]-3.5)<1.2);
            auto grip=desk;
            grip.pose=1;
            grip.center[1]=.26;
            const auto unbounded=seated.standing_places(0,grip,WalkActor::eye_height,open);
            seated.player_journeys=true;
            seated.object_archive.clear();
            const auto available=seated.standing_places(0,grip,WalkActor::eye_height,open);
            CHECK(!available.empty() && available.size()<unbounded.size());
            for(const auto& feet:available) {
                const auto arm=grip.center-(feet+Vec{0.,WalkActor::eye_height,0.});
                CHECK(std::sqrt(dot(arm,arm))<=studio::machines::InventoryPickupRay::max_reach);
            }
            grip.center[1]=.024;
            CHECK(seated.standing_places(0,grip,WalkActor::eye_height,open).empty());
            grip.pose=0; // Fixed surfaces can still be observed from farther away.
            CHECK(!seated.standing_places(0,grip,WalkActor::eye_height,open).empty());
        }
        {
            // By its number in the house's list instead of by a click: from behind the rack, to its front.
            auto listed=object_card;listed.live_pose_backup=true;listed.object_archive="archive";
            listed.named_objects={{"lab/rack.nowhere","",-1,0,{3,1.,3.5},{0,0,1},0.},{"lab/rack.front","",0,0,{3,1.,3.5},{0,0,1},0.}};
            MemoryOutputArchive bytes;
            Card kept;
            CHECK(listed.serialize(bytes));MemoryInputArchive back_in(bytes.bytes);CHECK(kept.deserialize(back_in) && kept.named_objects.size()==2 && kept.named_objects[1].center==listed.named_objects[1].center);
            Routes by_name;by_name.install(kept);by_name.observe({3,WalkActor::eye_height,.5,WalkActor::eye_height});
            ObjectJourneyRequest named{98,17,0};named.object=1;
            RoomSearch way;
            auto plan=by_name.begin_named_journey(named,way,poses);
            CHECK(plan.action==JourneyAction::approach_object && std::string(plan.object)=="lab/rack.front" && plan.destination_room==0);
            while(!way.step(by_name.card,4096)){}
            const auto points=by_name.complete_journey(plan,way);
            CHECK(!points.empty() && points.back()[2]>4. && std::abs(points.back()[0]-3.)<.2);
            for(const int number:{-1,0,2}){named.object=number;CHECK(by_name.begin_named_journey(named,way,poses).action==JourneyAction::blocked);}
            named.object=1;named.room=1;CHECK(by_name.begin_named_journey(named,way,poses).action==JourneyAction::blocked);
        }
        const auto front=object_routes.begin_object_journey(click,search,source,poses);
        CHECK(front.action==JourneyAction::approach_object && std::string(front.object)=="lab/rack.front_panel");
        while(!search.step(object_card,4096)){}
        const auto forward=object_routes.complete_journey(front,search);
        CHECK(!forward.empty() && forward.back()[2]>3.75);
        // The archived click still identifies the same rack, now moved east.
        // Routing and the final viewing point use the current physical poses.
        auto moving_card=object_card;moving_card.solids[0].pose=1;moving_card.object_occluders[0].pose=1;
        Routes moving_routes;moving_routes.install(moving_card);
        moving_routes.observe({source[0],source[1],source[2],WalkActor::eye_height});
        const PoseLookup live=[](int pose)->std::optional<Mat> {
            if(pose==3)return studio::machines::pose_hidden();
            auto m=identity;if(pose==1||pose==2)m[12]=1.f;return m;
        };
        auto snapshot=moving_card.live_obstacles({},-1,live);
        CHECK(snapshot.replaced.contains(1)&&snapshot.dynamic.size()==1);
        const auto moving_front=moving_routes.begin_object_journey(click,search,source,poses,
            std::move(snapshot.dynamic),false,std::move(snapshot.replaced),live);
        CHECK(moving_front.action==JourneyAction::approach_object&&moving_front.threshold[0]==4.);
        while(!search.step(moving_card,4096)){}
        const auto moving_forward=moving_routes.complete_journey(moving_front,search);
        CHECK(!moving_forward.empty()&&std::abs(moving_forward.back()[0]-4.)<.2);
        // A raw surface hit also follows its actual local surface transform.
        moving_card.object_faces.clear();moving_routes.install(moving_card);
        moving_routes.observe({source[0],source[1],source[2],WalkActor::eye_height});
        snapshot=moving_card.live_obstacles({},-1,live);
        const auto moving_surface=moving_routes.begin_object_journey(click,search,source,poses,
            std::move(snapshot.dynamic),false,std::move(snapshot.replaced),live);
        CHECK(moving_surface.action==JourneyAction::approach_object&&std::abs(moving_surface.threshold[0]-4.)<.01);
        click.side=ObjectSide::opposite;
        const auto back=object_routes.begin_object_journey(click,search,source,poses);
        CHECK(back.action==JourneyAction::approach_object && std::string(back.object)=="lab/rack.back_panel");
        while(!search.step(object_card,4096)){}
        const auto around=object_routes.complete_journey(back,search);
        CHECK(around.size()>=3 && around.back()[2]<2.25);
        CHECK(std::ranges::any_of(around,[](const Vec& p){return std::abs(p[0]-3)>.75;}));
        WalkWorld body;body.position=source;body.minimum={-10,-10,-10};body.maximum={10,10,10};
        body.sensitivity=.0025;body.move_speed=2.;body.colliders=object_card.solids;body.surfaces=object_card.rooms[0].floor;
        for(auto name:{"dt","position_x","position_y","position_z","velocity_y","minimum_y"})
            body.physics_in[name]=body.inputs.size(),body.inputs.push_back(0.);
        JourneyFollower walker;walker.start(back,around);
        std::optional<JourneyResult> done;
        for(int tick=0;tick<4000 && !done;++tick)done=walker.tick(body,.02);
        CHECK(done && done->status && done->arrival_room==0 &&
              dot(body.heading(),unit(back.threshold-body.eye()))>.998);
        CHECK(object_routes.begin_object_journey(click,search,{0,1.65,0},poses).action==JourneyAction::blocked);
        CHECK(object_routes.begin_object_journey(click,search,source,[](int)->std::optional<Mat>{return {};}).action==JourneyAction::blocked);
        CHECK(object_routes.begin_object_journey(click,search,source,[](int pose)->std::optional<Mat>{
            auto moved=identity;if(pose==1)moved[12]=1;return moved;
        }).action==JourneyAction::blocked);
        auto wall=rack;wall.center={3,1.,4.5};wall.radius={.7,1.,.1};wall.update(identity);
        object_card.object_occluders.push_back(wall);
        object_routes.install(object_card);
        object_routes.observe({source[0],source[1],source[2],WalkActor::eye_height});
        CHECK(object_routes.begin_object_journey(click,search,source,poses).action==JourneyAction::blocked);
        click.side=ObjectSide::selected;
        const auto visible_wall=object_routes.begin_object_journey(click,search,source,poses);
        CHECK(visible_wall.action==JourneyAction::approach_object&&std::string(visible_wall.object)=="Room surface");
        while(!search.step(object_card,4096)){}
        CHECK(!object_routes.complete_journey(visible_wall,search).empty());
        click.direction=unit(Vec{1.5,0.,4.5}-source);
        const auto floor=object_routes.begin_object_journey(click,search,source,poses);
        CHECK(floor.action==JourneyAction::approach_object&&std::string(floor.object)=="Room floor");
        while(!search.step(object_card,4096)){}
        const auto floor_path=object_routes.complete_journey(floor,search);
        CHECK(!floor_path.empty()&&std::hypot(floor_path.back()[0]-1.5,floor_path.back()[2]-4.5)<.2);
        object_routes.observe({2.8,source[1],5.5,WalkActor::eye_height});
        CHECK(object_routes.begin_object_journey(click,search,source,poses).action==JourneyAction::blocked);
        const auto replanned=object_routes.begin_object_journey(click,search,source,poses,{},true);
        CHECK(replanned.action==JourneyAction::approach_object&&replanned.departure_eye[0]==2.8);
    }
    std::cout<<"detour "<<detour<<" m, straight "<<signs.panels[0].onward[0].metres<<" m\n";
}
