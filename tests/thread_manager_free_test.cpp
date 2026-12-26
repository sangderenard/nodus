#include "graph_runtime.h"
#include "canvas_abi.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "table_abi.h"

#include <atomic>
#include <vector>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <thread>
#include <functional>
#include <source_location>
#include <cstdio>

class CountingTool final : public ITool {
public:
    CountingTool(std::atomic<uint64_t>& count, std::chrono::microseconds work)
        : count_(count), work_(work) {}
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    void execute_stack(ToolStackContext&) override {
        const auto deadline = std::chrono::steady_clock::now() + work_;
        while (std::chrono::steady_clock::now() < deadline)
            std::atomic_signal_fence(std::memory_order_seq_cst);
        count_.fetch_add(1, std::memory_order_relaxed);
    }
private:
    std::atomic<uint64_t>& count_;
    std::chrono::microseconds work_;
};

class StackTool final : public ITool {
public:
    explicit StackTool(std::function<void(ToolStackContext&)> fn,int ports=0) : fn_(std::move(fn)), ports_(ports) {}
    int32_t row_port_count() const override { return ports_; }
    ToolRowPort row_port(int32_t) const override { return {ToolPortKind::Argument,0.f,.5f,"sample",sizeof(float)}; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    void execute_stack(ToolStackContext& ctx) override { fn_(ctx); }
private:
    std::function<void(ToolStackContext&)> fn_;
    int ports_;
};

static void expect(bool condition,std::source_location at=std::source_location::current()) {
    if (!condition) {
        std::fprintf(stderr,"scheduler check failed at %s:%u\n",at.file_name(),at.line());
        std::abort();
    }
}

// Own the offered handles exactly as a walker writing its camera port does.
class PoseSource final : public ITool {
public:
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t) const override { return {ToolPortKind::Return,1.f,.5f,"pose",8}; }
    void execute_stack(ToolStackContext& ctx) override {
        const auto& ports=*ctx.row_ports;
        const uint64_t shape[]{1};
        NodusTensorDesc desc{};
        for (double value : {1.,1.,2.,3.}) {
            const auto id=nodus_tensor_create(NODUS_DTYPE_F64,1,shape);
            expect(id && nodus_tensor_write(id,0,&value,sizeof(value))==sizeof(value));
            expect(ports.publish(ports.host,0,&id,sizeof(id)));
            if (!first) first=id;
            else if (value==1.) {
                expect(nodus_tensor_describe(id,&desc)!=NODUS_OK); // duplicate suppressed
                expect(nodus_tensor_describe(first,&desc)==NODUS_OK);
            }
        }
        expect(nodus_tensor_describe(first,&desc)!=NODUS_OK); // unread wheel eviction
    }
    uint64_t first{};
};

static void check_owned_wheel() {
    GraphRuntime graph;
    graph.module_io_rows.resize(1);
    graph.module_plugin_instances.resize(1);
    ModuleIORow row{};
    row.kind=ModuleRowKind::Tool;
    row.tool_origin=ModuleToolOrigin::Plugin;
    graph.module_io_rows[0].push_back(row);
    graph.module_plugin_instances[0].emplace_back(new PoseSource,[](ITool* p){delete p;});
    std::unique_ptr<GP_TableContext,decltype(&gp_table_destroy)> root(gp_table_create(nullptr),gp_table_destroy);
    std::unique_ptr<GP_TableContext,decltype(&gp_table_destroy)> board(gp_table_create(nullptr),gp_table_destroy);
    constexpr int pin=GP_CANVAS_ROW_PORT_CONTACT_BASE;
    constexpr uint64_t reader=uint64_t(1)<<32;
    expect(gp_table_add_edge(root.get(),uint64_t(pin)<<16,reader));
    GP_TableEdgeTensorSpecTyped spec{};
    spec.dims[0]=spec.dim_count=1;
    spec.slots=spec.top_k=2;
    spec.elem_size=sizeof(uint64_t);
    spec.type_id=ValueTypeRegistry::global().builtin(VT_ABSTRACT_TENSOR);
    expect(gp_table_edge_set_tensor_spec(root.get(),0,&spec));
    expect(gp_table_edge_set_delta_mode(root.get(),0,1));
    expect(gp_table_edge_subscribe_ex(root.get(),0,reader,1));
    ThreadManager::TickRequest request{};
    request.root_table=root.get();
    ThreadManager::ModuleContract module{};
    module.module_idx=0;
    module.table=board.get();
    module.sim_enabled=0;
    module.exec_mode=ThreadManager::ExecMode::Sequential;
    request.modules.push_back(module);
    ThreadManager::EdgeContract edge{};
    edge.edge_idx=0;
    edge.a_module=0;
    edge.a_contact_idx=pin;
    edge.b_module=1;
    edge.b_contact_idx=0;
    request.edges.push_back(edge);
    graph.thread_mgr->start();
    graph.thread_mgr->submit_tick(request,true);
    graph.thread_mgr->stop();
    for (double expected : {2.,3.}) {
        uint64_t id{};
        int32_t bytes{};
        double value{};
        expect(gp_table_edge_consume(root.get(),0,reader,&id,sizeof(id),&bytes) && bytes==sizeof(id));
        expect(nodus_tensor_read(id,0,&value,sizeof(value))==sizeof(value) && value==expected);
        nodus_tensor_destroy(id);
    }
}

// Explicit tool-port contracts on a scheduled table. A required input must
// remain queued until one of the other two inputs can accompany it.
static void check_scheduled_ports() {
    std::unique_ptr<GP_CanvasContext,decltype(&gp_canvas_destroy)> canvas(gp_canvas_create(100,100),gp_canvas_destroy);
    std::unique_ptr<GP_TableContext,decltype(&gp_table_destroy)> root(gp_table_create(nullptr),gp_table_destroy);
    std::unique_ptr<GP_TableContext,decltype(&gp_table_destroy)> table(gp_table_create(nullptr),gp_table_destroy);
    GraphRuntime graph;
    graph.module_io_rows.resize(2);
    graph.module_plugin_instances.resize(2);
    ModuleIORow row{};
    row.kind=ModuleRowKind::Tool;
    row.tool_origin=ModuleToolOrigin::Plugin;
    graph.module_io_rows[1].push_back(row);
    unsigned runs=0;
    graph.module_plugin_instances[1].emplace_back(new StackTool([&](ToolStackContext& ctx) {
        const auto& ports=*ctx.row_ports;
        float sample{};
        size_t bytes{};
        for (const auto pin : {0, runs == 0 ? 2 : 1}) {
            expect(ports.consume(ports.host,pin,&sample,sizeof(sample),&bytes) && bytes==sizeof(sample));
            expect(sample==float(pin+1));
        }
        ++runs;
    },3),[](ITool* p){delete p;});
    ThreadManager::TickRequest req{};
    req.canvas=canvas.get();
    req.root_table=root.get();
    req.modules.emplace_back(); // synthetic canvas root, reserved for boundary contacts
    ThreadManager::ModuleContract mod{};
    mod.module_idx=1;
    mod.table=table.get();
    mod.sim_enabled=0;
    mod.exec_mode=ThreadManager::ExecMode::Sequential;
    mod.port_empty=std::make_shared<nodus::PortEmptyState>();
    constexpr int base=GP_CANVAS_ROW_PORT_CONTACT_BASE;
    for (int i=0;i<3;++i) {
        mod.port_empty->by_contact[base+i]=i ? nodus::kPortEmptyAny : nodus::kPortEmptyWait;
        const auto reader=(uint64_t(1)<<32)|(uint64_t(base+i)<<16);
        expect(gp_table_add_edge(root.get(),uint64_t(i+2)<<32,reader));
        GP_TableEdgeTensorSpecTyped spec{};
        spec.dims[0]=spec.dim_count=1;
        spec.slots=2;
        spec.elem_size=sizeof(float);
        spec.type_id=ValueTypeRegistry::global().builtin(VT_FLOAT32);
        expect(gp_table_edge_set_tensor_spec(root.get(),i,&spec));
        // Headless subscribes every connected endpoint before the producer's first turn.
        expect(gp_table_edge_subscribe_ex(root.get(),i,reader,1));
        ThreadManager::EdgeContract edge{};
        edge.edge_idx=i;
        edge.a_module=i+2;
        edge.b_module=1;
        edge.b_contact_idx=base+i;
        req.edges.push_back(edge);
    }
    req.modules.push_back(mod);
    graph.thread_mgr->start();
    const auto offer=[&](int pin, unsigned expected) {
        const float sample=float(pin+1);
        int32_t dropped{};
        expect(gp_table_edge_publish(root.get(),pin,uint64_t(pin+2)<<32,&sample,sizeof(sample),&dropped));
        graph.thread_mgr->submit_tick(req,true);
        if (runs!=expected) std::fprintf(stderr,"pin=%d runs=%u expected=%u waits=%llu\n",pin,runs,expected,
                                         (unsigned long long)mod.port_empty->waits.load());
        expect(runs==expected);
    };
    graph.thread_mgr->submit_tick(req,true);
    expect(runs==0);
    offer(0,0);
    offer(2,1);
    offer(1,1);
    offer(0,2);
    graph.thread_mgr->stop();
    expect(mod.port_empty->waits.load()==3);
}

// Two direct tree FIFOs end on one tool pin. No canvas ports and no local
// edges. After startup, FIFO activity alone has to wake the Free table.
static void check_direct_wire_flow() {
    std::unique_ptr<GP_CanvasContext,decltype(&gp_canvas_destroy)> canvas(gp_canvas_create(100,100),gp_canvas_destroy);
    std::unique_ptr<GP_TableContext,decltype(&gp_table_destroy)> wires(gp_table_create(nullptr),gp_table_destroy);
    std::unique_ptr<GP_TableContext,decltype(&gp_table_destroy)> table(gp_table_create(nullptr),gp_table_destroy);
    GP_CanvasModuleDesc desc{};
    desc.w=420; desc.h=320;
    const int m=gp_canvas_add_module(canvas.get(),&desc);
    expect(m>=0);
    const GP_CanvasModuleRowDesc declared[]={{1,0,0,0,nullptr}};
    expect(gp_canvas_set_module_rows(canvas.get(),m,declared,1)>0);
    constexpr int base=GP_CANVAS_ROW_PORT_CONTACT_BASE;
    const auto key=(uint64_t(m)<<32)|(uint64_t(base)<<16);
    const auto send=key+(1ull<<16);
    for (int e=0;e<3;++e) {
        expect(gp_table_add_edge(wires.get(),e==2?send:100+e,e==2?200:key));
        GP_TableEdgeTensorSpecTyped spec{};
        spec.slots=spec.dim_count=spec.dims[0]=1;
        spec.elem_size=sizeof(float);
        spec.type_id=ValueTypeRegistry::global().builtin(VT_FLOAT32);
        expect(gp_table_edge_set_tensor_spec(wires.get(),e,&spec));
        expect(gp_table_edge_subscribe_ex(wires.get(),e,e==2?200:key,1));
        expect(gp_canvas_add_tree_wire(canvas.get(),m,base+(e==2),e==2,wires.get(),e));
    }
    GraphRuntime graph;
    graph.module_io_rows.resize(m+1);
    graph.module_plugin_instances.resize(m+1);
    ModuleIORow row{};
    row.kind=ModuleRowKind::Tool;
    row.tool_origin=ModuleToolOrigin::Plugin;
    graph.module_io_rows[m].push_back(row);
    std::atomic<int> runs{};
    graph.module_plugin_instances[m].emplace_back(new StackTool([&](ToolStackContext& ctx) {
        auto& p=*ctx.row_ports;
        float sample{}; size_t bytes{};
        expect(p.consume(p.host,0,&sample,sizeof(sample),&bytes) && bytes==sizeof(sample));
        expect(p.publish(p.host,1,&sample,sizeof(sample)));
        ++runs;
    },2),[](ITool* p){delete p;});
    ThreadManager::TickRequest req{};
    req.canvas=canvas.get();
    req.modules.resize(m+1);
    auto& mod=req.modules[m];
    mod.table=table.get(); mod.module_idx=m; mod.sim_enabled=0;
    mod.exec_mode=ThreadManager::ExecMode::Free;
    mod.port_empty=std::make_shared<nodus::PortEmptyState>();
    mod.port_empty->by_contact[base]=nodus::kPortEmptyAny;
    mod.port_empty->by_contact[base+1]=nodus::kPortEmptyWait;
    graph.thread_mgr->start();
    graph.thread_mgr->submit_tick(req,true);
    auto offer=[&](int e,float sample) {
        int32_t dropped{};
        expect(gp_table_edge_publish(wires.get(),e,100+e,&sample,sizeof(sample),&dropped));
    };
    auto await_run=[&](int n) {
        auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while (runs<n && std::chrono::steady_clock::now()<until) std::this_thread::yield();
        expect(runs==n);
    };
    auto take=[&](float expected) {
        int32_t bytes{}; float value{};
        expect(gp_table_edge_consume(wires.get(),2,200,&value,sizeof(value),&bytes));
        expect(bytes==sizeof(value) && value==expected);
    };
    offer(1,42); await_run(1); offer(0,17);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    int32_t pending{};
    expect(runs==1 && gp_table_edge_unread(wires.get(),0,key,&pending) && pending==1);
    take(42); await_run(2); take(17);
    for (int i=0;i<100;++i) { offer(i%2,float(i)); await_run(i+3); take(float(i)); }
    graph.thread_mgr->stop();
}

// A table with a period of its own runs at it, however often the workers are stopped and started in between.
static void check_period_kept() {
    GraphRuntime graph;
    graph.module_io_rows.resize(2);
    graph.module_plugin_instances.resize(2);
    std::atomic<uint64_t> counts[2]{};
    std::unique_ptr<GP_TableContext, decltype(&gp_table_destroy)> tables[] = {{gp_table_create(nullptr), gp_table_destroy}, {gp_table_create(nullptr), gp_table_destroy}};
    ThreadManager::TickRequest req{};
    for (int i = 0; i < 2; ++i) {
        gp_table_set_sim_enabled(tables[i].get(), 0);
        ThreadManager::ModuleContract mod{};
        mod.module_idx = i; mod.table = tables[i].get(); mod.sim_enabled = 0;
        mod.exec_mode = i ? ThreadManager::ExecMode::Sequential : ThreadManager::ExecMode::Free;
        mod.free_clock = i ? 0 : 50000;
        req.modules.push_back(mod);
        ModuleIORow row{};
        row.tool_origin = ModuleToolOrigin::Plugin;
        graph.module_io_rows[i].push_back(row);
        graph.module_plugin_instances[i].emplace_back(new CountingTool(counts[i], std::chrono::microseconds(0)), [](ITool* p) { delete p; });
    }
    auto& manager = *graph.thread_mgr;
    manager.start();
    const auto began = std::chrono::steady_clock::now();
    for (int turn = 0; std::chrono::steady_clock::now() - began < std::chrono::milliseconds(500); ++turn) {
        req.modules[1].exec_skip_count = turn & 1;       // another request each time: the workers start again
        manager.submit_tick(req, true);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    manager.stop();
    expect(counts[0].load() >= 6 && counts[0].load() <= 11);
}

// A row's id is made when it is first asked for, by whichever worker asks: all of them get the same one, and the map holds.
static void ids_from_many_workers() {
    for (int round = 0; round < 20; ++round) {
        GP_CanvasContext* canvas = gp_canvas_create(64, 64);
        constexpr int workers = 8, modules = 40, rows = 50;
        std::vector<std::vector<uint64_t>> got(workers);
        std::atomic<int> ready{0};
        std::vector<std::thread> threads;
        for (int w = 0; w < workers; ++w) threads.emplace_back([&, w] {
            ++ready;
            while (ready.load() < workers) std::this_thread::yield();
            for (int m = 0; m < modules; ++m) for (int r = 0; r < rows; ++r) got[w].push_back(gp_canvas_get_tool_row_id(canvas, m, r));
        });
        for (auto& t : threads) t.join();
        for (int w = 1; w < workers; ++w) expect(got[w] == got[0]);
        for (const uint64_t id : got[0]) expect(id != 0);
        gp_canvas_destroy(canvas);
    }
}

int main() {
    ids_from_many_workers();
    check_direct_wire_flow();
    check_period_kept();
    check_scheduled_ports();
    check_owned_wheel();
    GraphRuntime graph;
    graph.module_io_rows.resize(3);
    graph.module_plugin_instances.resize(3);
    std::atomic<uint64_t> fast{0}, slow{0}, scheduled{0};
    std::unique_ptr<GP_TableContext, decltype(&gp_table_destroy)> tables[] = {
        {gp_table_create(nullptr), gp_table_destroy},
        {gp_table_create(nullptr), gp_table_destroy},
        {gp_table_create(nullptr), gp_table_destroy},
    };
    ThreadManager::TickRequest req{};
    for (int i = 0; i < 3; ++i) {
        expect(bool(tables[i]));
        gp_table_set_sim_enabled(tables[i].get(), 0);
        ThreadManager::ModuleContract mod{};
        mod.module_idx = i;
        mod.table = tables[i].get();
        mod.sim_enabled = 0;
        mod.exec_mode = i == 2 ? ThreadManager::ExecMode::Sequential : ThreadManager::ExecMode::Free;
        req.modules.push_back(mod);
        ModuleIORow row{};
        row.tool_origin = ModuleToolOrigin::Plugin;
        graph.module_io_rows[i].push_back(row);
        auto* count = i == 0 ? &fast : i == 1 ? &slow : &scheduled;
        auto work = i == 1 ? std::chrono::microseconds(500) : std::chrono::microseconds(0);
        graph.module_plugin_instances[i].emplace_back(new CountingTool(*count, work), [](ITool* p) { delete p; });
    }
    auto& manager = *graph.thread_mgr;
    manager.start();
    manager.submit_tick(req, true);
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    const uint64_t first_fast = fast.load();
    const uint64_t first_slow = slow.load();
    expect(first_fast > 0 && first_slow > 0);
    expect(scheduled.load() == 1);
    manager.submit_tick(req, true);
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    expect(fast.load() > first_fast && slow.load() > first_slow);
    expect(scheduled.load() == 2);
    manager.stop();
    const auto stopped_fast = fast.load();
    const auto stopped_slow = slow.load();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    expect(fast.load() == stopped_fast && slow.load() == stopped_slow);

    // A slow consumer fills a two-slot lossless edge. The producer must pause
    // before invoking its next row, while an unrelated table keeps running.
    GraphRuntime connected;
    connected.module_io_rows.resize(3);
    connected.module_plugin_instances.resize(3);
    std::unique_ptr<GP_TableContext, decltype(&gp_table_destroy)> root(gp_table_create(nullptr), gp_table_destroy);
    std::unique_ptr<GP_TableContext, decltype(&gp_table_destroy)> nodes[] = {
        {gp_table_create(nullptr), gp_table_destroy},
        {gp_table_create(nullptr), gp_table_destroy},
        {gp_table_create(nullptr), gp_table_destroy},
    };
    expect(bool(root) && bool(nodes[0]) && bool(nodes[1]) && bool(nodes[2]));
    std::atomic<uint64_t> produced{0}, consumed{0}, independent{0};
    std::atomic<bool> in_order{true};
    auto add_row = [&](int module, ModuleRowKind kind, int contact, ITool* tool = nullptr) {
        ModuleIORow row{};
        row.kind = kind;
        row.contact_idx = contact;
        if (tool) row.tool_origin = ModuleToolOrigin::Plugin;
        connected.module_io_rows[module].push_back(row);
        connected.module_plugin_instances[module].emplace_back(tool, [](ITool* p) { delete p; });
    };
    add_row(0, ModuleRowKind::Tool, 0, new StackTool([&](ToolStackContext& ctx) {
        tool_stack_push(ctx.stack, static_cast<float>(produced.fetch_add(1) + 1));
    }));
    add_row(0, ModuleRowKind::Output, 1);
    add_row(1, ModuleRowKind::Input, 0);
    add_row(1, ModuleRowKind::Tool, 0, new StackTool([&](ToolStackContext& ctx) {
        const float value = tool_stack_pop(ctx.stack);
        if (value != static_cast<float>(consumed.fetch_add(1) + 1))
            in_order.store(false);
        const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(200);
        while (std::chrono::steady_clock::now() < until)
            std::atomic_signal_fence(std::memory_order_seq_cst);
    }));
    std::atomic<unsigned> owners{0}, slices{0};
    add_row(2, ModuleRowKind::Tool, 0, new StackTool([&](ToolStackContext& ctx) {
        // A thread-owned graphics context must survive the house clock's changing dt.
        thread_local bool attached = false;
        if (!attached) { ++owners; attached = true; }
        if (ctx.dt == 0.015625) slices.fetch_or(1);
        if (ctx.dt == 0.03125) slices.fetch_or(2);
        ++independent;
    }));
    const uint64_t output_key = uint64_t(1) << 16;
    const uint64_t input_key = uint64_t(1) << 32;
    expect(gp_table_add_edge(root.get(), output_key, input_key));
    GP_TableEdgeTensorSpecTyped spec{};
    spec.dims[0] = 1;
    spec.dim_count = 1;
    spec.slots = 2;
    spec.top_k = 0;
    spec.elem_size = sizeof(float);
    spec.type_id = ValueTypeRegistry::global().builtin(VT_FLOAT32);
    expect(gp_table_edge_set_tensor_spec(root.get(), 0, &spec));
    ThreadManager::TickRequest connected_req{};
    connected_req.root_table = root.get();
    for (int i = 0; i < 3; ++i) {
        gp_table_set_sim_enabled(nodes[i].get(), 0);
        ThreadManager::ModuleContract module{};
        module.module_idx = i;
        module.table = nodes[i].get();
        module.sim_enabled = 0;
        module.exec_mode = ThreadManager::ExecMode::Free;
        module.stack_contract = ModuleStackContract::ScalarF32;
        connected_req.modules.push_back(module);
    }
    ThreadManager::EdgeContract edge{};
    edge.edge_idx = 0;
    edge.a_module = 0;
    edge.a_contact_idx = 1;
    edge.b_module = 1;
    edge.b_contact_idx = 0;
    connected_req.edges.push_back(edge);
    auto& connected_manager = *connected.thread_mgr;
    connected_manager.start();
    connected_req.dt = 0.015625;
    connected_manager.submit_tick(connected_req, true);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!slices.load() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    connected_req.dt = 0.03125;
    connected_manager.submit_tick(connected_req, true);
    while ((consumed.load() < 500 || slices.load() != 3) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    connected_manager.stop();
    expect(owners.load() == 1 && slices.load() == 3);
    expect(consumed.load() >= 500);
    expect(in_order.load());
    expect(produced.load() >= consumed.load());
    expect(produced.load() <= consumed.load() + 2);
    expect(independent.load() > consumed.load());
}
