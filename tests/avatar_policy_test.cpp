#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house/avatar_policy.h"
#include "house_row_test_ports.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include <cassert>
#include <memory>

using namespace studio;
using namespace studio::machines;

int main() {
    const AvatarPolicySettings settings{"NN-1"};
    constexpr std::size_t stride=map_state::slot_values+64;
    std::vector<double> map(map_state::header+3*stride);
    map[map_state::capacity]=map[map_state::count]=3.;map[map_state::identity_bytes]=64.;
    const auto place=[&](std::size_t slot,std::string_view name,double x,double room) {
        auto* values=map.data()+map_state::header+slot*stride;
        values[1]=room;values[2]=x;
        for(std::size_t i=0;i<name.size();++i)values[map_state::slot_values+i]=name[i];
    };
    place(0,"NN-1",0.,1.);place(1,"NN-2",5.,1.);place(2,"Other room",.5,2.);
    const ActorWalkObservation pose{{},1,{0.,WalkActor::eye_height,0.},0.,0.,WalkActor::eye_height,.01,3.};
    const auto candidates=avatar_actions(settings,pose,map,1.5,2.);
    assert(candidates[1].eligible&&candidates[1].command.operation==WalkOperation::walk&&candidates[1].command.parameters[1]<-.99);
    assert(candidates[6].eligible&&candidates[6].command.operation==WalkOperation::fire);
    assert(candidates[1].observation[8]==5./settings.maximum_fire_distance&&candidates[1].observation[12]==2.);
    auto looking=pose;looking.yaw=1.;
    const auto turned=avatar_actions(settings,looking,map,1.5,2.);
    assert(!turned[6].eligible&&turned[5].eligible&&turned[5].command.parameters[0]<0.);
    map[map_state::header]=map_console::frozen;
    const auto frozen=avatar_actions(settings,pose,map,1.5,2.);
    for(const auto& candidate:frozen)assert(!candidate.eligible);
    map[map_state::header]=0.;

    auto policy=std::unique_ptr<ITool>(make_avatar_policy());
    MemoryOutputArchive saved;assert(settings.serialize(saved));MemoryInputArchive in(saved.bytes);assert(policy->deserialize(in));
    house_test::Ports ports;
    ports.available[3]=ports.available[4]=true;
    const std::uint64_t map_shape=map.size();
    const auto state=nodus_tensor_create(NODUS_DTYPE_F64,1,&map_shape);
    assert(nodus_tensor_write(state,0,map.data(),map.size()*sizeof(double))==map.size()*sizeof(double));
    ports.send(0,state);ports.send(1,pose);
    ToolStackContext context{};context.dt=.1;context.row_ports=&ports.access;
    policy->execute_stack(context);
    auto input=ports.take<std::uint64_t>(3);NodusTensorDesc desc{};
    assert(nodus_tensor_describe(input,&desc)==NODUS_OK&&desc.rank==2&&desc.total_bytes==avatar_candidates*avatar_features*sizeof(double));
    nodus_tensor_destroy(input);
    // A controlled carrier reply exercises the actual inference-selection adapter, with retreat highest.
    std::array<double,avatar_candidates> scores{};scores[1]=2.;scores[6]=1.;
    const std::uint64_t score_shape=avatar_candidates;
    auto prediction=nodus_tensor_create(NODUS_DTYPE_F64,1,&score_shape);
    assert(nodus_tensor_write(prediction,0,scores.data(),sizeof(scores))==sizeof(scores));ports.send(2,prediction);
    policy->execute_stack(context);
    const auto order=ports.take<WalkOrder>(4);assert(order.command.operation==WalkOperation::walk&&order.command.parameters[1]<-.99);
    policy->execute_stack(context);assert(ports.outputs[3].empty()); // await actual actuator pose and receipt
    auto after=pose;after.receipt={order.ticket,0};ports.send(1,after);ports.send(5,after.receipt);
    policy->execute_stack(context);nodus_tensor_destroy(ports.take<std::uint64_t>(3));
}
