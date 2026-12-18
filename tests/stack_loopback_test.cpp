// Stack loopback options (include/stack_loopback.h).
//
// A table in stack loopback: Input(in float32) | stack_echo (a row that only reads the stack). Each tick the test sends
// the tick's number on "in" and reads the table's stack at the end of the tick (nodus_headless_get_stack_tail).
//   - plain: the stack grows 1, 2, 3 ... new on top;
//   - new under carried: each new item goes under the carried stack: 3, 2, 1;
//   - expire by count 2: an item carried more than 2 ticks is dropped: the stack holds the last three;
//   - expire by time: 2.5 ticks of dt, the same;
//   - no input until empty, with expiry 2: item 1 alone until it expires, then item 2 (which waited on its edge);
//   - the policy is saved with the canvas.
// Usage: stack_loopback_test <work dir>
#include "headless_rows.h"
#include "nodus_headless_abi.h"
#include "value_types.h"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

std::string echo_id;
const double kDt = 1.0 / 60.0;

struct Table {
    NodusHeadlessGraph* g = nodus_headless_create();
    int t = -1;
    explicit Table(const NodusHeadlessLoopbackPolicy& p) {
        nodus_headless_set_scheduler_mode(g, 1);
        GP_CanvasModuleDesc desc{};
        desc.w = 420; desc.h = 320;
        std::snprintf(desc.label, sizeof(desc.label), "carrier");
        t = nodus_headless_add_module(g, &desc);
        const GP_CanvasModuleRowDesc rows[2] = {{0, 0, 1, 0, nullptr}, {1, 0, 0, 1, echo_id.c_str()}};
        CHECK(t >= 0 && nodus_headless_set_module_rows(g, t, rows, 2) && nodus_headless_set_module_stack_contract(g, t, 1) &&
              nodus_headless_set_module_stack_loopback(g, t, 1) && nodus_headless_set_module_loopback_policy(g, t, &p));
        const int f32 = static_cast<int>(ValueTypeRegistry::global().builtin(VT_FLOAT32));
        NodusHeadlessFifoConfig in{4, 16, 0, f32, 2, 0, 0};
        CHECK(nodus_headless_declare_input_port_ex(g, "in", t, 0, &in));
    }
    ~Table() { nodus_headless_destroy(g); }
    // Sends `value` (0 = nothing), runs one tick, returns the stack bottom first.
    std::vector<uint32_t> tick(uint32_t value) {
        const float v = static_cast<float>(value);
        if (value) CHECK(nodus_headless_push_token(g, "in", &v, sizeof(v)));
        nodus_headless_step(g, kDt);
        float tail[64] = {};
        int32_t n = 0;
        std::vector<uint32_t> stack;
        if (!nodus_headless_get_stack_tail(g, t, tail, 64, &n)) return {0xDEADu};
        for (int32_t i = 0; i < n; ++i) stack.push_back(static_cast<uint32_t>(tail[i]));
        return stack;
    }
};

std::string text(const std::vector<uint32_t>& v) {
    std::string s = "[";
    for (size_t i = 0; i < v.size(); ++i) s += (i ? " " : "") + std::to_string(v[i]);
    return s + "]";
}

void expect(const char* what, const std::vector<uint32_t>& got, const std::vector<uint32_t>& want) {
    if (got != want) { std::printf("FAIL %s: got %s, want %s\n", what, text(got).c_str(), text(want).c_str()); ++failures; }
}

void cases(const fs::path& dir) {
    {
        Table plain(NodusHeadlessLoopbackPolicy{0, 0, 0, 0.0});
        expect("plain 1", plain.tick(1), {1});
        expect("plain 2", plain.tick(2), {1, 2});
        expect("plain 3", plain.tick(3), {1, 2, 3});
    }
    {
        Table under(NodusHeadlessLoopbackPolicy{1, 0, 0, 0.0});
        expect("new under carried 1", under.tick(1), {1});
        expect("new under carried 2", under.tick(2), {2, 1});
        expect("new under carried 3", under.tick(3), {3, 2, 1});
    }
    {
        Table count(NodusHeadlessLoopbackPolicy{0, 0, 2, 0.0});
        expect("expire count 1", count.tick(1), {1});
        expect("expire count 2", count.tick(2), {1, 2});
        expect("expire count 3", count.tick(3), {1, 2, 3});
        expect("expire count 4", count.tick(4), {2, 3, 4});   // 1 was carried 3 ticks
        expect("expire count 5", count.tick(5), {3, 4, 5});
        uint64_t r[2] = {};
        CHECK(nodus_headless_module_loopback_report(count.g, count.t, r) && r[0] == 2 && r[1] == 0);
    }
    {
        Table time(NodusHeadlessLoopbackPolicy{0, 0, 0, 2.5 * kDt});
        time.tick(1); time.tick(2); time.tick(3);
        expect("expire time 4", time.tick(4), {2, 3, 4});
        expect("expire time 5", time.tick(5), {3, 4, 5});
    }
    {
        // No input until empty, items expire after 2 ticks carried: 1 stands alone, 2..4 wait on the edge.
        Table wait(NodusHeadlessLoopbackPolicy{0, 1, 2, 0.0});
        expect("wait 1", wait.tick(1), {1});
        expect("wait 2", wait.tick(2), {1});
        expect("wait 3", wait.tick(3), {1});
        expect("wait 4", wait.tick(4), {2});    // 1 expired, the stack was empty, 2 came off its edge
        expect("wait 5", wait.tick(0), {2});
        expect("wait 6", wait.tick(0), {2});
        expect("wait 7", wait.tick(0), {3});
        uint64_t r[2] = {};
        CHECK(nodus_headless_module_loopback_report(wait.g, wait.t, r) && r[0] == 2 && r[1] == 4);
    }
    {
        const fs::path file = dir / "loopback.nodus";
        {
            Table saved(NodusHeadlessLoopbackPolicy{1, 1, 7, 0.25});
            CHECK(nodus_headless_save_file(saved.g, file.string().c_str()));
        }
        NodusHeadlessGraph* back = nodus_headless_create();
        CHECK(nodus_headless_load_file(back, file.string().c_str()));
        NodusHeadlessLoopbackPolicy p{};
        CHECK(nodus_headless_get_module_loopback_policy(back, 0, &p) && p.order == 1 && p.wait == 1 && p.expire_ticks == 7 &&
              p.expire_seconds == 0.25);
        nodus_headless_destroy(back);
    }
    {
        // The plain policy removes the options.
        Table t(NodusHeadlessLoopbackPolicy{1, 0, 0, 0.0});
        const NodusHeadlessLoopbackPolicy plain{0, 0, 0, 0.0};
        NodusHeadlessLoopbackPolicy p{9, 9, 9, 9.0};
        CHECK(nodus_headless_set_module_loopback_policy(t.g, t.t, &plain) &&
              nodus_headless_get_module_loopback_policy(t.g, t.t, &p) && p.order == 0 && p.wait == 0 && !p.expire_ticks);
        const NodusHeadlessLoopbackPolicy bad{2, 0, 0, 0.0};
        CHECK(!nodus_headless_set_module_loopback_policy(t.g, t.t, &bad));
    }
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: stack_loopback_test <work dir>\n"); return 2; }
    const fs::path work = fs::path(argv[1]) / ("stack_loopback_test_" + std::to_string(std::time(nullptr)));
    fs::create_directories(work);
    echo_id = headless_rows::build(fs::path(NODUS_REPO_ROOT) / "tests" / "rows" / "stack_echo_row.cpp", work / "rows");
    if (echo_id.empty()) { std::printf("FAIL the echo row did not build\n"); return 1; }
    cases(work);
    std::printf("%d failures\n", failures);
    return failures ? 1 : 0;
}
