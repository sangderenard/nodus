// An encapsidated table (row_capsule.h): its row a console program of its own that slows as traffic drops, ends when idle
// and is started by input, set by an instance's orders (instance_policy.h).
//   row_capsule_test <work folder> <apart_row library>
#include "nodus_headless_abi.h"
#include "plugin_manager.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <windows.h>
#include <process.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
namespace {
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s | %s\n", __FILE__, __LINE__, #c, said.c_str()); ++failures; } } while (0)
NodusHeadlessGraph* g = nullptr;
std::string said;
int target = -1;
bool order(const std::string& text) {
    std::vector<char> out(1 << 16);
    const bool done = nodus_headless_instance_policy(g, text.c_str(), out.data(), int32_t(out.size())) != 0;
    said = out.data();
    return done;
}
std::string at() { return "0 " + std::to_string(target); }
bool line(const std::string& start) { return ("\n" + said).find("\n" + start) != std::string::npos; }
bool stands(const char* how) { return order("say") && line("capsule " + at() + " " + how); }
template <class F> bool within(int ms, F&& f) {
    for (const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms); std::chrono::steady_clock::now() < end;) {
        nodus_headless_step(g, 1. / 60.);
        if (f()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}
bool lives(int64_t pid) {
    const HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, DWORD(pid));
    const bool yes = h && WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    if (h) CloseHandle(h);
    return yes;
}
struct Said { int first = -1; int64_t pid = 0, runs = 0; };
void put(int first) {
    const uint64_t shape[1] = {64}, t = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
    nodus_tensor_zero(t, 0, 0);
    const uint8_t v = uint8_t(first);
    nodus_tensor_write(t, 0, &v, 1);
    CHECK(nodus_headless_canvas_port_publish(g, "given", &t, sizeof(t)));
}
bool take(Said& s) {
    uint64_t h = 0;
    size_t n = 0;
    if (!nodus_headless_canvas_port_consume(g, "same", &h, sizeof(h), &n)) return false;
    uint8_t v = 0;
    nodus_tensor_read(h, 0, &v, 1);
    s.first = v;
    nodus_tensor_destroy(h);
    if (nodus_headless_canvas_port_consume(g, "made", &h, sizeof(h), &n)) {
        int64_t say[4] = {};
        nodus_tensor_read(h, 0, say, sizeof(say));
        s.pid = say[0]; s.runs = say[1];
        nodus_tensor_destroy(h);
    }
    return true;
}
Said through(int first) { Said s; put(first); CHECK(within(15000, [&] { return take(s); })); CHECK(s.first == first + 1); return s; }
double tick_us(int n) {
    const auto t = std::chrono::steady_clock::now();
    for (int i = 0; i < n; ++i) nodus_headless_step(g, 1. / 60.);
    return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t).count() / n;
}
void lay() {
    g = nodus_headless_create();
    GP_CanvasModuleDesc d{};
    d.w = 300; d.h = 200;
    std::snprintf(d.label, sizeof(d.label), "counts");
    const GP_CanvasModuleRowDesc row{1, 0, 0, 1, "apart_row"};
    target = nodus_headless_add_module(g, &d);
    CHECK(target >= 0 && nodus_headless_set_module_rows(g, target, &row, 1) && nodus_headless_set_module_stack_contract(g, target, 1));
    const NodusHeadlessFifoConfig fifo{8, 8, 0, nodus_headless_abstract_tensor_type_id(), 2, 0, 0};
    const auto port = [&](const char* name, int kind) { return nodus_headless_declare_canvas_port(g, name, kind, 0); };
    const int given = port("given", GP_CANVAS_PORT_IN), same = port("same", GP_CANVAS_PORT_OUT), made = port("made", GP_CANVAS_PORT_OUT);
    const int root = nodus_headless_canvas_root_module(g), first = GP_CANVAS_ROW_PORT_CONTACT_BASE;
    for (const GP_CanvasEdgeDesc e : {GP_CanvasEdgeDesc{root, given, target, first}, {target, first + 1, root, same}, {target, first + 2, root, made}}) {
        const int k = nodus_headless_add_edge(g, &e, 0);
        CHECK(k >= 0 && nodus_headless_configure_edge_fifo(g, k, &fifo));
    }
}
// `free`: the table runs on its own thread instead of at the tick.
void whole(const fs::path& work, bool free) {
    std::printf("-- %s\n", free ? "a free table" : "on the tick");
    lay();
    if (free) CHECK(nodus_headless_set_module_exec_mode(g, target, 3));
    auto s = through(3);
    CHECK(s.pid == _getpid() && s.runs == 1);
    const double here = tick_us(3000);
    int32_t ran = -1;
    CHECK(nodus_headless_get_module_exec_mode(g, target, &ran));
    CHECK(order("say") && line("could " + at() + " counts") && line("periods 1 200 5000"));
    CHECK(!order("capsules on at 0 77") && !order("capsules off") && !order("capsules set idle 100"));
    CHECK(order("capsules set idle 500\ncapsules set slow 100") && line("periods 1 100 500"));

    // Made one: its program starts, is found idle and ends; the state it had goes with it.
    CHECK(order("capsules on at " + at()) && line("capsule " + at()) && line("made " + at()));
    CHECK(!line("could " + at()));
    int32_t mode = -1;
    CHECK(nodus_headless_get_module_exec_mode(g, target, &mode) && mode == 3);     // no tick waits for it
    CHECK(within(15000, [] { return stands("dormant auto"); }));
    const double asleep = tick_us(3000);
    s = through(7);
    const int64_t pid = s.pid;
    CHECK(pid && pid != _getpid() && s.runs == 2 && lives(pid) && stands("running auto"));
    s = through(8);
    CHECK(s.pid == pid && s.runs == 3);
    CHECK(within(15000, [] { return stands("dormant auto"); }) && within(5000, [&] { return !lives(pid); }));
    // Everything that comes while it wakes waits for it, in order.
    for (int i = 0; i < 5; ++i) put(20 + i);
    for (int i = 0; i < 5; ++i) { CHECK(within(15000, [&] { return take(s); }) && s.first == 21 + i && s.runs == 4 + i && s.pid != pid); }
    // Far more than one run a millisecond takes: what does not fit is refused at the port, and all that went in comes back.
    int in = 0, back = 0;
    const auto flood = [&] { Said x; while (take(x)) { CHECK(x.first == back % 200 + 1); ++back; } };
    for (int i = 0; i < 4000; ++i) {
        const uint64_t shape[1] = {64}, t = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
        nodus_tensor_zero(t, 0, 0);
        const uint8_t v = uint8_t(in % 200);
        nodus_tensor_write(t, 0, &v, 1);
        if (nodus_headless_canvas_port_publish(g, "given", &t, sizeof(t))) ++in; else nodus_tensor_destroy(t);
        nodus_headless_step(g, 1. / 60.);
        flood();
    }
    CHECK(within(15000, [&] { flood(); return back == in; }) && in > 20);
    std::printf("flooded: %d of 4000 taken in, %d back\n", in, back);
    s = through(1);
    const int64_t so_far = s.runs;
    CHECK(so_far == 9 + in);
    std::printf("a tick: %.1f us here, %.1f us asleep\n", here, asleep);

    // Kept awake, put to sleep, and set again while it stands.
    CHECK(order("capsules awake at " + at()) && within(15000, [] { return stands("running awake"); }));
    CHECK(!within(900, [] { return !stands("running awake"); }));
    CHECK(order("capsules set idle 60000 at " + at()) && order("capsules auto at " + at()) && stands("running auto 1 100 60000"));
    CHECK(order("capsules rest at " + at()) && within(5000, [] { return stands("dormant auto"); }));

    // Saved asleep it is asleep when the file is read, no program started, with its state and its setting.
    const std::string file = (work / (free ? "free.canvas" : "tick.canvas")).string();
    CHECK(nodus_headless_save_file(g, file.c_str()));
    auto* first = g;
    g = nodus_headless_create();
    CHECK(nodus_headless_load_file(g, file.c_str()));
    CHECK(!within(300, [] { return !stands("dormant auto 1 100 60000"); }) && line("periods 1 100 500"));
    s = through(1);
    CHECK(s.runs == so_far + 1 && s.pid != _getpid());
    nodus_headless_destroy(g);
    g = first;

    // One that fails stands still and says so; the graph goes on, and it can be started again with the state it had.
    put(250);
    CHECK(within(15000, [] { return stands("failed"); }));
    std::printf("%s\n", said.substr(said.find("made ")).substr(0, 160).c_str());
    CHECK(order("capsules again at " + at()));
    s = through(30);
    CHECK(s.runs == so_far + 1 && s.pid != _getpid());

    CHECK(order("capsules off") && line("could " + at() + " counts") && !line("capsule "));
    CHECK(nodus_headless_get_module_exec_mode(g, target, &mode) && mode == ran);
    s = through(40);
    CHECK(s.runs == so_far + 2 && s.pid == _getpid());
    nodus_headless_destroy(g);
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    const fs::path work = fs::absolute(argv[1]);
    fs::create_directories(work);
    char id[512] = {};
    CHECK(gp_plugin_load_from_path(fs::absolute(argv[2]).string().c_str(), id, int(sizeof(id))));
    whole(work, false);
    whole(work, true);
    std::printf("row_capsule_test: %d failures\n", failures);
    return failures ? 1 : 0;
}
