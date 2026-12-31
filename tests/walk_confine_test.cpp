// Who is in a space whose contact a machine holds does not leave it however long a step is, and a seat's reins hold its steps.
#include "house/signal_relays.h"
#include "house/walk_world.h"
#include "house_row_test_ports.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include <cmath>
#include <cstring>
#include <iostream>
#include <map>
#include <string>
#include <memory>
#include <numbers>
#include <vector>

using namespace studio;
using house_test::Ports;
#define CHECK(c) do {if(!(c)){std::cerr<<"Failed line "<<__LINE__<<": "<<#c<<'\n';return 1;}}while(0)

namespace {
struct Kept final : OutputArchive, InputArchive {
    std::vector<char> bytes; std::size_t at{};
    bool write(const void* d, size_t n) override { const auto* c=static_cast<const char*>(d); bytes.insert(bytes.end(),c,c+n); return true; }
    bool read(void* d, size_t n) override { if (at+n>bytes.size()) return false; std::memcpy(d,bytes.data()+at,n); at+=n; return true; }
};
WalkCommand held(ITool& relay, Ports& ports, const std::array<double,6>& reins, double forward, double strafe) {
    const std::uint64_t count=reins.size();
    const auto handle=nodus_tensor_create(NODUS_DTYPE_F64,1,&count);
    nodus_tensor_write(handle,0,reins.data(),sizeof(reins));
    ports.send(4,handle);
    ports.send(2,std::uint8_t{1});
    ports.send(0,PlayerCommand{0,0,{WalkOperation::walk,{.016,forward,strafe,0.}}});
    ports.run(relay);
    return ports.take<WalkOrder>(1).command;
}
}

int main() {
    for (const double dt : {1./60, .1, .5}) for (const bool claimed : {true, false}) {
        WalkWorld w;
        w.minimum={-20,-20,-20}; w.maximum={20,20,20};
        w.move_speed=2.1; w.run_multiplier=2.; w.jump_speed=3.6;
        w.position={0,WalkActor::eye_height,0};
        for(auto name:{"dt","position_x","position_y","position_z","velocity_y","minimum_y"})
        w.physics_in[name]=w.inputs.size(),w.inputs.push_back(0.);
        Confine room{7};
        room.contact=claimed; room.solved=true;
        room.low={-2,-1,-2}; room.high={2,3,2}; room.free={9,9,9,9};
        w.confines.push_back(room);
        for (int k=0;k<int(8/dt);++k) w.apply({WalkOperation::walk,{dt,1.,.3,k%2==0 ? 3. : 1.}});
        CHECK((std::abs(w.position[0])<=2.-WalkState::radius+1e-9 && std::abs(w.position[2])<=2.-WalkState::radius+1e-9)==claimed);
    }

    // The ground there comes up by more than a step in one pass, stays up, and goes down again: nobody falls through it.
    {
        std::map<std::string,double> fields;
        ToolTableObject table{};
        table.host=&fields;
        table.field=[](void* host,const char* name,uint64_t* n,const char** storage)->void* {
            *n=1; *storage="float64";
            return &(*static_cast<std::map<std::string,double>*>(host))[name];
        };
        WalkWorld w;
        w.minimum={-20,-20,-20}; w.maximum={20,20,20};
        w.position={0,WalkActor::eye_height,0};
        w.grounded=true;
        w.poses={identity};
        w.physics_object=&table;
        for(auto name:{"dt","position_x","position_y","position_z","velocity_y","minimum_y"})
            w.physics_in[name]=w.inputs.size(),w.inputs.push_back(0.);
        w.physics_out={{"position_y_next",0},{"velocity_y_next",1}};
        w.outputs.resize(2);
        Confine room{7};
        room.contact=room.solved=true;
        room.low={-2,-.1,-2}; room.high={2,3,2}; room.free={9,9,9,9};
        w.confines.push_back(room);
        double fall=0;
        const auto foot=[&](double ground,int passes) {
            w.confines[0].height=ground;
            for (int k=0;k<passes;++k) {
                w.apply({WalkOperation::walk,{.05,0,0,0}});
                fall=w.vertical_velocity-9.81*.05;
                fields["position_y_next"]=fields["position_y"]+fall*.05;
                fields["velocity_y_next"]=fall;
                w.finish_vertical();
            }
            return w.position[1]-WalkActor::eye_height;
        };
        CHECK(std::abs(foot(0,4))<1e-9);
        CHECK(std::abs(foot(.15,1)-.15)<1e-9);      // a step up
        CHECK(std::abs(foot(1.35,40)-.15)<1e-9);    // a wall under them: held where they were
        CHECK(std::abs(foot(0,40))<1e-9);           // and down with it
    }

    // A wall ahead, and answers about it that are passes old, on a belt that runs back under the runner: never into the wall.
    for (const int late : {0, 1, 3}) for (const double dt : {1./60, .05, .1}) {
        WalkWorld w;
        w.minimum={-20,-20,-20}; w.maximum={20,20,20};
        w.move_speed=2.1; w.run_multiplier=2.;
        w.position={0,WalkActor::eye_height,0};
        for(auto name:{"dt","position_x","position_y","position_z","velocity_y","minimum_y"})
            w.physics_in[name]=w.inputs.size(),w.inputs.push_back(0.);
        Confine room{7};
        room.contact=room.solved=true;
        room.low={-2,-1,-2}; room.high={2,3,2};
        w.confines.push_back(room);
        w.yaw=0;
        double wall=3, belt=0, nearest=9;
        std::vector<Confine> answers;
        for (int k=0;k<int(6/dt);++k) {
            auto now=w.confines[0];
            now.foot={w.position[0],w.position[2]};
            now.free={wall-w.position[0],9,9,9};
            now.belt={belt,0};
            now.solved_gone=now.gone;
            answers.push_back(now);
            const auto gone=w.confines[0].gone;
            w.confines[0]=answers[std::size_t(std::max(0,k-late))];
            w.confines[0].gone=gone;
            w.confines[0].belt={belt,0};
            w.grounded=true;
            w.apply({WalkOperation::walk,{dt,1.,0,1.}});
            wall+=belt*dt;
            belt+=std::min(1.,14*dt)*(-w.velocity[0]-3*w.position[0]-belt);
            nearest=std::min(nearest,wall-w.position[0]);
        }
        CHECK(nearest>=WalkWorld::radius-1e-9 && nearest<WalkWorld::radius+.02);
    }

    std::unique_ptr<ITool> relay(machines::make_signal_relay());
    Kept kept;
    CHECK((machines::SignalRelay{machines::SignalRelay::player_seat,std::uint32_t(sizeof(PlayerCommand)),std::uint32_t(sizeof(WalkOrder)),8,3,0,true}.serialize(kept)));
    CHECK(relay->deserialize(kept));
    Ports ports;
    ports.available.fill(true);
    // facing +z, its lead taut toward +x
    auto step=held(*relay,ports,{1,1,1,0,0,1},1,0);
    CHECK(std::abs(step.parameters[1]-1.)<1e-12 && std::abs(step.parameters[2])<1e-12 && std::abs(step.parameters[0]-.016)<1e-12);
    step=held(*relay,ports,{1,1,1,0,0,1},0,-1);       // a step to its left is a step along +x
    CHECK(std::abs(step.parameters[1])<1e-12 && std::abs(step.parameters[2])<1e-12);
    step=held(*relay,ports,{1,1,1,0,0,1},0,1);        // and one to its right is back toward the lead
    CHECK(std::abs(step.parameters[2]-1.)<1e-12);
    step=held(*relay,ports,{.25,0,1,0,0,1},1,0);      // little power, small steps
    CHECK(std::abs(step.parameters[0]-.004)<1e-12);

    // The body comes to face the way its lead does, though word of where it faces is passes late, and then rests.
    {
        std::map<std::string,std::vector<double>> fields{{"lead",{0,1.6,0,3.,.2}},{"observation",{0,1.65,0,-3.,-.1,1.65,.0025,2.1}}};
        ToolTableObject table{};
        table.host=&fields;
        table.field=[](void* host,const char* name,uint64_t* n,const char** storage)->void* {
            auto& at=(*static_cast<std::map<std::string,std::vector<double>>*>(host))[name];
            *n=at.size(); *storage="float64";
            return at.data();
        };
        WalkWorld body;
        body.sensitivity=.0025; body.yaw=-3.; body.pitch=-.1;
        std::vector<std::array<double,2>> said;
        int turns=0;
        for (int k=0;k<400;++k) {
            ToolStackContext context{};
            context.row_ports=&ports.access; context.object=&table;
            ports.outputs[1].clear();
            relay->execute_stack(context);
            for (const auto& packet : ports.outputs[1]) {
                WalkOrder order{};
                std::memcpy(&order,packet.data(),sizeof(order));
                if (order.command.operation==WalkOperation::look) { body.apply(order.command); ++turns; }
            }
            said.push_back({body.yaw,body.pitch});
            const auto& late=said[std::size_t(std::max(0,k-30))];
            fields["observation"][3]=late[0]; fields["observation"][4]=late[1];
        }
        CHECK(turns==1 && std::abs(std::remainder(body.yaw-3.,2*std::numbers::pi))<1e-6 && std::abs(body.pitch-.2)<1e-6);
    }
    std::cout<<"walk confine: passed\n";
}
