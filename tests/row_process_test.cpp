// A row moved into a process of its own and back while its graph runs (row_process.h), and what that costs.
//   row_process_test <work folder> <apart_row library>
#include "canvas_hook.h"
#include "graph_policy.h"
#include "nodus_headless_abi.h"
#include "plugin_manager.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <process.h>
#include <sstream>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

namespace fs = std::filesystem;
using nodus::canvas_hook::Op;
namespace {
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)
NodusHeadlessGraph* g = nullptr;
struct Answer { int32_t status = 0, value = 0; std::string text; };
void step(int n) { for (int i = 0; i < n; ++i) nodus_headless_step(g, 1. / 60.); }

Answer ask(Op op, int32_t a, int32_t b, const std::string& text) {
    const auto req = nodus::canvas_hook::request(op, 7, -1, -1, a, b, text, nullptr, 0);
    const uint64_t shape[1] = {req.size()}, t = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
    nodus_tensor_write(t, 0, req.data(), req.size());
    CHECK(nodus_headless_canvas_port_publish(g, "requests", &t, sizeof(t)));
    Answer out;
    for (int k = 0; k < 8; ++k) {
        step(1);
        uint64_t h = 0;
        size_t n = 0;
        if (!nodus_headless_canvas_port_consume(g, "results", &h, sizeof(h), &n) || !h) continue;
        NodusTensorDesc d{};
        nodus_tensor_describe(h, &d);
        std::vector<uint8_t> r(size_t(d.shape[0]));
        nodus_tensor_read(h, 0, r.data(), r.size());
        nodus_tensor_destroy(h);
        nodus::canvas_hook::Result head;
        std::memcpy(&head, r.data(), sizeof(head));
        out.status = head.status; out.value = head.value;
        out.text.assign(r.begin() + sizeof(head), r.end());
        return out;
    }
    CHECK(!"an answer");
    return out;
}
bool has(const Answer& a, const char* what) { return a.text.find(what) != std::string::npos; }
// The row's version changed, with the graph running on meanwhile; how it went.
Answer replace(const std::string& library, int how) {
    CHECK(ask(Op::ReplaceRows, 0, how, "apart_row\n" + library).status == 1);
    Answer a;
    for (int k = 0; k < 3000; ++k) {
        a = ask(Op::RowVersion, 0, 0, "apart_row");
        if (!has(a, "\"state\":\"waiting\"")) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return a;
}
int table(const char* label, const std::vector<GP_CanvasModuleRowDesc>& rows) {
    GP_CanvasModuleDesc d{};
    d.w = 300; d.h = 200;
    std::snprintf(d.label, sizeof(d.label), "%s", label);
    const int m = nodus_headless_add_module(g, &d);
    CHECK(m >= 0 && nodus_headless_set_module_rows(g, m, rows.data(), int(rows.size())) && nodus_headless_set_module_stack_contract(g, m, 1));
    return m;
}

struct Said { bool came = false, same = false; int first = -1; int64_t pid = 0, runs = 0, level = 0, budget = 0; };
void put(uint64_t t) { CHECK(nodus_headless_canvas_port_publish(g, "given", &t, sizeof(t))); }
uint64_t tensor(int first, uint64_t bytes) {
    const uint64_t shape[1] = {bytes}, t = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
    nodus_tensor_zero(t, 0, 0);
    const uint8_t v = uint8_t(first);
    nodus_tensor_write(t, 0, &v, 1);
    return t;
}
// One tensor through the row; what came back, both let go of unless `keep`.
Said through(uint64_t t, bool keep = false, int ticks = 12) {
    Said s;
    put(t);
    for (int k = 0; k < ticks && !s.came; ++k) {
        step(1);
        uint64_t h = 0, made = 0;
        size_t n = 0;
        if (!nodus_headless_canvas_port_consume(g, "same", &h, sizeof(h), &n)) continue;
        s.came = true;
        s.same = h == t;
        uint8_t v = 0;
        nodus_tensor_read(h, 0, &v, 1);
        s.first = v;
        if (!keep) nodus_tensor_destroy(h);
        if (nodus_headless_canvas_port_consume(g, "made", &made, sizeof(made), &n)) {
            int64_t say[4] = {};
            nodus_tensor_read(made, 0, say, sizeof(say));
            s.pid = say[0]; s.runs = say[1]; s.level = say[2]; s.budget = say[3];
            nodus_tensor_destroy(made);
        }
    }
    return s;
}
template <class F> double us_each(int n, F&& f) {
    const auto t = std::chrono::steady_clock::now();
    for (int i = 0; i < n; ++i) f();
    return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t).count() / n;
}
void cost(const char* where) {
    std::printf("%s: %.1f us a tick with nothing waiting", where, us_each(2000, [] { step(1); }));
    // Fewer than 250: the row adds one to the first byte every time.
    for (const auto& [bytes, runs] : {std::pair<uint64_t, int>{64, 200}, {3686400, 100}}) {
        const uint64_t t = tensor(0, bytes);
        int came = 0;
        const double us = us_each(runs, [&] { came += through(t, true).came; });
        CHECK(came == runs);
        std::printf(", %.1f us for a %llu byte tensor there and back", us, static_cast<unsigned long long>(bytes));
        nodus_tensor_destroy(t);
    }
    std::printf("\n");
}
// The table's settings changed as the editors change them; what they are after.
template <class F> nodus::graph_policy::Table set(int target, F&& change) {
    namespace gp = nodus::graph_policy;
    const auto call = [](const gp::Policy& p, std::vector<uint8_t>& out) {
        const auto bytes = gp::encode(p);
        out.assign(1 << 16, 0);
        out.resize(size_t(nodus_headless_graph_policy(g, bytes.data(), int64_t(bytes.size()), out.data(), int64_t(out.size()))));
        gp::Receipt r;
        std::memcpy(&r, out.data(), sizeof(r));
        CHECK(r.status == 1);
        return r;
    };
    std::vector<uint8_t> out;
    gp::Policy p, now;
    p.head.topology = call(p, out).topology;
    p.head.command = uint32_t(gp::Command::apply);
    p.tables.push_back({0, target});
    change(p.tables[0]);
    call(p, out);
    call(gp::Policy{}, out);
    CHECK(gp::decode(out.data() + sizeof(gp::Receipt), out.size() - sizeof(gp::Receipt), now));
    for (const auto& t : now.tables) if (t.canvas == 0 && t.module == target) return t;
    CHECK(!"the table");
    return {};
}
// How much the table takes in one run.
void batch(int target, int most) { CHECK(set(target, [&](auto& t) { t.batch = most; }).batch == most); }
// How far the jobs a row of the table hands out are to be stripped, as the row is told it.
void stress(int target) {
    for (const auto& [level, budget] : {std::pair{3, 0}, {0, 5000}, {64, 2000000000}, {0, 0}}) {
        const auto is = set(target, [&, level = level, budget = budget](auto& t) { t.level = level; t.budget = budget; });
        CHECK(is.level == level && is.budget == budget);
        const auto s = through(tensor(3, 64));
        CHECK(s.came && s.level == level && s.budget == budget);
    }
}
// How many of five waiting tensors one tick takes, each once and in order.
int taken(int first) {
    for (int i = 0; i < 5; ++i) put(tensor(first - (i && first == 240 ? 100 : 0) + i, 64));
    int came = 0, in_one = 0;
    for (int k = 0; k < 12; ++k) {
        step(1);
        uint64_t h = 0;
        size_t n = 0;
        int now = 0;
        for (; nodus_headless_canvas_port_consume(g, "same", &h, sizeof(h), &n); ++now, ++came) {
            uint8_t v = 0;
            nodus_tensor_read(h, 0, &v, 1);
            CHECK(v == first - (came && first == 240 ? 100 : 0) + came + 1);
            nodus_tensor_destroy(h);
        }
        while (nodus_headless_canvas_port_consume(g, "made", &h, sizeof(h), &n)) nodus_tensor_destroy(h);
        in_one = (std::max)(in_one, now);
    }
    CHECK(came == 5);
    return in_one;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    const fs::path work = fs::absolute(argv[1]);
    fs::create_directories(work);
    const std::string library = fs::absolute(argv[2]).string();
    g = nodus_headless_create();
    char id[512] = {};
    CHECK(g && gp_plugin_load_from_path(library.c_str(), id, int(sizeof(id))));
    const GP_CanvasModuleRowDesc in{0, 0, 1, 0, nullptr}, out{2, 0, 1, 0, nullptr}, row{1, 0, 0, 1, "apart_row"};
    const int asker = table("asker", {in, out}), answers = table("answers", {in, out}), target = table("target", {row});
    const NodusHeadlessFifoConfig fifo{8, 8, 0, nodus_headless_abstract_tensor_type_id(), 2, 0, 0};
    const auto port = [&](const char* name, int kind) { return nodus_headless_declare_canvas_port(g, name, kind, 0); };
    const int requests = port("requests", GP_CANVAS_PORT_IN), hooks = port("hooks", GP_CANVAS_PORT_HOOK), results = port("results", GP_CANVAS_PORT_OUT),
              given = port("given", GP_CANVAS_PORT_IN), same = port("same", GP_CANVAS_PORT_OUT), made = port("made", GP_CANVAS_PORT_OUT);
    const int root = nodus_headless_canvas_root_module(g), at = GP_CANVAS_ROW_PORT_CONTACT_BASE;
    const auto lay = [&](int a, int ac, int b, int bc) {
        const GP_CanvasEdgeDesc d{a, ac, b, bc};
        const int e = nodus_headless_add_edge(g, &d, 0);
        CHECK(e >= 0 && nodus_headless_configure_edge_fifo(g, e, &fifo));
    };
    lay(root, requests, asker, 0); lay(asker, 1, root, hooks); lay(root, hooks, answers, 0); lay(answers, 1, root, results);
    lay(root, given, target, at); lay(target, at + 1, root, same); lay(target, at + 2, root, made);
    CHECK(nodus_headless_set_module_class(g, target, "nodus.table-class.v1\nclass test\nfield before float64 1\nfield total int64 3\n"));
    const auto total = [&] { return static_cast<int64_t*>(nodus_headless_module_object_field(g, target, "total", nullptr, nullptr)); };
    step(2);

    auto s = through(tensor(3, 64));
    CHECK(total() && total()[2] == 10);
    CHECK(s.came && s.same && s.first == 4 && s.pid == _getpid() && s.runs == 1);
    cost("in the house");
    s = through(tensor(3, 64));

    // Run again within the tick (first byte 10), or taking them all in its one run (240).
    CHECK(taken(10) == 1 && taken(240) == 1);
    batch(target, 3);
    CHECK(taken(10) == 3 && taken(240) == 3);
    batch(target, 64);
    CHECK(taken(10) == 5 && taken(240) == 5);
    // What eight waiting tensors cost: a tick each, run again within a tick, and in the row's one run.
    for (const auto& [most, first, how] : {std::tuple{0, 10, "a tick each"}, {8, 10, "run again in one tick"}, {8, 240, "in the row's one run"}}) {
        batch(target, most);
        int ticks = 0;
        const double us = us_each(200, [&] {
            for (int i = 0; i < 8; ++i) put(tensor(i ? 10 : first, 64));
            for (int came = 0; came < 8;) {
                step(1); ++ticks;
                uint64_t h = 0;
                size_t n = 0;
                while (nodus_headless_canvas_port_consume(g, "same", &h, sizeof(h), &n)) { nodus_tensor_destroy(h); ++came; }
                while (nodus_headless_canvas_port_consume(g, "made", &h, sizeof(h), &n)) nodus_tensor_destroy(h);
            }
        });
        std::printf("eight waiting, %s: %.1f us, %.1f ticks\n", how, us, ticks / 200.);
    }
    batch(target, 64);
    stress(target);
    const int64_t all = total()[2];
    s = through(tensor(3, 64));
    CHECK(total()[2] == all + 10);
    const int64_t before = s.runs;

    const double ms = us_each(1, [&] {
        const auto a = replace(library, 4);
        std::printf("%s\n", a.text.c_str());
        CHECK(has(a, "\"state\":\"done\"") && has(a, "\"apart\":1") && has(a, "\"guarded\":1") && has(a, "\"fresh\":0"));
    }) / 1000.;
    std::printf("moved out in %.0f ms, the graph running on\n", ms);
    s = through(tensor(7, 64));
    CHECK(s.came && s.same && s.first == 8 && s.pid && s.pid != _getpid() && s.runs == before + 1);
    // The table's shared fields go there and come back, and what the house writes is seen there.
    CHECK(total()[2] == s.runs * 10);
    total()[2] = 1000;
    through(tensor(7, 64));
    CHECK(total()[2] == 1010 && total()[0] == 0);
    const int64_t pid = s.pid;
    s = through(tensor(9, 5000000));
    CHECK(s.came && s.same && s.first == 10 && s.pid == pid && s.runs == before + 3);
    for (const uint64_t bytes : {64, 4096, 64, 1000000, 65}) {   // one number, tensors of another size each time
        s = through(tensor(30, bytes));
        CHECK(s.came && s.same && s.first == 31 && s.pid == pid);
    }
    cost("apart");
    stress(target);
    CHECK(taken(10) == 5 && taken(240) == 5);

    NodusArenaStats was{}, now{};
    for (int i = 0; i < 20; ++i) through(tensor(1, 4096));
    nodus_tensor_arena_stats(&was);
    for (int i = 0; i < 300; ++i) CHECK(through(tensor(1, 4096)).first == 2);
    nodus_tensor_arena_stats(&now);
    CHECK(now.active_leases <= was.active_leases + 4);   // nothing kept for the copies
    // Several that the row ends in one run: the library gives their number again, and the house's own end all the same.
    for (int i = 0; i < 40; ++i) { for (int k = 0; k < 5; ++k) put(tensor(252, 4096)); step(2); }
    step(4);
    nodus_tensor_arena_stats(&now);
    CHECK(now.active_leases <= was.active_leases + 4);
    if (now.active_leases > was.active_leases + 4) std::printf("%llu tensors kept of 200\n", static_cast<unsigned long long>(now.active_leases - was.active_leases));

    // Saved apart, it is apart when the file is read, with its state.
    const std::string file = (work / "apart.canvas").string();
    CHECK(nodus_headless_save_file(g, file.c_str()));
    std::ostringstream text;
    text << std::ifstream(file, std::ios::binary).rdbuf();
    CHECK(text.str().find("MODULE_BATCH " + std::to_string(target) + " 64") != std::string::npos);
    CHECK(text.str().find("ROW_APART " + std::to_string(target) + " 0") != std::string::npos);
    const int64_t runs = through(tensor(1, 64)).runs;
    auto* first = g;
    g = nodus_headless_create();
    CHECK(nodus_headless_load_file(g, file.c_str()));
    step(2);
    s = through(tensor(1, 64));
    CHECK(s.came && s.pid != _getpid() && s.pid != pid && s.runs == runs);
    nodus_headless_destroy(g);
    g = first;

    // Its process goes; the graph does not, and the row is mended where it stands.
    for (const auto& [bad, how] : {std::pair{250, 4}, std::pair{251, 2}}) {
        put(tensor(bad, 64));
        step(4);
        auto a = ask(Op::RowVersion, 0, 0, "apart_row");
        int32_t paused = 0;
        CHECK(has(a, "\"failed\":1") && nodus_headless_get_module_paused(g, target, &paused) && paused);
        a = replace(library, how);
        CHECK(has(a, "\"state\":\"done\"") && has(a, how == 4 ? "\"apart\":1" : "\"apart\":0"));
        s = through(tensor(20, 64));
        CHECK(s.came && s.same && s.first == 21 && (s.pid == _getpid()) == (how == 2) && s.runs > before);
    }
    nodus_headless_destroy(g);
    std::printf("row_process_test: %d failures\n", failures);
    return failures ? 1 : 0;
}
