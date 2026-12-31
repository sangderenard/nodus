// instance_policy_test <work dir> [exec row id]: an administrator's orders about fusing and encapsidation
// (instance_policy.h), given to an instance itself and, over a link, to one it looks at and to one that one looks at.
//   1 an instance says how it stands, and an order with a mistake in it changes nothing
//   2 fusing cannot be switched on where nothing to fuse with was given; where it was, it goes on and off and keeps its numbers
//   3 a linked instance refuses until it was told to take orders, and then does what the same words do at home
//   4 an order goes on through that instance to one it looks at, by the same rule there
//   5 what was ordered is saved with the canvas
//   6 with an encapsidated row (NODUS_EXEC_ROWS declares it): it is kept awake, put to sleep, and takes other periods
#include "nodus_link.h"          // first: winsock2.h before windows.h
#include "nodus_headless_abi.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %d %s\n", __LINE__, #c); ++failures; } } while (0)

static std::string said;
static bool order(NodusHeadlessGraph* g, const std::string& text) {
    std::vector<char> out(1 << 18);
    const bool done = nodus_headless_instance_policy(g, text.c_str(), out.data(), int32_t(out.size())) != 0;
    said = out.data();
    return done;
}
static bool has(const std::string& s, const char* what) { return ("\n" + s).find(std::string("\n") + what) != std::string::npos; }
static int32_t table(NodusHeadlessGraph* g, const char* label) {
    GP_CanvasModuleDesc d{};
    d.x = 20; d.y = 20; d.w = 200; d.h = 100;
    std::snprintf(d.label, sizeof(d.label), "%s", label);
    return nodus_headless_add_module(g, &d);
}

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const fs::path work = fs::absolute(fs::path(argv[1]) / ("instance_policy_test_" + std::to_string(std::time(nullptr))));
    fs::create_directories(work);
    nodus::link::Key key{};
    nodus::link::random_bytes(key.data(), key.size());
    { std::ofstream k(work / "link.key", std::ios::binary); k.write(reinterpret_cast<const char*>(key.data()), key.size()); }
    NodusHeadlessGraph* g[3] = {nodus_headless_create(), nodus_headless_create(), nodus_headless_create()};
    const char* names[3] = {"a", "b", "c"};
    for (int i = 0; i < 3; ++i) {
        CHECK(nodus_headless_graph_report_begin(g[i], (work / (std::string(names[i]) + ".html")).string().c_str(), names[i], names[i]));
        CHECK(table(g[i], (std::string("a table of ") + names[i]).c_str()) >= 0);
    }
    const auto run = [&](double seconds, const std::function<bool()>& done) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
        while (std::chrono::steady_clock::now() < end) {
            for (auto* one : g) nodus_headless_step(one, 1. / 60.);
            if (done()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
        return false;
    };

    // 1, 2: at home
    CHECK(order(g[0], "say") && has(said, "fusing none") && has(said, "able 0"));
    CHECK(!order(g[0], "fusing on") && said.find("--may-fuse") != std::string::npos);
    CHECK(!order(g[0], "") && !order(g[0], "erase everything") && !order(g[0], "capsules awake") && !order(g[0], "fusing set repo 3"));
    CHECK(nodus_headless_may_fuse(g[0], "C:/checkout", "C:/builder") && !nodus_headless_may_fuse(g[0], "a\nb", "c"));
    const int32_t before = nodus_headless_get_module_count(g[0]);
    CHECK(!order(g[0], "fusing on\nfusing sideways") && nodus_headless_get_module_count(g[0]) == before);
    CHECK(order(g[0], "fusing set quiet 77") && has(said, "fusing off") && has(said, "number quiet 77"));     // a number switches nothing on
    CHECK(order(g[0], "fusing on") && has(said, "fusing on") && has(said, "number quiet 77") && has(said, "now "));
    CHECK(order(g[0], "fusing set least 5") && has(said, "fusing on") && has(said, "number least 5") && has(said, "number quiet 77"));
    CHECK(order(g[0], "fusing off") && has(said, "fusing off") && has(said, "number least 5"));
    CHECK(said.find("C:/") == std::string::npos);                                                             // it names no file
    CHECK(nodus_headless_policy_told(g[0]) == 4);
    CHECK(!order(g[0], "at Second\nsay") && !order(g[0], "at Second"));                                       // nobody there

    // 3: A looks at B, and B at C
    const auto join = [&](NodusHeadlessGraph* from, const std::string& id, const char* name, NodusHeadlessGraph* to, const std::string& host) {
        const int32_t port = nodus_headless_open_link_host(to, host.c_str(), host.c_str(), 0, 0, (work / "link.key").string().c_str());
        const auto l = nodus::link::new_link_id();
        const uint64_t life = nodus::link::ListenerConfig{}.max_ticket_life;
        const auto ticket = [&](nodus::link::Channel c) {
            return nodus::link::sign_ticket(nodus::link::make_ticket(c, nodus::link::Role::Dialer, l, host.c_str(), 7, uint64_t(std::time(nullptr)), life), key);
        };
        const auto c = ticket(nodus::link::Channel::Control), k = ticket(nodus::link::Channel::Bulk);
        return port > 0 && nodus_headless_register_link_dialer(from, id.c_str(), "127.0.0.1", uint16_t(port), host.c_str(), c.data(), k.data(), 5000, 0) &&
               nodus_headless_compose_link_tables(from, id.c_str(), 0) && nodus_headless_view_graph(from, id.c_str(), name, 500) && nodus_headless_share_graph(to, host.c_str());
    };
    CHECK(join(g[0], "down", "Second", g[1], "up") && join(g[1], "to_c", "Third", g[2], "c_up"));
    // The answer to an order for a linked instance, asked for until it is there: "1" or "0" and what it said; "" when none came.
    const std::function<std::string(NodusHeadlessGraph*, std::vector<std::string>, const std::string&, double)> ask =
        [&](NodusHeadlessGraph* from, std::vector<std::string> path, const std::string& what, double seconds) -> std::string {
        if (path.empty()) { const bool done = order(from, what); return (done ? "1" : "0") + said; }
        const std::string last = path.back();
        path.pop_back();
        std::string got = ask(from, path, "at " + last + "\n" + what, seconds);
        if (got.rfind("1asked ", 0) != 0) return got;
        const std::string number = std::to_string(std::strtoull(got.c_str() + 7, nullptr, 10));
        for (const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds); std::chrono::steady_clock::now() < end;) {
            got = ask(from, path, "at " + last + "\nanswer " + number, seconds);
            const auto at = got.find("\nanswered " + number + " ");
            if (at != std::string::npos) { const auto line = got.find('\n', at + 1); return got.substr(line - 1, 1) + got.substr(line + 1); }
            run(.05, [] { return false; });
        }
        return "";
    };
    CHECK(run(15, [&] { return order(g[0], "at Second\nanswer 0") && order(g[0], "at Second\nsay"); }));
    std::string got = ask(g[0], {"Second"}, "say", 15);
    CHECK(got.rfind("0", 0) == 0 && got.find("--share-control") != std::string::npos);
    CHECK(nodus_headless_may_fuse(g[1], "C:/checkout-b", "C:/builder-b"));
    got = ask(g[0], {"Second"}, "fusing on", 15);
    CHECK(got.rfind("0", 0) == 0 && order(g[1], "say") && has(said, "fusing none"));
    CHECK(nodus_headless_share_samples(g[1], "up", 1) && nodus_headless_share_control(g[1], "up", 1));
    const auto began = std::chrono::steady_clock::now();
    got = ask(g[0], {"Second"}, "fusing on\nfusing set quiet 88", 15);
    std::printf("an order over the link took %.2f s\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count());
    CHECK(got.rfind("1", 0) == 0 && has(got.substr(1), "fusing on") && has(got.substr(1), "number quiet 88"));
    // Told to stop over the link: the answer comes back, and only that one is told.
    got = ask(g[0], {"Second"}, "stop", 15);
    CHECK(got.rfind("1", 0) == 0 && nodus_headless_stop_asked(g[1]) && !nodus_headless_stop_asked(g[0]));
    CHECK(!order(g[0], "stop\nfusing on") && !nodus_headless_stop_asked(g[0]));      // only by itself
    CHECK(order(g[1], "say") && has(said, "fusing on") && order(g[0], "say") && has(said, "fusing off"));     // that one, not this one
    got = ask(g[0], {"Second"}, "fusing sideways", 15);
    CHECK(got.rfind("0", 0) == 0 && got.find("sideways") != std::string::npos);
    got = ask(g[0], {"Second"}, "fusing off", 15);
    CHECK(got.rfind("1", 0) == 0 && order(g[1], "say") && has(said, "fusing off"));

    // 4: on through B to C
    CHECK(run(15, [&] { return order(g[1], "at Third\nsay"); }));
    got = ask(g[0], {"Second", "Third"}, "say", 25);
    CHECK(got.rfind("0", 0) == 0 && got.find("--share-control") != std::string::npos);
    CHECK(nodus_headless_share_control(g[2], "c_up", 1) && nodus_headless_may_fuse(g[2], "C:/checkout-c", "C:/builder-c"));
    got = ask(g[0], {"Second", "Third"}, "fusing on", 25);
    CHECK(got.rfind("1", 0) == 0 && has(got.substr(1), "fusing on") && order(g[2], "say") && has(said, "fusing on"));
    got = ask(g[0], {"Second", "Nobody"}, "say", 25);
    CHECK(got.rfind("0", 0) == 0 && got.find("no linked instance") != std::string::npos);
    CHECK(nodus_headless_share_control(g[1], "up", 0));
    got = ask(g[0], {"Second", "Third"}, "fusing off", 25);
    CHECK(got.rfind("0", 0) == 0 && order(g[2], "say") && has(said, "fusing on"));

    // 6
    const std::string row = argc > 2 ? argv[2] : "";
    if (!row.empty()) {
        const int32_t t = table(g[0], "an encapsidated table");
        const GP_CanvasModuleRowDesc d{1, 0, 0, 1, row.c_str()};
        CHECK(t >= 0 && nodus_headless_set_module_rows(g[0], t, &d, 1));
        const auto stands = [&](const char* how) { return order(g[0], "say") && ("\n" + said).find("\ncapsule 0 " + std::to_string(t) + " " + how) != std::string::npos; };
        run(.2, [] { return false; });
        CHECK(stands("dormant auto"));
        CHECK(order(g[0], "capsules awake") && run(10, [&] { return stands("running awake"); }));
        run(3, [] { return false; });
        CHECK(stands("running awake"));                                                                       // longer than it would have stayed by itself
        CHECK(order(g[0], "capsules rest at 0 " + std::to_string(t)) && run(10, [&] { return stands("dormant auto"); }));
        CHECK(!order(g[0], "capsules awake at 0 0") && !order(g[0], "capsules set fast 5000") && stands("dormant auto"));
        auto* lone = nodus_headless_create();                                                                 // by itself, for a host to load
        const int32_t only = table(lone, "an encapsidated table");
        CHECK(only >= 0 && nodus_headless_set_module_rows(lone, only, &d, 1) && nodus_headless_save_file(lone, (work / "capsule.canvas").string().c_str()));
        nodus_headless_destroy(lone);
        CHECK(order(g[0], "capsules set idle 4000\ncapsules set slow 300") && said.find(" 300 4000 an encapsidated table") != std::string::npos);
    }

    // 5
    CHECK(nodus_headless_save_file(g[0], (work / "a.nodus.txt").string().c_str()));
    auto* again = nodus_headless_create();
    CHECK(nodus_headless_load_file(again, (work / "a.nodus.txt").string().c_str()));
    CHECK(order(again, "say") && has(said, "fusing off") && has(said, "number quiet 77") && has(said, "number least 5"));
    if (!row.empty()) CHECK(said.find(" auto ") != std::string::npos && said.find(" 300 4000 an encapsidated table") != std::string::npos);
    nodus_headless_destroy(again);
    for (auto* one : g) nodus_headless_destroy(one);
    std::printf("instance_policy_test: %d failures\n", failures);
    return failures ? 1 : 0;
}
