// The tensor state library's request packets and settled pin (include/tensor_state_library_tool.h).
//
// A machine sends its states as request packets, U8[96+n] (the U64[12] request, then n payload bytes), on the same
// wire as its work, so each state is in place before the work that reads it. The library answers each packet, and
// each finished work packet, on its "settled" pin. Passes when: a Card packet opens the card; a Write packet puts an
// address that is not held and overwrites one that is; a Write of another size is refused; the results arrive on the
// settled pin in the order the packets came; packets and pads mixed on one stack are all taken.
#include "nodus_link_volunteer_lane.h"
#include "nodus_work_records.h"
#include "tensor_state_library_tool.h"
#include "gpu_work_row_tool.h"
#include "tool_registry.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <deque>
#include <ctime>
#include <chrono>
#include <thread>
#include <vector>

namespace {
using Library = nodus::gpu::TensorStateLibraryTool;
namespace link=nodus::link;
namespace work=nodus::work;
constexpr std::uint64_t kCard = 31, kAddress = 4001;

struct Pins {
    std::deque<Library::Settled> settled;
    int32_t settled_pin{};
    int32_t worker_pin=-1;
    std::deque<std::uint64_t> work;
    std::array<std::deque<std::uint64_t>, 64> waiting;  // what each order port has to give
};
int32_t publish(void* host, int32_t pin, const void* data, std::size_t bytes) {
    auto& pins = *static_cast<Pins*>(host);
    if (pin==pins.worker_pin && bytes==sizeof(std::uint64_t)) {
        std::uint64_t token{};
        std::memcpy(&token,data,bytes);
        pins.work.push_back(token);
        return true;
    }
    if (pin != pins.settled_pin || bytes != sizeof(Library::Settled)) return false;
    Library::Settled value{};
    std::memcpy(value.data(), data, bytes);
    pins.settled.push_back(value);
    return true;
}
int32_t consume(void* host, int32_t pin, void* data, std::size_t capacity, std::size_t* written) {
    auto& pins = *static_cast<Pins*>(host);
    if (pin < 0 || pin >= static_cast<int32_t>(pins.waiting.size()) || pins.waiting[pin].empty() ||
        capacity < sizeof(std::uint64_t)) return 0;
    std::memcpy(data, &pins.waiting[pin].front(), sizeof(std::uint64_t));
    pins.waiting[pin].pop_front();
    *written = sizeof(std::uint64_t);
    return 1;
}
int32_t can_publish(void*, int32_t, int32_t) { return 1; }

std::uint64_t packet(std::uint64_t op, std::uint64_t address, const std::vector<std::uint8_t>& payload,
                     std::uint64_t offset=0,std::uint64_t width=0) {
    std::array<std::uint64_t, 12> request{};
    request[0] = op; request[1] = kCard; request[2] = 1; request[3] = address;
    if (op == 1) request[4] = 1 << 20;
    if (op == 9) request[4] = offset;
    if (op == 10) {request[4]=offset;request[5]=width;}
    const std::uint64_t shape[1] = {sizeof(request) + payload.size()};
    const auto h = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
    nodus_tensor_write(h, 0, request.data(), sizeof(request));
    if (!payload.empty()) nodus_tensor_write(h, sizeof(request), payload.data(), payload.size());
    return h;
}

int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    failures += !ok;
}

class TicketObserver final : public ITool {
public:
    explicit TicketObserver(std::vector<std::uint64_t>& observed):observed_(observed){}
    void initialize(const ToolInitContext&) override{}
    void shutdown() override{}
    void tick(double,HostAPI&) override{}
    void render(RenderContext&) override{}
    int32_t row_port_count() const override{return 1;} // use the inline placed work row
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        nodus::tensors::AbstractTensorHandle token{};
        if(!context.stack.raw || !raw_stack_pop_abstract_tensor(*context.stack.raw,token))return;
        NodusTensorDesc desc{};
        if(nodus_tensor_describe(token.id,&desc)!=NODUS_OK || desc.rank!=1 || desc.dtype!=NODUS_DTYPE_U64) {
            context.succeeded=false;return;
        }
        observed_.resize(desc.shape[0]);
        if(nodus_tensor_read(token.id,0,observed_.data(),observed_.size()*sizeof(std::uint64_t))!=
           std::int64_t(observed_.size()*sizeof(std::uint64_t))) {context.succeeded=false;return;}
        const std::array<std::uint64_t,9> receipt{0,0,observed_[2],0,observed_[3],observed_[1],0,0,1};
        const std::uint64_t shape[]{receipt.size()};
        const auto response=nodus_tensor_create(NODUS_DTYPE_U64,1,shape);
        if(!response || nodus_tensor_write(response,0,receipt.data(),sizeof(receipt))!=sizeof(receipt)) {
            if(response)nodus_tensor_destroy(response);
            context.succeeded=false;return;
        }
        raw_stack_push_abstract_tensor(*context.stack.raw,{response});
    }
private:
    std::vector<std::uint64_t>& observed_;
};

void assigned_work_ticket() {
    using nodus::gpu::GpuWorkRowTool;
    std::vector<std::uint64_t> observed;
    const std::string name="test.native.assigned-ticket";
    auto& registry=tool_registry_global();
    ToolRegistry::Entry entry;
    entry.id=name;entry.name=name;
    entry.factory=[&](){return std::unique_ptr<ITool,std::function<void(ITool*)>>(new TicketObserver(observed),
        [](ITool* row){delete row;});};
    check(registry.register_tool(std::move(entry)),"register the native ticket fixture");
    const auto execute=[&](GpuWorkRowTool& worker,std::uint64_t adapter,std::uint64_t mask) {
        const std::uint64_t shape[]{1,nodus::gpu::VolunteerSlots::kWords};
        const auto batch=nodus_tensor_create(NODUS_DTYPE_U64,2,shape);
        const std::array<std::uint64_t,nodus::gpu::VolunteerSlots::kWords> work{nodus::gpu::VolunteerSlots::kWork,31,4001,1,99,0,1,42,0,adapter,mask};
        nodus_tensor_write(batch,0,work.data(),sizeof(work));
        RawStackFrame frame{};
        raw_stack_init_frame(frame,4096);
        raw_stack_push_abstract_tensor(frame,{batch});
        ToolStackContext context{};context.stack.raw=&frame;
        worker.execute_stack(context);
        std::array<std::uint64_t,nodus::gpu::VolunteerSlots::kWords> receipt{};
        nodus_tensor_read(batch,0,receipt.data(),sizeof(receipt));
        check(context.succeeded && receipt[0]==nodus::gpu::VolunteerSlots::kReceipt && receipt[5]==99,"assigned work preserves the original receipt slot");
        nodus::tensors::AbstractTensorHandle handle{};
        raw_stack_pop_abstract_tensor(frame,handle);
        nodus_tensor_destroy(batch);
        raw_stack_free_mask(frame);
        if(frame.backend)gp_mem_backend_release(frame.backend);
    };
    {
        GpuWorkRowTool legacy;
        check(legacy.configure(name,{},1,42,1,1),"legacy work row configures");
        execute(legacy,0x123456,1);
        check(observed==std::vector<std::uint64_t>{31,4001,1,99},"legacy job still receives four work words");
    }
    {
        GpuWorkRowTool assigned;
        check(assigned.configure(name,{},1,42,1,1,true),"assigned work row configures");
        MemoryOutputArchive saved;
        check(assigned.serialize(saved),"assigned work contract is saved");
        MemoryInputArchive input(saved.bytes);
        GpuWorkRowTool loaded;
        check(loaded.deserialize(input),"assigned work contract survives load");
        execute(loaded,0x123456,3);
        check(observed==std::vector<std::uint64_t>{31,4001,1,99,1,0x123456,3},
              "the selected target identity arrives in the extended ticket");
        execute(loaded,0,0);
        check(observed.size()==7 && observed[4]==1 && !observed[5] && !observed[6],
              "missing identity reaches the strict assigned job rather than legacy fallback");
    }
    registry.unregister_tool(name);
}

void linked_volunteer() {
    using namespace nodus::link;
    constexpr std::uint64_t program=51,target=Library::kRemoteTargetBase+2,account=42,work_id=201;
    Key key{};random_bytes(key.data(),key.size());
    ListenerConfig config;config.prefix="library-volunteer";config.key=key;
    LinkListener listener(config);
    const auto id=new_link_id();const auto now=std::uint64_t(std::time(nullptr));
    const auto control=sign_ticket(make_ticket(Channel::Control,Role::Dialer,id,config.prefix,account,now,60),key);
    const auto bulk=sign_ticket(make_ticket(Channel::Bulk,Role::Dialer,id,config.prefix,account,now,60),key);
    DialTarget destination;destination.port=listener.port();destination.prefix=config.prefix;
    LinkDialer dialer(destination,control,bulk);
    std::unique_ptr<Link> server,client;
    for(auto end=std::chrono::steady_clock::now()+std::chrono::seconds(5);std::chrono::steady_clock::now()<end && !(server && client);) {
        dialer.poll();listener.poll(std::uint64_t(std::time(nullptr)));
        if(!client && dialer.ready())client=dialer.take();
        if(!server)server=listener.take();
        if(client)client->poll();
    }
    check(server && client,"authenticated volunteer Link connected");
    if(!server || !client)return;
    Library library(64ull<<20,{},false);
    library.configure_worker_ports({target,Library::kCpuTarget});
    library.configure_program_targets({{program,{target}},{program+1,{Library::kCpuTarget}}});library.initialize({});
    ControlMux server_control(*server),client_control(*client);
    ContractRouter server_router(server_control),client_router(client_control);
    BulkMux server_bulk(*server),client_bulk(*client);
    bool admitted=false;
    LibraryVolunteerLane row(library,server_router,server_bulk,account,target,program,
        [](const LibraryVolunteerLane::Slot& slot)->std::optional<WorkItem> {
            WorkItem item;item.id=slot[4];item.definition=slot[7];item.card=slot[1];
            item.inputs.push_back(tensor1(NODUS_DTYPE_U64,std::vector<std::uint64_t>{17}));return item;
        },[&](const LibraryVolunteerLane::Slot& slot,const WorkOutputs& output) {
            std::uint64_t value{};
            if(output.id!=slot[4] || output.row_output.dtype!=NODUS_DTYPE_U64 ||
               output.row_output.shape!=std::vector<std::uint64_t>{1} || output.row_output.bytes.size()!=sizeof(value) || !output.state.empty())return false;
            std::memcpy(&value,output.row_output.bytes.data(),sizeof(value));return admitted=value==51;
        });
    check(row.enroll(),"qualified authenticated adapter enrolls the placed target");
    LinkContractHost worker(client_router,account,[](const Loan& loan){return loan.work.revision==program;},
        [&](const Loan& loan,std::uint64_t& status) {
            TypedStream stream;
            if(!client_bulk.take(BulkStreamKind::WorkItem,stream))return false;
            WorkItem item;
            std::uint64_t value{};
            if(!decode_work(stream.bytes,item) || item.id!=loan.work.id || item.inputs.size()!=1 ||
               item.inputs[0].bytes.size()!=sizeof(value))return false;
            std::memcpy(&value,item.inputs[0].bytes.data(),sizeof(value));
            WorkOutputs output;output.id=item.id;output.status=0;
            output.row_output=tensor1(NODUS_DTYPE_U64,std::vector<std::uint64_t>{value*3});
            client_bulk.send(BulkStreamKind::Outputs,output.id,encode_outputs(output));status=0;return true;
        });
    Pins pins;pins.worker_pin=2;pins.settled_pin=library.settled_pin();
    ToolRowPortAccess ports{&pins,publish,consume,can_publish,nullptr};
    const auto run=[&](ITool& tool,std::uint64_t token,bool own_ports) {
        RawStackFrame frame{};raw_stack_init_frame(frame,4096);
        if(token)raw_stack_push_abstract_tensor(frame,{token});
        ToolStackContext context{};context.stack.raw=&frame;if(own_ports)context.row_ports=&ports;
        tool.execute_stack(context);
        raw_stack_free_mask(frame);if(frame.backend)gp_mem_backend_release(frame.backend);
    };
    const std::uint64_t batch_shape[]{1,nodus::gpu::VolunteerSlots::kWords},ticket_shape[]{7};
    pins.waiting[0].push_back(nodus_tensor_create(NODUS_DTYPE_U64,2,batch_shape));
    const auto ticket=nodus_tensor_create(NODUS_DTYPE_U64,1,ticket_shape);
    const std::array<std::uint64_t,7> order{kCard,kAddress,1,work_id,0,0,program};
    nodus_tensor_write(ticket,0,order.data(),sizeof(order));run(library,ticket,true);
    for(auto end=std::chrono::steady_clock::now()+std::chrono::seconds(5);std::chrono::steady_clock::now()<end && pins.settled.empty();) {
        client->poll();client_bulk.pump();worker.poll();
        if(!pins.work.empty()) {
            const auto batch=pins.work.front();pins.work.pop_front();run(row,batch,false);run(library,batch,true);
        } else run(row,0,false);
    }
    check(admitted && pins.settled.size()==1 && pins.settled.front()[2]==work_id && pins.settled.front()[3]==0 &&
          worker.results()==1,"native library assigns, remote peer computes typed result, owner admits and settles exact work");
    for(auto end=std::chrono::steady_clock::now()+std::chrono::seconds(1);std::chrono::steady_clock::now()<end && !worker.receipts();) {
        server->poll();client->poll();worker.poll();
    }
    check(worker.receipts()==1,"remote peer receives the existing contract receipt");
    pins.settled.clear();
    const auto second=nodus_tensor_create(NODUS_DTYPE_U64,1,ticket_shape);
    auto next=order;next[3]=work_id+1;
    nodus_tensor_write(second,0,next.data(),sizeof(next));run(library,second,true);
    if(!pins.work.empty()) {
        const auto batch=pins.work.front();pins.work.pop_front();run(row,batch,false);run(library,batch,true);
    }
    client->close();
    for(auto end=std::chrono::steady_clock::now()+std::chrono::seconds(2);std::chrono::steady_clock::now()<end && !library.cycle_counts().retried;) {
        if(!pins.work.empty()) {
            const auto batch=pins.work.front();pins.work.pop_front();run(row,batch,false);run(library,batch,true);
        } else run(row,0,false);
    }
    check(library.cycle_counts().retried==1 && library.cycle_counts().queued==1 && !library.cycle_counts().outstanding && pins.settled.empty(),
          "a disconnected remote loan returns to its native library queue");
    // The departed remote-only program retains its oldest work. A separate
    // locally eligible program may use its own ordinary volunteer lane.
    pins.worker_pin=3;
    const auto local=nodus_tensor_create(NODUS_DTYPE_U64,1,ticket_shape);
    next[3]=work_id+2;next[6]=program+1;
    nodus_tensor_write(local,0,next.data(),sizeof(next));run(library,local,true);
    check(pins.work.size()==1 && library.cycle_counts().queued==1,"departed remote program does not block independent local work");
    if(!pins.work.empty()) {
        const auto batch=pins.work.front();pins.work.pop_front();
        std::array<std::uint64_t,nodus::gpu::VolunteerSlots::kWords> words{};nodus_tensor_read(batch,0,words.data(),sizeof(words));
        check(words[0]==nodus::gpu::VolunteerSlots::kWork && words[4]==work_id+2 && words[6]==Library::kCpuTarget,"local work keeps its eligible program and target");
        words={nodus::gpu::VolunteerSlots::kReceipt,0,Library::kCpuTarget,1,100,work_id+2,kAddress,0,100,1};
        nodus_tensor_write(batch,0,words.data(),sizeof(words));run(library,batch,true);
        check(pins.settled.size()==1 && pins.settled.front()[2]==work_id+2 && library.cycle_counts().queued==1,
              "local receipt settles while remote work remains retained");
    }
    row.shutdown();library.shutdown();
}

void malformed_remote_output() {
    // A browser cannot make an input extent wrap the native Link reader.
    nodus::link::Writer bad;
    bad.u(0x3154554F,4);bad.u(1);bad.u(0);bad.u(NODUS_DTYPE_U8,4);bad.u(1,4);bad.u(4);
    bad.u(UINT64_MAX);
    nodus::link::WorkOutputs output;
    check(!nodus::link::decode_outputs(bad.b,output),"remote output refuses overflowing blob extent");
    nodus::link::Writer rank;
    rank.u(0x3154554F,4);rank.u(1);rank.u(0);rank.u(NODUS_DTYPE_U8,4);rank.u(NODUS_TENSOR_MAX_RANK+1,4);
    check(!nodus::link::decode_outputs(rank.b,output),"remote output refuses excess tensor rank");
}
void program_card_quota() {
    // The selected archive card's GPU budget comes from the native program
    // eligibility. A missing physical adapter must never reserve an ordinal.
    Library library(64ull<<20,{},false);
    constexpr std::uint64_t program=71;
    library.configure_worker_ports({1,2,3});library.configure_program_targets({{program,{1,2,3}}});library.initialize({});
    check(library.restrict_program_targets(program,{3}) && !library.restrict_program_targets(program,{1}),
          "session narrows a placed program to the actual verified worker");
    Pins pins;pins.settled_pin=library.settled_pin();
    ToolRowPortAccess ports{&pins,publish,consume,can_publish,nullptr};
    const auto run=[&](std::uint64_t token) {
        RawStackFrame frame{};raw_stack_init_frame(frame,4096);raw_stack_push_abstract_tensor(frame,{token});
        ToolStackContext context{};context.stack.raw=&frame;context.row_ports=&ports;
        library.execute_stack(context);raw_stack_free_mask(frame);if(frame.backend)gp_mem_backend_release(frame.backend);
    };
    std::array<std::uint64_t,Library::kRequestWords> words{1,kCard,1,0,1<<20};
    words[8]=Library::kCardProgramQuota;words[9]=program;words[10]=1<<20;
    const std::uint64_t shape[]{sizeof(words)};
    const auto token=nodus_tensor_create(NODUS_DTYPE_U8,1,shape);nodus_tensor_write(token,0,words.data(),sizeof(words));run(token);
    check(pins.settled.size()==1 && pins.settled.front()[3]==std::uint64_t(Library::Result::DeviceUnavailable),
          "program-reserved card refuses unavailable physical GPU rather than guessing");
    pins.settled.clear();run(packet(1,0,{}));
    check(pins.settled.size()==1 && !pins.settled.front()[3],"ordinary CPU card remains unchanged");
    library.shutdown();
}

// Orders of a law leave with their tensors, on the port of the law worker they are for, and the answer's outputs land in
// this library's own states. The two workers here are the test's: pins 2 and 3.
struct LawPins {
    std::deque<std::uint64_t> settled;             // status of each settled order, by its work id's order
    std::deque<std::uint64_t> sent[2];
    std::size_t room[2]{64,64};
};
int32_t law_publish(void* host, int32_t pin, const void* data, std::size_t bytes) {
    auto& pins=*static_cast<LawPins*>(host);
    std::uint64_t words[4]{};
    if(bytes>sizeof(words))return 0;
    std::memcpy(words,data,bytes);
    if(pin==2 || pin==3) {
        if(pins.sent[pin-2].size()>=pins.room[pin-2])return 0;
        pins.sent[pin-2].push_back(words[0]);
        return 1;
    }
    if(bytes==sizeof(Library::Settled) && words[2]){pins.settled.push_back(words[2]);pins.settled.push_back(words[3]);}
    return 1;
}
void law_orders() {
    constexpr std::uint64_t program=0x71,a=Library::kLawTargetBase,b=a+1,base=9000;
    const work::LawBuffer four{NODUS_DTYPE_F32,{4}},one{NODUS_DTYPE_F32,{1}};
    const std::vector<Library::Law> laws{{program,{four,one},{four}}};
    Library library;
    library.configure(64ull<<20,{},false);
    library.configure_worker_ports({a,b});
    library.configure_program_targets({{program,{a,b}}});
    check(library.configure_laws(laws,2,80),"a law's buffers are declared");
    library.initialize({});
    check(std::strcmp(library.row_port(2).name,"law_0_work")==0 && std::strcmp(library.row_port(3).name,"law_1_work")==0,
          "each law worker has a named port");
    LawPins pins;
    ToolRowPortAccess ports{&pins,law_publish,consume,can_publish,nullptr};
    const auto run=[&](const std::vector<std::uint64_t>& tokens={}) {
        RawStackFrame frame{};raw_stack_init_frame(frame,4096);
        for(const auto t:tokens)raw_stack_push_abstract_tensor(frame,{t});
        ToolStackContext context{};context.stack.raw=&frame;
        ToolRowPortAccess quiet=ports;quiet.consume=[](void*,int32_t,void*,std::size_t,std::size_t*)->int32_t{return 0;};
        context.row_ports=&quiet;
        library.execute_stack(context);raw_stack_free_mask(frame);if(frame.backend)gp_mem_backend_release(frame.backend);
    };
    const auto floats=[](const std::vector<float>& v){
        std::vector<std::uint8_t> bytes(v.size()*4);std::memcpy(bytes.data(),v.data(),bytes.size());return bytes;};
    run({packet(1,0,{})});
    const auto order=[&](std::uint64_t id,std::uint64_t at) {
        const std::uint64_t shape[]{7},words[]{kCard,at,1,id,0,0,program};
        const auto t=nodus_tensor_create(NODUS_DTYPE_U64,1,shape);nodus_tensor_write(t,0,words,sizeof(words));run({t});
    };
    const auto states=[&](std::uint64_t at,float scale) {
        run({packet(8,at+1,floats({scale}))});run({packet(8,at,floats({1,2,3,4}))});
    };
    const auto take=[&](int worker) {
        link::WorkItem item;
        if(pins.sent[worker].empty())return item;
        const auto t=pins.sent[worker].front();pins.sent[worker].pop_front();
        link::decode_work(link::tensor_of(t).bytes,item);nodus_tensor_destroy(t);return item;
    };
    const auto answer=[&](const link::WorkItem& item,std::uint64_t status=0,std::size_t extra=0) {
        link::WorkOutputs out;out.id=item.id;out.status=status;out.ms=1;
        if(item.inputs.size()==2) {
            float v[4],s;std::memcpy(v,item.inputs[0].bytes.data(),16);std::memcpy(&s,item.inputs[1].bytes.data(),4);
            std::vector<float> y;for(const auto x:v)y.push_back(x*s);
            y.resize(4+extra);
            if(!status)out.state.push_back({item.outputs.at(0),floats(y)});
        }
        run({link::handle_of(link::tensor1(NODUS_DTYPE_U8,link::encode_outputs(out)))});
    };
    const auto held=[&](std::uint64_t at,std::vector<float> wanted) {
        const auto loan=library.borrow_cpu(kCard,at,false);
        return loan && loan.bytes()==wanted.size()*4 && std::memcmp(loan.data(),wanted.data(),loan.bytes())==0;
    };
    states(base,3);order(1,base);
    const auto first=take(pins.sent[0].empty()?1:0);
    check(first.id==1 && first.definition==program && first.inputs.size()==2 && first.inputs[0].bytes==floats({1,2,3,4}) &&
          first.inputs[1].shape==std::vector<std::uint64_t>{1} && first.outputs==std::vector<std::uint64_t>{base+2},
          "an order leaves with its input tensors in it");
    answer(first);
    check(pins.settled==std::deque<std::uint64_t>{1,0} && held(base+2,{3,6,9,12}) && !library.cycle_counts().outstanding,
          "the answer's outputs land in this library's states and the order settles");
    answer(first);
    check(pins.settled.size()==2,"a second answer of the same order counts for nothing");
    pins.settled.clear();order(2,base+100);
    check(pins.settled==std::deque<std::uint64_t>{2,Library::kTerminalWorkFailure} && pins.sent[0].empty() && pins.sent[1].empty(),
          "an order whose inputs are not here fails without being sent");
    pins.settled.clear();order(3,base);
    answer(take(pins.sent[0].empty()?1:0),0,1);
    check(pins.settled==std::deque<std::uint64_t>{3,Library::kTerminalWorkFailure} && held(base+2,{3,6,9,12}),
          "an answer of another size is refused and changes nothing");
    pins.settled.clear();pins.room[0]=0;
    for(std::uint64_t id=10;id<12;++id)order(id,base);
    check(pins.sent[1].size()==2,"a worker with no room passes its orders to the other");
    order(12,base);
    check(pins.sent[1].size()==2 && library.cycle_counts().queued==1,"no more than the set number are out at one worker");
    pins.room[0]=64;run();
    check(pins.sent[0].size()==1,"waiting work leaves as soon as there is room");
    answer(take(0));answer(take(1));answer(take(1));
    check(pins.settled.size()==6 && !library.cycle_counts().outstanding && !library.cycle_counts().queued,"all three settle");
    // The worker the order went to says nothing: it goes to the other one, once the patience set above is over.
    pins.settled.clear();order(20,base);
    const int silent=pins.sent[0].empty()?1:0;
    const auto lost=take(silent);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));run();
    const auto again=take(1-silent);
    check(lost.id==20 && again.id==20 && again.inputs[0].bytes==lost.inputs[0].bytes,"unanswered work goes to another worker");
    order(21,base);
    check(pins.sent[silent].empty() && pins.sent[1-silent].size()==1,"a silent worker is the last choice for a while");
    answer(again);answer(lost);answer(take(1-silent));
    check(pins.settled==std::deque<std::uint64_t>{20,0,21,0},"whichever answer is first counts, once");
    MemoryOutputArchive saved;
    check(library.serialize(saved),"law settings are saved");
    Library reopened;
    MemoryInputArchive in(saved.bytes);
    MemoryOutputArchive twice;
    check(reopened.deserialize(in) && reopened.serialize(twice) && twice.bytes==saved.bytes,"and come back the same");
    library.shutdown();
}
}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    auto made = tool_registry_global().create("nodus.tensor.state.library");
    auto* library = dynamic_cast<Library*>(made.get());
    if (!library) { std::printf("FAIL no library row\n"); return 1; }
    library->configure(64ull << 20, {}, false);
    library->configure_order_ports({"order_0", "order_1"});
    library->initialize({});
    Pins pins;
    pins.settled_pin = library->settled_pin();
    ToolRowPortAccess ports{&pins, publish, consume, can_publish, nullptr};
    check(library->row_port(pins.settled_pin).name && std::strcmp(library->row_port(pins.settled_pin).name, "settled") == 0,
          "the settled pin is named and placed after the worker pins");

    auto run = [&](const std::vector<std::uint64_t>& tokens) {
        RawStackFrame frame{};
        raw_stack_init_frame(frame, 4096);
        for (const auto t : tokens) raw_stack_push_abstract_tensor(frame, {t});
        ToolStackContext context{};
        context.stack.raw = &frame;
        context.row_ports = &ports;
        library->execute_stack(context);
        const bool ok = context.succeeded;
        raw_stack_free_mask(frame);
        if (frame.backend) gp_mem_backend_release(frame.backend);
        return ok;
    };

    const std::vector<std::uint8_t> first{1, 2, 3, 4, 5, 6, 7, 8}, second{9, 9, 9, 9, 9, 9, 9, 9}, wrong{1, 2, 3};
    // Pushed bottom first; the library takes the top first, so the stack holds them last to first.
    check(run({packet(8, kAddress, first), 0, packet(1, 0, {})}), "a stack of packets and a pad is taken in one turn");
    check(pins.settled.size() == 2 && pins.settled[0][3] == 0 && pins.settled[1][1] == kAddress && pins.settled[1][3] == 0,
          "Card then Write(put) settle Ok, in the order taken");
    {
        auto loan = library->borrow_cpu(kCard, kAddress, false);
        check(loan && loan.bytes() == first.size() && std::memcmp(loan.data(), first.data(), first.size()) == 0,
              "the written state holds the payload");
    }
    pins.settled.clear();
    check(run({packet(8, kAddress, second)}), "a second Write is taken");
    {
        auto loan = library->borrow_cpu(kCard, kAddress, false);
        check(pins.settled.size() == 1 && pins.settled[0][3] == 0 && loan &&
              std::memcmp(loan.data(), second.data(), second.size()) == 0, "Write overwrites a held address");
    }
    // The library's own order ports: each drained in port order, before the stack.
    {
        const auto first_port = pins.settled_pin + 1;
        check(library->row_port(first_port).name && std::strcmp(library->row_port(first_port).name, "order_0") == 0 &&
              library->row_port(first_port + 1).kind == ToolPortKind::Argument &&
              std::strcmp(library->row_port(first_port + 1).name, "order_1") == 0,
              "the order ports are named, into the row, after settled");
        pins.settled.clear();
        constexpr std::uint64_t kOther = 4002;
        pins.waiting[first_port + 1].push_back(packet(8, kOther, first));
        pins.waiting[first_port].push_back(packet(8, kAddress, first));
        run({packet(8, kOther, second)});
        auto loan = library->borrow_cpu(kCard, kOther, false);
        check(pins.settled.size() == 3 && pins.settled[0][1] == kAddress && pins.settled[1][1] == kOther &&
              pins.settled[2][1] == kOther && pins.waiting[first_port].empty() && pins.waiting[first_port + 1].empty() &&
              loan && std::memcmp(loan.data(), second.data(), second.size()) == 0,
              "ported packets are taken in port order, then the stack's");
    }
    pins.settled.clear();
    {
        const auto first_port=pins.settled_pin+1;
        pins.waiting[first_port].push_back(packet(9,kAddress,{10,11,12},2));
        pins.waiting[first_port+1].push_back(packet(9,kAddress,{20,21},3));
        run({packet(9,kAddress,{99},7)});
        const std::vector<std::uint8_t> expected{1,2,10,20,21,6,7,99};
        auto loan=library->borrow_cpu(kCard,kAddress,false);
        check(pins.settled.size()==3 && pins.settled[0][3]==0 && pins.settled[1][3]==0 &&
              pins.settled[2][3]==0 && loan && loan.bytes()==expected.size() &&
              std::memcmp(loan.data(),expected.data(),expected.size())==0,
              "independent region writes obey the library's ordinary FIFO order");
    }
    pins.settled.clear();
    run({packet(9,kAddress,{1,2},7)});
    check(pins.settled.size()==1 && pins.settled[0][3]==std::uint64_t(Library::Result::Invalid),
          "a region outside the held extent is refused");
    pins.settled.clear();
    {
        const std::uint64_t indices[]{6,1,2,6};
        std::vector<std::uint8_t> payload(sizeof(indices)+4);
        std::memcpy(payload.data(),indices,sizeof(indices));
        std::copy_n(std::array<std::uint8_t,4>{51,52,53,54}.begin(),4,payload.begin()+sizeof(indices));
        run({packet(10,kAddress,payload,4,1)});
        const std::vector<std::uint8_t> expected{1,52,53,20,21,6,54,99};
        auto loan=library->borrow_cpu(kCard,kAddress,false);
        check(pins.settled.size()==1 && pins.settled[0][3]==0 && loan &&
              std::memcmp(loan.data(),expected.data(),expected.size())==0,
              "arbitrary unsorted slice indices scatter into their original locations");
    }
    pins.settled.clear();
    run({packet(8, kAddress, wrong)});
    check(pins.settled.size() == 1 && pins.settled[0][3] == std::uint64_t(Library::Result::Invalid),
          "Write of another size is refused and settled with its result");
    pins.settled.clear();
    run({packet(2, kAddress, second)});
    check(pins.settled.size() == 1 && pins.settled[0][3] == std::uint64_t(Library::Result::StateConflict),
          "Put of a held address still conflicts");
    // The same order lane applies an exact write before dispatch, and the
    // library chooses an eligible worker without a caller-specified target.
    {
        constexpr std::uint64_t program=42, work_id=99;
        library->configure_worker_ports({Library::kCpuTarget});
        library->configure_program_targets({{program,{Library::kCpuTarget}}});
        pins.settled_pin=library->settled_pin();
        pins.worker_pin=2;
        const std::uint64_t batch_shape[]{1,nodus::gpu::VolunteerSlots::kWords};
        pins.waiting[0].push_back(nodus_tensor_create(NODUS_DTYPE_U64,2,batch_shape));
        const std::uint64_t ticket_shape[]{7};
        const auto ticket=nodus_tensor_create(NODUS_DTYPE_U64,1,ticket_shape);
        const std::array<std::uint64_t,7> request{kCard,kAddress,1,work_id,0,0,program};
        nodus_tensor_write(ticket,0,request.data(),sizeof(request));
        run({ticket,packet(9,kAddress,{17,18},3)});
        check(pins.work.size()==1,"library selects the placed CPU worker for its program");
        if(!pins.work.empty()){
            const auto batch=pins.work.front();pins.work.pop_front();
            std::array<std::uint64_t,nodus::gpu::VolunteerSlots::kWords> words{};
            nodus_tensor_read(batch,0,words.data(),sizeof(words));
            auto loan=library->borrow_cpu_region(kCard,kAddress,3,2);
            const std::uint8_t expected[]{17,18};
            check(words[0]==nodus::gpu::VolunteerSlots::kWork && words[4]==work_id && words[6]==Library::kCpuTarget &&
                  words[7]==program && !words[8] && !words[9] && !words[10] && loan && loan.bytes()==2 &&
                  std::memcmp(loan.data(),expected,sizeof(expected))==0,
                  "the dispatched eligible work reads exactly the preceding slice");
            loan=Library::CpuLoan{};
            words={nodus::gpu::VolunteerSlots::kReceipt,0,Library::kCpuTarget,1,100,work_id,kAddress,10,90,1};
            nodus_tensor_write(batch,0,words.data(),sizeof(words));
            run({batch});
            const auto observed=library->work_performance(Library::ExecutionApi::Volunteer,
                                                          Library::kCpuTarget,program,1);
            check(observed && observed->samples==1 && observed->average_total_ns>=100,
                  "worker receipt records measured wait and completion for the chosen program");
        }
        using Slots = nodus::gpu::VolunteerSlots;
        constexpr std::uint64_t max_level=7;
        check(library->configure_program_levels({{program,max_level}}) && library->set_level(program,4),
              "configure the batch program's adaptive level");
        const auto check_level = [&](std::uint64_t id, std::uint64_t requested, std::uint64_t expected) {
            pins.waiting[0].push_back(nodus_tensor_create(NODUS_DTYPE_U64,2,batch_shape));
            const std::array<std::uint64_t,8> request{kCard,kAddress,1,id,0,0,program,requested};
            const std::uint64_t shape[]{request.size()};
            const auto ticket=nodus_tensor_create(NODUS_DTYPE_U64,1,shape);
            nodus_tensor_write(ticket,0,request.data(),sizeof(request));
            run({ticket});
            check(pins.work.size()==1,"the quality order reaches the worker");
            if (pins.work.empty()) return;
            const auto batch=pins.work.front();
            pins.work.pop_front();
            std::array<std::uint64_t,Slots::kWords> words{};
            nodus_tensor_read(batch,0,words.data(),sizeof(words));
            check(words[0]==Slots::kWork && words[4]==id && words[Slots::kLevel]==expected,
                  "the work slot contains the expected actual level");
            words={Slots::kReceipt,0,Library::kCpuTarget,1,100,id,kAddress,10,90,1,expected};
            nodus_tensor_write(batch,0,words.data(),sizeof(words));
            run({batch});
        };
        check_level(200,max_level,4);
        check(library->set_budget(program,1),"set a short adaptive budget");
        for (std::uint64_t level=0;level<=max_level;++level)
            check_level(201+level,nodus::gpu::kFixedWorkLevel | level,level);
        check(library->set_budget(program,0),"clear the test budget");
        check_level(209,max_level,4);
    }
    // A remote lane only becomes eligible after the actual adapter enrolls.
    // Its ordinary receipts are matched to the assigned work rather than to
    // a fabricated local Vulkan index; elapsed time is measured by the owner.
    {
        constexpr std::uint64_t remote=Library::kRemoteTargetBase+1,program=43,work_id=101;
        library->configure_worker_ports({remote});
        library->configure_program_targets({{program,{remote}}});
        pins.settled_pin=library->settled_pin();pins.worker_pin=2;
        pins.settled.clear();
        const std::uint64_t batch_shape[]{1,nodus::gpu::VolunteerSlots::kWords};
        const std::uint64_t ticket_shape[]{7};
        pins.waiting[0].push_back(nodus_tensor_create(NODUS_DTYPE_U64,2,batch_shape));
        const auto ticket=nodus_tensor_create(NODUS_DTYPE_U64,1,ticket_shape);
        const std::array<std::uint64_t,7> request{kCard,kAddress,1,work_id,0,0,program};
        nodus_tensor_write(ticket,0,request.data(),sizeof(request));
        run({ticket});
        check(pins.work.empty(),"unconnected remote volunteer receives no work");
        check(!library->set_remote_worker_ready(remote+1,true) && library->set_remote_worker_ready(remote,true),
              "only an authored remote target can enroll");
        run({});
        check(pins.work.size()==1,"enrolled remote volunteer takes an ordinary library batch");
        if(!pins.work.empty()) {
            const auto batch=pins.work.front();pins.work.pop_front();
            std::array<std::uint64_t,nodus::gpu::VolunteerSlots::kWords> words{};
            nodus_tensor_read(batch,0,words.data(),sizeof(words));
            check(words[0]==nodus::gpu::VolunteerSlots::kWork && words[4]==work_id && words[6]==remote && words[7]==program && !words[8] && !words[9] && !words[10],
                  "remote batch carries exact program and no local adapter declaration");
            words={nodus::gpu::VolunteerSlots::kReceipt,0,remote-1,1,UINT64_MAX,work_id,kAddress+1,0,0,1};
            nodus_tensor_write(batch,0,words.data(),sizeof(words));
            run({batch});
            check(pins.settled.empty() && library->cycle_counts().outstanding==1,
                  "unrelated remote result cannot settle the assigned address");
            if(!pins.work.empty()) {
                const auto next=pins.work.front();pins.work.pop_front();
                words={nodus::gpu::VolunteerSlots::kReceipt,0,remote-1,1,UINT64_MAX,work_id,kAddress,0,0,1};
                nodus_tensor_write(next,0,words.data(),sizeof(words));
                run({next});
                const auto observed=library->work_performance(Library::ExecutionApi::Volunteer,remote-1,program,1);
                check(pins.settled.size()==1 && pins.settled.front()[2]==work_id && observed && observed->samples==1 &&
                      observed->average_total_ns>0 && observed->average_total_ns<UINT64_MAX,
                      "remote completion uses server-measured turnaround and exact receipt");
            }
        }
        check(library->set_remote_worker_ready(remote,false),"remote lane withdraws on disconnect");
    }
    assigned_work_ticket();
    library->shutdown();
    linked_volunteer();
    malformed_remote_output();
    program_card_quota();
    law_orders();
    std::printf("%d failures\n", failures);
    return failures;
}
