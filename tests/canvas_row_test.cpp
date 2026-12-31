// canvas_row_test: a canvas nested in a table row (module_library/source/tools/canvas_row.cpp,
// docs/MESH_CANVAS_UP_PORTS_2026-11-21.md stage 3).
//
// A child canvas passes values from its IN canvas port "in" through one table to its OUT canvas port "out", once with
// that table stepping on the tick the canvas row gives the child, once with it free-running (exec mode Free). A parent
// canvas holds it in a canvas row: the parent's feed table drives the row's Argument port "in", and the row's Return
// port "out" ends at the parent's own OUT canvas port "result". Two canvases coexist in one process, each on its own
// scheduler; every value arrives at the top, in order. The parent is saved (the row's state, the child canvas, rides in
// a ROW_STATE record) and loaded into a third graph, whose restored canvas row carries values again.
//
//   canvas_row_test <path to the canvas_row plugin library>
#include "nodus_link.h"
#include "canvas_abi.h"
#include "nodus_headless_abi.h"
#include "headless_rows.h"
#include "tool_registry.h"
// The canvas row itself, compiled in for the custody case (its exports renamed, as the image composes a plugin source).
#define NODUS_PLUGIN_COMPOSITE 1
#define NODUS_PLUGIN_FACTORY_NAME canvas_row_test_create
#define NODUS_PLUGIN_DESTROY_NAME canvas_row_test_destroy
#define NODUS_PLUGIN_SOURCE_NAME canvas_row_test_source
#include "../module_library/source/tools/canvas_row.cpp"
#include "graph_policy.h"
#include "nodus_graph_dump.h"
#include <array>
#include <thread>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <numeric>
#include <string>
#include <chrono>
#include <thread>
#include <vector>

namespace {

int failures = 0;
#define CHECK(cond)                                                                                  \
    do {                                                                                             \
        if (!(cond)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++failures; } \
    } while (0)

constexpr int32_t kRowKindInput = 0, kRowKindOutput = 2;
constexpr int32_t kCanvasPortOut = 0, kCanvasPortIn = 1;
constexpr int32_t kRowPortBase = 20000, kRowPortStride = 64;    // GP_CANVAS_ROW_PORT_CONTACT_BASE / _STRIDE

NodusHeadlessFifoConfig float_fifo() { return NodusHeadlessFifoConfig{4, 8, 0, -1, 2, 0, 0}; }   // one float, lossless

int32_t add_module(NodusHeadlessGraph* g, const char* label) {
    GP_CanvasModuleDesc d{};
    d.x = 40; d.y = 40; d.w = 160; d.h = 80;
    std::snprintf(d.label, sizeof(d.label), "%s", label);
    return nodus_headless_add_module(g, &d);
}

// A table of one Input row (contact 0) and one Output row (contact 1): what comes in goes out.
int32_t pass_table(NodusHeadlessGraph* g, const char* label) {
    const int32_t m = add_module(g, label);
    const GP_CanvasModuleRowDesc rows[2] = {{kRowKindInput, 0, 1, 0, nullptr}, {kRowKindOutput, 0, 1, 0, nullptr}};
    if (m < 0 || !nodus_headless_set_module_rows(g, m, rows, 2)) return -1;
    return m;
}

// One tensor handle a token, lossless (file_link_test's edges): the canvas ports over such edges carry tensors.
NodusHeadlessFifoConfig tensor_fifo() {
    NodusHeadlessFifoConfig f{8, 4, 0, 0, 2, 16, 0};
    f.type_id = nodus_headless_abstract_tensor_type_id();
    return f;
}

bool edge(NodusHeadlessGraph* g, int32_t a, int32_t ac, int32_t b, int32_t bc, int32_t slots = 8, bool tensors = false) {
    GP_CanvasEdgeDesc d{a, ac, b, bc};
    const int32_t e = nodus_headless_add_edge(g, &d, 0);
    NodusHeadlessFifoConfig fifo = tensors ? tensor_fifo() : float_fifo();
    fifo.slots = slots;
    return e >= 0 && nodus_headless_configure_edge_fifo(g, e, &fifo);
}

std::vector<uint8_t> read_file(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// The child: canvas port "in" -> pass table -> canvas port "out". Saved, its bytes are a canvas row's state. The pass
// table's exec mode is the child's own choice: -1 steps on the tick the canvas row gives it, 3 (Free) free-runs on its
// own worker; the choice is saved with the child (MODULE_POLICY).
std::vector<uint8_t> child_canvas_state(const std::filesystem::path& dir, int32_t exec_mode, int32_t slots = 8,
                                        bool tensors = false) {
    NodusHeadlessGraph* child = nodus_headless_create();
    CHECK(child != nullptr);
    if (!child) return {};
    const int32_t in = nodus_headless_declare_canvas_port(child, "in", kCanvasPortIn, 1);
    const int32_t out = nodus_headless_declare_canvas_port(child, "out", kCanvasPortOut, 1);
    const int32_t root = nodus_headless_canvas_root_module(child);
    const int32_t pass = pass_table(child, "pass");
    CHECK(in >= 0 && out >= 0 && root >= 0 && pass >= 0);
    if (tensors) CHECK(nodus_headless_set_module_stack_contract(child, pass, 1));
    CHECK(edge(child, root, in, pass, 0, slots, tensors));
    CHECK(edge(child, pass, 1, root, out, slots, tensors));
    CHECK(nodus_headless_set_module_exec_mode(child, pass, exec_mode));
    const auto path = dir / ("child_" + std::to_string(exec_mode + 1) + "_" + std::to_string(slots) + (tensors ? "_t" : "") +
                             ".nodus.txt");
    CHECK(nodus_headless_save_file(child, path.string().c_str()));
    nodus_headless_destroy(child);
    std::vector<uint8_t> canvas = read_file(path);
    const std::string text(canvas.begin(), canvas.end());
    CHECK(text.find("MODULE_POLICY " + std::to_string(pass) + " " + std::to_string(exec_mode) + " ") != std::string::npos);
    // NCR1 v1, then the canvas file's byte count and bytes (canvas_row.cpp's saved state).
    std::vector<uint8_t> state;
    const uint32_t head[2] = {0x3152434E, 1};
    const uint64_t size = canvas.size();
    state.insert(state.end(), reinterpret_cast<const uint8_t*>(head), reinterpret_cast<const uint8_t*>(head) + 8);
    state.insert(state.end(), reinterpret_cast<const uint8_t*>(&size), reinterpret_cast<const uint8_t*>(&size) + 8);
    state.insert(state.end(), canvas.begin(), canvas.end());
    return state;
}

// Push 1..n into "feed" and read "result" at the top until every value arrived; an Input row with nothing on its edge
// outputs 0, so zeros are idle ticks, not values.
std::vector<float> carry(NodusHeadlessGraph* parent, int n) {
    std::vector<float> got;
    int next = 1;
    for (int tick = 0; tick < 2000 && static_cast<int>(got.size()) < n; ++tick) {
        if (next <= n) {
            const float v = static_cast<float>(next);
            NodusHeadlessPublishResult r{};
            if (nodus_headless_push_token_ex(parent, "feed", &v, sizeof(v), &r) && r.accepted) ++next;
        }
        nodus_headless_step(parent, 1.0 / 60.0);
        for (;;) {
            float v = 0.0f;
            size_t w = 0;
            if (!nodus_headless_canvas_port_consume(parent, "result", &v, sizeof(v), &w) || w != sizeof(v)) break;
            if (v != 0.0f) got.push_back(v);
        }
    }
    return got;
}

// A parent canvas holding that child in a canvas row: its feed table drives the row's "in", and the row's "out" ends at
// the parent's canvas port "result". The top level gives a tick to the holder table, the table to the canvas row, and
// the row to the canvas it holds.
void run_case(const char* tool_id, const std::filesystem::path& dir, int32_t exec_mode, const char* label) {
    const std::vector<uint8_t> state = child_canvas_state(dir, exec_mode);
    CHECK(!state.empty());

    // The parent: feed table -> canvas row "in"; canvas row "out" -> the parent's own canvas port "result".
    NodusHeadlessGraph* parent = nodus_headless_create();
    CHECK(parent != nullptr);
    if (!parent) return;
    const int32_t feed = pass_table(parent, "feed");
    const NodusHeadlessFifoConfig fifo = float_fifo();
    CHECK(nodus_headless_declare_input_port_ex(parent, "feed", feed, 0, &fifo));
    const int32_t holder = add_module(parent, "holder");
    const int32_t row = nodus_headless_bind_plugin_tool(parent, holder, tool_id);
    CHECK(row >= 0);
    CHECK(nodus_headless_set_row_state(parent, holder, row, state.data(), state.size()));
    const int32_t result = nodus_headless_declare_canvas_port(parent, "result", kCanvasPortOut, 1);
    const int32_t root = nodus_headless_canvas_root_module(parent);
    CHECK(result >= 0 && root >= 0);
    CHECK(edge(parent, feed, 1, holder, kRowPortBase + row * kRowPortStride + 0));        // row port 0: "in"
    CHECK(edge(parent, holder, kRowPortBase + row * kRowPortStride + 1, root, result));   // row port 1: "out"

    std::vector<float> wanted;
    for (int i = 1; i <= 12; ++i) wanted.push_back(static_cast<float>(i));
    const std::vector<float> got = carry(parent, 12);
    CHECK(got == wanted);
    std::printf("%s nested: %zu of %zu values arrived in order\n", label, got.size(), wanted.size());

    // Saved, the parent carries its canvas row's canvas; loaded into another graph, the row carries values again.
    const auto saved = dir / ("parent_" + std::to_string(exec_mode + 1) + ".nodus.txt");
    CHECK(nodus_headless_save_file(parent, saved.string().c_str()));
    const std::vector<uint8_t> text = read_file(saved);
    const std::string s(text.begin(), text.end());
    CHECK(s.find("ROW_STATE_BYTES " + std::to_string(holder) + " " + std::to_string(row) + " ") != std::string::npos);
    nodus_headless_destroy(parent);

    NodusHeadlessGraph* again = nodus_headless_create();
    CHECK(again != nullptr);
    if (!again) return;
    CHECK(nodus_headless_load_file(again, saved.string().c_str()));
    size_t restored_size = 0;
    nodus_headless_get_row_state(again, holder, row, nullptr, 0, &restored_size);
    CHECK(restored_size > 16);
    const std::vector<float> got_again = carry(again, 12);
    CHECK(got_again == wanted);
    std::printf("%s reloaded: %zu of %zu values arrived in order\n", label, got_again.size(), wanted.size());

    // Saved twice to one path with only the nested canvas changed in between, the second save writes it: the save's
    // change signature counts row state (review 6e1b5069). The other exec mode's child is a different nested canvas.
    const auto twice = dir / ("twice_" + std::to_string(exec_mode + 1) + ".nodus.txt");
    CHECK(nodus_headless_save_file(again, twice.string().c_str()));
    const std::vector<uint8_t> before = read_file(twice);
    const std::vector<uint8_t> other = child_canvas_state(dir, exec_mode == -1 ? 3 : -1);
    CHECK(nodus_headless_set_row_state(again, holder, row, other.data(), other.size()));
    CHECK(nodus_headless_save_file(again, twice.string().c_str()));
    const std::vector<uint8_t> after = read_file(twice);
    CHECK(!before.empty() && after != before);
    std::printf("%s a second save after only the nested canvas changed: %s\n", label, after != before ? "written" : "SKIPPED");
    nodus_headless_destroy(again);

}

// A canvas row's saved state for a canvas file's bytes (NCR1 v1, byte count, bytes).
std::vector<uint8_t> row_state_of(const std::vector<uint8_t>& canvas) {
    std::vector<uint8_t> state;
    const uint32_t head[2] = {0x3152434E, 1};
    const uint64_t size = canvas.size();
    state.insert(state.end(), reinterpret_cast<const uint8_t*>(head), reinterpret_cast<const uint8_t*>(head) + 8);
    state.insert(state.end(), reinterpret_cast<const uint8_t*>(&size), reinterpret_cast<const uint8_t*>(&size) + 8);
    state.insert(state.end(), canvas.begin(), canvas.end());
    return state;
}

// A direct wire across the tree (nodus_headless_connect_across). The top T holds canvases P and Q; P holds A and Q
// holds B, each A and B the pass child ("in" -> pass -> "out"). One wire runs from A's holder row port "out" in P to
// B's holder row port "in" in Q: one FIFO the top owns, no canvas port declared on P, Q or T. Values pushed on A's
// "in" come out of B's "out" in order.
// The same nested canvas, run by the graph's own clock: this thread only puts values on "feed" and takes them off
// "result", never stepping. A step taken while the clock runs is refused; the nested canvas inside the canvas row is
// refused a clock of its own (it runs on its holder row's ticks).
void clock_case(const char* tool_id, const std::filesystem::path& dir) {
    const std::vector<uint8_t> state = child_canvas_state(dir, -1);
    NodusHeadlessGraph* parent = nodus_headless_create();
    CHECK(parent != nullptr);
    if (!parent) return;
    const int32_t feed = pass_table(parent, "feed");
    const NodusHeadlessFifoConfig fifo = float_fifo();
    CHECK(nodus_headless_declare_input_port_ex(parent, "feed", feed, 0, &fifo));
    const int32_t holder = add_module(parent, "holder");
    const int32_t row = nodus_headless_bind_plugin_tool(parent, holder, tool_id);
    CHECK(row >= 0);
    CHECK(nodus_headless_set_row_state(parent, holder, row, state.data(), state.size()));
    const int32_t result = nodus_headless_declare_canvas_port(parent, "result", kCanvasPortOut, 1);
    const int32_t root = nodus_headless_canvas_root_module(parent);
    CHECK(edge(parent, feed, 1, holder, kRowPortBase + row * kRowPortStride + 0));
    CHECK(edge(parent, holder, kRowPortBase + row * kRowPortStride + 1, root, result));
    CHECK(nodus_headless_step(parent, 1.0 / 60.0));   // the canvas row opens its canvas on its first tick

    NodusHeadlessGraph* nested = nodus_headless_row_canvas(parent, holder, row);
    CHECK(nested != nullptr && !nodus_headless_clock_start(nested, 1.0 / 120.0, 0.1));
    CHECK(!nodus_headless_clock_start(parent, 0.0, 0.1));
    CHECK(nodus_headless_clock_start(parent, 1.0 / 240.0, 0.1));
    CHECK(!nodus_headless_clock_start(parent, 1.0 / 240.0, 0.1));   // one clock
    CHECK(!nodus_headless_step(parent, 1.0 / 60.0));

    std::vector<float> got;
    int next = 1;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (static_cast<int>(got.size()) < 12 && std::chrono::steady_clock::now() < deadline) {
        if (next <= 12) {
            const float v = static_cast<float>(next);
            NodusHeadlessPublishResult r{};
            if (nodus_headless_push_token_ex(parent, "feed", &v, sizeof(v), &r) && r.accepted) ++next;
        }
        for (;;) {
            float v = 0.0f;
            size_t w = 0;
            if (!nodus_headless_canvas_port_consume(parent, "result", &v, sizeof(v), &w) || w != sizeof(v)) break;
            if (v != 0.0f) got.push_back(v);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const uint64_t ticks = nodus_headless_clock_ticks(parent);
    CHECK(nodus_headless_clock_stop(parent));
    CHECK(!nodus_headless_clock_stop(parent));
    CHECK(nodus_headless_step(parent, 1.0 / 60.0));   // stopped, the graph may be stepped again
    std::vector<float> wanted;
    for (int i = 1; i <= 12; ++i) wanted.push_back(static_cast<float>(i));
    CHECK(got == wanted);
    CHECK(ticks > 0);
    std::printf("own clock: %zu of %zu values arrived in order over %llu clock ticks, no step taken\n", got.size(),
                wanted.size(), static_cast<unsigned long long>(ticks));
    nodus_headless_destroy(parent);
}

// A paused table and the Free tables under it. The holder's canvas row holds the pass child, free-running. While the
// holder is paused its canvas gets no tick, and the child's Free table must not go on alone; unpaused, it runs again
// with the canvas's next tick and carries values as before.
void pause_case(const char* tool_id, const std::filesystem::path& dir) {
    const std::vector<uint8_t> state = child_canvas_state(dir, 3);
    NodusHeadlessGraph* parent = nodus_headless_create();
    CHECK(parent != nullptr);
    if (!parent) return;
    const int32_t feed = pass_table(parent, "feed");
    const NodusHeadlessFifoConfig fifo = float_fifo();
    CHECK(nodus_headless_declare_input_port_ex(parent, "feed", feed, 0, &fifo));
    const int32_t holder = add_module(parent, "holder");
    const int32_t row = nodus_headless_bind_plugin_tool(parent, holder, tool_id);
    CHECK(row >= 0);
    CHECK(nodus_headless_set_row_state(parent, holder, row, state.data(), state.size()));
    const int32_t result = nodus_headless_declare_canvas_port(parent, "result", kCanvasPortOut, 1);
    const int32_t root = nodus_headless_canvas_root_module(parent);
    CHECK(edge(parent, feed, 1, holder, kRowPortBase + row * kRowPortStride + 0));
    CHECK(edge(parent, holder, kRowPortBase + row * kRowPortStride + 1, root, result));
    const std::vector<float> first = carry(parent, 6);
    NodusHeadlessGraph* nested = nodus_headless_row_canvas(parent, holder, row);
    CHECK(nested != nullptr);
    const int32_t before = nested ? nodus_headless_free_workers_running(nested) : -1;
    CHECK(nodus_headless_set_module_paused(parent, holder, 1));
    const int32_t paused = nested ? nodus_headless_free_workers_running(nested) : -1;
    // Four ticks: "feed" goes on writing its empty input's zero each tick into the paused holder's cable of 8 slots.
    // Past 8 that cable is full, and feed, a table with no loopback, would run on and lose what it could not write.
    for (int i = 0; i < 4; ++i) CHECK(nodus_headless_step(parent, 1.0 / 60.0));
    const int32_t still = nested ? nodus_headless_free_workers_running(nested) : -1;
    CHECK(nodus_headless_set_module_paused(parent, holder, 0));
    const std::vector<float> again = carry(parent, 6);
    const int32_t after = nested ? nodus_headless_free_workers_running(nested) : -1;
    CHECK(first.size() == 6 && again.size() == 6);
    CHECK(before == 1 && paused == 0 && still == 0 && after == 1);
    std::printf("paused holder: the nested Free table ran %d, paused %d, after 4 ticks paused %d, unpaused %d; %zu and %zu "
                "values carried\n", before, paused, still, after, first.size(), again.size());
    for (const float v : again) std::printf(" %g", v);
    std::printf(" came after the pause\n");
    nodus_headless_destroy(parent);
}

// A row whose ports declare their bytes: out "out" 12, in "in" 12, in "wide" 16.
class SizedPorts final : public ITool {
public:
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    const char* id_cstr() const noexcept override { return "test.cable.sized"; }
    int32_t row_port_count() const override { return 3; }
    ToolRowPort row_port(int32_t i) const override {
        if (i == 0) return ToolRowPort{ToolPortKind::Return, 1.0f, 0.5f, "out", 12};
        if (i == 1) return ToolRowPort{ToolPortKind::Argument, 0.0f, 0.3f, "in", 12};
        return ToolRowPort{ToolPortKind::Argument, 0.0f, 0.7f, "wide", 16};
    }
};

void declared_case(const char* tool_id, const std::filesystem::path& dir) {
    const std::vector<uint8_t> child = child_canvas_state(dir, -1);
    // P and Q: a canvas holding one canvas row with the pass child.
    const auto holder_canvas = [&](const char* label, int32_t& holder, int32_t& row) {
        NodusHeadlessGraph* g = nodus_headless_create();
        holder = add_module(g, label);
        row = nodus_headless_bind_plugin_tool(g, holder, tool_id);
        CHECK(row >= 0 && nodus_headless_set_row_state(g, holder, row, child.data(), child.size()));
        const auto path = dir / (std::string("declared_") + label + ".nodus.txt");
        CHECK(nodus_headless_save_file(g, path.string().c_str()));
        nodus_headless_destroy(g);
        return row_state_of(read_file(path));
    };
    int32_t holder_a = -1, row_a = -1, holder_b = -1, row_b = -1;
    const auto p_state = holder_canvas("p", holder_a, row_a);
    const auto q_state = holder_canvas("q", holder_b, row_b);
    NodusHeadlessGraph* top = nodus_headless_create();
    CHECK(top != nullptr);
    if (!top) return;
    NodusHeadlessGraph* mid[2] = {};
    for (int i = 0; i < 2; ++i) {
        const int32_t holder = add_module(top, i ? "q" : "p");
        const int32_t row = nodus_headless_bind_plugin_tool(top, holder, tool_id);
        const auto& state = i ? q_state : p_state;
        CHECK(row >= 0 && nodus_headless_set_row_state(top, holder, row, state.data(), state.size()));
        mid[i] = nodus_headless_row_canvas(top, holder, row);
        int32_t module = -1, held = -1;
        CHECK(mid[i] && nodus_headless_canvas_parent(mid[i], &module, &held) == top && module == holder && held == row);
    }
    NodusHeadlessGraph* a = mid[0] ? nodus_headless_row_canvas(mid[0], holder_a, row_a) : nullptr;
    NodusHeadlessGraph* b = mid[1] ? nodus_headless_row_canvas(mid[1], holder_b, row_b) : nullptr;
    CHECK(a && b && nodus_headless_canvas_parent(top, nullptr, nullptr) == nullptr);
    if (!a || !b) { nodus_headless_destroy(top); return; }
    const int32_t ports_before[3] = {nodus_headless_canvas_port_count(top), nodus_headless_canvas_port_count(mid[0]),
                                     nodus_headless_canvas_port_count(mid[1])};
    // The cable as the graph's description declares it: its ends by place, its whole contract as text.
    NodusHeadlessGraph* found = nullptr;
    CHECK(nodus_headless_find_place(top, "p|p", &found) == holder_a && found == mid[0]);
    CHECK(nodus_headless_find_place(top, "q|nowhere", &found) < 0);
    char place[128] = {};
    CHECK(nodus_headless_place_of(mid[1], holder_b, place, sizeof(place)) > 0 && std::string(place) == "q|q");
    // Identities: two tables of one label (the chairs around a table) are each their own place by identity.
    {
        // A contract without bytes: the byte FIFO takes its ends' declared bytes, and two that differ lay nothing.
        {
            static const bool sized = tool_registry_global().register_tool({"test.cable.sized", "Sized", ToolCaps::None, {},
                [] { return ToolRegistry::Factory::result_type(new SizedPorts, [](ITool* t) { delete t; }); }});
            const int32_t from = add_module(top, "sized_from"), to = add_module(top, "sized_to");
            CHECK(sized && nodus_headless_bind_plugin_tool(top, from, "test.cable.sized") >= 0 &&
                  nodus_headless_bind_plugin_tool(top, to, "test.cable.sized") >= 0);
            char why[256] = {};
            int32_t how = -1;
            CHECK(nodus_headless_lay_cable(top, "sized_from.*:out > sized_to.*:wide", "slots 2", &how, why, sizeof(why)) < 0 &&
                  std::string(why).find("12 and 16") != std::string::npos);
            const int32_t laid = nodus_headless_lay_cable(top, "sized_from.*:out > sized_to.*:in", "slots 2", &how, why,
                                                          sizeof(why));
            if (laid < 0) std::fprintf(stderr, "sized lay_cable: %s\n", why);
            CHECK(laid >= 0 && how == 0);
            // A stack cable: the stack itself, one table's stack out to the next's stack in. No FIFO, nothing laid.
            const int32_t above = add_module(top, "stacked_above"), below = add_module(top, "stacked_below");
            const int32_t edges_before = nodus_headless_get_edge_count(top);
            CHECK(above >= 0 && below >= 0 &&
                  nodus_headless_lay_cable(top, "stacked_above.stack:out > stacked_below.stack:in", "medium stack", &how, why,
                                           sizeof(why)) == 0 && how == 2 && nodus_headless_get_edge_count(top) == edges_before);
            CHECK(nodus_headless_lay_cable(top, "stacked_above.stack:out > stacked_below.stack:in", "slots 2", &how, why,
                                           sizeof(why)) < 0);  // a stack is no FIFO
            CHECK(nodus_headless_lay_cable(top, "stacked_above.stack:in > stacked_below.stack:in", "medium stack", &how, why,
                                           sizeof(why)) < 0);
            CHECK(nodus_headless_lay_cable(top, "sized_from.*:out > stacked_below.stack:in", "medium stack", &how, why,
                                           sizeof(why)) < 0);
            CHECK(nodus_headless_lay_cable(top, "stacked_above.stack:side > stacked_below.stack:in", "medium stack", &how,
                                           why, sizeof(why)) < 0);
        }
        const int32_t chair_a = add_module(top, "chair"), chair_b = add_module(top, "chair");
        CHECK(nodus_headless_find_place(top, "chair", &found) < 0);
        CHECK(nodus_headless_set_module_identity(top, chair_a, "office/chair_1"));
        CHECK(nodus_headless_set_module_identity(top, chair_b, "office/chair_2"));
        CHECK(!nodus_headless_set_module_identity(top, chair_b, "office/chair_1"));
        CHECK(!nodus_headless_set_module_identity(top, chair_b, "bad|name"));
        CHECK(nodus_headless_find_place(top, "@office/chair_2", &found) == chair_b && found == top);
        CHECK(nodus_headless_place_of(top, chair_a, place, sizeof(place)) > 0 && std::string(place) == "@office/chair_1");
        // An identity shared by tables of two canvases names no single place.
        CHECK(nodus_headless_set_module_identity(mid[0], holder_a, "office/chair_1"));
        CHECK(nodus_headless_find_place(top, "@office/chair_1", &found) < 0);
        CHECK(nodus_headless_set_module_identity(mid[0], holder_a, "p/holder"));
        CHECK(nodus_headless_find_place(top, "@p/holder", &found) == holder_a && found == mid[0]);
    }
    char error[256] = {};
    int32_t kind = -1;
    // The rows' own port names, row by number on one end and found by name (*) on the other.
    const std::string pair = "p|p." + std::to_string(row_a) + ":1 > q|q.*:in";
    const std::string backwards = "q|q." + std::to_string(row_b) + ":0 > p|p." + std::to_string(row_a) + ":1";
    // No bytes in the contract: the cable takes its ends' declared bytes; a canvas row's ports declare none.
    CHECK(nodus_headless_lay_cable(top, pair.c_str(), "slots 4", &kind, error, sizeof(error)) < 0 &&
          std::string(error).find("declare none") != std::string::npos);
    CHECK(nodus_headless_lay_cable(top, ("p|nowhere.0:1 > q|q." + std::to_string(row_b) + ":0").c_str(),
                                   "bytes 4 slots 4", &kind, error, sizeof(error)) < 0);
    CHECK(nodus_headless_lay_cable(top, backwards.c_str(), "bytes 4 slots 4", &kind, error, sizeof(error)) < 0);
    // The first place found anywhere in the tree: q is on top, but a table named only below is found too.
    CHECK(nodus_headless_find_place(top, "p", &found) >= 0 && found == top);
    const int32_t wire = nodus_headless_lay_cable(top, pair.c_str(), "bytes 4 slots 6 on_change 0 medium invisible",
                                                  &kind, error, sizeof(error));
    if (wire < 0) std::fprintf(stderr, "lay_cable: %s\n", error);
    CHECK(wire >= 0 && kind == 1);
    NodusCableContract read{};
    CHECK(nodus_headless_get_wire_contract(top, wire, &read) && read.fifo.slots == 6 && read.fifo.token_bytes == 4 &&
          std::string(read.medium) == "invisible" && read.plugged == 1);
    // A route may include a cross-canvas wire and an unrelated local edge.
    // The profile leaves the canvas holders' execution settings alone.
    const int source = pass_table(a, "path source");
    const int target = pass_table(a, "path target");
    const int local = nodus_headless_get_edge_count(a);
    CHECK(edge(a, source, 1, target, 0, 4));
    NodusPathSegmentPolicy path[] = {
        {top, wire, 1, 2, -1, -2, -2},
        {a, local, 0, 2, 2, 3, 3}
    };
    CHECK(nodus_headless_apply_path_policy(top, path, 2));
    NodusCableContract local_contract{};
    CHECK(nodus_headless_get_wire_contract(top, wire, &read) && read.fifo.top_k == 2);
    CHECK(nodus_headless_get_edge_contract(a, local, &local_contract) &&
          local_contract.fifo.top_k == 2 && local_contract.empty == 2);
    int mode = -1;
    CHECK(nodus_headless_get_module_exec_mode(a, target, &mode) && mode == 3);
    path[0].keep = 0;
    path[1].keep = 5;
    CHECK(!nodus_headless_apply_path_policy(top, path, 2));
    CHECK(nodus_headless_get_wire_contract(top, wire, &read) && read.fifo.top_k == 2);
    path[1].keep = 0;
    path[1].source_exec = path[1].target_exec = -1;
    path[1].input_empty = 0;
    CHECK(nodus_headless_apply_path_policy(top, path, 2));
    CHECK(nodus_headless_get_wire_contract(top, wire, &read) && read.fifo.top_k == 0);
    std::vector<float> got;
    int next = 1;
    for (int tick = 0; tick < 2000 && got.size() < 8; ++tick) {
        if (next <= 8) {
            const float v = static_cast<float>(next);
            if (nodus_headless_canvas_port_publish(a, "in", &v, sizeof(v))) ++next;
        }
        nodus_headless_step(top, 1.0 / 60.0);
        for (;;) {
            float v = 0.0f;
            size_t w = 0;
            if (!nodus_headless_canvas_port_consume(b, "out", &v, sizeof(v), &w) || w != sizeof(v)) break;
            if (v != 0.0f) got.push_back(v);
        }
    }
    std::vector<float> wanted;
    for (int i = 1; i <= 8; ++i) wanted.push_back(static_cast<float>(i));
    CHECK(got == wanted);
    std::printf("declared cable p|p -> q|q (medium %s): %zu of %zu values arrived in order\n", read.medium, got.size(),
                wanted.size());
    nodus_headless_destroy(top);
}

void across_case(const char* tool_id, const std::filesystem::path& dir) {
    const std::vector<uint8_t> child = child_canvas_state(dir, -1);
    // P and Q: a canvas holding one canvas row with the pass child.
    const auto holder_canvas = [&](const char* label, int32_t& holder, int32_t& row) {
        NodusHeadlessGraph* g = nodus_headless_create();
        holder = add_module(g, label);
        row = nodus_headless_bind_plugin_tool(g, holder, tool_id);
        CHECK(row >= 0 && nodus_headless_set_row_state(g, holder, row, child.data(), child.size()));
        const auto path = dir / (std::string("across_") + label + ".nodus.txt");
        CHECK(nodus_headless_save_file(g, path.string().c_str()));
        nodus_headless_destroy(g);
        return row_state_of(read_file(path));
    };
    int32_t holder_a = -1, row_a = -1, holder_b = -1, row_b = -1;
    const auto p_state = holder_canvas("p", holder_a, row_a);
    const auto q_state = holder_canvas("q", holder_b, row_b);
    NodusHeadlessGraph* top = nodus_headless_create();
    CHECK(top != nullptr);
    if (!top) return;
    NodusHeadlessGraph* mid[2] = {};
    for (int i = 0; i < 2; ++i) {
        const int32_t holder = add_module(top, i ? "q" : "p");
        const int32_t row = nodus_headless_bind_plugin_tool(top, holder, tool_id);
        const auto& state = i ? q_state : p_state;
        CHECK(row >= 0 && nodus_headless_set_row_state(top, holder, row, state.data(), state.size()));
        mid[i] = nodus_headless_row_canvas(top, holder, row);
        int32_t module = -1, held = -1;
        CHECK(mid[i] && nodus_headless_canvas_parent(mid[i], &module, &held) == top && module == holder && held == row);
    }
    NodusHeadlessGraph* a = mid[0] ? nodus_headless_row_canvas(mid[0], holder_a, row_a) : nullptr;
    NodusHeadlessGraph* b = mid[1] ? nodus_headless_row_canvas(mid[1], holder_b, row_b) : nullptr;
    CHECK(a && b && nodus_headless_canvas_parent(top, nullptr, nullptr) == nullptr);
    if (!a || !b) { nodus_headless_destroy(top); return; }
    const int32_t ports_before[3] = {nodus_headless_canvas_port_count(top), nodus_headless_canvas_port_count(mid[0]),
                                     nodus_headless_canvas_port_count(mid[1])};
    const NodusHeadlessFifoConfig fifo = float_fifo();
    char error[256] = {};
    const int32_t wire = nodus_headless_connect_across(mid[0], holder_a, kRowPortBase + row_a * kRowPortStride + 1,
                                                       mid[1], holder_b, kRowPortBase + row_b * kRowPortStride + 0,
                                                       "a_to_b", &fifo, error, sizeof(error));
    if (wire < 0) std::fprintf(stderr, "connect_across: %s\n", error);
    CHECK(wire >= 0);
    CHECK(nodus_headless_canvas_port_count(top) == ports_before[0] &&
          nodus_headless_canvas_port_count(mid[0]) == ports_before[1] &&
          nodus_headless_canvas_port_count(mid[1]) == ports_before[2]);
    std::vector<float> got;
    int next = 1;
    for (int tick = 0; tick < 2000 && got.size() < 12; ++tick) {
        if (next <= 12) {
            const float v = static_cast<float>(next);
            if (nodus_headless_canvas_port_publish(a, "in", &v, sizeof(v))) ++next;
        }
        nodus_headless_step(top, 1.0 / 60.0);
        for (;;) {
            float v = 0.0f;
            size_t w = 0;
            if (!nodus_headless_canvas_port_consume(b, "out", &v, sizeof(v), &w) || w != sizeof(v)) break;
            if (v != 0.0f) got.push_back(v);
        }
    }
    std::vector<float> wanted;
    for (int i = 1; i <= 12; ++i) wanted.push_back(static_cast<float>(i));
    CHECK(got == wanted);
    std::printf("direct wire across the tree: %zu of %zu values arrived in order, no canvas port declared\n", got.size(),
                wanted.size());
    // Unplugged, the wire carries nothing; plugged back, the next value arrives.
    const auto pass_one = [&](float v) {
        nodus_headless_canvas_port_publish(a, "in", &v, sizeof(v));
        float seen = 0.0f;
        for (int tick = 0; tick < 200 && seen == 0.0f; ++tick) {
            nodus_headless_step(top, 1.0 / 60.0);
            for (;;) {
                float out = 0.0f;
                size_t w = 0;
                if (!nodus_headless_canvas_port_consume(b, "out", &out, sizeof(out), &w) || w != sizeof(out)) break;
                if (out != 0.0f) seen = out;
            }
        }
        return seen;
    };
    CHECK(nodus_headless_wire_plugged(a, wire) == 1);
    CHECK(nodus_headless_set_wire_plugged(b, wire, 0) && nodus_headless_wire_plugged(top, wire) == 0);
    CHECK(pass_one(13.0f) == 0.0f);
    CHECK(nodus_headless_set_wire_plugged(mid[0], wire, 1) && nodus_headless_wire_plugged(top, wire) == 1);
    const float after = pass_one(14.0f);
    CHECK(after == 13.0f || after == 14.0f);
    std::printf("unplugged: nothing arrived; plugged back: %g arrived\n", after);
    // The wire's contract: read as made, put back changed (a fresh FIFO of 8 slots, on-change, its medium), read again.
    NodusCableContract made{};
    CHECK(nodus_headless_get_wire_contract(top, wire, &made) && made.fifo.slots == fifo.slots &&
          made.fifo.token_bytes == fifo.token_bytes && made.plugged == 1 && made.delay == 0 && made.on_change == 0);
    NodusCableContract changed = made;
    char contract_error[128] = {};
    CHECK(nodus_cable_contract_parse("slots 8 on_change 1 medium fiber", &changed, contract_error, sizeof(contract_error)) &&
          changed.fifo.slots == 8 && changed.on_change == 1 &&
          changed.given == (NODUS_CABLE_SLOTS | NODUS_CABLE_ON_CHANGE | NODUS_CABLE_MEDIUM));
    CHECK(!nodus_cable_contract_parse("slots 2 keep 3", &made, contract_error, sizeof(contract_error)));
    CHECK(!nodus_cable_contract_parse("gauge 4", &made, contract_error, sizeof(contract_error)));
    NodusCableContract tensor{};
    CHECK(nodus_cable_contract_parse("bytes 8 slots 2 type abstract-tensor", &tensor, contract_error, sizeof(contract_error)) &&
          tensor.fifo.type_id == nodus_headless_abstract_tensor_type_id() && (tensor.given & NODUS_CABLE_TYPE));
    CHECK(nodus_headless_set_wire_contract(mid[1], wire, &changed));
    NodusCableContract read{};
    CHECK(nodus_headless_get_wire_contract(a, wire, &read) && read.fifo.slots == 8 && read.on_change == 1 &&
          read.plugged == 1 && std::string(read.medium) == "fiber");
    const float through = pass_one(15.0f);
    CHECK(through == 15.0f);
    char text[256] = {};
    CHECK(nodus_cable_contract_format(&read, text, sizeof(text)) > 0);
    NodusCableContract again{};
    CHECK(nodus_cable_contract_parse(text, &again, contract_error, sizeof(contract_error)) &&
          again.fifo.slots == read.fifo.slots && again.fifo.token_bytes == read.fifo.token_bytes &&
          again.on_change == read.on_change && std::string(again.medium) == "fiber");
    NodusCableContract delayed = read;
    delayed.delay = 1;
    CHECK(!nodus_headless_set_wire_contract(top, wire, &delayed));
    std::printf("contract: %s; carried %g after the change\n", text, through);
    nodus_headless_destroy(top);
}

// Exactly once across a save (review f1a3eb8f). A canvas row takes a token from one side only when the other side has
// room, so a token is in its custody only when the far side then refuses: the canvas's IN edge filling, or a publish
// failing after the edge said it had room. Those moments are driven here directly, with the row's ports played by
// the test (as link_rows_test plays a link row's): the feed always offers the next value, and the output edge says it
// has room but refuses every publish. The row then holds a token on each side. It is saved, restored into a new row,
// and drained with the output accepting: each held value comes out exactly once, and nothing comes out twice. Values
// that were in the nested canvas's own FIFOs at the save are that canvas's, and a canvas save keeps no FIFO contents.
struct PlayedPorts {
    std::deque<float> feed;                 // what the Argument port "in" offers, in order
    std::vector<float> published;           // what the Return port "out" accepted
    bool refuse = true;                     // the output says it has room, then refuses
    static int32_t consume(void* h, int32_t port, void* out, size_t cap, size_t* written) {
        auto* p = static_cast<PlayedPorts*>(h);
        if (written) *written = 0;
        if (port != 0 || p->feed.empty() || cap < sizeof(float)) return 0;
        std::memcpy(out, &p->feed.front(), sizeof(float));
        p->feed.pop_front();
        if (written) *written = sizeof(float);
        return 1;
    }
    static int32_t publish(void* h, int32_t port, const void* bytes, size_t len) {
        auto* p = static_cast<PlayedPorts*>(h);
        if (port != 1 || len != sizeof(float) || p->refuse) return 0;
        float v = 0.0f;
        std::memcpy(&v, bytes, sizeof(v));
        p->published.push_back(v);
        return 1;
    }
    static int32_t can_publish(void*, int32_t port, int32_t) { return port == 1 ? 1 : 0; }
    ToolRowPortAccess access() {
        ToolRowPortAccess a{};
        a.host = this; a.consume = &consume; a.publish = &publish; a.can_publish = &can_publish;
        return a;
    }
};

void execute(nodus::canvas_row::CanvasRow& row, PlayedPorts& ports) {
    RawStackFrame frame{};
    raw_stack_init_frame(frame, 1 << 12);
    const ToolRowPortAccess access = ports.access();
    ToolStackContext c{};
    c.stack.raw = &frame;
    c.row_ports = &access;
    c.dt = 1.0 / 60.0;
    row.execute_stack(c);
    raw_stack_free_mask(frame);
}

void custody_case(const std::filesystem::path& dir) {
    const std::vector<uint8_t> child = child_canvas_state(dir, -1, 1);   // one-slot edges inside the canvas
    PlayedPorts ports;
    for (int v = 1; v <= 40; ++v) ports.feed.push_back(static_cast<float>(v));
    std::vector<uint8_t> saved;
    {
        nodus::canvas_row::CanvasRow row;
        MemoryInputArchive in(child);
        CHECK(row.deserialize(in));
        for (int i = 0; i < 6; ++i) execute(row, ports);              // the output refuses: tokens pile up in custody
        MemoryOutputArchive out;
        CHECK(row.serialize(out));
        saved = out.bytes;
    }                                                                 // the row is gone; only its saved state remains
    // Its held tokens, from the saved state (NCR1 v4): after the snapshot, per port a kind and the token.
    std::vector<float> held;
    {
        size_t at = 16 + 4;
        uint32_t n = 0, ws = 0, nports = 0;
        uint64_t snap = 0;
        std::memcpy(&n, saved.data() + at, 4); at += 4 + n * 32;
        std::memcpy(&ws, saved.data() + at, 4); at += 4 + ws + 8;
        std::memcpy(&snap, saved.data() + at, 8); at += 8 + static_cast<size_t>(snap);
        std::memcpy(&nports, saved.data() + at, 4); at += 4;
        for (uint32_t i = 0; i < nports; ++i) {
            const uint8_t kind = saved[at++];
            float v = 0.0f;
            if (kind == 1) {
                uint32_t len = 0;
                std::memcpy(&len, saved.data() + at, 4); at += 4;
                if (len == sizeof(v)) std::memcpy(&v, saved.data() + at, sizeof(v));
                at += len;
            }
            held.push_back(v);
        }
    }
    std::printf("custody: held at the save: in %g, out %g (nothing published while the output refused: %zu)\n",
                held.size() > 0 ? held[0] : -1.0, held.size() > 1 ? held[1] : -1.0, ports.published.size());
    CHECK(held.size() == 2 && held[0] != 0.0f && held[1] != 0.0f && ports.published.empty());
    {
        nodus::canvas_row::CanvasRow row;
        MemoryInputArchive in(saved);
        CHECK(row.deserialize(in));
        ports.refuse = false;
        for (int i = 0; i < 120; ++i) execute(row, ports);
    }
    std::vector<float> got;
    for (float v : ports.published) if (v != 0.0f) got.push_back(v);
    auto count = [&](float v) { return std::count(got.begin(), got.end(), v); };
    bool unique = true;
    for (float v : got) unique = unique && count(v) == 1;
    std::printf("custody: after the restore %zu values came out; the held ones %ld and %ld times\n", got.size(),
                held.size() > 0 ? static_cast<long>(count(held[0])) : -1L, held.size() > 1 ? static_cast<long>(count(held[1])) : -1L);
    CHECK(held.size() == 2 && count(held[0]) == 1 && count(held[1]) == 1);
    CHECK(unique);
}


// A large typed raw value crosses both declared canvas boundaries without
// a tensor wrapper. The native child echoes one exact 312-byte FIFO packet.
constexpr size_t wide_bytes=312;
class WideEcho final : public ITool {
public:
    const char* id_cstr() const noexcept override{return "test.canvas.wide.echo";}
    const char* name_cstr() const noexcept override{return "Wide echo";}
    void initialize(const ToolInitContext&) override{}
    void shutdown() override{}
    void tick(double,HostAPI&) override{}
    void render(RenderContext&) override{}
    int32_t row_port_count() const override{return 2;}
    ToolRowPort row_port(int32_t index) const override {
        return {index==0?ToolPortKind::Argument:ToolPortKind::Return,index==0?0.f:1.f,.5f,
                index==0?"in":"out",wide_bytes};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded=true;
        const auto* ports=ctx.row_ports;
        if(!ports || !ports->can_publish(ports->host,1,1))return;
        std::array<uint8_t,wide_bytes> packet{};
        size_t got{};
        if(ports->consume(ports->host,0,packet.data(),packet.size(),&got)) {
            CHECK(got==packet.size());
            CHECK(ports->publish(ports->host,1,packet.data(),got));
        }
    }
};
struct WidePorts {
    using Packet=std::array<uint8_t,wide_bytes>;
    std::deque<Packet> input;
    std::vector<Packet> output;
    bool refuse=true;
    ToolRowPortAccess access() {
        ToolRowPortAccess ports{};
        ports.host=this;
        ports.consume=[](void* host,int32_t pin,void* out,size_t capacity,size_t* got)->int32_t {
            auto& self=*static_cast<WidePorts*>(host);
            if(pin!=0 || self.input.empty() || capacity<wide_bytes)return 0;
            std::memcpy(out,self.input.front().data(),wide_bytes);
            self.input.pop_front();*got=wide_bytes;return 1;
        };
        ports.publish=[](void* host,int32_t pin,const void* bytes,size_t count)->int32_t {
            auto& self=*static_cast<WidePorts*>(host);
            if(self.refuse || pin!=1 || count!=wide_bytes)return 0;
            Packet packet{};
            std::memcpy(packet.data(),bytes,count);
            self.output.push_back(packet);
            return 1;
        };
        ports.can_publish=[](void*,int32_t pin,int32_t)->int32_t{return pin==1;};
        return ports;
    }
};
void wide_boundary_case(const std::filesystem::path& dir) {
    static const bool registered=tool_registry_global().register_tool(
        {"test.canvas.wide.echo","Wide echo",ToolCaps::None,{},[]{
            return ToolRegistry::Factory::result_type(new WideEcho,[](ITool* row){delete row;});
        }});
    CHECK(registered);
    auto* child=nodus_headless_create();
    CHECK(child);
    if(!child)return;
    const auto in=nodus_headless_declare_canvas_port(child,"in",kCanvasPortIn,1);
    const auto out=nodus_headless_declare_canvas_port(child,"out",kCanvasPortOut,1);
    const auto root=nodus_headless_canvas_root_module(child);
    const auto echo=add_module(child,"wide echo");
    const auto row=nodus_headless_bind_plugin_tool(child,echo,"test.canvas.wide.echo");
    const NodusHeadlessFifoConfig fifo{wide_bytes,1,0,-1,2,0,0};
    const GP_CanvasEdgeDesc input{root,in,echo,kRowPortBase+row*kRowPortStride};
    const GP_CanvasEdgeDesc output{echo,kRowPortBase+row*kRowPortStride+1,root,out};
    const auto first=nodus_headless_add_edge(child,&input,0),last=nodus_headless_add_edge(child,&output,0);
    CHECK(first>=0 && last>=0 && nodus_headless_configure_edge_fifo(child,first,&fifo) &&
          nodus_headless_configure_edge_fifo(child,last,&fifo));
    const auto file=dir/"wide-child.canvas";
    CHECK(nodus_headless_save_file(child,file.string().c_str()));
    nodus_headless_destroy(child);
    const auto state=row_state_of(read_file(file));
    nodus::canvas_row::CanvasRow canvas;
    MemoryInputArchive settings(state);
    CHECK(canvas.deserialize(settings));
    CHECK(canvas.row_port_count()==2);
    WidePorts ports;
    std::vector<WidePorts::Packet> expected;
    for(unsigned n=0;n<5;++n) {
        WidePorts::Packet packet{};
        for(size_t i=0;i<packet.size();++i)packet[i]=uint8_t(n*19+i*31);
        expected.push_back(packet);ports.input.push_back(packet);
    }
    const auto tick=[&] {
        RawStackFrame frame{};raw_stack_init_frame(frame,4096);
        const auto access=ports.access();
        ToolStackContext context{};context.stack.raw=&frame;context.row_ports=&access;context.dt=1./60.;
        canvas.execute_stack(context);
        CHECK(context.succeeded);
        raw_stack_free_mask(frame);
        if(frame.backend)gp_mem_backend_release(frame.backend);
    };
    for(int i=0;i<3;++i)tick();
    CHECK(ports.output.empty() && !ports.input.empty());
    ports.refuse=false;
    for(int i=0;i<25 && ports.output.size()<expected.size();++i)tick();
    CHECK(ports.input.empty() && ports.output==expected);
    std::printf("wide canvas boundary: %zu of %zu complete %zu-byte packets in order after backpressure\n",
                ports.output.size(),expected.size(),wide_bytes);
}
// The parts of a saved row (NCR1 v4) around its snapshot: the bytes before its size, the snapshot, the held tokens.
struct SavedParts {
    std::vector<uint8_t> head, snapshot, held;
};
bool split_saved(const std::vector<uint8_t>& s, SavedParts& parts) {
    size_t at = 16 + 4;
    uint32_t n = 0, ws = 0;
    uint64_t snap = 0;
    if (s.size() < at + 4) return false;
    std::memcpy(&n, s.data() + at, 4); at += 4 + static_cast<size_t>(n) * 32;
    if (s.size() < at + 4) return false;
    std::memcpy(&ws, s.data() + at, 4); at += 4 + ws + 8;
    if (s.size() < at + 8) return false;
    std::memcpy(&snap, s.data() + at, 8);
    if (s.size() < at + 8 + snap) return false;
    parts.head.assign(s.begin(), s.begin() + static_cast<std::ptrdiff_t>(at));
    parts.snapshot.assign(s.begin() + static_cast<std::ptrdiff_t>(at + 8),
                          s.begin() + static_cast<std::ptrdiff_t>(at + 8 + snap));
    parts.held.assign(s.begin() + static_cast<std::ptrdiff_t>(at + 8 + snap), s.end());
    return true;
}
// The saved row again with one more table file in its snapshot (magic, version, canvas size, canvas, file count, files).
std::vector<uint8_t> with_table_file(const SavedParts& parts, const std::string& name, const std::string& body) {
    std::vector<uint8_t> snap = parts.snapshot;
    uint64_t canvas = 0;
    std::memcpy(&canvas, snap.data() + 8, 8);
    const size_t count_at = 16 + static_cast<size_t>(canvas);
    uint32_t files = 0;
    std::memcpy(&files, snap.data() + count_at, 4);
    ++files;
    std::memcpy(snap.data() + count_at, &files, 4);
    std::vector<uint8_t> entry;
    const uint32_t name_size = static_cast<uint32_t>(name.size());
    const uint64_t body_size = body.size();
    entry.insert(entry.end(), reinterpret_cast<const uint8_t*>(&name_size), reinterpret_cast<const uint8_t*>(&name_size) + 4);
    entry.insert(entry.end(), name.begin(), name.end());
    entry.insert(entry.end(), reinterpret_cast<const uint8_t*>(&body_size), reinterpret_cast<const uint8_t*>(&body_size) + 8);
    entry.insert(entry.end(), body.begin(), body.end());
    snap.insert(snap.begin() + static_cast<std::ptrdiff_t>(count_at + 4), entry.begin(), entry.end());
    std::vector<uint8_t> out = parts.head;
    const uint64_t size = snap.size();
    out.insert(out.end(), reinterpret_cast<const uint8_t*>(&size), reinterpret_cast<const uint8_t*>(&size) + 8);
    out.insert(out.end(), snap.begin(), snap.end());
    out.insert(out.end(), parts.held.begin(), parts.held.end());
    return out;
}

// A snapshot comes from a peer, and its table-file names are the peer's (review eba4505a): a rooted ("\x", "/x"),
// drive-relative ("D:x"), climbing ("../x", "a/../../x") or stream ("x:s") name is refused and nothing is written
// outside the row's scratch folder; an ordinary relative name still loads.
void path_case(const std::filesystem::path& dir) {
    SavedParts parts;
    {
        nodus::canvas_row::CanvasRow row;
        const std::vector<uint8_t> child = child_canvas_state(dir, -1);
        MemoryInputArchive in(child);
        CHECK(row.deserialize(in));
        MemoryOutputArchive out;
        CHECK(row.serialize(out));
        CHECK(split_saved(out.bytes, parts));
    }
    const std::string escape = "nodus_escape_" + std::to_string(::time(nullptr)) + ".txt";
    std::error_code ec;
    const auto temp = std::filesystem::temp_directory_path(ec);
    const auto root = temp.root_path();
    const std::string back(1, static_cast<char>(92));               // a backslash
    const std::vector<std::string> bad = {back + escape, "/" + escape, "D:" + escape, "../" + escape,
                                          "a/../../" + escape, ".." + back + escape, escape + ":stream",
                                          "C:" + back + escape};
    int refused = 0;
    for (const std::string& name : bad) {
        nodus::canvas_row::CanvasRow row;
        const std::vector<uint8_t> state = with_table_file(parts, name, "escaped");
        MemoryInputArchive in(state);
        if (!row.deserialize(in)) ++refused;
        else std::fprintf(stderr, "path: '%s' was accepted%s", name.c_str(), "\n");
    }
    const bool outside = std::filesystem::exists(temp / escape, ec) || std::filesystem::exists(root / escape, ec) ||
                         std::filesystem::exists(std::filesystem::current_path(ec) / escape, ec);
    std::printf("path: %d of %zu peer names refused; a file outside the scratch folder: %s%s", refused, bad.size(),
                outside ? "yes" : "no", "\n");
    CHECK(refused == static_cast<int>(bad.size()));
    CHECK(!outside);
    nodus::canvas_row::CanvasRow row;
    const std::vector<uint8_t> state = with_table_file(parts, "sub/ok.txt", "fine");
    MemoryInputArchive in(state);
    CHECK(row.deserialize(in));
}

// Held tensors are saved as their contents, or the save fails (review eba4505a): never a stale handle or zeros. The
// child's edges carry tensors; the feed offers tensor handles and the output refuses, so the row takes some into its
// custody. Saved while they live, they are saved by value; once they are freed, the row and its canvas are still saved,
// with those ports holding nothing (2026-12-24: a refused row was left out of the canvas file, its canvas with it, and
// the file then would not load).
struct TensorPorts {
    std::deque<uint64_t> feed;
    static int32_t consume(void* h, int32_t port, void* out, size_t cap, size_t* written) {
        auto* p = static_cast<TensorPorts*>(h);
        if (written) *written = 0;
        if (port != 0 || p->feed.empty() || cap < sizeof(uint64_t)) return 0;
        std::memcpy(out, &p->feed.front(), sizeof(uint64_t));
        p->feed.pop_front();
        if (written) *written = sizeof(uint64_t);
        return 1;
    }
    static int32_t publish(void*, int32_t, const void*, size_t) { return 0; }
    static int32_t can_publish(void*, int32_t port, int32_t) { return port == 1 ? 1 : 0; }
    ToolRowPortAccess access() {
        ToolRowPortAccess a{};
        a.host = this; a.consume = &consume; a.publish = &publish; a.can_publish = &can_publish;
        return a;
    }
};

void tensor_custody_case(const std::filesystem::path& dir) {
    const std::vector<uint8_t> child = child_canvas_state(dir, -1, 1, true);
    TensorPorts ports;
    std::vector<uint64_t> made;
    for (int v = 1; v <= 12; ++v) {
        const uint64_t shape[1] = {1};
        const uint64_t t = nodus_tensor_create(NODUS_DTYPE_F32, 1, shape);
        const float x = 100.0f + static_cast<float>(v);
        CHECK(t && nodus_tensor_write(t, 0, &x, sizeof(x)) == static_cast<int64_t>(sizeof(x)));
        made.push_back(t);
        ports.feed.push_back(t);
    }
    nodus::canvas_row::CanvasRow row;
    MemoryInputArchive in(child);
    CHECK(row.deserialize(in));
    for (int i = 0; i < 6; ++i) {
        RawStackFrame frame{};
        raw_stack_init_frame(frame, 1 << 12);
        const ToolRowPortAccess access = ports.access();
        ToolStackContext c{};
        c.stack.raw = &frame;
        c.row_ports = &access;
        c.dt = 1.0 / 60.0;
        row.execute_stack(c);
        raw_stack_free_mask(frame);
    }
    MemoryOutputArchive live;
    const bool saved_live = row.serialize(live);
    SavedParts parts;
    int tensors_saved = 0;
    if (saved_live && split_saved(live.bytes, parts) && parts.held.size() >= 4) {
        size_t at = 4;
        uint32_t nports = 0;
        std::memcpy(&nports, parts.held.data(), 4);
        for (uint32_t i = 0; i < nports && at < parts.held.size(); ++i) {
            const uint8_t kind = parts.held[at++];
            if (kind == 1) {
                uint32_t n = 0;
                std::memcpy(&n, parts.held.data() + at, 4);
                at += 4 + n;
            } else if (kind == 2) {
                uint32_t rank = 0;
                std::memcpy(&rank, parts.held.data() + at + 4, 4);
                at += 8 + static_cast<size_t>(rank) * 8;
                uint64_t n = 0;
                std::memcpy(&n, parts.held.data() + at, 8);
                at += 8;
                float x = 0.0f;
                if (n == sizeof(x)) std::memcpy(&x, parts.held.data() + at, sizeof(x));
                if (x > 100.0f && x <= 112.0f) ++tensors_saved;
                at += static_cast<size_t>(n);
            }
        }
    }
    for (uint64_t t : made) nodus_tensor_destroy(t);                // the held handles no longer name live tensors
    MemoryOutputArchive stale;
    const bool saved_stale = row.serialize(stale);
    std::printf("tensor custody: saved live: %s, %d tensor(s) by value; saved after they were freed: %s%s",
                saved_live ? "yes" : "no", tensors_saved, saved_stale ? "yes" : "no", "\n");
    CHECK(saved_live && tensors_saved >= 1);
    // Freed: the row is saved all the same, its canvas whole, and no port holds anything: never a stale handle, never zeros.
    SavedParts after;
    CHECK(saved_stale && split_saved(stale.bytes, after) && after.snapshot.size() == parts.snapshot.size() && after.held.size() >= 4);
    uint32_t ports_after = 0;
    if (after.held.size() >= 4) std::memcpy(&ports_after, after.held.data(), 4);
    CHECK(after.held.size() == 4 + ports_after && std::all_of(after.held.begin() + 4, after.held.end(), [](uint8_t kind) { return kind == 0; }));
    nodus::canvas_row::CanvasRow restored;
    MemoryInputArchive again(stale.bytes);
    CHECK(restored.deserialize(again));
}

// Unlike across_case's direct tool ports, these are the stack Input/Output
// contacts used by the house's machine sockets. All movement is on the top's
// scheduler clock. Exercise both orders of one wired and one unwired copy of
// the same handle, and a genuinely discarded handle going to a trash mint.
void stack_tree_wire_case(const char* canvas_id, const std::filesystem::path& dir) {
    const auto lib = dir / "module_library";
    const std::string dup = headless_rows::build_named("tensor_handle_dup", lib);
    const std::string returns = headless_rows::build_named("tensor_returns", lib);
    const std::string mint = headless_rows::build_named("tensor_mint", lib);
    CHECK(!dup.empty() && !returns.empty() && !mint.empty());
    if (dup.empty() || returns.empty() || mint.empty()) return;
    const std::string empty = "CANVAS V4\n1280 720 48\nOFFSET 0 0\n";
    const auto state = row_state_of(std::vector<uint8_t>(empty.begin(), empty.end()));
    auto* top = nodus_headless_create();
    CHECK(top != nullptr);
    if (!top) return;
    const auto child = [&](const char* label) {
        const int holder = add_module(top, label);
        const int row = nodus_headless_bind_plugin_tool(top, holder, canvas_id);
        CHECK(holder >= 0 && row >= 0 && nodus_headless_set_row_state(top, holder, row, state.data(), state.size()));
        return nodus_headless_row_canvas(top, holder, row);
    };
    auto* left = child("stack send");
    auto* right = child("stack receive");
    CHECK(left && right);
    if (!left || !right) { nodus_headless_destroy(top); return; }
    const NodusHeadlessFifoConfig fifo = tensor_fifo();
    const int trash = add_module(left, "trash mint");
    const GP_CanvasModuleRowDesc trash_rows[3] = {{1, 0, 0, 1, mint.c_str()},
                                                  {1, 0, 0, 1, mint.c_str()}, {1, 0, 0, 1, mint.c_str()}};
    CHECK(nodus_headless_set_module_rows(left, trash, trash_rows, 3));
    CHECK(nodus_headless_set_module_stack_contract(left, trash, 1));
    constexpr int copies = 2, requests = 3;
    const char* feed[requests]{"drop_first", "wire_first", "discard"};
    const char* result[copies]{"first_result", "second_result"};
    int recv[copies]{};
    CHECK(nodus_headless_set_module_timing_enabled(right, 1));
    for (int i = 0; i < requests; ++i) {
        const int send = add_module(left, feed[i]);
        std::vector<GP_CanvasModuleRowDesc> rows{{kRowKindInput, 0, 1, 0, nullptr}};
        if (i < copies) {
            rows.push_back({1, 0, 0, 1, dup.c_str()});
            rows.push_back({kRowKindOutput, 0, 1, 0, nullptr});
        }
        rows.push_back({kRowKindOutput, 0, 1, 0, nullptr});
        const int return_row = static_cast<int>(rows.size());
        rows.push_back({1, 0, 0, 1, returns.c_str()});
        CHECK(nodus_headless_set_module_rows(left, send, rows.data(), static_cast<int>(rows.size())));
        CHECK(nodus_headless_set_module_stack_contract(left, send, 1));
        CHECK(nodus_headless_set_module_empty_input(left, send, 1));
        CHECK(nodus_headless_declare_input_port_ex(left, feed[i], send, 0, &fifo));
        CHECK(edge(left, send, kRowPortBase + kRowPortStride * return_row,
                   trash, kRowPortBase + kRowPortStride * i, 4, true));
        if (i == copies) continue;
        recv[i] = pass_table(right, result[i]);
        CHECK(nodus_headless_set_module_stack_contract(right, recv[i], 1));
        CHECK(nodus_headless_set_module_empty_input(right, recv[i], 1));
        CHECK(nodus_headless_declare_output_port_ex(right, result[i], recv[i], 1, &fifo, 0));
        char why[256]{};
        // Output contacts 1 and 2 are in stack order. Only one is wired.
        const int from = i == 0 ? 2 : 1;
        const int wire = nodus_headless_connect_across(left, send, from, right, recv[i], 0,
                                                       result[i], &fifo, why, sizeof(why));
        if (wire < 0) std::fprintf(stderr, "stack tree wire refused: %s\n", why);
        CHECK(wire >= 0);
        if (i == 0) {
            CHECK(nodus_headless_set_wire_plugged(top, wire, 0));
            CHECK(nodus_headless_set_wire_plugged(top, wire, 1));
        }
    }
    uint64_t handles[requests]{};
    for (int i = 0; i < requests; ++i) {
        const uint64_t shape[1]{1};
        handles[i] = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
        const double value = 100.0 + i;
        CHECK(handles[i] && nodus_tensor_write(handles[i], 0, &value, sizeof(value)) == sizeof(value));
    }
    const auto wait_until = [](const auto& done) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!done() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return done();
    };
    // The first board's one-shot publication can precede the receiver's first turn
    // (the camera group mask on startup). The second receiver should still be idle.
    CHECK(nodus_headless_push_token(left, feed[0], &handles[0], sizeof(handles[0])));
    CHECK(nodus_headless_run_start(top, 60.0));
    CHECK(wait_until([&] { return nodus_headless_clock_ticks(top) >= 3; }));
    uint64_t idle_runs = 0; double idle_seconds = 0;
    CHECK(!nodus_headless_get_module_timing(right, recv[1], &idle_runs, &idle_seconds) || idle_runs == 0);
    for (int i = 1; i < requests; ++i)
        CHECK(nodus_headless_push_token(left, feed[i], &handles[i], sizeof(handles[i])));

    uint64_t received[copies]{};
    CHECK(wait_until([&] {
        for (int i = 0; i < copies; ++i) if (!received[i]) {
            size_t bytes = 0;
            nodus_headless_pull_token(right, result[i], &received[i], sizeof(received[i]), &bytes);
        }
        NodusTensorDesc desc{};
        return received[0] && received[1] && nodus_tensor_describe(handles[2], &desc) != NODUS_OK;
    }));
    const uint64_t delivered = nodus_headless_clock_ticks(top);
    CHECK(wait_until([&] { return nodus_headless_clock_ticks(top) >= delivered + 3; }));
    CHECK(nodus_headless_run_stop(top));
    for (int i = 0; i < copies; ++i) {
        CHECK(received[i] == handles[i]);
        double value = 0.;
        CHECK(nodus_tensor_read(received[i], 0, &value, sizeof(value)) == sizeof(value) && value == 100.0 + i);
        uint64_t extra = 0; size_t bytes = 0;
        CHECK(!nodus_headless_pull_token(right, result[i], &extra, sizeof(extra), &bytes));
        uint64_t runs = 0; double seconds = 0;
        CHECK(nodus_headless_get_module_timing(right, recv[i], &runs, &seconds) && runs == 1);
    }
    NodusTensorDesc desc{};
    CHECK(nodus_tensor_describe(handles[2], &desc) != NODUS_OK);
    for (int i = 0; i < copies; ++i) if (received[i]) nodus_tensor_destroy(received[i]);
    nodus_headless_destroy(top);
    std::printf("stack tree wire: single delivery in both copy orders, idle wait, trash returned\n");
}

void supercanvas_network_case(const std::filesystem::path& dir) {
    // Each real child separates local submissions from the addressed deliveries it receives.
    const auto program = dir / "network-member.canvas";
    auto* source = nodus_headless_create();
    for (const auto& [input, output] : {std::pair{"submit", "send"}, std::pair{"receive", "result"}}) {
        const int32_t in = nodus_headless_declare_canvas_port(source, input, kCanvasPortIn, 1);
        const int32_t out = nodus_headless_declare_canvas_port(source, output, kCanvasPortOut, 1);
        const int32_t root = nodus_headless_canvas_root_module(source), pass = pass_table(source, input);
        CHECK(in >= 0 && out >= 0 && root >= 0 && pass >= 0);
        CHECK(nodus_headless_set_module_stack_contract(source, pass, 1));
        CHECK(edge(source, root, in, pass, 0, 8, true));
        CHECK(edge(source, pass, 1, root, out, 8, true));
    }
    CHECK(nodus_headless_save_file(source, program.string().c_str()));
    nodus_headless_destroy(source);

    auto* remote = nodus_headless_create();
    auto* top = nodus_headless_create();
    char why[256]{};
    CHECK(nodus_headless_load_supercanvas(top, program.string().c_str(), 2, 0, why, sizeof(why)));
    CHECK(nodus_headless_load_supercanvas(remote, program.string().c_str(), 2, 0, why, sizeof(why)));
    const int decoy = add_module(top, "link decoy bulk send");
    CHECK(decoy >= 0 && !nodus_headless_supercanvas_link(top, 0, "send", "decoy", 8));

    using namespace nodus::link;
    Key key{};
    random_bytes(key.data(), key.size());
    const auto port = nodus_headless_register_link_host(remote, "stack-peer", "stack-peer", 0, key.data(), 0);
    CHECK(port > 0 && nodus_headless_compose_link_tables(remote, "stack-peer", 0));
    const auto id = new_link_id();
    const auto now = uint64_t(std::time(nullptr));
    const auto ticket = [&](Channel lane) {
        return sign_ticket(make_ticket(lane, Role::Dialer, id, "stack-peer", 7, now, ListenerConfig{}.max_ticket_life), key);
    };
    const auto control = ticket(Channel::Control), bulk = ticket(Channel::Bulk);
    CHECK(nodus_headless_register_link_dialer(top, "stack-dial", "127.0.0.1", uint16_t(port), "stack-peer",
                                              control.data(), bulk.data(), 5000, 0));
    CHECK(nodus_headless_compose_link_tables(top, "stack-dial", 0));
    const NodusSupercanvasLobe left[]{{0, "send", "receive", 11, 22}, {1, "send", "receive", 12, 21}};
    const NodusSupercanvasLobe right[]{{0, "send", "receive", 21, 12}, {1, "send", "receive", 22, 11}};
    CHECK(!nodus_headless_supercanvas_trunk(top, "stack-peer", left, 2, 8));
    CHECK(nodus_headless_supercanvas_trunk(top, "stack-dial", left, 2, 8));
    CHECK(nodus_headless_supercanvas_trunk(remote, "stack-peer", right, 2, 8));
    CHECK(!nodus_headless_supercanvas_trunk(top, "stack-dial", left, 2, 8));
    CHECK(!nodus_headless_supercanvas_link(top, 0, "send", "stack-dial", 8));
    CHECK(nodus_headless_wire_count(top) == 6 && nodus_headless_wire_count(remote) == 6);

    const auto page = dir / "stack-topology.html", peer_page = dir / "stack-peer-topology.html";
    CHECK(nodus_headless_graph_report_begin(top, page.string().c_str(), "stack-top", "Stack top"));
    CHECK(nodus_headless_graph_report_begin(remote, peer_page.string().c_str(), "stack-peer", "Stack peer"));

    const auto turn = [&] {
        nodus_headless_step(top, 1. / 60.);
        nodus_headless_step(remote, 1. / 60.);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    };
    uint64_t counts[16]{};
    int32_t state = 0;
    const auto handshake = std::chrono::steady_clock::now() + std::chrono::seconds(6);
    do {
        turn();
        CHECK(nodus_headless_link_report("stack-dial", &state, counts));
    } while (state != 1 && std::chrono::steady_clock::now() < handshake);
    CHECK(state == 1);
    CHECK(nodus_headless_meter_edges(top, 20000, "stack-link-test"));
    turn();
    NodusHeadlessGraph* members[]{nodus_headless_row_canvas(top, 0, 0), nodus_headless_row_canvas(top, 1, 0),
        nodus_headless_row_canvas(remote, 0, 0), nodus_headless_row_canvas(remote, 1, 0)};
    const uint8_t sent[]{11, 12, 21, 22}, expected[]{22, 21, 12, 11};
    const uint64_t shape[]{1};
    for (int32_t i = 0; i < 4; ++i) {
        const uint64_t handle = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
        CHECK(nodus_tensor_write(handle, 0, &sent[i], 1) == 1);
        CHECK(nodus_headless_canvas_port_publish(members[i], "submit", &handle, sizeof(handle)));
    }
    int32_t deliveries[4]{};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (std::chrono::steady_clock::now() < deadline &&
           std::accumulate(std::begin(deliveries), std::end(deliveries), 0) < 4) {
        turn();
        for (int32_t i = 0; i < 4; ++i) {
            uint64_t arrived = 0;
            size_t size = 0;
            if (!nodus_headless_canvas_port_consume(members[i], "result", &arrived, sizeof(arrived), &size) || !arrived) continue;
            uint8_t value = 0;
            CHECK(size == sizeof(arrived) && nodus_tensor_read(arrived, 0, &value, 1) == 1 && value == expected[i]);
            ++deliveries[i];
            nodus_tensor_destroy(arrived);
        }
    }
    for (const int count : deliveries) CHECK(count == 1);
    CHECK(nodus_headless_link_report("stack-dial", &state, counts) && state == 1 && counts[6] == 2 && counts[7] == 2);
    CHECK(nodus_headless_link_report("stack-peer", &state, counts) && state == 1 && counts[6] == 2 && counts[7] == 2);
    CHECK(nodus_headless_graph_report_finish(top, 1));
    CHECK(nodus_headless_graph_report_finish(remote, 1));
    std::string connection;
    for (const uint8_t n : id) {
        constexpr char hex[] = "0123456789abcdef";
        connection.push_back(hex[n >> 4]);
        connection.push_back(hex[n & 15]);
    }
    for (const auto& report : {page, peer_page}) {
        const auto bytes = read_file(report);
        const std::string text(bytes.begin(), bytes.end());
        CHECK(text.find("\"connection\":\"" + connection + "\"") != std::string::npos);
    }
    nodus_headless_destroy(top);
    nodus_headless_destroy(remote);
    if (!failures) std::puts("supercanvas network: two addressed lobes each way through one registered TCP bulk link");
}

void supercanvas_case(const std::string& row_id, const std::filesystem::path& dir) {
    child_canvas_state(dir, -1);
    const auto program = dir / "child_0_8.nodus.txt", saved = dir / "stack.canvas";
    const auto fifo = float_fifo();
    const auto original = read_file(program);

    const auto verify = [&](NodusHeadlessGraph* top, int wire_count) {
        CHECK(nodus_headless_get_module_count(top) == 3);
        int32_t policy = -1;
        CHECK(nodus_headless_get_module_exec_mode(top, 0, &policy) && policy == 0);
        CHECK(nodus_headless_get_module_exec_mode(top, 1, &policy) && policy == 1);
        auto* left = nodus_headless_row_canvas(top, 0, 0);
        auto* right = nodus_headless_row_canvas(top, 1, 0);
        auto* idle = nodus_headless_row_canvas(top, 2, 0);
        CHECK(left && right && idle && left != right && left != idle && idle != right);
        if (!left || !right || !idle) return;
        CHECK(nodus_headless_canvas_parent(left, nullptr, nullptr) == top);
        CHECK(nodus_headless_canvas_parent(right, nullptr, nullptr) == top);
        if (!wire_count) {
            char why[256]{};
            const int wire = nodus_headless_connect_across(top, 0, kRowPortBase + 1, top, 1, kRowPortBase,
                                                          "sibling", &fifo, why, sizeof(why));
            if (wire < 0) std::fprintf(stderr, "%s\n", why);
            CHECK(wire >= 0);
        }
        CHECK(nodus_headless_wire_count(top) == 1);
        const float expected = 42.25f;
        CHECK(nodus_headless_canvas_port_publish(left, "in", &expected, sizeof(expected)));
        float result = 0.0f;
        size_t bytes = 0;
        bool arrived = false;
        for (int i = 0; i < 32 && !arrived; ++i) {
            nodus_headless_step(top, 1.0 / 60.0);
            while (nodus_headless_canvas_port_consume(right, "out", &result, sizeof(result), &bytes) && bytes) {
                CHECK(bytes == sizeof(result));
                if (result == expected) arrived = true;
                else CHECK(result == 0.0f);  // the ordinary stack Input yields zero on an idle tick
            }
            while (nodus_headless_canvas_port_consume(idle, "out", &result, sizeof(result), &bytes) && bytes)
                CHECK(bytes == sizeof(result) && result == 0.0f);
        }
        CHECK(arrived);
        char place[256]{};
        const auto pass = nodus_headless_find_place(right, "pass", nullptr);
        CHECK(pass >= 0 && nodus_headless_place_of(right, pass, place, sizeof(place)) > 0);
        NodusHeadlessGraph* resolved{};
        CHECK(nodus_headless_find_place(top, place, &resolved) == pass && resolved == right);
    };
    auto* top = nodus_headless_create();
    char why[256]{};
    CHECK(nodus_headless_load_supercanvas(top, program.string().c_str(), 3, 0, why, sizeof(why)));
    CHECK(nodus_headless_set_module_exec_mode(top, 1, 1));
    verify(top, 0);
    const int64_t size = nodus_headless_timing_reading(top, nullptr, 0);
    CHECK(size > 0);
    if (size > 0) {
        std::vector<uint8_t> bytes(static_cast<size_t>(size));
        CHECK(nodus_headless_timing_reading(top, bytes.data(), size) == size);
        nodus::canvas_hook::Result result{};
        nodus::canvas_hook::TimingSnapshot snapshot;
        const bool decoded = nodus::canvas_hook::decode_timing_snapshot(bytes.data(), bytes.size(), result, snapshot);
        CHECK(decoded);
        if (decoded) {
            CHECK(snapshot.canvases.size() == 4);
            CHECK(std::count_if(snapshot.tables.begin(), snapshot.tables.end(), [](const auto& table) {
                return (table.head.flags & nodus::canvas_hook::timing_table_supercanvas_member) != 0;
            }) == 3);
            const auto serialized = house_load::GraphDump::snapshot_entry("stack", "Stack fixture", true, 0., 0, snapshot);
            std::ofstream graph(dir / "stack-graph.json");
            graph << serialized;
            CHECK(!serialized.empty() && graph.good());
        }
    }
    CHECK(nodus_headless_save_file(top, saved.string().c_str()));
    nodus_headless_destroy(top);
    auto* again = nodus_headless_create();
    CHECK(nodus_headless_load_file(again, saved.string().c_str()));
    verify(again, 1);
    nodus_headless_destroy(again);
    CHECK(read_file(program) == original);
    std::printf("supercanvas: three independent holders, local FIFO and save/reload (%s)\n", row_id.c_str());
}

nodus::graph_policy::Policy policy_make(nodus::graph_policy::Command c, uint64_t topology) {
    nodus::graph_policy::Policy p;
    p.head.command = uint32_t(c); p.head.topology = topology;
    return p;
}
struct PolicyAnswer { nodus::graph_policy::Receipt receipt; nodus::graph_policy::Policy policy; };
PolicyAnswer policy_call(NodusHeadlessGraph* g, const nodus::graph_policy::Policy& p) {
    namespace gp = nodus::graph_policy;
    const auto bytes = gp::encode(p);
    std::vector<uint8_t> out(1 << 20);
    const int64_t n = nodus_headless_graph_policy(g, bytes.data(), int64_t(bytes.size()), out.data(), int64_t(out.size()));
    PolicyAnswer a{};
    CHECK(n >= int64_t(sizeof(a.receipt)) && n <= int64_t(out.size()));
    std::memcpy(&a.receipt, out.data(), sizeof(a.receipt));
    if (n > int64_t(sizeof(a.receipt))) CHECK(gp::decode(out.data() + sizeof(a.receipt), size_t(n) - sizeof(a.receipt), a.policy));
    return a;
}
// A Free table's clock linked to another canvas's ticks, and to every third packet of a path; kept by a save.
void linked_clock_case(const char* tool_id, const std::filesystem::path& dir) {
    namespace gp = nodus::graph_policy;
    auto* g = nodus_headless_create();
    CHECK(g);
    const int sender = pass_table(g, "sender"), reader = pass_table(g, "reader"), by_path = pass_table(g, "by path"), by_tick = pass_table(g, "by tick"), holder = add_module(g, "holder");
    const auto state = child_canvas_state(dir, -1);
    const int32_t row = nodus_headless_bind_plugin_tool(g, holder, tool_id);
    CHECK(row >= 0 && nodus_headless_set_row_state(g, holder, row, state.data(), state.size()));
    CHECK(nodus_headless_set_module_exec_skip_count(g, holder, 1));       // the canvas in it ticks every second tick
    const auto fifo = float_fifo();
    const int data = nodus_headless_declare_canvas_port(g, "data", kCanvasPortIn, 0), root = nodus_headless_canvas_root_module(g);
    const GP_CanvasEdgeDesc in{root, data, sender, 0}, over{sender, 1, reader, 0};
    const int a = nodus_headless_add_edge(g, &in, 0), path = nodus_headless_add_edge(g, &over, 0);
    CHECK(a >= 0 && path >= 0 && nodus_headless_configure_edge_fifo(g, a, &fifo) && nodus_headless_configure_edge_fifo(g, path, &fifo));
    nodus_headless_set_module_timing_enabled(g, 1);
    nodus_headless_step(g, 1.0 / 60.0);

    const auto seen = policy_call(g, policy_make(gp::Command::current, 0));
    int32_t inner = -1;
    for (const auto& t : seen.policy.tables) inner = std::max(inner, t.canvas);
    CHECK(inner == 1);
    int32_t held_by = -1;
    auto p = policy_make(gp::Command::apply, seen.receipt.topology);
    for (const auto& [module, clock, skip] : {std::array{by_path, gp::follow_path(0, path), 2}, std::array{by_tick, gp::follow_tick(inner), 0}}) {
        gp::Table t;
        t.canvas = 0; t.module = module; t.mode = 3; t.clock = clock; t.skip = skip;
        p.tables.push_back(t);
    }
    CHECK(policy_call(g, p).receipt.status == 1);
    // How many threads share the inner canvas's tick, by the table that holds it: read back, undone, kept in the file.
    {
        gp::Table t;
        for (const auto& x : seen.policy.tables) if (x.canvas == 0 && t.module < 0) {
            auto q = policy_make(gp::Command::apply, seen.receipt.topology);
            q.head.trial_ticks = 100;
            t.canvas = 0; t.module = x.module; t.workers = 3;
            q.tables = {t};
            if (policy_call(g, q).receipt.status != 1) t.module = -1;   // it holds no canvas: refused, and nothing is on trial
        }
        CHECK(t.module >= 0);
        const auto workers = [&](NodusHeadlessGraph* of) { for (const auto& x : policy_call(of, policy_make(gp::Command::current, 0)).policy.tables) if (x.canvas == 0 && x.module == t.module) return x.workers; return -9; };
        CHECK(workers(g) == 3);
        CHECK(policy_call(g, policy_make(gp::Command::revert, seen.receipt.topology)).receipt.status == 1 && workers(g) == 0);
        auto q = policy_make(gp::Command::apply, seen.receipt.topology);
        t.workers = 5; q.tables = {t};
        CHECK(policy_call(g, q).receipt.status == 1 && workers(g) == 5);
        held_by = t.module;
    }
    const auto check = [&](NodusHeadlessGraph* of, const char* when) {
        const auto now = policy_call(of, policy_make(gp::Command::current, 0)).policy;
        for (const auto& x : now.tables) if (x.canvas == 0 && x.module == held_by) CHECK(x.workers == 5);
        for (const auto& t : now.tables) if (t.canvas == 0) {
            if (t.module == by_path) CHECK(t.clock == gp::follow_path(0, path));
            if (t.module == by_tick) CHECK(t.clock == gp::follow_tick(inner));
        }
        const auto runs = [&](int m) { uint64_t n = 0; double s = 0; nodus_headless_get_module_timing(of, m, &n, &s); return n; };
        const auto turn = [&](int n) {
            while (n--) { nodus_headless_step(of, 1.0 / 60.0); std::this_thread::sleep_for(std::chrono::milliseconds(4)); }
        };
        turn(4);
        const uint64_t p0 = runs(by_path), t0 = runs(by_tick);
        turn(30);                                             // the sender's Output row sends one packet a tick
        const uint64_t p1 = runs(by_path) - p0, t1 = runs(by_tick) - t0;
        std::printf("linked clocks, %s: %llu runs by every third of 30 packets, %llu by 30 ticks of a canvas that takes every second\n", when,
                    (unsigned long long)p1, (unsigned long long)t1);
        CHECK(p1 >= 9 && p1 <= 11 && t1 >= 14 && t1 <= 16);
    };
    check(g, "as set");
    const auto file = (dir / "clock-links.canvas").string();
    CHECK(nodus_headless_save_file(g, file.c_str()));
    auto* again = nodus_headless_create();
    CHECK(again && nodus_headless_load_file(again, file.c_str()));
    nodus_headless_set_module_timing_enabled(again, 1);
    nodus_headless_step(again, 1.0 / 60.0);
    check(again, "loaded");
    nodus_headless_destroy(again);
    nodus_headless_destroy(g);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: canvas_row_test <work dir>\n"); return 2; }
    const auto dir = std::filesystem::path(argv[1]) / ("canvas_row_test_" + std::to_string(::time(nullptr)));
    std::filesystem::create_directories(dir);
    if (argc==3 && std::string(argv[2])=="--wide-boundary") {
        wide_boundary_case(dir);
        return failures?1:0;
    }
    const std::string row_id = headless_rows::build_named("canvas_row", dir / "module_library");
    if (row_id.empty()) return 2;
    const char* tool_id = row_id.c_str();
    if (argc == 3 && std::string(argv[2]) == "--supercanvas") {
        supercanvas_case(row_id, dir);
        supercanvas_network_case(dir);
        return failures ? 1 : 0;
    }
    if (argc == 3 && std::string(argv[2]) == "--stack-tree") {
        stack_tree_wire_case(tool_id, dir);
        return failures ? 1 : 0;
    }
    run_case(tool_id, dir, -1, "respects the tick:");
    run_case(tool_id, dir, 3, "free-runs:");
    custody_case(dir);
    wide_boundary_case(dir);
    path_case(dir);
    tensor_custody_case(dir);
    across_case(tool_id, dir);
    declared_case(tool_id, dir);
    clock_case(tool_id, dir);
    linked_clock_case(tool_id, dir);
    pause_case(tool_id, dir);
    stack_tree_wire_case(tool_id, dir);

    if (failures) { std::fprintf(stderr, "%d check(s) failed\n", failures); return 1; }
    std::printf("OK\n");
    return 0;
}
