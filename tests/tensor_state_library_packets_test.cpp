// The tensor state library's request packets and settled pin (include/tensor_state_library_tool.h).
//
// A machine sends its states as request packets, U8[96+n] (the U64[12] request, then n payload bytes), on the same
// wire as its work, so each state is in place before the work that reads it. The library answers each packet, and
// each finished work packet, on its "settled" pin. Passes when: a Card packet opens the card; a Write packet puts an
// address that is not held and overwrites one that is; a Write of another size is refused; the results arrive on the
// settled pin in the order the packets came; packets and pads mixed on one stack are all taken.
#include "tensor_state_library_tool.h"
#include "gpu_work_row_tool.h"
#include "tool_registry.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <deque>
#include <vector>

namespace {
using Library = nodus::gpu::TensorStateLibraryTool;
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
        const std::uint64_t shape[]{1,10};
        const auto batch=nodus_tensor_create(NODUS_DTYPE_U64,2,shape);
        const std::array<std::uint64_t,10> work{7,31,4001,1,99,0,1,42,adapter,mask};
        nodus_tensor_write(batch,0,work.data(),sizeof(work));
        RawStackFrame frame{};
        raw_stack_init_frame(frame,4096);
        raw_stack_push_abstract_tensor(frame,{batch});
        ToolStackContext context{};context.stack.raw=&frame;
        worker.execute_stack(context);
        std::array<std::uint64_t,10> receipt{};
        nodus_tensor_read(batch,0,receipt.data(),sizeof(receipt));
        check(context.succeeded && receipt[0]==9 && receipt[5]==99,"assigned work preserves the original receipt slot");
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
        const std::uint64_t batch_shape[]{1,10};
        pins.waiting[0].push_back(nodus_tensor_create(NODUS_DTYPE_U64,2,batch_shape));
        const std::uint64_t ticket_shape[]{7};
        const auto ticket=nodus_tensor_create(NODUS_DTYPE_U64,1,ticket_shape);
        const std::array<std::uint64_t,7> request{kCard,kAddress,1,work_id,0,0,program};
        nodus_tensor_write(ticket,0,request.data(),sizeof(request));
        run({ticket,packet(9,kAddress,{17,18},3)});
        check(pins.work.size()==1,"library selects the placed CPU worker for its program");
        if(!pins.work.empty()){
            const auto batch=pins.work.front();pins.work.pop_front();
            std::array<std::uint64_t,10> words{};
            nodus_tensor_read(batch,0,words.data(),sizeof(words));
            auto loan=library->borrow_cpu_region(kCard,kAddress,3,2);
            const std::uint8_t expected[]{17,18};
            check(words[0]==7 && words[4]==work_id && words[6]==Library::kCpuTarget &&
                  words[7]==program && !words[8] && !words[9] && loan && loan.bytes()==2 &&
                  std::memcmp(loan.data(),expected,sizeof(expected))==0,
                  "the dispatched eligible work reads exactly the preceding slice");
            loan=Library::CpuLoan{};
            words={9,0,Library::kCpuTarget,1,100,work_id,kAddress,10,90,1};
            nodus_tensor_write(batch,0,words.data(),sizeof(words));
            run({batch});
            const auto observed=library->work_performance(Library::ExecutionApi::Volunteer,
                                                          Library::kCpuTarget,program,1);
            check(observed && observed->samples==1 && observed->average_total_ns>=100,
                  "worker receipt records measured wait and completion for the chosen program");
        }
    }
    assigned_work_ticket();
    library->shutdown();
    std::printf("%d failures\n", failures);
    return failures;
}
