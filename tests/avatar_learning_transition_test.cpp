// Exercise the native actor policy, real CPU reward product and genuine carrier
// tensor contract without a house lay. Inference/weight replies are controlled
// test tokens; production inference and weight updates remain the certified NN.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house/avatar_policy.h"
#include "house_row_test_ports.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <memory>
#include <sstream>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

using namespace studio;
using namespace studio::machines;

namespace {
using Observations=std::array<double,avatar_candidates*avatar_features>;
using Values=std::array<double,avatar_candidates>;

std::uint64_t tensor(const double* data,std::size_t count) {
    const std::uint64_t shape=count;
    const auto handle=nodus_tensor_create(NODUS_DTYPE_F64,1,&shape);
    assert(handle&&nodus_tensor_write(handle,0,data,count*sizeof(double))==count*sizeof(double));
    return handle;
}
template<class T> T take_tensor(house_test::Ports& ports,int pin) {
    T data{};const auto handle=ports.take<std::uint64_t>(pin);NodusTensorDesc desc{};
    assert(nodus_tensor_describe(handle,&desc)==NODUS_OK&&desc.dtype==NODUS_DTYPE_F64&&desc.total_bytes==sizeof(data));
    if(pin==3)assert(desc.rank==2&&desc.shape[0]==avatar_candidates&&desc.shape[1]==avatar_features);
    if(pin==10)assert(desc.rank==3&&desc.shape[0]==2&&desc.shape[1]==avatar_candidates&&desc.shape[2]==avatar_features);
    if(pin==11)assert(desc.rank==3&&desc.shape[0]==2&&desc.shape[1]==avatar_candidates&&desc.shape[2]==1);
    assert(nodus_tensor_read(handle,0,&data,sizeof(data))==sizeof(data));nodus_tensor_destroy(handle);return data;
}
void carrier_reply(house_test::Ports& ports,const Values& prediction) {
    ports.send(2,tensor(prediction.data(),prediction.size()));
    constexpr std::array<std::size_t,4> widths{384,24,24,1};
    for(std::size_t i=0;i<widths.size();++i) {
        std::vector<double> weight(widths[i]);ports.send(12+int(i),tensor(weight.data(),weight.size()));
    }
}
struct CarrierInput {
    Observations inference{};
    double learning{};
    std::array<double,2*avatar_candidates*avatar_features> observations{};
    std::array<double,2*avatar_candidates> targets{};
};
CarrierInput carrier_input(house_test::Ports& ports) {
    return {take_tensor<Observations>(ports,3),take_tensor<double>(ports,9),
        take_tensor<std::array<double,2*avatar_candidates*avatar_features>>(ports,10),
        take_tensor<std::array<double,2*avatar_candidates>>(ports,11)};
}

struct RewardBoard {
    std::int64_t count{},sent{},computed{};
    double ready{},many{};
    std::array<std::uint8_t,sizeof(AvatarRewardRequest)> record{};
    std::map<std::string,double> columns;
    ToolTableObject object{this,nullptr,[](void* host,const char* name,std::uint64_t* size,const char** type)->void* {
        auto& board=*static_cast<RewardBoard*>(host);
        const std::string_view field(name);
        if(field=="batch_count"||field=="batch_sent"||field=="batch_computed") {
            *size=1;*type="int64";return field=="batch_count"?&board.count:field=="batch_sent"?&board.sent:&board.computed;
        }
        if(field=="batch_records") {*size=board.record.size();*type="uint8";return board.record.data();}
        *size=1;*type="float64";
        if(field=="batch_ready")return &board.ready;
        if(field=="batch_many")return &board.many;
        return &board.columns[name];
    }};
    using Function=void(*)(void**,std::int32_t*);
    AvatarRewardResponse run(const AvatarRewardRequest& request,Function law) {
        projectile_batch::Adapter<AvatarGameReward,true> input;
        projectile_batch::Adapter<AvatarGameReward,false> output;
        house_test::Ports ports;ports.send(0,request);
        ports.run(input,&object);assert(count==1&&ready==1.);
        std::array<void*,11> fields{};
        for(std::size_t i=0;i<AvatarGameReward::inputs.size();++i)fields[i]=&columns[AvatarGameReward::inputs[i]];
        for(std::size_t i=0;i<AvatarGameReward::outputs.size();++i)fields[AvatarGameReward::inputs.size()+i]=&columns[AvatarGameReward::outputs[i]];
        law(fields.data(),nullptr);computed=1;
        ports.run(output,&object);assert(count==1&&ports.outputs[0].empty()); // downstream pressure
        ports.run(input,&object);assert(ready==0.&&count==1&&computed==1); // no second evaluation
        ports.available[0]=true;ports.run(output,&object);
        auto receipt=ports.take<AvatarRewardResponse>(0);assert(receipt.request==request&&count==0);
        return receipt;
    }
};

// Test-only driver for the already certified native row product. Import its
// exact manifest buffer order and authored machine-table initial fields.
// The DLL, not this fixture, performs forward inference and Adam updates.
class CertifiedCarrier {
    struct Buffer {
        std::vector<double> floating;
        std::vector<std::int32_t> integer;
        void* address() {return floating.empty()?static_cast<void*>(integer.data()):floating.data();}
    };
    std::map<std::string,Buffer> values_;
    std::map<std::string,std::string> columns_;
    std::vector<void*> buffers_;
    RewardBoard::Function entry_{};
#ifdef _WIN32
    HMODULE library_{};
#else
    void* library_{};
#endif
    Buffer& field(const std::string& name) {return values_.at(columns_.at(name));}
public:
    explicit CertifiedCarrier(const std::filesystem::path& table) {
        std::ifstream machine_file(table);assert(machine_file);
        std::string machine,line;
        while(std::getline(machine_file,line)) {
            std::istringstream row(line);std::string type;row>>type;
            if(type=="machine")row>>machine;
        }
        assert(!machine.empty());
        const auto backend=table.parent_path()/"backend";
        std::ifstream abi(backend/(machine+".nodus_buffer_abi.txt"));assert(abi);
        std::string entry;
        while(std::getline(abi,line)) {
            std::istringstream row(line);std::string type;row>>type;
            if(type=="ENTRY")row>>std::quoted(entry);
            if(type=="VALUE") {
                std::string direction,id,dtype;std::size_t rank{},count=1;
                row>>direction>>std::quoted(id)>>std::quoted(dtype)>>rank;
                for(std::size_t i=0;i<rank;++i){std::size_t n{};row>>n;assert(n);count*=n;}
                assert(row&&count&&count<=4096);
                auto& buffer=values_[id];
                if(dtype=="f64")buffer.floating.resize(count);else {assert(dtype=="i32");buffer.integer.resize(count);}
            } else if(type=="COLUMN") {
                std::string id,name;row>>std::quoted(id)>>std::quoted(name);columns_.emplace(name,id);
            } else if(type=="BUFFER") {
                std::string id;row>>std::quoted(id);buffers_.push_back(values_.at(id).address());
            }
        }
        assert(!entry.empty()&&!buffers_.empty());
        machine_file.clear();machine_file.seekg(0);
        while(std::getline(machine_file,line)) {
            std::istringstream row(line);std::string type,name;row>>type>>name;
            if(type!="value"&&type!="values")continue;
            if(!columns_.contains(name))continue;
            auto& buffer=field(name);
            if(!buffer.floating.empty()) {
                if(type=="value"){double value{};row>>value;std::ranges::fill(buffer.floating,value);}
                else for(auto& value:buffer.floating){row>>value;assert(row);}
            } else {
                assert(type=="value");std::int32_t value{};row>>value;std::ranges::fill(buffer.integer,value);
            }
        }
#ifdef _WIN32
        library_=LoadLibraryW((backend/(machine+".dll")).c_str());assert(library_);
        entry_=reinterpret_cast<RewardBoard::Function>(GetProcAddress(library_,entry.c_str()));
#else
        library_=dlopen((backend/(machine+".so")).c_str(),RTLD_NOW);assert(library_);
        entry_=reinterpret_cast<RewardBoard::Function>(dlsym(library_,entry.c_str()));
#endif
        assert(entry_);
    }
    ~CertifiedCarrier() {
#ifdef _WIN32
        FreeLibrary(library_);
#else
        dlclose(library_);
#endif
    }
    std::vector<double> weights() {return field("input_weight").floating;}
    void run(house_test::Ports& ports,const CarrierInput& input) {
        field("learning").floating[0]=input.learning;
        std::ranges::copy(input.inference,field("inference_observation").floating.begin());
        std::ranges::copy(input.observations,field("observation").floating.begin());
        std::ranges::copy(input.targets,field("target").floating.begin());
        entry_(buffers_.data(),nullptr);
        const auto& prediction=field("prediction").floating;
        ports.send(2,tensor(prediction.data(),prediction.size()));
        constexpr std::array<const char*,4> fields{"input_weight","hidden_bias","output_weight","output_bias"};
        for(std::size_t i=0;i<fields.size();++i) {
            const auto& weight=field(fields[i]).floating;ports.send(12+int(i),tensor(weight.data(),weight.size()));
        }
    }
};

void actual_carrier_transition(const std::filesystem::path& table,RewardBoard& reward,RewardBoard::Function law) {
    CertifiedCarrier carrier(table);const auto weights_before=carrier.weights();
    AvatarPolicySettings settings{"NN-1"};settings.training=true;settings.exploration_rate=0.;
    auto policy=std::unique_ptr<ITool>(make_avatar_policy());
    MemoryOutputArchive saved;assert(settings.serialize(saved));MemoryInputArchive in(saved.bytes);assert(policy->deserialize(in));
    constexpr std::size_t stride=map_state::slot_values+64;
    std::vector<double> map(map_state::header+2*stride);
    map[map_state::capacity]=map[map_state::count]=2.;map[map_state::identity_bytes]=64.;
    for(std::size_t slot=0;slot<2;++slot) {
        auto* values=map.data()+map_state::header+slot*stride;values[1]=1.;values[2]=double(slot)*5.;
        const auto name="NN-"+std::to_string(slot+1);
        for(std::size_t i=0;i<name.size();++i)values[map_state::slot_values+i]=name[i];
    }
    ActorWalkObservation pose{{},1,{0.,WalkActor::eye_height,0.},0.,0.,WalkActor::eye_height,.01,3.};
    house_test::Ports ports;for(int pin:{3,4,7,9,10,11})ports.available[pin]=true;
    ToolStackContext context{};context.dt=.1;context.row_ports=&ports.access;
    const auto run=[&](){policy->execute_stack(context);assert(context.succeeded);};
    ports.send(0,tensor(map.data(),map.size()));ports.send(1,pose);run();
    auto a=carrier_input(ports);assert(a.learning==0.);carrier.run(ports,a);run();
    const auto first=ports.take<WalkOrder>(4);
    pose.receipt={first.ticket,0};ports.send(1,pose);ports.send(5,pose.receipt);run();
    auto b=carrier_input(ports);assert(b.learning==0.);carrier.run(ports,b);run();
    assert(carrier.weights()==weights_before); // inference does not mutate the carrier's weights
    const auto first_reward=ports.take<AvatarRewardRequest>(7);ports.send(8,reward.run(first_reward,law));
    const auto second=ports.take<WalkOrder>(4);
    AvatarHitFeedback damage{};damage.victim=0;damage.shooter=1;damage.received_hits=1;damage.stopped=1;
    ports.send(6,damage);pose.receipt={second.ticket,0};ports.send(1,pose);ports.send(5,pose.receipt);
    map[map_state::header]=map_console::frozen;ports.send(0,tensor(map.data(),map.size()));run();
    const auto terminal=ports.take<AvatarRewardRequest>(7);assert(terminal.received_hits==1.&&terminal.alive==0.);
    ports.send(8,reward.run(terminal,law));run();
    const auto update=carrier_input(ports);assert(update.learning==1.);carrier.run(ports,update);run();
    const auto weights_after=carrier.weights();
    assert(weights_after!=weights_before&&std::ranges::all_of(weights_after,[](double value){return std::isfinite(value);}));
    assert(ports.outputs[3].empty()&&ports.outputs[4].empty());
}

void actual_carrier_exploration(const std::filesystem::path& table,RewardBoard& reward,RewardBoard::Function law) {
    CertifiedCarrier carrier(table);
    const auto weights_before=carrier.weights();
    AvatarPolicySettings settings{"NN-1"};settings.training=true;
    auto policy=std::unique_ptr<ITool>(make_avatar_policy());
    MemoryOutputArchive saved;assert(settings.serialize(saved));
    MemoryInputArchive in(saved.bytes);assert(policy->deserialize(in));
    constexpr std::size_t stride=map_state::slot_values+64;
    std::vector<double> map(map_state::header+2*stride);
    map[map_state::capacity]=map[map_state::count]=2.;map[map_state::identity_bytes]=64.;
    for(std::size_t slot=0;slot<2;++slot) {
        auto* values=map.data()+map_state::header+slot*stride;values[1]=20.;values[2]=15.71-double(slot)*.8;
        values[3]=3.004;values[4]=-4.58;
        const auto name="NN-"+std::to_string(slot+1);
        for(std::size_t i=0;i<name.size();++i)values[map_state::slot_values+i]=name[i];
    }
    ActorWalkObservation pose{{},20,{15.71,4.654,-4.58},0.,0.,WalkActor::eye_height,.01,3.};
    auto candidates=avatar_actions(settings,pose,map,0.,0.);
    house_test::Ports ports;for(int pin:{3,4,7,9,10,11})ports.available[pin]=true;
    ToolStackContext context{};context.dt=.1;context.row_ports=&ports.access;
    ports.send(0,tensor(map.data(),map.size()));ports.send(1,pose);
    int orders=0,walks=0,updates=0;
    for(int tick=0;tick<400&&orders<40;++tick) {
        policy->execute_stack(context);assert(context.succeeded);
        if(!ports.outputs[3].empty()) {
            auto input=carrier_input(ports);carrier.run(ports,input);updates+=input.learning==1.;
        }
        if(!ports.outputs[7].empty())ports.send(8,reward.run(ports.take<AvatarRewardRequest>(7),law));
        if(!ports.outputs[4].empty()) {
            const auto order=ports.take<WalkOrder>(4);++orders;
            assert(std::ranges::any_of(candidates,[&](const AvatarCandidate& c){return c.eligible&&c.command.operation==order.command.operation;}));
            walks+=order.command.operation==WalkOperation::walk;
            // Acknowledged test actuator receipt, never a synthetic damage hit.
            pose.receipt={order.ticket,0};ports.send(1,pose);ports.send(5,pose.receipt);
        }
    }
    assert(orders==40&&walks>0&&updates>0&&carrier.weights()!=weights_before);
    std::printf("Actual certified carrier: %d accepted test orders, %d walking intents, %d training batches\n",orders,walks,updates);
}
}

int main(int argc,char** argv) {
    assert(argc==2||argc==3);
#ifdef _WIN32
    const auto library=LoadLibraryA(argv[1]);assert(library);
    const auto law=reinterpret_cast<RewardBoard::Function>(GetProcAddress(library,"avatar_game_reward__avatar_game_reward"));
#else
    const auto library=dlopen(argv[1],RTLD_NOW);assert(library);
    const auto law=reinterpret_cast<RewardBoard::Function>(dlsym(library,"avatar_game_reward__avatar_game_reward"));
#endif
    assert(law);RewardBoard reward;
    AvatarPolicySettings settings{"NN-1"};settings.training=true;settings.exploration_rate=0.;
    auto policy=std::unique_ptr<ITool>(make_avatar_policy());
    MemoryOutputArchive saved;assert(settings.serialize(saved));MemoryInputArchive in(saved.bytes);assert(policy->deserialize(in));
    assert(policy->row_port_count()==16);
    constexpr std::size_t stride=map_state::slot_values+64;
    std::vector<double> map(map_state::header+2*stride);
    map[map_state::capacity]=map[map_state::count]=2.;map[map_state::identity_bytes]=64.;
    const auto place=[&](std::size_t slot,std::string_view name,double x) {
        auto* values=map.data()+map_state::header+slot*stride;values[1]=1.;values[2]=x;
        for(std::size_t i=0;i<name.size();++i)values[map_state::slot_values+i]=name[i];
    };
    place(0,"NN-1",0.);place(1,"NN-2",5.);
    ActorWalkObservation pose{{},1,{0.,WalkActor::eye_height,0.},0.,0.,WalkActor::eye_height,.01,3.};
    house_test::Ports ports;
    for(int pin:{3,4,9,10,11})ports.available[pin]=true;
    ToolStackContext context{};context.dt=.1;context.row_ports=&ports.access;
    const auto run=[&](){policy->execute_stack(context);assert(context.succeeded);};
    ports.send(0,tensor(map.data(),map.size()));ports.send(1,pose);run();
    const auto a=carrier_input(ports);assert(a.learning==0.);
    Values a_scores{};a_scores[6]=3.;carrier_reply(ports,a_scores);run();
    const auto first=ports.take<WalkOrder>(4);assert(first.command.operation==WalkOperation::fire);
    pose.receipt={first.ticket,0};ports.send(1,pose);ports.send(5,pose.receipt);run();
    const auto b=carrier_input(ports);assert(b.learning==0.);
    Values b_scores{};b_scores[1]=4.;carrier_reply(ports,b_scores);run();
    assert(ports.outputs[4].empty()&&ports.outputs[7].empty()); // reward request FIFO blocked
    ports.available[7]=true;run();
    const auto first_reward=ports.take<AvatarRewardRequest>(7);
    assert(first_reward.ticket==std::uint64_t(first.ticket)&&first_reward.alive==1.&&first_reward.future_value==4.&&first_reward.seconds>0.);
    assert(first_reward.confirmed_hits==0.&&first_reward.received_hits==0.); // a trigger receipt is never a hit
    const auto first_result=reward.run(first_reward,law);
    ports.send(8,first_result);
    const auto second=ports.take<WalkOrder>(4);assert(second.command.operation==WalkOperation::walk&&second.command.parameters[1]<-.99);

    AvatarHitFeedback credited{};credited.shooter=0;credited.victim=1;credited.credited_hits=1;credited.received_hits=1;
    AvatarHitFeedback received{};received.shooter=1;received.victim=0;received.credited_hits=1;received.received_hits=1;received.stopped=1;
    ports.send(6,credited);ports.send(6,received);
    pose.receipt={second.ticket,0};ports.send(1,pose);ports.send(5,pose.receipt);
    map[map_state::header]=map_console::frozen;ports.send(0,tensor(map.data(),map.size()));run();
    const auto terminal=ports.take<AvatarRewardRequest>(7);
    assert(terminal.ticket==std::uint64_t(second.ticket)&&terminal.alive==0.&&terminal.future_value==0.);
    assert(terminal.confirmed_hits==1.&&terminal.received_hits==1.&&terminal.seconds>=0.);
    const auto final_result=reward.run(terminal,law);ports.send(8,final_result);run();
    // Both genuine observed transitions, exact carrier dimensions. No training
    // sample is generated by a bare trigger, and terminal value has no bootstrap.
    const auto train=carrier_input(ports);assert(train.learning==1.);
    assert(std::equal(a.inference.begin(),a.inference.end(),train.observations.begin()));
    assert(std::equal(b.inference.begin(),b.inference.end(),train.observations.begin()+a.inference.size()));
    for(std::size_t i=0;i<avatar_candidates;++i) {
        assert(train.targets[i]==(i==6?first_result.training_target:a_scores[i]));
        assert(train.targets[i+avatar_candidates]==(i==1?final_result.training_target:b_scores[i]));
    }
    carrier_reply(ports,b_scores);run();
    assert(ports.outputs[4].empty()&&ports.outputs[3].empty()); // update's prediction is not another action
    if(argc==3) {
        actual_carrier_transition(argv[2],reward,law);
        actual_carrier_exploration(argv[2],reward,law);
    }
#ifdef _WIN32
    FreeLibrary(library);
#else
    dlclose(library);
#endif
}
