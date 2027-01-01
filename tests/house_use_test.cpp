// Captured device presses and the walker's actual door/curtain actuation on its own tick.
#include "module_library/source/tools/house/game_io_rows.h"
#include "module_library/source/tools/house/machine_signals.h"
#include "module_library/source/tools/house/walk_world.h"
#include "nodus_shell_contract.h"
#include "house/freight_lift.h"
#include "house/journey_follow.h"
#include "house/walk_collide.h"
#include "house/avatar_projector.h"
#include "house/avatar_circulation.h"
#include "house/vcr_capture.h"
#include "house/inventory.h"
#include "canvas_abi.h"
#include "platform_library.h"
#include "table_flow.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house_row_test_ports.h"
#include <cassert>
#include <map>
#include <memory>
#include <fstream>
#include <filesystem>
#include <iomanip>
#include <sstream>

using namespace studio;
using namespace studio::machines;
using house_test::Ports;

namespace {
void wide_walker_vertical(const std::filesystem::path& scene) {
    using Columns = std::map<std::string, double>;
    Columns fields;
    ToolTableObject table{};
    table.host = &fields;
    table.field = [](void* host, const char* name, std::uint64_t* count, const char** storage) -> void* {
        *count = 1;
        *storage = "float64";
        return &(*static_cast<Columns*>(host))[name];
    };

    WalkCollideSettings config;
    config.loop_end = true;
    config.separate_bake = true;
    config.driven = {0};
    config.world.curtains.resize(1);
    config.world.curtains.front().socket = 1;
    config.world.poses = {identity};
    config.eye = {0., WalkActor::eye_height, 0.};
    config.target = {1., WalkActor::eye_height, 0.};
    config.authored_eye = WalkActor::eye_height;
    config.world.minimum = {-5., 0., -5.};
    config.world.maximum = {5., 6., 5.};
    config.world.jump_speed = 4.;
    config.world.surfaces.push_back({{-3.,0.,-3.},{6.,0.,0.},{0.,0.,6.}});
    config.places.push_back({"test floor", config.world.surfaces});
    for (int i = 0; i < 5; ++i) config.actors.push_back({"NN-" + std::to_string(i + 1), config.eye, 0});

    std::ifstream source(scene);
    std::vector<std::string> inputs, outputs;
    std::string library, symbol, line;
    while (std::getline(source, line)) {
        std::istringstream record(line);
        std::string kind, name;
        record >> kind;
        if (kind == "physics") record >> std::quoted(library) >> std::quoted(symbol);
        else if (!library.empty() && kind == "input") {
            double value{};
            assert(record >> name >> value);
            config.world.physics_in.emplace(name, inputs.size());
            inputs.push_back(name);
            config.world.inputs.push_back(value);
        } else if (!library.empty() && kind == "output") {
            assert(record >> name);
            config.world.physics_out.emplace(name, outputs.size());
            outputs.push_back(name);
            config.world.outputs.push_back(0.);
        } else if (!outputs.empty()) break;
    }
    assert(!inputs.empty() && !outputs.empty());
    auto* module = platform_library_open((scene.parent_path() / library).string().c_str());
    assert(module);
    const auto solve = reinterpret_cast<void(*)(const double*, double*)>(platform_library_symbol(module, symbol.c_str()));
    assert(solve);

    MemoryOutputArchive bytes;
    assert(config.serialize(bytes));
    MemoryInputArchive saved(bytes.bytes);
    WalkCollideTool walker;
    assert(walker.deserialize(saved) && walker.flow_role() == ToolFlow::End);
    assert(walker.row_port_count() == 67 && gp_canvas_row_port_span(7, 8, 67) == 67);
    assert(std::string(walker.row_port(64).name) == "FPS navigation");
    assert(std::string(walker.row_port(65).name) == "FPS route");
    assert(std::string(walker.row_port(66).name) == "FPS result");

    const std::vector<ToolFlow> roles{ToolFlow::Loop, ToolFlow::Break, ToolFlow::If, ToolFlow::None,
                                      ToolFlow::End, walker.flow_role()};
    Ports ports;
    ports.available[5] = ports.available[WalkCollideTool::state_pin] = true;
    double highest = config.eye[1], eye = highest;
    std::vector<double> in(inputs.size()), out(outputs.size());
    for (int tick = 1; tick <= 90; ++tick) {
        ports.send(4, WalkOrder{tick, {WalkOperation::walk, {1./60., 0., 0., tick == 1 ? double(signals::player_jump) : 0.}}});
        TableFlow flow;
        assert(flow.pair(roles, {}, {}, nullptr));
        int laws = 0;
        int visits = 0;
        for (int row = 0; row < int(roles.size());) {
            assert(++visits < 25);
            const int arrival = flow.arrival_at(row);
            bool taken = true;
            if (row == 0 && arrival == 0) fields["walk_done"] = fields["walk_physics_ask"] = 0.;
            if (row == 1) taken = fields["walk_done"] != 0.;
            if (row == 2) taken = fields["walk_physics_ask"] != 0.;
            if (row == 3) {
                ++laws;
                for (std::size_t i = 0; i < inputs.size(); ++i) in[i] = fields[inputs[i]];
                solve(in.data(), out.data());
                for (std::size_t i = 0; i < outputs.size(); ++i) fields[outputs[i]] = out[i];
            }
            if (row == 5) ports.run(walker, &table);
            row = flow.after(row, taken, 0., int(roles.size()));
        }
        assert(laws == 1 && ports.take<WalkReceipt>(5).ticket == tick);
        assert(fields["walk_physics_ask"] == 0.);
        if (!ports.outputs[WalkCollideTool::state_pin].empty()) {
            const auto state = ports.take<std::uint64_t>(WalkCollideTool::state_pin);
            assert(nodus_tensor_read(state, sizeof(double), &eye, sizeof(eye)) == sizeof(eye));
            nodus_tensor_destroy(state);
        }
        highest = std::max(highest, eye);
    }
    assert(highest > config.eye[1] + .2 && std::abs(eye - config.eye[1]) < .02);
    std::printf("Wide walker handled 90 turns of native gravity and returned to the floor.\n");
    platform_library_close(module);
}

void input_press() {
    auto antenna=std::unique_ptr<ITool>(make_sdl_input());
    auto controller=std::unique_ptr<ITool>(make_game_controller());
    auto joystick=std::unique_ptr<ITool>(make_joystick_reader());
    Ports receiver, keys, pad;
    receiver.available[2]=true;
    keys.available[3]=pad.available[2]=true;
    NodusShellInput pressed{}, released{};
    pressed.mouse_captured=released.mouse_captured=1.;
    pressed.keys[0]=std::uint64_t(1)<<signals::key_e;
    pressed.pads[0].present=released.pads[0].present=1.;
    pressed.pads[0].buttons=std::uint64_t(1)<<signals::pad_button_west;
    receiver.send(0,pressed);
    receiver.send(0,released);
    receiver.run(*antenna);
    assert(receiver.outputs[1].empty() && receiver.outputs[3].empty());
    receiver.available[1]=receiver.available[3]=true;
    receiver.run(*antenna);
    assert(receiver.outputs[1].size()==2 && receiver.outputs[3].size()==2);
    keys.send(1,receiver.take<signals::MouseHand>(2));
    while (!receiver.outputs[1].empty()) keys.send(0,receiver.take<signals::KeySet>(1));
    keys.run(*controller);
    assert(int(keys.take<signals::PlayerControl>(3)[6]) & signals::player_pickup);
    keys.run(*controller);
    assert(!(int(keys.take<signals::PlayerControl>(3)[6]) & signals::player_pickup));
    while (!receiver.outputs[3].empty()) pad.send(0,receiver.take<signals::PadState>(3));
    std::int64_t selection=1;
    ToolTableObject object{&selection,[](void*)->const char* { return "Joystick Reader"; },
        [](void* host,const char*,std::uint64_t* count,const char** storage)->void* {
            *count=1; *storage="int64"; return host;
        }};
    pad.run(*joystick,&object);
    const auto use=pad.take<signals::PlayerControl>(2);
    assert(int(use[6]) & signals::player_pickup);
    keys.send(2,use);
    keys.run(*controller);
    assert(int(keys.take<signals::PlayerControl>(3)[6]) & signals::player_pickup);
    pad.run(*joystick,&object);
    assert(!(int(pad.take<signals::PlayerControl>(2)[6]) & signals::player_pickup));
}

void signs_toggle() {
    auto controller=std::unique_ptr<ITool>(make_game_controller());
    Ports p;
    p.available[3]=p.available[4]=true;
    signals::KeySet down{};
    down[0]=std::uint64_t(1)<<signals::key_n;
    p.send(0,down);
    p.run(*controller);
    assert(p.take<std::uint8_t>(4)==1);
    p.send(0,down);
    p.run(*controller);
    assert(p.outputs[4].empty());
    p.send(0,signals::KeySet{});
    p.send(0,down);
    p.available[4]=false;
    p.run(*controller);
    assert(p.outputs[4].empty());
    p.available[4]=true;
    p.run(*controller);
    assert(p.take<std::uint8_t>(4)==0);
}
// The camera's keys and the pad's right stick reach the Player Camera as one packet, a press counted once.
void pad_selector() {
    const auto reader=std::unique_ptr<ITool>(make_joystick_reader());
    std::int64_t selection=1;
    ToolTableObject object{&selection,[](void*)->const char* { return "Joystick Reader"; },
        [](void* host,const char*,std::uint64_t* count,const char** storage)->void* {
            *count=1; *storage="int64"; return host;
        }};
    Ports pad;
    pad.available[2]=true;
    signals::PadState first{}, second{};
    first[0]=second[0]=1.;
    first[signals::pad_left_x]=.5;
    second[signals::pad_left_x]=-.5;
    pad.send(0,first);
    pad.send(1,second);
    pad.run(*reader,&object);
    assert(pad.take<signals::PlayerControl>(2)[1]==.5);

    pad.send(joystick_selector_port,std::int32_t{0});  // a press advances one detent
    pad.run(*reader,&object);
    assert(selection==2 && pad.take<signals::PlayerControl>(2)[1]==-.5);

    pad.send(joystick_selector_port,std::int32_t{1});
    pad.run(*reader,&object);
    assert(selection==0 && pad.outputs[2].empty());

    pad.send(joystick_selector_port,std::int32_t{-2});
    pad.run(*reader,&object);
    assert(selection==1 && pad.take<signals::PlayerControl>(2)[1]==.5);
}

void finder_input() {
    auto controller=std::unique_ptr<ITool>(make_game_controller());
    auto joystick=std::unique_ptr<ITool>(make_joystick_reader());
    Ports p;
    p.available[3]=p.available[6]=true;
    const auto hold=[](std::initializer_list<int> codes) {
        signals::KeySet keys{};
        for(int code:codes)keys[std::size_t(code>>6)]|=std::uint64_t(1)<<(code&63);
        return keys;
    };
    p.run(*controller);
    p.take<signals::LensAdjustment>(6);          // the lens the player walks with, at the start
    p.send(0,hold({signals::key_v,signals::key_rightbracket,signals::key_comma}));
    p.send(0,hold({signals::key_v,signals::key_rightbracket,signals::key_comma}));
    p.send(5,2.);
    p.run(*controller);
    auto lens=p.take<signals::LensAdjustment>(6);
    assert(lens.finder_presses==1. && lens.focus_steps==1. && lens.iris_steps==-1. && lens.focal_steps==2. && lens.projection_steps==0.);
    p.run(*controller);
    assert(p.outputs[6].empty());
    p.outputs[3].clear();
    // A right-stick click on the pad, held: one press, and the walk never sees its flag.
    Ports pad;
    pad.available[2]=true;
    std::int64_t selection=1;
    ToolTableObject object{&selection,[](void*)->const char* { return "Joystick Reader"; },
        [](void* host,const char*,std::uint64_t* count,const char** storage)->void* {
            *count=1; *storage="int64"; return host;
        }};
    signals::PadState click{};
    click[0]=1.;click[7]=double(std::uint64_t(1)<<signals::pad_button_right_stick);
    for(int turn=0;turn<2;++turn) {
        pad.send(0,click);
        pad.run(*joystick,&object);
        p.send(2,pad.take<signals::PlayerControl>(2));
    }
    p.send(1,signals::MouseHand{0.,0.,1.});
    p.run(*controller);
    assert(p.take<signals::LensAdjustment>(6).finder_presses==1.);
    assert(!(int(p.take<signals::PlayerControl>(3)[6])&signals::player_finder));
}
void fire_input() {
    auto receiver=std::unique_ptr<ITool>(make_sdl_input());
    auto controller=std::unique_ptr<ITool>(make_game_controller());
    Ports radio,game;
    radio.available[6]=true;
    NodusShellInputV2 sample{};
    sample.devices.mouse_captured=1.;sample.devices.mouse_dx=12.;sample.mouse_presses[0]=2;
    radio.send(5,sample);radio.run(*receiver);
    const auto mouse=radio.take<signals::MouseSample>(6);
    assert(mouse.motion[0]==12.&&mouse.presses[0]==2);
    game.send(7,mouse);game.run(*controller);
    assert(game.inputs[7].size()==1&&game.outputs[3].empty());
    game.available[3]=true;game.run(*controller);
    auto control=game.take<signals::PlayerControl>(3);
    assert((int(control[6])&signals::player_fire)&&control[2]==12.);
    game.run(*controller);control=game.take<signals::PlayerControl>(3);
    assert((int(control[6])&signals::player_fire)&&control[2]==0.);
    game.run(*controller);assert(!(int(game.take<signals::PlayerControl>(3)[6])&signals::player_fire));
}

void climb() {
    using Columns=std::map<std::string,double>;
    Columns fields;
    ToolTableObject table{};
    table.host=&fields;
    table.field=[](void* host,const char* name,uint64_t* n,const char** storage)->void* {
        *n=1; *storage="float64";
        return &(*static_cast<Columns*>(host))[name];
    };
    auto trial=[&](double rise,bool support,bool roof,bool airborne) {
        WalkWorld w;
        w.minimum={-5,-1,-5}; w.maximum={5,5,5};
        w.position={0,WalkActor::eye_height,0};
        w.grounded=!airborne;
        w.move_speed=2.;
        w.poses={identity};
        w.surfaces.push_back({{-3,0,-3},{6,0,0},{0,0,6}});
        w.physics_object=&table;
        for (auto name:{"dt","position_x","position_y","position_z","velocity_y","minimum_y"})
            w.physics_in[name]=w.inputs.size(),w.inputs.push_back(0.);
        w.physics_out={{"position_y_next",0},{"velocity_y_next",1}};
        w.outputs.resize(2);
        Collider lip{};
        lip.minimum={.30,0,-.5}; lip.maximum={1,rise,.5}; lip.walk_support=support;
        w.colliders.push_back(lip);
        if (roof) {
            Collider beam{};
            beam.minimum={.30,1.94,-.5}; beam.maximum={1,2.1,.5};
            w.colliders.push_back(beam);
        }
        w.apply({WalkOperation::walk,{.08,1,0,0}});
        assert(w.vertical_pending());
        // Return the law's descending contact sample on the next pass.
        fields["position_y_next"]=fields["position_y"]-.002;
        fields["velocity_y_next"]=-.1;
        w.finish_vertical();
        assert(!w.vertical_pending());
        return w.position;
    };
    for (double rise:{.011,.19,WalkState::step_height}) {
        const auto p=trial(rise,true,false,false);
        assert(p[0]>.05 && std::abs(p[1]-WalkActor::eye_height-rise)<1e-9);
    }
    for (auto p:{trial(.203,true,false,false),trial(2.,true,false,false),
                 trial(.12,false,false,false),trial(.12,true,true,false),trial(.12,true,false,true)})
        assert(p[0]<=.05 && std::abs(p[1]-WalkActor::eye_height)<1e-9);
}

void weather_ladder() {
    WalkWorld w;
    WeatherLadder ladder{{0,1.30,0},{0,7,0},{0,1.65,-.5},{0,7.78,.5}};
    w.position=ladder.ground_eye;
    auto unit=[](Vec v) { return v*(1./std::sqrt(dot(v,v))); };
    auto up=unit(ladder.bottom-w.position);
    assert(!ladder.use(w,w.position,up,.10));
    assert(!ladder.use(w,w.position,{1.,0.,0.},2.));
    assert(ladder.use(w,w.position,up,2.) && w.position==ladder.roof_eye);
    assert(ladder.use(w,w.position,unit(ladder.top-w.position),2.));
    assert(w.position==ladder.ground_eye);
}
void lift_contacts() {
    WalkWorld w;
    w.poses.assign(5,identity);
    w.colliders.resize(freight::guard_count);
    for (auto name:{"dt","position_x","position_y","position_z","velocity_y","minimum_y"})
        w.physics_in[name]=w.inputs.size(),w.inputs.push_back(0.);
    w.minimum={-6,-1,-6}; w.maximum={6,12,6};
    w.position={0,WalkActor::eye_height,0};
    w.move_speed=2.;
    freight::Layout l{1,2,3,4}; l.travel=7.4;
    freight::State bottom{}, moving{}, top{};
    bottom.gate=1.; bottom.bottom=true;
    moving.height=3.5; moving.direction=1; moving.leaves=.4;
    top.height=l.travel; top.top=true; top.gate=1.;
    freight::apply(w,l,bottom,moving);
    assert(l.aboard(w,moving) && std::abs(w.position[1]-WalkActor::eye_height-3.5)<1e-9);
    assert(!w.colliders[0].surface && !w.colliders[1].surface);
    w.yaw=std::numbers::pi/2;
    for (int i=0;i<20;++i) w.apply({WalkOperation::walk,{.08,1,0,0}});
    assert(w.position[2]>1. && w.position[2]<=1.56);
    freight::apply(w,l,moving,top);
    assert(!w.colliders[0].surface && w.colliders[1].surface && l.aboard(w,top));
    for (int i=0;i<8;++i) w.apply({WalkOperation::walk,{.08,1,0,0}});
    assert(w.position[2]>2. && !l.aboard(w,top));
    const double y=w.position[1];
    freight::apply(w,l,top,moving);
    assert(w.position[1]==y && !w.colliders[1].surface);
}
// In the garden: the shut doors hold whoever crosses them; from when the bow iron parts them until the car has arrived
// nobody gets into the opening from any side, and what stands over the shaft then comes down on the car.
void lift_doors() {
    const auto world=[](WalkWorld& w,const freight::Layout& l,const freight::State& s) {
        w.poses.assign(5,identity);
        w.colliders.clear();
        for (int side:{-1,1}) {
            Collider leaf{};
            leaf.pose=side<0?l.west:l.east;
            leaf.center=Vec{side*.65,l.travel+.01,-.05};
            leaf.radius={.65,.01,2.};
            leaf.axes={Vec{1,0,0},Vec{0,1,0},Vec{0,0,1}};
            w.colliders.push_back(leaf);
        }
        w.colliders.resize(w.colliders.size()+freight::guard_count);
        w.minimum={-9,-1,-9}; w.maximum={9,12,9};
        w.move_speed=2.;
        w.grounded=true;
        freight::apply(w,l,{},s);
    };
    freight::Layout l{1,2,3,4}; l.travel=7.4;
    freight::State below{}, parting{}, rising{}, up{};
    below.bottom=true; below.gate=1.;
    parting.height=3.2; parting.leaves=.05; parting.direction=1;
    rising.height=6.; rising.leaves=1.; rising.direction=1;
    up.height=l.travel; up.leaves=1.; up.top=true; up.gate=1.;
    struct Side { Vec from; double yaw; };
    const double half=std::numbers::pi/2;
    const std::array<Side,4> sides{{{{0,0,3.},-half},{{0,0,-3.4},half},{{-2.6,0,0},0.},{{2.6,0,0},2*half}}};
    const auto over=[](const WalkWorld& w) {
        return std::abs(w.position[0])<1.3 && w.position[2]>-2.05 && w.position[2]<1.8;
    };
    for (const auto& side:sides)
        for (const auto& [state,enters]:{std::pair{&below,true},{&parting,false},{&rising,false},{&up,side.yaw==-half}}) {
            WalkWorld w;
            for (auto name:{"dt","position_x","position_y","position_z","velocity_y","minimum_y"})
                w.physics_in[name]=w.inputs.size(),w.inputs.push_back(0.);
            world(w,l,*state);
            w.position=side.from+Vec{0,l.travel+WalkActor::eye_height,0};
            w.yaw=side.yaw;
            bool entered=false;
            for (int i=0;i<30;++i) {
                w.apply({WalkOperation::walk,{.08,1,0,0}});
                w.grounded=true;
                entered=entered || over(w);
            }
            assert(entered==enters);
            // on the shut doors the walker's feet are on the plate, not in it
            if (state==&below) assert(w.position[1]-WalkActor::eye_height>=l.travel+.02-1e-9);
        }
}
void doors() {
    WalkWorld world;
    world.poses.assign(3,identity);
    Door regular{};
    regular.threshold={2.2,0.,0.};
    regular.hinge={2.2,0.,-.5};
    regular.axis={0.,1.,0.};
    regular.pose=1; regular.width=1.; regular.open=90.;
    world.doors.push_back(regular);
    Collider leaf{};
    leaf.pose=1; leaf.center={2.2,1.,0.}; leaf.radius={.04,1.,.5};
    leaf.axes={Vec{1.,0.,0.},Vec{0.,1.,0.},Vec{0.,0.,1.}};
    leaf.update(world.poses[1]);
    world.colliders.push_back(leaf);
    const Vec eye{0.,WalkActor::eye_height*.67,0.}, forward{1.,0.,0.};
    assert(!world.use(eye,forward,.7,0)); // a different physical obstruction is in front
    assert(world.doors[0].target==0.);
    assert(world.use(eye,forward,2.16,1)==&world.doors[0]); // the closed door's own collider
    assert(world.doors[0].target==90.);
    assert(world.move_doors(.4));
    assert(world.poses[1]!=identity && world.motion_revision==1 && world.colliders[0].minimum!=leaf.minimum);
    assert(world.use(eye,forward,2.8,-1)==&world.doors[0]);
    assert(world.doors[0].target==0.);
    assert(world.move_doors(.4) && world.poses[1]==identity);
    world.doors[0].locked=true;
    assert(!world.use(eye,forward,2.8,-1));
    assert(world.doors[0].target==0.);

    Door cabinet{};
    cabinet.threshold={1.,eye[1],0.}; cabinet.normal={-1.,0.,0.};
    cabinet.right={0.,0.,1.}; cabinet.up={0.,1.,0.};
    cabinet.pose=2; cabinet.width=.6; cabinet.cabinet_height=.6; cabinet.open=90.;
    cabinet.axis={0.,1.,0.}; cabinet.hinge={1.,0.,-.3};
    world.doors.push_back(cabinet);
    assert(!world.use(eye,forward,.5,0));
    assert(world.use(eye,forward,1.,2)==&world.doors[1]);
    assert(world.move_doors(.2) && world.poses[2]!=identity);

    Curtain curtain{}; curtain.pull={.7,eye[1],0.};
    curtain.open_frame=20; curtain.close_frame=0; curtain.fps=10.;
    world.curtains.push_back(curtain);
    world.use(eye,forward,.5,0);
    assert(!world.curtains[0].target_open);
    world.use(eye,forward,.8,-1);
    assert(world.curtains[0].target_open);
    assert(world.move_doors(.2) && world.curtains[0].frame>0.);
}
void journey() {
    WalkWorld world;
    world.minimum={-4.,-2.,-4.};
    world.maximum={4.,4.,4.};
    world.position={0.,WalkActor::eye_height,0.};
    world.move_speed=2.;
    world.sensitivity=.0025;
    for (auto name:{"dt","position_x","position_y","position_z","velocity_y","minimum_y"})
        world.physics_in[name]=world.inputs.size(),world.inputs.push_back(0.);
    world.grounded=true;
    navigation::JourneyFollower follower;
    navigation::JourneyHeader plan{};
    plan.ticket=42;
    plan.action=navigation::JourneyAction::approach_portal;
    plan.threshold={1.,0.,1.};
    follower.start(plan,{{.5,0.,0.},{1.,0.,0.},{1.,0.,1.}});
    std::optional<navigation::JourneyResult> result;
    for (int i=0;i<1000 && !result;++i) {
        const auto old_yaw=world.yaw;
        result=follower.tick(world,.02);
        assert(std::abs(std::remainder(world.yaw-old_yaw,2.*std::acos(-1.)))<=.050001);
    }
    assert(result && result->ticket==42 && result->status==1);
    assert(std::hypot(world.position[0]-1.,world.position[2]-1.)<.08);
    // The approach has already reached its standing point. An unconsumed
    // fraction of a look step can still miss a small oriented fastener.
    WalkActor service_actor{};
    service_actor.position={0.,WalkActor::eye_height,0.};
    constexpr auto dt=.02;
    service_actor.yaw=2.5*dt+.015;
    auto service_plan=plan;
    service_plan.action=navigation::JourneyAction::approach_object;
    service_plan.threshold={1.,WalkActor::eye_height,0.};
    follower.start(service_plan,{{0.,0.,0.}},true);
    assert(!follower.tick(world,service_actor,dt,true));
    assert(std::abs(service_actor.yaw-.015)<1e-12);
    result=follower.tick(world,service_actor,dt,true);
    assert(result && result->status==1);
    const auto delta=service_plan.threshold-world.eye(service_actor);
    const auto direction=world.heading(service_actor);
    const auto miss=delta-direction*(delta[0]/direction[0]);
    assert(dot(miss,miss)<1e-24);
    world.position={0.,WalkActor::eye_height,0.};
    world.poses.assign(2,identity);
    Door door{};
    door.threshold={1.5,0.,0.}; door.hinge={1.5,0.,-.5};
    door.axis={0.,1.,0.}; door.pose=1; door.width=1.; door.open=90.;
    world.doors.push_back(door);
    plan.threshold=door.threshold;
    follower.start(plan,{{1.,0.,0.},{1.5,0.,0.},{2.,0.,0.}});
    const auto before=world.position;
    assert(!follower.tick(world,.02));
    assert(world.doors[0].target==90. && world.position==before);
    assert(world.move_doors(.2));
    assert(!follower.tick(world,.02));
    assert(world.doors[0].target==90. && world.position==before);
}

void independent_gate_walkers() {
    // The west/east rear gates have the same nominal leaf width and
    // hinge travel. Both sides use the ordinary physical door interaction.
    WalkWorld world;
    world.position={12.,WalkActor::eye_height,8.};
    const auto player=world.position;
    world.poses.assign(3,identity);
    for (int side:{-1,1}) {
        Door gate{};
        gate.name=side<0?"west_garden_gate":"east_garden_gate";
        gate.threshold={double(side)*3.57,0.,-5.32};
        gate.hinge=gate.threshold-Vec{.705,0.,0.};
        gate.axis={0.,1.,0.};gate.pose=side<0?1:2;gate.width=1.41;gate.open=100.;
        world.doors.push_back(gate);
    }
    for (int index=0;index<2;++index) {
        auto& gate=world.doors[index];
        WalkActor actor{};
        actor.position=gate.threshold+Vec{0.,WalkActor::eye_height,index==0?1.6:-1.6};
        navigation::JourneyHeader plan{};
        plan.ticket=100+index;plan.action=navigation::JourneyAction::approach_portal;
        plan.threshold=gate.threshold;
        navigation::JourneyFollower follower;
        follower.start(plan,{gate.threshold,gate.threshold+Vec{0.,0.,index==0?-1.:1.}});
        const auto before=actor.position;
        assert(!follower.tick(world,actor,.04));
        assert(gate.target==gate.open && actor.position==before);
        assert(world.position==player);
        assert(world.move_doors(.04));
        assert(gate.value>0. && world.poses[gate.pose]!=identity);
        assert(world.position==player);
    }
}

void independent_walker_channels() {
    WalkCollideSettings config;
    config.player=true;config.separate_bake=true;
    config.world.sensitivity=.01;config.world.move_speed=3.;
    config.eye={1.,WalkActor::eye_height,1.};config.target={2.,WalkActor::eye_height,1.};
    config.world.poses={identity,identity};config.world.minimum={-10.,-2.,-10.};config.world.maximum={10.,5.,10.};
    Collider obstruction{};obstruction.pose=1;obstruction.center={6.,1.65,2.};obstruction.radius={.1,.5,.5};
    obstruction.axes={Vec{1.,0.,0.},Vec{0.,1.,0.},Vec{0.,0.,1.}};
    config.world.colliders.push_back(obstruction);
    config.places.push_back({"yard",{{{-10.,0.,-10.},{20.,0.,0.},{0.,0.,20.}}}});
    config.local_room=0;
    config.actors={{"NN-1",{3.,WalkActor::eye_height,1.},0},{"NN-2",{4.,WalkActor::eye_height,1.},0}};
    MemoryOutputArchive saved;assert(config.serialize(saved));
    MemoryInputArchive source(saved.bytes);
    WalkCollideTool tool;assert(tool.deserialize(source));
    Ports pins;
    const auto bake=tool.bake_pin(),actor=tool.actor_pin();
    for(int pin:{7,bake+1,bake+2,bake+3,actor+1,actor+3,tool.actor_moves_pin(),tool.local_move_pin()})pins.available[pin]=true;
    pins.available[tool.actor_observation_pin()]=pins.available[tool.actor_observation_pin()+1]=true;
    ToolTableObject object{};
    object.field=[](void*,const char*,std::uint64_t* count,const char** storage)->void*{*count=0;*storage=nullptr;return nullptr;};
    pins.send(bake,WalkOrder{1,{WalkOperation::place,{5.,WalkActor::eye_height,2.,1.}}});
    pins.send(actor,WalkOrder{2,{WalkOperation::look,{.25,0.}}});
    pins.send(actor+2,WalkOrder{3,{WalkOperation::look,{-.25,0.}}});
    for(int i=0;i<4;++i)pins.run(tool,&object);
    assert(pins.take<WalkReceipt>(bake+1).ticket==1);
    assert(pins.take<WalkReceipt>(actor+1).ticket==2);
    assert(pins.take<WalkReceipt>(actor+3).ticket==3);
    const auto first_spawn=pins.take<ActorWalkObservation>(tool.actor_observation_pin());
    const auto first_look=pins.take<ActorWalkObservation>(tool.actor_observation_pin());
    const auto second_spawn=pins.take<ActorWalkObservation>(tool.actor_observation_pin()+1);
    const auto second_look=pins.take<ActorWalkObservation>(tool.actor_observation_pin()+1);
    assert(first_spawn.receipt.ticket==0&&first_look.receipt.ticket==2&&first_look.eye[0]==3.&&first_look.yaw>first_spawn.yaw);
    assert(second_spawn.receipt.ticket==0&&second_look.receipt.ticket==3&&second_look.eye[0]==4.&&second_look.yaw<second_spawn.yaw);
    const auto first=pins.take<studio::machines::MapOrder>(tool.actor_moves_pin());
    const auto second=pins.take<studio::machines::MapOrder>(tool.actor_moves_pin());
    assert(std::string(first.identity.data())=="NN-1" && first.feet[0]==3.);
    assert(std::string(second.identity.data())=="NN-2" && second.feet[0]==4.);
    const auto local=pins.take<MapOrder>(tool.local_move_pin());
    assert(local.kind==MapOrder::occupant && local.a==0 && local.feet[0]==1. && local.feet[1]==0.);
    assert(pins.outputs[tool.local_move_pin()].empty());
    assert(pins.outputs[bake+3].size()==1); // unrelated actor turns cannot emit extra bake frames
    for(int pin:{7,bake+3}) {
        while(!pins.outputs[pin].empty()) {
            const auto tensor=pins.take<std::uint64_t>(pin);
            std::array<double,6> pose{};
            assert(nodus_tensor_read(tensor,0,pose.data(),sizeof(pose))==sizeof(pose));
            assert(pose[0]==(pin==7?1.:5.));
            nodus_tensor_destroy(tensor);
        }
    }
    // A door between levels puts a seat's body down on the map's ground, and out of the way again (seat_door.h); nobody else moves.
    for(const auto& [x,y,room]:{std::tuple{7.,WalkActor::eye_height,std::int64_t{0}},std::tuple{3.,-50.,std::int64_t{-1}}}) {
        pins.send(actor,WalkOrder{-1,{WalkOperation::place,{x,y,1.,1.}}});
        for(int i=0;i<3;++i)pins.run(tool,&object);
        const auto told=pins.take<WalkReceipt>(actor+1);
        assert(told.ticket==-1&&told.result==0);
        const auto put=pins.take<studio::machines::MapOrder>(tool.actor_moves_pin());
        assert(std::string(put.identity.data())=="NN-1"&&put.feet[0]==x);
        ActorWalkObservation seen{};
        while(!pins.outputs[tool.actor_observation_pin()].empty())seen=pins.take<ActorWalkObservation>(tool.actor_observation_pin());
        assert(seen.receipt.ticket==-1&&seen.eye[0]==x&&seen.room==room);
        assert(pins.outputs[tool.actor_moves_pin()].empty()&&pins.outputs[tool.local_move_pin()].empty());
    }
    pins.send(actor,WalkOrder{5,{WalkOperation::reset}});
    for(int i=0;i<3;++i)pins.run(tool,&object);
    while(!pins.outputs[actor+1].empty())pins.take<WalkReceipt>(actor+1);
    while(!pins.outputs[tool.actor_moves_pin()].empty())pins.take<studio::machines::MapOrder>(tool.actor_moves_pin());
    while(!pins.outputs[tool.actor_observation_pin()].empty())pins.take<ActorWalkObservation>(tool.actor_observation_pin());
    pins.available[5]=true;
    pins.send(4,WalkOrder{4,{WalkOperation::place,{2.,WalkActor::eye_height,2.,1.}}});
    pins.run(tool,&object);
    assert(pins.take<WalkReceipt>(5).ticket==4);
    const auto moved=pins.take<MapOrder>(tool.local_move_pin());
    assert(moved.a==0 && moved.feet[0]==2. && moved.feet[2]==2.);
    assert(pins.outputs[bake+3].empty());
    while(!pins.outputs[7].empty())nodus_tensor_destroy(pins.take<std::uint64_t>(7));
    // An admitted remote ray is clipped by the actual live collider from the remote eye,
    // with neither local nor bake walker being moved to generate it.
    pins.available[tool.actor_use_pin()+1]=true;
    const AdmittedUse use{7,{5.,1.65,2.},{1.,0.,0.}};
    pins.send(tool.actor_use_pin(),use);pins.run(tool,&object);
    const auto aimed=pins.take<ActorUseRay>(tool.actor_use_pin()+1);
    assert(aimed.actor==7&&aimed.ray.eye==use.eye&&aimed.ray.blocked_pose==1&&std::abs(aimed.ray.reach-.9)<1e-5);
    pins.send(tool.actor_use_pin(),AdmittedUse{{7,true},use.eye,use.direction});pins.run(tool,&object);
    const auto guest_ray=pins.take<ActorUseRay>(tool.actor_use_pin()+1);
    assert(guest_ray.actor.slot==7&&guest_ray.actor.guest==1&&guest_ray.ray.blocked_pose==1);
    assert(pins.outputs[tool.local_move_pin()].empty()&&pins.outputs[bake+3].empty());
    pins.available[tool.live_fire_pin()]=true;
    pins.send(actor,WalkOrder{11,{WalkOperation::fire}});
    pins.send(actor+2,WalkOrder{12,{WalkOperation::fire}});
    signals::PlayerControl control{};control[6]=double(signals::player_fire);control[7]=1.;
    pins.send(6,control);
    for(int i=0;i<4;++i)pins.run(tool,&object);
    bool local_fire=false,nn1=false,nn2=false;
    while(!pins.outputs[tool.live_fire_pin()].empty()) {
        const auto fire=pins.take<LiveFireIntent>(tool.live_fire_pin());
        const std::string_view name(fire.identity.data());
        if(name.empty()){local_fire=true;assert(fire.eye[0]==2.);}
        if(name=="NN-1"){nn1=true;assert(fire.eye[0]==3.);}
        if(name=="NN-2"){nn2=true;assert(fire.eye[0]==4.);}
    }
    assert(local_fire&&nn1&&nn2&&pins.outputs[bake+3].empty());
}

void local_map_occupant() {
    auto map=std::unique_ptr<ITool>(make_house_map());
    MemoryOutputArchive saved;
    assert((HouseMapSettings{0,3,64,{{22,2,.5,AvatarHitGroup::limb}}}.serialize(saved)));
    MemoryInputArchive input(saved.bytes);
    assert(map->deserialize(input));
    struct State {
        std::map<std::string,std::vector<std::int64_t>> i64;
        std::vector<double> feet=std::vector<double>(9);
    } state;
    for(const auto* name:{"at","revision","step_pending","occupant_count","occupant_selected","occupant_seek",
         "monitor_floor","monitor_floors","monitor_zoom","monitor_pan_x","monitor_pan_y","monitor_follow",
         "panel_command","panel_value"}) state.i64[name]={0};
    state.i64["occupant_count"]={1};
    state.i64["occupant_flags"]={0,0,0};
    state.i64["occupant_room"]={0,0,0};
    state.i64["occupant_identity"].resize(192);
    const std::string local_identity="Player";
    std::ranges::copy(local_identity,state.i64["occupant_identity"].begin());
    ToolTableObject object{&state,nullptr,[](void* host,const char* name,std::uint64_t* count,const char** storage)->void* {
        auto& s=*static_cast<State*>(host);
        if(std::string_view(name)=="occupant_feet") {*count=s.feet.size();*storage="float64";return s.feet.data();}
        auto it=s.i64.find(name);
        if(it==s.i64.end())return nullptr;
        *count=it->second.size();*storage="int64";return it->second.data();
    }};
    Ports pins;
    const int local_pin=map_console::pins+7;
    const int avatar_pin=map_console::pins+8;
    const int network_pin=map_console::pins+9;
    pins.available[avatar_pin]=pins.available[network_pin]=true;
    auto projector=std::unique_ptr<ITool>(make_avatar_projector());
    MemoryOutputArchive bodies;
    assert((AvatarProjectorSettings{{10,11,12}}.serialize(bodies)));
    MemoryInputArchive body_settings(bodies.bytes);
    assert(projector->deserialize(body_settings));
    Ports projection;
    MapOrder moved{MapOrder::occupant,0,1};
    moved.feet={4.,0.,3.};
    pins.send(local_pin,moved);
    pins.run(*map,&object);
    assert(state.i64["occupant_room"][0]==1 && state.feet[0]==4. && state.feet[2]==3.);
    assert(state.i64["occupant_count"][0]==1 && state.i64["occupant_identity"][0]=='P');
    const auto avatar_state=pins.take<std::uint64_t>(avatar_pin),network_state=pins.take<std::uint64_t>(network_pin);
    assert(avatar_state!=network_state);
    NodusTensorDesc state_desc{};
    assert(nodus_tensor_describe(network_state,&state_desc)==NODUS_OK && state_desc.dtype==NODUS_DTYPE_F64);
    std::array<double,map_state::header+3*(map_state::slot_values+64)> snapshot{};
    assert(nodus_tensor_read(network_state,0,snapshot.data(),sizeof(snapshot))==sizeof(snapshot));
    assert(snapshot[map_state::count]==1. && snapshot[map_state::header+1]==1. && snapshot[map_state::header+2]==4.);
    nodus_tensor_destroy(network_state);
    projection.send(2,avatar_state);
    projection.run(*projector); // backpressure retains both body changes
    assert(projection.outputs[3].empty());
    projection.available[3]=true;
    projection.run(*projector);
    const auto local_body=projection.take<WalkEdit>(3),empty_body=projection.take<WalkEdit>(3);
    assert(local_body.index==10 && local_body.values[12]==4. && local_body.values[14]==3. && local_body.values[0]==1.);
    assert(empty_body.index==11 && empty_body.values[0]==0. && empty_body.values[15]==1.);
    assert(projection.take<WalkEdit>(3).index==12);
    MapOrder web{MapOrder::occupant,0,0};
    web.feet={1.,0.,2.};
    std::ranges::copy(std::string_view("web-test"),web.identity.begin());
    pins.send(map_console::pins+5,web);
    pins.run(*map,&object);
    assert(state.i64["occupant_count"][0]==2 && state.feet[3]==1. && state.feet[0]==4.);
    nodus_tensor_destroy(pins.take<std::uint64_t>(network_pin));
    projection.send(2,pins.take<std::uint64_t>(avatar_pin));
    projection.run(*projector);
    const auto web_body=projection.take<WalkEdit>(3);
    assert(web_body.index==11 && web_body.values[12]==1. && web_body.values[14]==2. && web_body.values[0]==1.);
    assert(projection.outputs[3].empty());
    state.i64["occupant_flags"][1]=map_console::guest;
    pins.send(map_console::pins+5,web);
    pins.run(*map,&object);
    auto woodland=std::unique_ptr<ITool>(make_avatar_projector());
    MemoryOutputArchive roster;
    assert((AvatarProjectorSettings{{10,11,12},{20,21,22,23,24,25}}.serialize(roster)));
    MemoryInputArchive woodland_settings(roster.bytes);
    assert(woodland->deserialize(woodland_settings));
    Ports variants;
    variants.available[3]=true;
    variants.send(2,pins.take<std::uint64_t>(network_pin));
    variants.run(*woodland);
    std::vector<int> displayed;
    while(!variants.outputs[3].empty()) {
        const auto body=variants.take<WalkEdit>(3);
        if(body.values[0]==1.)displayed.push_back(body.index);
    }
    assert(displayed.size()==2 && displayed[0]==10 && (displayed[1]==21 || displayed[1]==24));
    projection.send(2,pins.take<std::uint64_t>(avatar_pin));
    projection.run(*projector);
    assert(projection.outputs[3].empty()); // projection keeps the last visible body
    state.i64["occupant_flags"][1]=0;
    MapOrder second{MapOrder::occupant,0,0};second.feet={3.,0.,4.};
    std::ranges::copy(std::string_view("web-second"),second.identity.begin());
    pins.send(map_console::pins+5,second);pins.run(*map,&object);
    nodus_tensor_destroy(pins.take<std::uint64_t>(network_pin));
    projection.send(2,pins.take<std::uint64_t>(avatar_pin));projection.run(*projector);
    assert(projection.take<WalkEdit>(3).index==12);
    const int use_pin=map_console::pins+10,admit_pin=map_console::pins+11;
    const MapUseCandidate request{web.identity,0,web.feet,{1.,WalkActor::eye_height,2.},{1.,0.,0.}};
    pins.send(use_pin,MapPlaybackEvent{MapPlaybackEvent::use,request});pins.run(*map,&object);
    assert(pins.outputs[admit_pin].empty()); // the admission wire is pressured
    pins.available[admit_pin]=true;pins.run(*map,&object);
    assert(pins.take<AdmittedUse>(admit_pin).actor==1);
    auto other=request;other.identity=second.identity;other.feet=second.feet;other.eye={3.,WalkActor::eye_height,4.};
    pins.send(use_pin,MapPlaybackEvent{MapPlaybackEvent::use,other});pins.run(*map,&object);
    assert(pins.take<AdmittedUse>(admit_pin).actor==2);
    other.eye[0]+=1.;pins.send(use_pin,MapPlaybackEvent{MapPlaybackEvent::use,other});pins.run(*map,&object);
    assert(pins.outputs[admit_pin].empty());
    // A later presentation in the same FIFO cannot overtake the preceding action admission.
    auto intermediate=request;intermediate.feet[0]=2.;intermediate.eye[0]=2.;
    pins.send(use_pin,MapPlaybackEvent{MapPlaybackEvent::present,intermediate});
    pins.send(use_pin,MapPlaybackEvent{MapPlaybackEvent::use,intermediate});
    pins.send(use_pin,MapPlaybackEvent{MapPlaybackEvent::present,request});
    pins.run(*map,&object);
    const auto ordered_use=pins.take<AdmittedUse>(admit_pin);
    assert(ordered_use.actor==1&&ordered_use.eye==intermediate.eye&&state.feet[3]==request.feet[0]);
    const int fire_pin=map_console::pins+12;
    pins.send(use_pin,MapPlaybackEvent{MapPlaybackEvent::trigger,request});
    pins.send(use_pin,MapPlaybackEvent{MapPlaybackEvent::present,intermediate});
    pins.run(*map,&object);
    assert(pins.outputs[fire_pin].empty()&&state.feet[3]==request.feet[0]);
    pins.available[fire_pin]=true;pins.run(*map,&object);
    const auto fire=pins.take<AdmittedFire>(fire_pin);
    assert(fire.actor==1&&fire.eye==request.eye&&state.feet[3]==intermediate.feet[0]);
    pins.send(use_pin,MapPlaybackEvent{MapPlaybackEvent::present,request});pins.run(*map,&object);
    while(!pins.outputs[network_pin].empty())nodus_tensor_destroy(pins.take<std::uint64_t>(network_pin));
    while(!pins.outputs[avatar_pin].empty()) {
        projection.send(2,pins.take<std::uint64_t>(avatar_pin));projection.run(*projector);
        while(!projection.outputs[3].empty())projection.take<WalkEdit>(3);
    }
    state.i64["occupant_flags"][1]=map_console::frozen;
    pins.send(use_pin,MapPlaybackEvent{MapPlaybackEvent::use,request});pins.run(*map,&object);
    assert(pins.outputs[admit_pin].empty());
    pins.send(use_pin,MapPlaybackEvent{MapPlaybackEvent::trigger,request});pins.run(*map,&object);
    assert(pins.outputs[fire_pin].empty());
    state.i64["occupant_flags"][1]=map_console::banned;
    pins.send(use_pin,MapPlaybackEvent{MapPlaybackEvent::use,request});pins.run(*map,&object);
    assert(pins.outputs[admit_pin].empty());
    while(!pins.outputs[network_pin].empty())nodus_tensor_destroy(pins.take<std::uint64_t>(network_pin));
    while(!pins.outputs[avatar_pin].empty()) {
        projection.send(2,pins.take<std::uint64_t>(avatar_pin));projection.run(*projector);
    }
    const auto banned_body=projection.take<WalkEdit>(3);
    assert(banned_body.index==11&&banned_body.values[0]==0.&&projection.outputs[3].empty());
    state.i64["occupant_flags"][0]=map_console::frozen;
    moved.feet={6.,0.,5.};
    pins.send(local_pin,moved);
    pins.run(*map,&object);
    assert(state.feet[0]==4. && state.feet[3]==1.);
    nodus_tensor_destroy(pins.take<std::uint64_t>(network_pin));
    projection.send(2,pins.take<std::uint64_t>(avatar_pin));
    projection.run(*projector);
    assert(projection.outputs[3].empty());
    const int live_fire=map_console::pins+13;
    LiveFireIntent local_intent{};local_intent.eye={4.,WalkActor::eye_height,3.};local_intent.direction={1.,0.,0.};
    pins.send(live_fire,local_intent);pins.run(*map,&object); // frozen local actor cannot fire
    assert(pins.outputs[fire_pin].empty());
    state.i64["occupant_flags"][0]=0;
    pins.send(live_fire,local_intent);pins.run(*map,&object);
    assert(pins.take<AdmittedFire>(fire_pin).actor==0);
    LiveFireIntent another{second.identity,{3.,WalkActor::eye_height,4.},{1.,0.,0.}};
    pins.send(live_fire,another);pins.run(*map,&object);
    assert(pins.take<AdmittedFire>(fire_pin).actor==2);
    const int impact_pin=map_console::pins+14,feedback_pin=map_console::pins+15;
    ConfirmedAvatarImpact impact{};
    impact.actor=0;impact.item=4;impact.ordinal=1;impact.stop_actor=1;
    impact.impact.request.state.ticket=7;impact.impact.request.state.shot=8;
    impact.impact.request.traversal={7,8,22,0,{1.,2.,3.},{1.,2.,4.},{0.,0.,-1.},1.,2.};
    impact.impact.values.energy_before_j=1.;
    pins.send(impact_pin,impact);pins.run(*map,&object);
    assert(pins.inputs[impact_pin].size()==1 && state.i64["occupant_flags"][2]==0);
    pins.available[feedback_pin]=true;pins.run(*map,&object);
    const auto hit=pins.take<AvatarHitFeedback>(feedback_pin);
    assert(hit.shooter==0 && hit.victim==2 && hit.item==4 && hit.credited_hits==1 && hit.received_hits==1 &&
           hit.ticket==7 && hit.shot==8 && hit.stopped && hit.zone_weight==.5);
    assert(state.i64["occupant_flags"][2]&map_console::frozen);
    pins.send(live_fire,another);pins.run(*map,&object);
    assert(pins.outputs[fire_pin].empty());
    impact.actor=2;impact.stop_actor=0;impact.ordinal=2;
    pins.send(impact_pin,impact);pins.run(*map,&object);
    const auto self_hit=pins.take<AvatarHitFeedback>(feedback_pin);
    assert(self_hit.shooter==2 && self_hit.victim==2 && self_hit.credited_hits==0 && self_hit.received_hits==1);
    impact.impact.request.traversal.instance=999;
    pins.send(impact_pin,impact);pins.run(*map,&object);
    assert(pins.outputs[feedback_pin].empty());
    while(!pins.outputs[network_pin].empty())nodus_tensor_destroy(pins.take<std::uint64_t>(network_pin));
    while(!pins.outputs[avatar_pin].empty())nodus_tensor_destroy(pins.take<std::uint64_t>(avatar_pin));
    // Pressure-derived consciousness precedes movement and trigger admission.
    MemoryOutputArchive circulation;
    assert((HouseMapSettings{0,3,64,{{22,2,.5,AvatarHitGroup::limb}},{"web-second"},true}.serialize(circulation)));
    MemoryInputArchive circulation_input(circulation.bytes);assert(map->deserialize(circulation_input));
    state.i64["occupant_flags"]={0,0,0};
    const int health_pin=map->row_port_count()-2,gate_pin=health_pin+1;
    pins.available[gate_pin]=true;
    pins.send(health_pin,AvatarCirculationHealth{0,.6,.3,1,0});
    pins.send(local_pin,moved);pins.send(live_fire,local_intent);pins.run(*map,&object);
    assert((state.i64["occupant_flags"][0]&map_console::unconscious)&&state.feet[0]==4.&&pins.outputs[fire_pin].empty());
    auto gate=pins.take<WalkEdit>(gate_pin);assert(gate.kind==WalkEdit::actor_admission&&gate.index==-1&&gate.values[0]==1.);
    gate=pins.take<WalkEdit>(gate_pin);assert(gate.index==0&&gate.values[0]==0.);
    pins.send(health_pin,AvatarCirculationHealth{2,.6,.3,1,0});
    pins.send(live_fire,another);pins.run(*map,&object);
    assert((state.i64["occupant_flags"][2]&map_console::unconscious)&&pins.outputs[fire_pin].empty());
    gate=pins.take<WalkEdit>(gate_pin);assert(gate.index==0&&gate.values[0]==1.);
    pins.send(health_pin,AvatarCirculationHealth{0,.8,.7,0,0});
    pins.send(live_fire,local_intent);pins.run(*map,&object);
    assert(!(state.i64["occupant_flags"][0]&map_console::unconscious)&&pins.take<AdmittedFire>(fire_pin).actor==0);
    gate=pins.take<WalkEdit>(gate_pin);assert(gate.index==-1&&gate.values[0]==0.);
    while(!pins.outputs[network_pin].empty())nodus_tensor_destroy(pins.take<std::uint64_t>(network_pin));
    while(!pins.outputs[avatar_pin].empty())nodus_tensor_destroy(pins.take<std::uint64_t>(avatar_pin));
}
void keyed_live_actor_controls(const char* receipt_path=nullptr, bool retain_inventory=false, bool service=false) {
    WalkCollideSettings walk;walk.player=true;walk.separate_bake=true;walk.keyed_live_actors=true;
    walk.player_journeys=retain_inventory;
    walk.player_service=service;
    walk.world.sensitivity=.01;walk.world.move_speed=3.;walk.world.poses={identity};
    for(const auto* name:{"dt","position_x","position_y","position_z","velocity_y","minimum_y"}){walk.world.physics_in.emplace(name,walk.world.inputs.size());walk.world.inputs.push_back(0.);}
    walk.world.minimum={5.,2.994,-15.};walk.world.maximum={25.,10.,5.};
    walk.eye={15.71,4.644,-3.78};walk.target={15.71,4.644,-2.78};walk.local_room=0;
    if(receipt_path){walk.eye={20.805625557212547,4.65,1.7202227968479065};walk.target={walk.eye[0],walk.eye[1],walk.eye[2]+1.};}
    walk.places.push_back({"rear_path",{{{5.,2.994,-15.},{20.,0.,0.},{0.,0.,20.}}}});
    if (service) {
        Collider box{};
        box.center=walk.eye+Vec{0.,0.,1.};
        box.radius={.2,.2,.1};
        box.axes={Vec{1.,0.,0.},Vec{0.,1.,0.},Vec{0.,0.,1.}};
        walk.world.colliders.push_back(box);
    }
    MemoryOutputArchive walker_settings;assert(walk.serialize(walker_settings));MemoryInputArchive walker_input(walker_settings.bytes);
    WalkCollideTool walker;assert(walker.deserialize(walker_input));
    HouseMapSettings settings{0,4,64};settings.keyed_live_actors=true;settings.keyed_spawn_room=0;
    settings.keyed_spawn_eye=walk.eye;settings.keyed_spawn_direction={0.,0.,1.};
    settings.retain_inventory_on_disconnect=retain_inventory;
    settings.player_journeys=retain_inventory;
    MemoryOutputArchive map_settings;assert(settings.serialize(map_settings));MemoryInputArchive map_input(map_settings.bytes);
    auto map=std::unique_ptr<ITool>(make_house_map());assert(map->deserialize(map_input));
    struct State {std::map<std::string,std::vector<std::int64_t>> i64;std::vector<double> feet=std::vector<double>(12);} state;
    for(const auto* name:{"at","revision","step_pending","occupant_count","occupant_selected","occupant_seek","monitor_floor","monitor_floors","monitor_zoom","monitor_pan_x","monitor_pan_y","monitor_follow","panel_command","panel_value","panel_result"})state.i64[name]={0};
    state.i64["occupant_count"]={1};state.i64["occupant_flags"].resize(4);state.i64["occupant_room"].resize(4);state.i64["occupant_identity"].resize(256);
    std::ranges::copy(std::string_view("Player"),state.i64["occupant_identity"].begin());
    ToolTableObject object{&state,nullptr,[](void* host,const char* name,std::uint64_t* count,const char** storage)->void* {
        auto& s=*static_cast<State*>(host);if(std::string_view(name)=="occupant_feet"){*count=s.feet.size();*storage="float64";return s.feet.data();}
        const auto it=s.i64.find(name);if(it==s.i64.end()){*count=0;*storage=nullptr;return nullptr;}
        *count=it->second.size();*storage="int64";return it->second.data();
    }};
    ToolTableObject collision{};collision.field=[](void*,const char*,std::uint64_t* count,const char** storage)->void*{*count=0;*storage=nullptr;return nullptr;};
    Ports roster,body;
    const int events=map_console::pins+10,base=map->row_port_count()-(retain_inventory?2:0);
    const int edits=base-4,camera=base-3,anchor=base-2,orders=base-1;
    const int network=map_console::pins+9,avatar=map_console::pins+8;
    roster.available[edits]=roster.available[camera]=roster.available[anchor]=roster.available[orders]=true;
    roster.available[network]=roster.available[avatar]=true;
    constexpr std::size_t prefix=map_state::header+4*(map_state::slot_values+64);
    const auto latest_tensor=[&](int pin){
        std::vector<double> result;
        while(!roster.outputs[pin].empty()) {
            const auto handle=roster.take<std::uint64_t>(pin);
            NodusTensorDesc desc{};
            assert(nodus_tensor_describe(handle,&desc)==NODUS_OK&&desc.rank==1&&desc.dtype==NODUS_DTYPE_F64);
            result.resize(std::size_t(desc.element_count));
            assert(nodus_tensor_read(handle,0,result.data(),desc.total_bytes)==std::int64_t(desc.total_bytes));
            nodus_tensor_destroy(handle);
        }
        return result;
    };
    const auto cameras=[&](std::size_t count){
        auto values=latest_tensor(network);
        assert(values.size()==prefix+map_state::network_camera_header+count*map_state::network_camera_values);
        assert(values[prefix]==double(map_state::network_camera_magic)&&values[prefix+1]==1.&&values[prefix+2]==double(count));
        return values;
    };
    const auto camera_matches=[&](const std::vector<double>& values,const MapActorMovement& receipt,std::uint64_t session){
        for(std::size_t offset=prefix+map_state::network_camera_header;offset<values.size();offset+=map_state::network_camera_values) {
            if(values[offset]!=double(receipt.actor_slot))continue;
            assert(values[offset+1]==double(std::uint32_t(session))&&values[offset+2]==double(std::uint32_t(session>>32)));
            assert(values[offset+3]==1.&&std::equal(receipt.eye.begin(),receipt.eye.end(),values.begin()+offset+4));
            assert(std::equal(receipt.direction.begin(),receipt.direction.end(),values.begin()+offset+7));
            return true;
        }
        return false;
    };
    roster.run(*map,&object);
    const auto empty=cameras(0),initial_avatar=latest_tensor(avatar);
    assert(initial_avatar.size()==prefix&&std::equal(initial_avatar.begin(),initial_avatar.end(),empty.begin()));
    body.available[walker.actor_moves_pin()]=body.available[walker.local_move_pin()]=body.available[walker.bake_pin()+3]=true;
    double run_dt=.04;
    const auto walk_tick=[&](){ToolStackContext context{};context.object=&collision;context.row_ports=&body.access;context.dt=run_dt;walker.execute_stack(context);assert(context.succeeded);};
    const auto exchange=[&](){
        roster.run(*map,&object);while(!roster.outputs[edits].empty())body.send(WalkCollideTool::edit_pin,roster.take<WalkEdit>(edits));
        walk_tick();while(!body.outputs[walker.actor_moves_pin()].empty())roster.send(map_console::pins+6,body.take<MapActorMovement>(walker.actor_moves_pin()));
        roster.run(*map,&object);
    };
    WalkActorIdentity a{},b{};std::ranges::copy(std::string_view("web-live-A"),a.begin());std::ranges::copy(std::string_view("web-live-B"),b.begin());
    constexpr std::uint64_t session_a=0xfedcba9876543210ull;
    roster.send(events,map_mode_event(MapPlaybackEvent::live_enter,MapLiveMode{a,-1,{},{},session_a}));
    roster.send(events,map_mode_event(MapPlaybackEvent::live_enter,MapLiveMode{b,-1,{},{},202}));
    exchange();exchange();
    const auto first=roster.take<MapActorMovement>(camera),second=roster.take<MapActorMovement>(camera);
    assert(first.order.identity==a&&first.actor_slot==1&&second.order.identity==b&&second.actor_slot==2);
    assert(first.eye==settings.keyed_spawn_eye&&second.eye==settings.keyed_spawn_eye&&state.i64["occupant_count"][0]==3);
    const auto started=cameras(2),started_avatar=latest_tensor(avatar);
    assert(camera_matches(started,first,session_a)&&camera_matches(started,second,202));
    assert(started_avatar.size()==prefix&&std::equal(started_avatar.begin(),started_avatar.end(),started.begin()));
    assert(walker.row_port_count()==WalkCollideTool::configured_port_count(walk));
    if(service) {
        const int output=walker.fps_pin()+5;
        assert(walker.row_port_count()==output+1);
        body.available[output]=true;
        const auto use=map_service_event(MapPlayerService{{a,session_a},319,5});
        roster.send(events,map_service_event(MapPlayerService{{a,202},318,5}));exchange();
        assert(body.outputs[output].empty());
        for(auto flags:{map_console::guest,map_console::frozen,map_console::unconscious,map_console::banned}) {
            state.i64["occupant_flags"][1]=flags;
            roster.send(events,use);exchange();
            assert(body.outputs[output].empty());
        }
        state.i64["occupant_flags"][1]=0;
        body.available[output]=false;
        roster.send(events,use);exchange();
        assert(body.outputs[output].empty());
        body.available[output]=true;exchange();
        const auto action=body.take<InventoryServiceOrder>(output);
        assert(action.order.ticket==319 && action.order.actor.slot==first.actor_slot && !action.order.actor.guest);
        assert(action.order.action==inventory_use && action.order.target==5);
        assert(action.ray.eye==first.eye && action.ray.direction==first.direction);
        assert(action.ray.blocked_pose==0 && std::abs(action.ray.reach-.9)<1e-9);
        exchange();assert(body.outputs[output].empty());
    }
    KeyedActorControl control{a,{.8,0.,0.,0.,receipt_path?.3:3.141592653589793,receipt_path?0.:.25,0.,1.}};
    roster.send(events,map_control_event(control,202));exchange();assert(roster.outputs[camera].empty());
    roster.available[camera]=false;roster.send(events,map_control_event(control,session_a));exchange();
    assert(state.feet[3]==first.order.feet[0]);roster.available[camera]=true;roster.run(*map,&object);
    auto moved=roster.take<MapActorMovement>(camera);
    assert(moved.order.identity==a&&moved.direction!=first.direction&&moved.eye!=first.eye);
    if(service) {
        roster.send(events,map_service_event(MapPlayerService{{a,session_a},320,5}));exchange();
        const auto action=body.take<InventoryServiceOrder>(walker.fps_pin()+5);
        assert(action.order.ticket==320 && action.ray.eye==moved.eye && action.ray.direction==moved.direction);
        assert(action.ray.blocked_pose==-1 && action.ray.reach==2.8);
    }
    assert(state.feet[3]==moved.order.feet[0]&&state.feet[6]==second.order.feet[0]);
    const auto updated=cameras(2);
    assert(camera_matches(updated,moved,session_a)&&camera_matches(updated,second,202));
    latest_tensor(avatar);
    if(receipt_path){std::ofstream file(receipt_path,std::ios::binary);file.write(reinterpret_cast<const char*>(&first),sizeof(first));file.write(reinterpret_cast<const char*>(&moved),sizeof(moved));assert(file);}
    // A direction-only accepted movement must publish even when the base
    // occupant tensor has no changes; a blocked network consumer gets it later.
    auto turned=moved;
    turned.direction=moved.direction==std::array<double,3>{0.,0.,1.}
        ?std::array<double,3>{1.,0.,0.}:std::array<double,3>{0.,0.,1.};
    roster.available[network]=false;
    roster.send(map_console::pins+6,turned);roster.run(*map,&object);
    assert(roster.take<MapActorMovement>(camera).direction==turned.direction);
    assert(roster.outputs[network].empty()&&roster.outputs[avatar].empty());
    roster.available[network]=true;roster.run(*map,&object);
    const auto oriented=cameras(2);
    assert(camera_matches(oriented,turned,session_a)&&camera_matches(oriented,second,202));
    // Resume the walker's actual last observation for the remaining fixture.
    roster.send(map_console::pins+6,moved);roster.run(*map,&object);
    assert(roster.take<MapActorMovement>(camera).direction==moved.direction);
    assert(camera_matches(cameras(2),moved,session_a));
    // An obsolete cached presentation cannot relocate the now live actor.
    MapPlaybackEvent stale{};stale.kind=MapPlaybackEvent::present;stale.frame.identity=a;stale.frame.room=0;stale.frame.feet={-8.,0.,-8.};
    roster.send(events,stale);exchange();assert(state.feet[3]==moved.order.feet[0]);
    state.i64["occupant_flags"][1]=map_console::frozen;
    roster.send(events,map_control_event(control,session_a));exchange();assert(roster.outputs[camera].empty());
    // A slot chosen in the browser is an order for that player's own slots, and the walker never sees it. A frozen
    // player chooses nothing, nor does a stale session, and an order waits for room with its control.
    KeyedActorControl choose{a,{0.,0.,0.,0.,0.,0.,double((3<<signals::player_slot_shift)|signals::player_crouch),1.}};
    const auto walker_told=[&](){const auto edit=roster.take<WalkEdit>(edits);KeyedActorControl told{};std::memcpy(&told,edit.values.data(),sizeof(told));return told;};
    roster.send(events,map_control_event(choose,session_a));roster.run(*map,&object);assert(roster.outputs[orders].empty()&&roster.outputs[edits].empty());
    state.i64["occupant_flags"][1]=0;
    roster.send(events,map_control_event(choose,202));roster.run(*map,&object);assert(roster.outputs[orders].empty()&&roster.outputs[edits].empty());
    roster.available[orders]=false;roster.send(events,map_control_event(choose,session_a));roster.run(*map,&object);assert(roster.outputs[edits].empty());
    roster.available[orders]=true;roster.run(*map,&object);
    const auto chosen=roster.take<InventoryOrder>(orders);assert(chosen.actor==1&&chosen.action==inventory_choose&&chosen.target==2);
    assert(walker_told().control[6]==double(signals::player_crouch)&&roster.outputs[orders].empty()&&roster.outputs[edits].empty());
    choose.control[6]=double((signals::player_first_item+388)<<signals::player_slot_shift);  // and a carried item, by its number
    roster.send(events,map_control_event(choose,session_a));roster.run(*map,&object);
    const auto held=roster.take<InventoryOrder>(orders);assert(held.actor==1&&held.action==inventory_hold&&held.target==388&&walker_told().control[6]==0.);
    for(const auto refused:{double(signals::player_finder),double(11<<signals::player_slot_shift),double(15<<signals::player_slot_shift)}) {
        choose.control[6]=refused;roster.send(events,map_control_event(choose,session_a));roster.run(*map,&object);assert(roster.outputs[orders].empty()&&roster.outputs[edits].empty());
    }
    state.i64["occupant_flags"][1]=0;
    roster.send(events,map_mode_event(MapPlaybackEvent::live_leave,MapLiveMode{a,-1,{},{},session_a,98765}));exchange();
    const auto terminal=roster.take<MapActorMovement>(camera);assert(terminal.keyed==2&&terminal.actor_slot==1&&terminal.eye==moved.eye);
    const auto put_back=roster.take<InventoryOrder>(orders);assert(put_back.actor==1&&put_back.action==inventory_put_back&&roster.outputs[orders].empty());
    const auto remaining=cameras(1);
    assert(!camera_matches(remaining,terminal,session_a)&&camera_matches(remaining,second,202));
    latest_tensor(avatar);
    const auto recorded=roster.take<RecordedModeAnchor>(anchor);assert(recorded.request.ticket==98765&&recorded.request.eye==terminal.eye&&recorded.request.room==terminal.order.a&&recorded.request.standalone==1&&recorded.direction==terminal.direction);
    roster.send(events,map_control_event(control,session_a));exchange();assert(roster.outputs[camera].empty());
    assert(body.outputs[walker.bake_pin()+3].empty()); // keyed live controls never order an archive camera
    assert(state.feet[3]==moved.order.feet[0]);
    if (retain_inventory) {
        KeyedActorControl control_b{b,{0.,1.,0.,0.,0.,0.,0.,1.}};
        roster.send(events,map_control_event(control_b,202));exchange();
        const auto moved_b=roster.take<MapActorMovement>(camera);
        assert(moved_b.order.identity==b&&moved_b.eye!=second.eye&&state.feet[3]==moved.order.feet[0]);
        // An ordinary disconnect keeps the stable custody slot. It can
        // finish even while the inventory order port has backpressure.
        roster.available[orders]=false;
        roster.send(events,map_mode_event(MapPlaybackEvent::live_leave,MapLiveMode{b,-1,{},{},202}));exchange();
        const auto disconnected=roster.take<MapActorMovement>(camera);
        assert(disconnected.keyed==2&&disconnected.order.identity==b&&disconnected.actor_slot==second.actor_slot&&disconnected.eye==moved_b.eye);
        assert(roster.outputs[orders].empty());
        roster.send(events,map_mode_event(MapPlaybackEvent::live_enter,MapLiveMode{b,-1,{},{},304}));exchange();
        const auto resumed=roster.take<MapActorMovement>(camera);
        assert(resumed.keyed==1&&resumed.order.identity==b&&resumed.actor_slot==second.actor_slot&&resumed.eye==disconnected.eye);
        assert(state.i64["occupant_count"][0]==3&&roster.outputs[orders].empty());
        assert(camera_matches(cameras(1),resumed,304));
        body.available[walker.fps_pin()+4]=true;
        navigation::JourneyHeader plan{986,0,-1,0,navigation::JourneyAction::approach_node};
        plan.departure_eye=resumed.eye;
        auto destination=resumed.order.feet;
        destination[0]+=.7;
        const std::vector<navigation::FpsRouteLeg> legs{{plan,{resumed.order.feet,destination}}};
        const navigation::PlayerJourneySeat stale_seat{b,202},live_seat{b,304};
        roster.available[base+1]=true;
        roster.send(base,MapPlayerJourney{stale_seat,{986,0,-1}});exchange();
        assert(roster.outputs[base+1].empty());
        roster.send(base,MapPlayerJourney{live_seat,{986,0,-1}});exchange();
        const auto request=roster.take<navigation::PlayerJourneyRequest>(base+1);
        assert(request.seat==live_seat&&request.destination.ticket==986&&request.position.x==resumed.eye[0]);
        body.send(walker.fps_pin()+3,navigation::pack_fps_route(legs,&stale_seat));
        exchange();
        assert(roster.outputs[camera].empty()&&body.outputs[walker.fps_pin()+4].empty());
        body.send(walker.fps_pin()+3,navigation::pack_fps_route(legs,&live_seat));
        for (int tick=0;tick<160 && body.outputs[walker.fps_pin()+4].empty();++tick) {
            exchange();
            while (!roster.outputs[camera].empty()) assert(roster.take<MapActorMovement>(camera).order.identity==b);
        }
        const auto arrived=body.take<navigation::PlayerJourneyResult>(walker.fps_pin()+4);
        assert(arrived.seat==live_seat&&arrived.result.ticket==986&&arrived.result.status);
        assert(std::abs(arrived.result.eye[0]-destination[0])<.1);
        return;
    }
    // Everything waiting is taken in one tick: one move per actor carrying every look, and a leave keeps its place.
    WalkActorIdentity c{};std::ranges::copy(std::string_view("web-live-C"),c.begin());
    const auto edits_for=[&](const auto& event){
        roster.send(events,event);roster.run(*map,&object);
        std::vector<WalkEdit> result;
        while(!roster.outputs[edits].empty())result.push_back(roster.take<WalkEdit>(edits));
        assert(!result.empty());return result;
    };
    const auto give=[&](const std::vector<WalkEdit>& queued){for(const auto& edit:queued)body.send(WalkCollideTool::edit_pin,edit);};
    const auto moves=[&](){
        walk_tick();std::vector<MapActorMovement> result;
        while(!body.outputs[walker.actor_moves_pin()].empty())result.push_back(body.take<MapActorMovement>(walker.actor_moves_pin()));
        return result;
    };
    const auto turn=[](const MapActorMovement& from,const MapActorMovement& to){
        return std::remainder(std::atan2(to.direction[2],to.direction[0])-std::atan2(from.direction[2],from.direction[0]),6.283185307179586);
    };
    const auto seat_c=edits_for(map_mode_event(MapPlaybackEvent::live_enter,MapLiveMode{c,-1,{},{},303}));
    KeyedActorControl step{c,{0.,0.,10.,0.,0.,0.,0.,1.}};
    const auto control_c=edits_for(map_control_event(step,303));
    const auto ahead=edits_for(map_control_event(KeyedActorControl{c,{0.,1.,0.,0.,0.,0.,0.,1.}},303));
    step.identity=b;
    const auto control_b=edits_for(map_control_event(step,202));
    const auto leave_c=edits_for(map_mode_event(MapPlaybackEvent::live_leave,MapLiveMode{c,-1,{},{},303,98766}));
    give(seat_c);const auto seated=moves();assert(seated.size()==1&&seated[0].order.identity==c);
    give(control_b);const auto b_before=moves();assert(b_before.size()==1&&b_before[0].order.identity==b);
    give(control_c);const auto once=moves();assert(once.size()==1);
    const double single=turn(seated[0],once[0]);assert(std::abs(single)>1e-3);
    give(control_c);give(control_b);give(control_c);give(control_c);give(control_b);
    const auto batch=moves();assert(batch.size()==2&&batch[0].order.identity==b&&batch[1].order.identity==c);
    assert(std::abs(turn(b_before[0],batch[0])-2*single)<1e-9&&std::abs(turn(once[0],batch[1])-3*single)<1e-9);
    give(control_c);give(leave_c);give(seat_c);give(control_c);
    const auto left=moves();assert(left.size()==1&&left[0].keyed==2&&std::abs(turn(batch[1],left[0])-single)<1e-9);
    const auto back=moves();assert(back.size()==1&&back[0].keyed==1&&std::abs(turn(seated[0],back[0])-single)<1e-9);
    assert(moves().empty());
    // A second of walking is as far however often the table runs: 25 runs and as many controls, or 500 with one in 20.
    const auto walked=[&](double dt,int runs,int every) {
        run_dt=.04;give(leave_c);moves();give(seat_c);
        const auto start=moves().at(0).eye;auto end=start;run_dt=dt;
        for(int i=1;i<=runs;++i) { if(i%every==0)give(ahead);for(const auto& move:moves())end=move.eye; }
        return std::hypot(end[0]-start[0],end[2]-start[2]);
    };
    const double usual_way=walked(.04,25,1),often=walked(.002,500,20);
    // All but the first control, which is worth the run it came in.
    assert(usual_way>.5&&std::abs(often/usual_way-(24*.04+.002)/(25*.04))<.005);
    // Standing still saves up no steps.
    const auto rested=[&](int idle) { run_dt=.002;for(int i=0;i<idle;++i)moves();give(ahead);const auto at=moves().at(0).eye;give(ahead);const auto on=moves().at(0).eye;
        return std::hypot(on[0]-at[0],on[2]-at[2]); };
    assert(rested(400)<.02);
}
}

static void separate_player_seat_pools() {
    constexpr std::size_t capacity = 16;
    HouseMapSettings settings{0,capacity,64};
    settings.keyed_live_actors = true;
    settings.keyed_spawn_room = 0;
    settings.keyed_spawn_eye = {0.,1.65,0.};
    settings.keyed_spawn_direction = {0.,0.,1.};
    settings.seat_limits = HouseMapSettings::SeatLimits{4,8};
    MemoryOutputArchive saved;
    assert(settings.serialize(saved));
    auto map = std::unique_ptr<ITool>(make_house_map());
    MemoryInputArchive input(saved.bytes);
    assert(map->deserialize(input));
    struct State {
        std::map<std::string,std::vector<std::int64_t>> fields;
        std::vector<double> feet = std::vector<double>(capacity*3);
    } state;
    for (const auto* name : {"at","revision","step_pending","occupant_count","occupant_selected","occupant_seek",
                            "monitor_floor","monitor_floors","monitor_zoom","monitor_pan_x","monitor_pan_y",
                            "monitor_follow","panel_command","panel_value","panel_result"})
        state.fields[name] = {0};
    state.fields["occupant_count"] = {1};
    state.fields["occupant_room"].resize(capacity);
    state.fields["occupant_flags"].resize(capacity);
    state.fields["occupant_identity"].resize(capacity*64);
    std::ranges::copy(std::string_view("Player"),state.fields["occupant_identity"].begin());
    ToolTableObject object{&state,nullptr,[](void* host,const char* name,std::uint64_t* count,const char** storage)->void* {
        auto& state=*static_cast<State*>(host);
        if (std::string_view(name)=="occupant_feet") {
            *count=state.feet.size(); *storage="float64"; return state.feet.data();
        }
        auto found=state.fields.find(name);
        if (found==state.fields.end()) { *count=0; *storage=nullptr; return nullptr; }
        *count=found->second.size(); *storage="int64"; return found->second.data();
    }};
    Ports ports;
    const int edits=map->row_port_count()-4;
    ports.available[edits]=true;
    const int network=map_console::pins+9;
    ports.available[network]=true;
    const auto enter=[&](std::uint64_t session,MapLiveMode::SeatKind kind,bool accepted) {
        MapLiveMode mode{};
        const auto identity=std::string("web-seat-")+std::to_string(session);
        std::ranges::copy(identity,mode.identity.begin());
        mode.session=session;
        mode.seat_kind=kind;
        ports.send(map_console::pins+10,map_mode_event(MapPlaybackEvent::live_enter,mode));
        ports.run(*map,&object);
        assert(ports.outputs[edits].size()==std::size_t(accepted));
        if (accepted) ports.take<WalkEdit>(edits);
    };
    enter(15,MapLiveMode::legacy,false);
    for (std::uint64_t session=1;session<=8;++session) enter(session,MapLiveMode::public_guest,true);
    enter(9,MapLiveMode::public_guest,false);
    for (std::uint64_t session=10;session<14;++session) enter(session,MapLiveMode::authenticated,true);
    enter(14,MapLiveMode::authenticated,false);
    assert(state.fields["occupant_count"][0]==13);
    std::vector<double> reply;
    while (!ports.outputs[network].empty()) {
        const auto handle=ports.take<std::uint64_t>(network);
        NodusTensorDesc desc{};
        assert(nodus_tensor_describe(handle,&desc)==NODUS_OK);
        reply.resize(desc.element_count);
        assert(nodus_tensor_read(handle,0,reply.data(),desc.total_bytes)==std::int64_t(desc.total_bytes));
        nodus_tensor_destroy(handle);
    }
    constexpr auto start=map_state::header+capacity*(map_state::slot_values+64);
    assert(reply.size()==start+map_state::network_seat_header+12*map_state::network_seat_values);
    assert(reply[start+1]==3 && reply[start+2]==0); // no camera frames
    assert(reply[start+3]==0 && reply[start+4]==0 && reply[start+5]==12);
    std::array<bool,13> seen{};
    for(auto pos=start+map_state::network_seat_header;pos<reply.size();pos+=3) {
        const auto slot=std::size_t(reply[pos]);
        assert(slot>0 && slot<=12 && !seen[slot]);
        assert(reply[pos+1]==double(slot+(slot>8)) && reply[pos+2]==0);
        seen[slot]=true;
    }
    for (std::size_t slot=1;slot<=12;++slot)
        assert(bool(state.fields["occupant_flags"][slot]&map_console::guest)==(slot<=8));
    // The same input is resolved by the map to different authority for
    // guest and reserved seats, including the hotbar's direct order wire.
    for(unsigned session : {1u,10u}) {
        const auto name=std::string("web-seat-")+std::to_string(session);
        LiveUseIntent intent{{},{0.,1.65,0.},{0.,0.,1.}};
        std::ranges::copy(name,intent.identity.begin());
        ports.available[map_console::pins+11]=ports.available[map_console::pins+12]=true;
        ports.send(map_console::pins+16,intent);
        ports.send(map_console::pins+13,intent);
        const int orders=map->row_port_count()-1;
        ports.available[orders]=true;
        KeyedActorControl control{intent.identity,{0.,0.,0.,0.,0.,0.,double(1<<signals::player_slot_shift),1.}};
        ports.send(map_console::pins+10,map_control_event(control,session));
        ports.run(*map,&object);
        for (auto access : {ports.take<AdmittedUse>(map_console::pins+11).actor,
                            ports.take<AdmittedFire>(map_console::pins+12).actor,
                            ports.take<InventoryOrder>(orders).actor}) {
            assert(access.slot==(session==1?1:9)&&access.guest==(session==1));
        }
    }
}

int main(int argc,char** argv) {
    if (argc == 3 && std::string_view(argv[1]) == "--walker-law") {
        wide_walker_vertical(argv[2]);
        return 0;
    }
    input_press();
    signs_toggle();
    fire_input();
    finder_input();
    pad_selector();
    climb();
    weather_ladder();
    lift_contacts();
    lift_doors();
    doors();
    journey();
    independent_gate_walkers();
    independent_walker_channels();
    local_map_occupant();
    keyed_live_actor_controls(argc==2?argv[1]:nullptr);
    if(argc==1){
        keyed_live_actor_controls(nullptr,true);
        keyed_live_actor_controls(nullptr,true,true);
        separate_player_seat_pools();
    }
}
