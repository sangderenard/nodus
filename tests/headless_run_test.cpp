// headless_run_test: the graph runs itself (nodus_headless_run_start), as the full version's sim clock does.
// Two tables: one holds a counter row (counts the ticks it is given), one passes an Input row to an Output row. The
// graph runs ~200 ms at 120 Hz with this thread only pushing and pulling port tokens, never stepping.
#include "nodus_headless_abi.h"
#include "tool_registry.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

namespace {
int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

std::atomic<int> g_counted{0};
class Counter final : public ITool {
public:
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void execute_stack(ToolStackContext&) override { g_counted.fetch_add(1, std::memory_order_relaxed); }
    void render(RenderContext&) override {}
    const char* id_cstr() const noexcept override { return "test.run.counter"; }
};

int32_t add_module(NodusHeadlessGraph* g, const char* label) {
    GP_CanvasModuleDesc d{};
    d.x = 40; d.y = 40; d.w = 160; d.h = 80;
    std::snprintf(d.label, sizeof(d.label), "%s", label);
    return nodus_headless_add_module(g, &d);
}
}  // namespace

int main() {
    static const bool reg = tool_registry_global().register_tool({"test.run.counter", "Counter", ToolCaps::None, {},
        [] { return ToolRegistry::Factory::result_type(new Counter, [](ITool* t) { delete t; }); }});
    CHECK(reg);
    NodusHeadlessGraph* g = nodus_headless_create();
    CHECK(g != nullptr);
    if (!g) return 1;
    const int32_t count_mod = add_module(g, "counter");
    CHECK(count_mod >= 0 && nodus_headless_bind_plugin_tool(g, count_mod, "test.run.counter") >= 0);
    const int32_t pass = add_module(g, "pass");
    const GP_CanvasModuleRowDesc rows[2] = {{0, 0, 1, 0, nullptr}, {2, 0, 1, 0, nullptr}};   // Input, Output
    CHECK(pass >= 0 && nodus_headless_set_module_rows(g, pass, rows, 2));
    NodusHeadlessFifoConfig fifo{4, 8, 0, -1, 2, 0, 0};
    CHECK(nodus_headless_declare_input_port_ex(g, "in", pass, 0, &fifo));
    CHECK(nodus_headless_declare_output_port_ex(g, "out", pass, 1, &fifo, 0));

    CHECK(!nodus_headless_running(g));
    CHECK(!nodus_headless_run_stop(g));
    CHECK(!nodus_headless_run_start(g, 0.0));
    CHECK(nodus_headless_run_start(g, 120.0));
    CHECK(nodus_headless_running(g) == 1);
    CHECK(!nodus_headless_run_start(g, 120.0));
    CHECK(!nodus_headless_step(g, 1.0 / 60.0));   // refused while running

    const auto t0 = std::chrono::steady_clock::now();
    int pushed = 0, got = 0;
    float last = 0.0f;
    while (std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(200)) {
        if (pushed < 5) {
            const float v = static_cast<float>(pushed + 1);
            if (nodus_headless_push_token(g, "in", &v, sizeof(v))) ++pushed;
        }
        float v = 0.0f; size_t w = 0;
        while (nodus_headless_pull_token(g, "out", &v, sizeof(v), &w) && w == sizeof(v)) { if (v != 0.0f) { ++got; last = v; } }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const int counted = g_counted.load();
    const uint64_t ticks = nodus_headless_clock_ticks(g);
    CHECK(nodus_headless_run_stop(g) == 1);
    CHECK(!nodus_headless_running(g));
    CHECK(nodus_headless_step(g, 1.0 / 60.0));    // stopped: steppable again
    std::printf("ran 200 ms at 120 Hz: counter row ticked %d times (clock ticks %llu); pushed %d, pulled %d (last %g)\n",
                counted, static_cast<unsigned long long>(ticks), pushed, got, last);
    CHECK(counted >= 12 && counted <= 30);
    CHECK(pushed == 5 && got == 5 && last == 5.0f);
    nodus_headless_destroy(g);
    std::printf(failures ? "FAILED\n" : "headless_run_test: OK\n");
    return failures ? 1 : 0;
}
