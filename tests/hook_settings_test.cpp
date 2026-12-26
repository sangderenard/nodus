// The canvas hook port's settings operations (include/canvas_hook.h SetEdgeContract, SetPortEmpty, SetLoopback): a
// table asks its own canvas, on the edge that ends at the canvas's hook port, to change another table's settings, and
// the canvas applies them after its tick with its own operators. A request for the wrong table is refused.
//
//   requests (canvas IN) -> asker: Input | Output -> hooks (canvas HOOK)
//   data (canvas IN)     -> target: Input | Output
#include "canvas_hook.h"
#include "graph_policy.h"
#include "nodus_headless_abi.h"
#include "port_empty.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

NodusHeadlessFifoConfig tensor_fifo() {
    return NodusHeadlessFifoConfig{8, 8, 0, nodus_headless_abstract_tensor_type_id(), 2, 0, 0};
}

int table(NodusHeadlessGraph* g, const char* label) {
    GP_CanvasModuleDesc d{};
    d.w = 300; d.h = 200;
    std::snprintf(d.label, sizeof(d.label), "%s", label);
    const int m = nodus_headless_add_module(g, &d);
    const GP_CanvasModuleRowDesc rows[2] = {{0, 0, 1, 0, nullptr}, {2, 0, 1, 0, nullptr}};
    CHECK(m >= 0 && nodus_headless_set_module_rows(g, m, rows, 2) && nodus_headless_set_module_stack_contract(g, m, 1));
    return m;
}

void ask(NodusHeadlessGraph* g, nodus::canvas_hook::Op op, int32_t module, int32_t a, int32_t b, const void* data,
         size_t bytes, const std::string& text = "") {
    const auto req = nodus::canvas_hook::request(op, 7, module, -1, a, b, text, data, bytes);
    const uint64_t shape[1] = {req.size()};
    const uint64_t t = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
    CHECK(t && nodus_tensor_write(t, 0, req.data(), req.size()) == static_cast<int64_t>(req.size()));
    CHECK(nodus_headless_canvas_port_publish(g, "requests", &t, sizeof(t)));
    for (int k = 0; k < 3; ++k) nodus_headless_step(g, 1.0 / 60.0);
}
namespace gp = nodus::graph_policy;
struct Answer { gp::Receipt receipt; gp::Policy policy; };
Answer call(NodusHeadlessGraph* g, const gp::Policy& p) {
    const auto bytes = gp::encode(p);
    std::vector<uint8_t> out(sizeof(gp::Receipt));
    int64_t n = nodus_headless_graph_policy(g, bytes.data(), int64_t(bytes.size()), out.data(), int64_t(out.size()));
    CHECK(n >= int64_t(sizeof(gp::Receipt)));
    if (n > int64_t(out.size())) {
        out.resize(size_t(n));
        CHECK(nodus_headless_graph_policy(g, bytes.data(), int64_t(bytes.size()), out.data(), n) == n);
    }
    Answer a;
    std::memcpy(&a.receipt, out.data(), sizeof(a.receipt));
    if (out.size() > sizeof(a.receipt)) CHECK(gp::decode(out.data() + sizeof(a.receipt), out.size() - sizeof(a.receipt), a.policy));
    return a;
}
gp::Policy make(gp::Command c, uint64_t topology, uint32_t trial = 0) {
    gp::Policy p;
    p.head.command = uint32_t(c); p.head.topology = topology; p.head.trial_ticks = trial;
    return p;
}
int32_t is(const gp::Receipt& r) { return r.status; }
constexpr int32_t done = 1, stale = -1, range = -2, conflict = -3, open_trial = -4, none = -5;

void graph_policy(NodusHeadlessGraph* g, int target, int edge) {
    const auto seen = call(g, make(gp::Command::current, 0));
    CHECK(is(seen.receipt) == done && seen.receipt.topology);
    const uint64_t topology = seen.receipt.topology;
    size_t t = SIZE_MAX, e = SIZE_MAX;
    for (size_t i = 0; i < seen.policy.tables.size(); ++i)
        if (seen.policy.tables[i].canvas == 0 && seen.policy.tables[i].module == target) t = i;
    for (size_t i = 0; i < seen.policy.paths.size(); ++i)
        if (seen.policy.paths[i].canvas == 0 && seen.policy.paths[i].index == edge) e = i;
    CHECK(t != SIZE_MAX && e != SIZE_MAX);
    if (t == SIZE_MAX || e == SIZE_MAX) return;
    const auto was_t = seen.policy.tables[t];
    const auto was_e = seen.policy.paths[e];
    const auto now = [&] { return call(g, make(gp::Command::current, topology)).policy; };
    const auto same = [&](const gp::Policy& p) {
        return !std::memcmp(p.tables.data(), seen.policy.tables.data(), p.tables.size() * sizeof(gp::Table)) &&
               !std::memcmp(p.paths.data(), seen.policy.paths.data(), p.paths.size() * sizeof(gp::Path));
    };

    // What it answers can be sent back whole: nothing changes and no worker is stopped.
    auto p = seen.policy;
    p.head = make(gp::Command::apply, topology).head;
    auto r = call(g, p).receipt;
    CHECK(is(r) == done && !r.tables_changed && !r.paths_changed && !r.canvases_suspended);

    // One bad record after good ones: nothing is set, and the answer names it.
    p = make(gp::Command::apply, topology);
    p.tables.push_back({0, target, 1, 4, 1, 1});
    p.paths.push_back({0, edge, 1000000, gp::kLeave, gp::kLeave, gp::kLeave});
    r = call(g, p).receipt;
    CHECK(is(r) == range && r.record == 1 && same(now()));
    p.paths.clear(); p.tables[0].mode = 7;
    CHECK(is(call(g, p).receipt) == range && same(now()));
    p.tables[0].mode = 1; p.tables[0].level = 65;
    CHECK(is(call(g, p).receipt) == range && same(now()));
    p.tables[0].level = 0; p.tables.push_back({0, target, 2});
    CHECK(is(call(g, p).receipt) == conflict && same(now()));
    p.head.topology ^= 1;
    r = call(g, p).receipt;
    CHECK(is(r) == stale && r.topology == topology && same(now()));

    // A change on trial, not confirmed: undone at its tick, every setting as it was.
    p = make(gp::Command::apply, topology, 4);
    p.tables.push_back({0, target, was_t.mode == 1 ? 0 : 1, 3, 1, 16667, gp::kLeave, gp::kLeave, 2, 5000});   // its jobs stripped two levels, back within 5 ms
    p.paths.push_back({0, edge, was_e.keep == 2 ? 3 : 2, was_e.on_change ? 0 : 1, 2, gp::kLeave});
    r = call(g, p).receipt;
    CHECK(is(r) == done && r.tables_changed == 1 && r.paths_changed == 1 && r.trial_ticks_left == 4 && !same(now()));
    CHECK(is(call(g, p).receipt) == open_trial);
    for (int k = 0; k < 3; ++k) nodus_headless_step(g, 1.0 / 60.0);
    CHECK(!same(now()));
    nodus_headless_step(g, 1.0 / 60.0);
    CHECK(same(now()) && call(g, make(gp::Command::current, 0)).receipt.trials_expired == 1);
    CHECK(is(call(g, make(gp::Command::confirm, topology)).receipt) == none);
    // Undone when asked, and kept when confirmed.
    CHECK(is(call(g, p).receipt) == done && is(call(g, make(gp::Command::revert, topology)).receipt) == done && same(now()));
    CHECK(is(call(g, p).receipt) == done && is(call(g, make(gp::Command::confirm, topology)).receipt) == done);
    for (int k = 0; k < 8; ++k) nodus_headless_step(g, 1.0 / 60.0);
    CHECK(!same(now()));
    // What it was built with is known while it differs, across a save too, and a trial open at a save is not in the file.
    const auto built = [&](NodusHeadlessGraph* of) { return call(of, make(gp::Command::built, 0)).policy; };
    CHECK(same(built(g)));
    {
        const char* file = "hook_settings_test.canvas";
        const auto kept = now();
        auto more = make(gp::Command::apply, topology, 1000);
        more.tables.push_back({0, target, gp::kLeave, 9});
        CHECK(is(call(g, more).receipt) == done && nodus_headless_save_file(g, file));
        CHECK(is(call(g, make(gp::Command::confirm, topology)).receipt) == none);
        auto* again = nodus_headless_create();
        CHECK(nodus_headless_load_file(again, file));
        const auto loaded = call(again, make(gp::Command::current, 0));
        const auto alike = [](const gp::Policy& a, const gp::Policy& b) {
            const auto d = gp::differing(a, b);
            return a.tables.size() == b.tables.size() && a.paths.size() == b.paths.size() && d.tables.empty() && d.paths.empty();
        };
        CHECK(alike(loaded.policy, kept) && alike(built(again), seen.policy) && !alike(loaded.policy, seen.policy));
        auto back = gp::differing(loaded.policy, built(again));
        CHECK(back.tables.size() == 1 && back.paths.size() == 1);
        back.head = make(gp::Command::apply, loaded.receipt.topology).head;
        CHECK(is(call(again, back).receipt) == done && alike(call(again, make(gp::Command::current, 0)).policy, seen.policy));
        nodus_headless_destroy(again);
        std::remove(file);
    }
    p = seen.policy;
    p.head = make(gp::Command::apply, topology).head;
    CHECK(is(call(g, p).receipt) == done && same(now()));

    // A queue's length: longer, shorter, too short for what it keeps, undone and as built.
    {
        const auto length = [&](int32_t n, int32_t keep = gp::kLeave, uint32_t trial = 0) {
            auto q = make(gp::Command::apply, topology, trial);
            gp::Path x; x.canvas = 0; x.index = edge; x.length = n; x.keep = keep;
            q.paths.push_back(x);
            return is(call(g, q).receipt);
        };
        const auto at = [&] { return now().paths[e]; };
        const int32_t first = was_e.length;
        CHECK(first > 1 && length(first + 5, first + 5) == done && at().length == first + 5 && at().keep == first + 5);
        CHECK(length(2) == range && at().length == first + 5);           // it keeps more than that
        CHECK(length(2, 1) == done && at().length == 2 && at().keep == 1);
        CHECK(length(0) == range && length(1 << 30) == range && length(2, 3) == range);
        CHECK(length(40, 30, 2) == done && at().length == 40 && at().keep == 30);
        for (int k = 0; k < 2; ++k) nodus_headless_step(g, 1.0 / 60.0);
        CHECK(at().length == 2 && at().keep == 1 && built(g).paths[e].length == first);
        const char* file = "hook_settings_length.canvas";
        CHECK(nodus_headless_save_file(g, file));
        auto* again = nodus_headless_create();
        CHECK(nodus_headless_load_file(again, file));
        CHECK(call(again, make(gp::Command::current, 0)).policy.paths[e].length == 2 && built(again).paths[e].length == first);
        nodus_headless_destroy(again);
        std::remove(file);
        p = seen.policy;
        p.head = make(gp::Command::apply, topology).head;
        CHECK(is(call(g, p).receipt) == done && same(now()));
    }

    // Through the hook port, from a table, while the target's worker is Free: the workers stop for the change.
    CHECK(nodus_headless_set_module_exec_mode(g, target, 3));
    for (int k = 0; k < 2; ++k) nodus_headless_step(g, 1.0 / 60.0);
    p = make(gp::Command::apply, topology);
    p.tables.push_back({0, target, 0, 0, 0, 0});
    const auto data = gp::encode(p);
    ask(g, nodus::canvas_hook::Op::SetGraphPolicy, -1, -1, -1, data.data(), data.size());
    CHECK(now().tables[t].mode == 0);

    // Cost of a switch back and forth, and of the whole graph sent unchanged.
    uint64_t change = 0, echo = 0;
    for (int k = 0; k < 200; ++k) {
        p.tables[0].mode = k & 1 ? 0 : 1;
        change += call(g, p).receipt.apply_ns;
        auto all = now();
        all.head = make(gp::Command::apply, topology).head;
        echo += call(g, all).receipt.apply_ns;
    }
    std::printf("policy: one change %.1f us, whole graph unchanged %.1f us\n", change / 200e3, echo / 200e3);
    // A table added is a new numbering.
    table(g, "later");
    CHECK(is(call(g, p).receipt) == stale);
}
void run_profiles(NodusHeadlessGraph* g, int target) {
    const auto action = [&](NodusHeadlessGraph* at, gp::ProfileAction op, const char* name, int32_t trial = 0) {
        ask(at, nodus::canvas_hook::Op::RunProfile, -1, int32_t(op), trial, nullptr, 0, name);
    };
    const auto mode = [&](NodusHeadlessGraph* at) {
        int32_t value = -10;
        CHECK(nodus_headless_get_module_exec_mode(at, target, &value));
        return value;
    };
    const auto before = mode(g);
    action(g, gp::ProfileAction::capture, "Original");
    CHECK(nodus_headless_set_module_exec_mode(g, target, before == 1 ? 0 : 1));
    const auto other = mode(g);
    action(g, gp::ProfileAction::capture, "Another workload");
    const char* file = "hook_settings_profiles.canvas";
    CHECK(nodus_headless_save_file(g, file));
    auto* loaded = nodus_headless_create();
    CHECK(nodus_headless_load_file(loaded, file) && mode(loaded) == other);
    action(loaded, gp::ProfileAction::activate, "Original", 12);
    CHECK(mode(loaded) == before);
    for (int k = 0; k < 12; ++k) nodus_headless_step(loaded, 1.0 / 60.);
    CHECK(mode(loaded) == other);
    action(loaded, gp::ProfileAction::activate, "Original");
    CHECK(mode(loaded) == before);
    action(loaded, gp::ProfileAction::activate, "Another workload");
    CHECK(mode(loaded) == other);
    CHECK(table(loaded, "new topology") >= 0);
    action(loaded, gp::ProfileAction::activate, "Original");
    CHECK(mode(loaded) == other);
    nodus_headless_destroy(loaded);
    std::remove(file);
    action(g, gp::ProfileAction::activate, "Original");
    CHECK(mode(g) == before);
}
}  // namespace

int main() {
    NodusHeadlessGraph* g = nodus_headless_create();
    const int asker = table(g, "asker"), target = table(g, "target");
    const int requests = nodus_headless_declare_canvas_port(g, "requests", 1, 0);
    const int hooks = nodus_headless_declare_canvas_port(g, "hooks", 2, 0);
    const int data = nodus_headless_declare_canvas_port(g, "data", 1, 0);
    const int root = nodus_headless_canvas_root_module(g);
    const NodusHeadlessFifoConfig fifo = tensor_fifo();
    const GP_CanvasEdgeDesc e_req{root, requests, asker, 0}, e_hook{asker, 1, root, hooks}, e_data{root, data, target, 0};
    const int32_t a = nodus_headless_add_edge(g, &e_req, 0), b = nodus_headless_add_edge(g, &e_hook, 0),
                  c = nodus_headless_add_edge(g, &e_data, 0);
    CHECK(a >= 0 && b >= 0 && c >= 0 && nodus_headless_configure_edge_fifo(g, a, &fifo) &&
          nodus_headless_configure_edge_fifo(g, b, &fifo) && nodus_headless_configure_edge_fifo(g, c, &fifo));

    // Port empty: the target's Input contact 0 to hold.
    ask(g, nodus::canvas_hook::Op::SetPortEmpty, target, 0, nodus::kPortEmptyHold, nullptr, 0);
    int32_t setting = -1;
    uint64_t report[3] = {};
    CHECK(nodus_headless_get_port_empty(g, target, 0, &setting, report) && setting == nodus::kPortEmptyHold);
    std::printf("%s port empty set through the hook\n", setting == nodus::kPortEmptyHold ? "ok  " : "FAIL");

    // Loopback with a policy.
    NodusHeadlessLoopbackPolicy policy{1, 0, 5, 0.0};
    ask(g, nodus::canvas_hook::Op::SetLoopback, target, 1, 0, &policy, sizeof(policy));
    int32_t on = 0;
    NodusHeadlessLoopbackPolicy got{};
    CHECK(nodus_headless_get_module_stack_loopback(g, target, &on) && on == 1);
    CHECK(nodus_headless_get_module_loopback_policy(g, target, &got) && got.order == 1 && got.expire_ticks == 5);
    std::printf("%s loopback and its policy set through the hook\n", on == 1 && got.expire_ticks == 5 ? "ok  " : "FAIL");

    // The data edge's contract: on change, hold when empty.
    NodusCableContract contract{};
    CHECK(nodus_headless_get_edge_contract(g, c, &contract));
    contract.on_change = 1;
    contract.empty = nodus::kPortEmptyHold;
    ask(g, nodus::canvas_hook::Op::SetEdgeContract, target, c, 0, &contract, sizeof(contract));
    NodusCableContract now{};
    CHECK(nodus_headless_get_edge_contract(g, c, &now) && now.on_change == 1);
    std::printf("%s edge contract set through the hook\n", now.on_change == 1 ? "ok  " : "FAIL");

    // Refused: the same contract named for the wrong table (the asker does not read that edge).
    contract.on_change = 0;
    ask(g, nodus::canvas_hook::Op::SetEdgeContract, asker, c, 0, &contract, sizeof(contract));
    CHECK(nodus_headless_get_edge_contract(g, c, &now) && now.on_change == 1);
    std::printf("%s a contract for an edge the named table does not read is refused\n", now.on_change == 1 ? "ok  " : "FAIL");

    // A Free table: the hook switches it to Sequential for one tick, applies the request, and puts it back in Free.
    CHECK(nodus_headless_set_module_exec_mode(g, target, 3));
    for (int k = 0; k < 2; ++k) nodus_headless_step(g, 1.0 / 60.0);
    ask(g, nodus::canvas_hook::Op::SetPortEmpty, target, 0, nodus::kPortEmptySkip, nullptr, 0);
    int32_t mode = -1;
    CHECK(nodus_headless_get_port_empty(g, target, 0, &setting, report) && setting == nodus::kPortEmptySkip);
    CHECK(nodus_headless_get_module_exec_mode(g, target, &mode) && mode == 3);
    std::printf("%s a Free table's setting applied through the hook, and the table back in Free\n",
                setting == nodus::kPortEmptySkip && mode == 3 ? "ok  " : "FAIL");

    // A table can request a path policy while the path's worker is Free.
    // The requested policy has its own mode, independent of the asker's mode.
    const auto route = "\"\" " + std::to_string(c) + " 0 0 2 -2 0";
    ask(g, nodus::canvas_hook::Op::SetPathPolicy, -1, -1, -1, nullptr, 0, route);
    CHECK(nodus_headless_get_edge_contract(g, c, &now) && now.fifo.top_k == 0 && now.empty == 2);
    CHECK(nodus_headless_get_module_exec_mode(g, target, &mode) && mode == 0);
    const auto restore = "\"\" " + std::to_string(c) + " 0 0 4 -2 3";
    ask(g, nodus::canvas_hook::Op::SetPathPolicy, -1, -1, -1, nullptr, 0, restore);
    CHECK(nodus_headless_get_port_empty(g, target, 0, &setting, report) && setting == 4);
    CHECK(nodus_headless_get_module_exec_mode(g, target, &mode) && mode == 3);

    graph_policy(g, target, c);
    run_profiles(g, target);
    nodus_headless_destroy(g);
    std::printf("%d failures\n", failures);
    return failures ? 1 : 0;
}
