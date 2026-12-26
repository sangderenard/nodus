// library_stress_test: the level and the time budget set on a table (graph_policy.h Table) reach the jobs that a tensor
// state library in that table hands out in batches, in a graph that is running. No graphics card is needed.
//
//   library table:  Input(2) | tensor state library | Output(1)   (Input 0: orders; Input 1: batches back from the work)
//   work table:     Input(1) | work row with one job | Output(1)
//   the test is the mint: a batch that leaves on "spent" goes back in on "blank"
//
// The job does nothing but note the level it was told, and says that it took 5 s whole, 3 s at level 1 and 1 ms at level 2.
//   1 with nothing set an order runs whole; with a level set on the table it runs at that level, no further than the order
//     allows; an order that allows none runs whole; with the setting taken off orders run whole again
//   2 with a budget of 1 s set on the table orders run at the first level that fits; without it, whole again
//   3 the same setting on the work table changes nothing: it is the library's table that hands the jobs out
#include "graph_policy.h"
#include "gpu_work_row_tool.h"
#include "kernel_library_session.h"
#include "nodus_headless_abi.h"
#include "tensor_state_library_tool.h"
#include "tool_registry.h"
#include "value_types.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace {
namespace gp = nodus::graph_policy;
using Library = nodus::gpu::TensorStateLibraryTool;
using Slots = nodus::gpu::VolunteerSlots;
using Levels = std::vector<uint64_t>;
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %d %s\n", __LINE__, #c); ++failures; } } while (0)

constexpr uint64_t kCard = 31, kProgram = 0x91, kBase = 9000, kDeepest = 2;
NodusHeadlessGraph* g = nullptr;
std::mutex told_mutex;
Levels told;   // the level of each order, as its job was told it

struct Job final : ITool {
    const char* id_cstr() const noexcept override { return "stress_job"; }
    const char* name_cstr() const noexcept override { return "stress job"; }
    ToolCaps caps() const override { return ToolCaps::None; }
    int32_t port_count() const override { return 0; }
    ToolPortSpec port_spec(int32_t) const override { return {}; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    void execute_stack(ToolStackContext& context) override {
        nodus::tensors::AbstractTensorHandle in{};
        if (!raw_stack_pop_abstract_tensor(*context.stack.raw, in)) return;
        NodusTensorDesc desc{};
        nodus_tensor_describe(in.id, &desc);
        std::vector<uint64_t> ticket(size_t(desc.shape[0]));
        nodus_tensor_read(in.id, 0, ticket.data(), ticket.size() * sizeof(uint64_t));
        const uint64_t level = ticket.size() == 8 ? ticket[7] : 0;
        { std::lock_guard lock(told_mutex); told.push_back(level); }
        constexpr std::array<uint64_t, 3> took{5000000000ull, 3000000000ull, 1000000ull};
        const uint64_t ns = took[level < took.size() ? level : took.size() - 1];
        const uint64_t receipt[10] = {0, Library::kCpuTarget, ticket[2], ns, ticket[3], ticket[1], 0, ns, 1, level}, shape[1] = {level ? 10ull : 9ull};
        const uint64_t out = nodus_tensor_create(NODUS_DTYPE_U64, 1, shape);
        nodus_tensor_write(out, 0, receipt, size_t(shape[0]) * sizeof(uint64_t));
        raw_stack_push_abstract_tensor(*context.stack.raw, {out});
        context.succeeded = true;
    }
};

int table(const char* label, const std::vector<GP_CanvasModuleRowDesc>& rows) {
    GP_CanvasModuleDesc d{};
    d.w = 300; d.h = 200;
    std::snprintf(d.label, sizeof(d.label), "%s", label);
    const int m = nodus_headless_add_module(g, &d);
    CHECK(m >= 0 && nodus_headless_set_module_rows(g, m, rows.data(), int(rows.size())) && nodus_headless_set_module_stack_contract(g, m, 1));
    return m;
}

// The table's level and budget (us), set as the graph page sets them.
void stress(int module, int32_t level, int32_t budget) {
    std::vector<uint8_t> out;
    const auto call = [&](const gp::Policy& p) {
        const auto bytes = gp::encode(p);
        out.assign(1 << 16, 0);
        const int64_t n = nodus_headless_graph_policy(g, bytes.data(), int64_t(bytes.size()), out.data(), int64_t(out.size()));
        gp::Receipt r;
        r.status = 0;
        if (n >= int64_t(sizeof(r)) && n <= int64_t(out.size())) std::memcpy(&r, out.data(), sizeof(r));
        CHECK(r.status == int32_t(gp::Status::done));
        out.resize(n > 0 && n <= int64_t(out.size()) ? size_t(n) : 0);
        return r;
    };
    gp::Policy p, now;
    p.head.topology = call(p).topology;
    p.head.command = uint32_t(gp::Command::apply);
    p.tables.push_back({0, module});
    p.tables[0].level = level;
    p.tables[0].budget = budget;
    call(p);
    call(gp::Policy{});
    CHECK(out.size() > sizeof(gp::Receipt) && gp::decode(out.data() + sizeof(gp::Receipt), out.size() - sizeof(gp::Receipt), now));
    bool set = false;
    for (const auto& t : now.tables) set = set || (t.canvas == 0 && t.module == module && t.level == level && t.budget == budget);
    CHECK(set);
}
}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    Library library;
    library.configure(64ull << 20, {}, false);
    CHECK(library.configure_program_levels({{kProgram, kDeepest}}));
    library.initialize({});

    ToolRegistry::Entry entry;
    entry.id = "stress.library";
    entry.name = "Library";
    entry.factory = [&library] { return ToolRegistry::Factory::result_type(new nodus::gpu::LibraryRowView(library), [](ITool* t) { delete t; }); };
    CHECK(tool_registry_global().register_tool(entry));
    entry.id = "stress.work";
    entry.name = "Work";
    entry.factory = [] {
        using Row = nodus::gpu::GpuWorkRowTool;
        return ToolRegistry::Factory::result_type(new Row("stress.work", Row::JobRow(new Job, [](ITool* t) { delete t; }), Library::kCpuTarget, kProgram, 4),
                                                  [](ITool* t) { delete t; });
    };
    CHECK(tool_registry_global().register_tool(entry));

    g = nodus_headless_create();
    CHECK(g);
    if (!g) return 1;
    const int lib = table("library", {{0, 0, 2, 0, nullptr}, {1, 0, 0, 1, "stress.library"}, {2, 0, 1, 0, nullptr}});
    const int work = table("work", {{0, 0, 1, 0, nullptr}, {1, 0, 0, 1, "stress.work"}, {2, 0, 1, 0, nullptr}});
    const NodusHeadlessFifoConfig fifo{8, 8, 0, nodus_headless_abstract_tensor_type_id(), 2, 0, 0};
    const int orders = nodus_headless_declare_canvas_port(g, "orders", GP_CANVAS_PORT_IN, 0);
    const int blank = nodus_headless_declare_canvas_port(g, "blank", GP_CANVAS_PORT_IN, 0);
    const int spent = nodus_headless_declare_canvas_port(g, "spent", GP_CANVAS_PORT_OUT, 0);
    const int root = nodus_headless_canvas_root_module(g), row = GP_CANVAS_ROW_PORT_CONTACT_BASE + GP_CANVAS_ROW_PORT_STRIDE;
    const auto lay = [&](int a, int ac, int b, int bc) {
        const GP_CanvasEdgeDesc d{a, ac, b, bc};
        const int e = nodus_headless_add_edge(g, &d, 0);
        CHECK(e >= 0 && nodus_headless_configure_edge_fifo(g, e, &fifo));
    };
    lay(root, orders, lib, 0); lay(lib, 2, work, 0); lay(work, 1, lib, 1);
    lay(root, blank, lib, row); lay(lib, row + 1, root, spent);

    const uint64_t batch_shape[2] = {8, Slots::kWords};
    uint64_t batch = nodus_tensor_create(NODUS_DTYPE_U64, 2, batch_shape);
    nodus_tensor_zero(batch, 0, 0);
    CHECK(nodus_headless_canvas_port_publish(g, "blank", &batch, sizeof(batch)));

    uint64_t next = 1;
    // `count` orders, each given once the one before is back; the levels their jobs were told.
    const auto send = [&](int count, uint64_t allowed) {
        { std::lock_guard lock(told_mutex); told.clear(); }
        for (int k = 0; k < count; ++k) {
            const uint64_t shape[1] = {8}, words[8] = {kCard, kBase, 1, next++, 0, Library::kCpuTarget, kProgram, allowed};
            const uint64_t order = nodus_tensor_create(NODUS_DTYPE_U64, 1, shape), wanted = library.cycle_counts().completed + 1;
            nodus_tensor_write(order, 0, words, sizeof(words));
            CHECK(nodus_headless_canvas_port_publish(g, "orders", &order, sizeof(order)));
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (library.cycle_counts().completed < wanted && std::chrono::steady_clock::now() < until) {
                nodus_headless_step(g, 1. / 60.);
                size_t n = 0;
                if (nodus_headless_canvas_port_consume(g, "spent", &batch, sizeof(batch), &n) && n == sizeof(batch))
                    CHECK(nodus_headless_canvas_port_publish(g, "blank", &batch, sizeof(batch)));
                std::this_thread::yield();
            }
            if (library.cycle_counts().completed != wanted) { CHECK(!"the order came back"); break; }
        }
        std::lock_guard lock(told_mutex);
        std::printf("  allowed %llu, told", static_cast<unsigned long long>(allowed));
        for (const auto level : told) std::printf(" %llu", static_cast<unsigned long long>(level));
        std::printf("\n");
        return told;
    };

    std::printf("nothing set\n");
    CHECK(send(2, kDeepest) == (Levels{0, 0}));
    std::printf("level 1 on the library's table, then 9, then taken off\n");
    stress(lib, 1, 0);
    CHECK(send(2, kDeepest) == (Levels{1, 1}) && send(1, 0) == Levels{0});
    stress(lib, 9, 0);
    CHECK(send(1, 9) == Levels{2} && send(1, 1) == Levels{1});
    stress(lib, 0, 0);
    CHECK(send(2, kDeepest) == (Levels{0, 0}));
    std::printf("level 2 on the work table\n");
    stress(work, 2, 0);
    CHECK(send(1, kDeepest) == Levels{0});
    stress(work, 0, 0);
    // Each level has answered by now, so an order goes straight to the first that fits.
    std::printf("a budget of 1 s on the library's table, then taken off\n");
    stress(lib, 0, 1000000);
    CHECK(send(3, kDeepest) == (Levels{2, 2, 2}) && send(1, 1) == Levels{1} && send(1, 0) == Levels{0});
    stress(lib, 0, 0);
    CHECK(send(1, kDeepest) == Levels{0});

    nodus_headless_destroy(g);
    tool_registry_global().unregister_tool("stress.work");
    tool_registry_global().unregister_tool("stress.library");
    library.shutdown();
    std::printf("library_stress_test: %d failures\n", failures);
    return failures ? 1 : 0;
}
