// graph_peer_test <work dir>: two plain Nodus graphs in one process, joined by a link, one looking at the other
// (graph_peer.h). Nothing in either canvas is made for this.
//   1 nothing is answered until the other instance shares
//   2 once it does, its tables stand under its name in the viewer's report, with readings over its own clock
//   3 a peer cannot ask for anything else: a hook request sent over the link changes nothing and is not answered
//   4 other tensors still pass over the same link, both ways of looking work at once, and no tensor is left behind
//   5 sharing and viewing are saved with the canvas
//   8 what an instance looks at it passes on with its own graph, one step and no further, and never back to whom it shows
//   6 an instance that restarts from its saved canvas and dials again is looked at again, with no row or cable doubled
//   7 the page row serves both graphs over HTTP from memory, only shows, and lets the meter go when nobody looks
#include "nodus_link.h"          // first: winsock2.h before windows.h
#include "graph_peer.h"
#include "nodus_headless_abi.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <future>
#include <sstream>
#include <string>
#include <thread>

namespace fs = std::filesystem;
namespace hook = nodus::canvas_hook;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %d %s\n", __LINE__, #c); ++failures; } } while (0)

static std::string text(const fs::path& p) { std::ifstream in(p, std::ios::binary); std::stringstream s; s << in.rdbuf(); return s.str(); }
// One HTTP exchange, on a thread of its own: status line, headers and body.
static std::string visit(int port, const std::string& request) {
    const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = htons(uint16_t(port));
    std::string got;
    if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0) {
        const std::string all = request + " HTTP/1.1\r\nHost: localhost\r\n\r\n";
        ::send(s, all.data(), int(all.size()), 0);
        char b[4096];
        for (int n; (n = ::recv(s, b, sizeof b, 0)) > 0;) got.append(b, size_t(n));
    }
    nodus::contracts::platform::close_socket(s);
    return got;
}
static int live_tensors() {
    int n = 0;
    for (uint64_t id = 1; id <= (1u << 16); ++id) { NodusTensorDesc d{}; if (nodus_tensor_describe(id, &d) == NODUS_OK) ++n; }
    return n;
}
static int32_t table(NodusHeadlessGraph* g, const char* label) {
    GP_CanvasModuleDesc d{};
    d.x = 20; d.y = 20; d.w = 200; d.h = 100;
    std::snprintf(d.label, sizeof(d.label), "%s", label);
    return nodus_headless_add_module(g, &d);
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const fs::path work = fs::absolute(fs::path(argv[1]) / ("graph_peer_test_" + std::to_string(std::time(nullptr))));
    fs::create_directories(work);
    nodus::link::Key key{};
    nodus::link::random_bytes(key.data(), key.size());
    { std::ofstream k(work / "link.key", std::ios::binary); k.write(reinterpret_cast<const char*>(key.data()), key.size()); }

    NodusHeadlessGraph *a = nodus_headless_create(), *b = nodus_headless_create();
    const fs::path page = work / "a.html", page_b = work / "b.html";
    CHECK(nodus_headless_graph_report_begin(a, page.string().c_str(), "run-a", "A"));
    CHECK(nodus_headless_graph_report_begin(b, page_b.string().c_str(), "run-b", "B"));
    CHECK(table(a, "a table of A") >= 0 && table(b, "a table of B") >= 0);
    const int32_t port = nodus_headless_open_link_host(b, "up", "plain", 0, 0, (work / "link.key").string().c_str());
    CHECK(port > 0);
    const uint64_t now = uint64_t(std::time(nullptr)), life = nodus::link::ListenerConfig{}.max_ticket_life;
    const auto link = nodus::link::new_link_id();
    const auto ticket = [&](nodus::link::Channel c) {
        return nodus::link::sign_ticket(nodus::link::make_ticket(c, nodus::link::Role::Dialer, link, "plain", 7, now, life), key);
    };
    const auto ct = ticket(nodus::link::Channel::Control), bt = ticket(nodus::link::Channel::Bulk);
    CHECK(!nodus_headless_share_graph(a, "down") && !nodus_headless_view_graph(a, "down", "Second", 500));   // no such link yet
    CHECK(nodus_headless_register_link_dialer(a, "down", "127.0.0.1", uint16_t(port), "plain", ct.data(), bt.data(), 5000, 0));
    CHECK(nodus_headless_compose_link_tables(a, "down", 0));
    CHECK(!nodus_headless_view_graph(a, "down", "", 500) && !nodus_headless_view_graph(a, "down", "Second", 10));
    CHECK(nodus_headless_view_graph(a, "down", "Second", 500));

    const auto run = [&](double seconds, auto&& done) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
        while (std::chrono::steady_clock::now() < end) {
            nodus_headless_step(a, 1. / 60.); nodus_headless_step(b, 1. / 60.);
            if (done()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
        return false;
    };
    const auto never = [] { return false; };
    run(5, never);
    CHECK(text(page).find("a table of B") == std::string::npos);
    // An open transport is visible locally even when its peer is not sharing a graph.
    CHECK(text(page).find("\"connections\":[{") != std::string::npos);

    CHECK(nodus_headless_share_graph(b, "up") && nodus_headless_share_graph(b, "up"));   // again: harmless
    CHECK(run(15, [&] { return text(page).find("\"peers\":[{\"name\":\"Second\"") != std::string::npos; }));
    run(5, never);
    const std::string seen = text(page), joined = seen.substr(std::min(seen.size(), seen.find("\"peers\":")));
    CHECK(joined.find("a table of B") != std::string::npos && joined.find("a table of A") == std::string::npos && seen.find("a table of A") != std::string::npos);
    constexpr char hex[] = "0123456789abcdef";
    std::string id;
    for (const auto byte : link) { id += hex[byte >> 4]; id += hex[byte & 15]; }
    const auto connection = "\"connection\":\"" + id + "\"";
    CHECK(seen.substr(0, seen.find("\"peers\":")).find(connection) != std::string::npos);
    CHECK(joined.find(connection) != std::string::npos);
    const auto at = joined.find("\"run\":");
    CHECK(at != std::string::npos && std::strtod(joined.c_str() + at + 6, nullptr) > 1.);
    CHECK(text(page_b).find("a table of A") == std::string::npos);   // looking shows nothing of the one who looks

    // A whole hook request, sent as if by a bad peer: it arrives as an ordinary tensor and no hook sees it.
    const int before = nodus_headless_get_module_count(b);
    const auto bad = hook::request(hook::Op::RemoveRow, 1, 0, 0, -1, -1, "", nullptr, 0);
    const uint64_t sent = nodus::graph_peer::tensor_of(bad.data(), bad.size());
    NodusHeadlessPublishResult pushed{};
    CHECK(nodus_headless_push_token_ex(a, "down.send", &sent, sizeof(sent), &pushed) && pushed.accepted);
    uint64_t arrived = 0;
    CHECK(run(10, [&] { size_t n = 0; return nodus_headless_pull_token(b, "up.received", &arrived, sizeof(arrived), &n) && n == 8 && arrived; }));
    if (arrived) nodus_tensor_destroy(arrived);
    CHECK(nodus_headless_get_module_count(b) == before);

    CHECK(nodus_headless_view_graph(b, "up", "First", 500) && nodus_headless_share_graph(a, "down"));
    CHECK(run(15, [&] { return text(page_b).find("a table of A") != std::string::npos; }));
    const int alive = live_tensors();
    run(8, never);
    const int later = live_tensors();
    std::printf("tensors alive %d, 8 s on %d\n", alive, later);
    CHECK(later <= alive + 6);

    // C, seen by B only, and D, seen by C only: A hears of C and not of D, and B not of itself.
    {
        const auto look_at = [&](NodusHeadlessGraph* from, const std::string& id, const char* name, NodusHeadlessGraph* to, const std::string& host_id) {
            const int32_t p = nodus_headless_open_link_host(to, host_id.c_str(), host_id.c_str(), 0, 0, (work / "link.key").string().c_str());
            const auto l = nodus::link::new_link_id();
            const auto t = [&](nodus::link::Channel c) {
                return nodus::link::sign_ticket(nodus::link::make_ticket(c, nodus::link::Role::Dialer, l, host_id.c_str(), 7, uint64_t(std::time(nullptr)), life), key);
            };
            const auto c = t(nodus::link::Channel::Control), k = t(nodus::link::Channel::Bulk);
            return p > 0 && nodus_headless_register_link_dialer(from, id.c_str(), "127.0.0.1", uint16_t(p), host_id.c_str(), c.data(), k.data(), 5000, 0) &&
                   nodus_headless_compose_link_tables(from, id.c_str(), 0) && nodus_headless_view_graph(from, id.c_str(), name, 500) && nodus_headless_share_graph(to, host_id.c_str());
        };
        NodusHeadlessGraph *c = nodus_headless_create(), *d = nodus_headless_create();
        const fs::path page_c = work / "c.html", page_d = work / "d.html";
        CHECK(nodus_headless_graph_report_begin(c, page_c.string().c_str(), "run-c", "C") && nodus_headless_graph_report_begin(d, page_d.string().c_str(), "run-d", "D"));
        CHECK(table(c, "a table of C") >= 0 && table(d, "a table of D") >= 0);
        CHECK(look_at(b, "to_c", "Third", c, "c_up") && look_at(c, "to_d", "Fourth", d, "d_up"));
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(25);
        const auto all = [&](int n) { for (int i = 0; i < n; ++i) { nodus_headless_step(c, 1. / 60.); nodus_headless_step(d, 1. / 60.); run(0.001, never); } };
        while (std::chrono::steady_clock::now() < end && (text(page).find("a table of C") == std::string::npos || text(page_c).find("a table of D") == std::string::npos)) all(10);
        for (const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(4); std::chrono::steady_clock::now() < until;) all(10);
        const auto latest = [&](const fs::path& p) { const auto s = text(p); const auto at = s.rfind("PAGES.push({\"id\""); return at == std::string::npos ? s : s.substr(at, s.find("\n", at) - at); };
        const std::string of_a = latest(page), of_b = latest(page_b);
        CHECK(of_a.find("\"via\":\"Second\"") != std::string::npos && of_a.find("{\"name\":\"Third\"") > of_a.find("{\"name\":\"Second\"") && of_a.find("a table of C") != std::string::npos);
        CHECK(of_a.find("a table of D") == std::string::npos && of_a.find("\"name\":\"First\"") == std::string::npos);
        CHECK(text(page_c).find("a table of D") != std::string::npos && of_b.find("a table of C") != std::string::npos && of_b.find("a table of D") != std::string::npos);
        CHECK(of_b.find("{\"name\":\"Second\"") == std::string::npos);
        nodus_headless_destroy(c);
        nodus_headless_destroy(d);
    }

    const int32_t cables = nodus_headless_get_edge_count(a), tables = nodus_headless_get_module_count(a);
    CHECK(nodus_headless_save_file(a, (work / "a.nodus.txt").string().c_str()));
    nodus_headless_destroy(a);
    a = nodus_headless_create();
    CHECK(nodus_headless_load_file(a, (work / "a.nodus.txt").string().c_str()));
    const auto again = nodus::link::new_link_id();
    const auto fresh = [&](nodus::link::Channel c) {
        return nodus::link::sign_ticket(nodus::link::make_ticket(c, nodus::link::Role::Dialer, again, "plain", 7, uint64_t(std::time(nullptr)), life), key);
    };
    const auto ct2 = fresh(nodus::link::Channel::Control), bt2 = fresh(nodus::link::Channel::Bulk);
    CHECK(nodus_headless_register_link_dialer(a, "down", "127.0.0.1", uint16_t(port), "plain", ct2.data(), bt2.data(), 5000, 0));
    CHECK(nodus_headless_compose_link_tables(a, "down", 0) && nodus_headless_share_graph(a, "down"));
    CHECK(nodus_headless_get_edge_count(a) == cables && nodus_headless_get_module_count(a) == tables);
    char why[256]{};
    const int page_port = std::getenv("NODUS_TEST_PORT") ? std::atoi(std::getenv("NODUS_TEST_PORT")) : 47991;   // another program may serve there
    CHECK(nodus_headless_serve_graph(a, page_port, why, sizeof why) == tables && nodus_headless_serve_graph(a, page_port, why, sizeof why) == tables);   // again: the same table
    uint64_t counts[16]{};
    CHECK(run(20, [&] { int32_t state = 0; return nodus_headless_link_report("down", &state, counts) && counts[6] >= 3; }));   // answers, not only questions
    const auto ask = [&](const std::string& request) {
        auto reply = std::async(std::launch::async, visit, page_port, request);
        run(10, [&] { return reply.wait_for(std::chrono::seconds(0)) == std::future_status::ready; });
        return reply.get();
    };
    const auto shell = ask("GET /anywhere/graph");
    CHECK(shell.rfind("HTTP/1.1 200", 0) == 0 && shell.find("const LIVE='api/graph'") != std::string::npos && shell.find("</html>") != std::string::npos);
    std::string reading;
    CHECK(run(1, never) || run(20, [&] { reading = ask("GET /api/graph?every=1"); return reading.find("\"peers\":[{\"name\":\"Second\"") != std::string::npos; }));
    if (reading.find("\"peers\"") == std::string::npos) std::printf("the last reading: %s\n", reading.substr(0, 3000).c_str());
    CHECK(reading.find("a table of B") != std::string::npos && reading.find("a table of A") != std::string::npos && reading.find("X-Graph-Edit: 0") != std::string::npos);
    CHECK(ask("GET /api/graph?every=0").rfind("HTTP/1.1 400", 0) == 0 && ask("POST /api/graph").rfind("HTTP/1.1 405", 0) == 0 && ask("GET /etc").rfind("HTTP/1.1 404", 0) == 0);
    const auto newest = ask("GET /api/graph");
    const auto from = newest.find("X-Graph-Version: ") + 17;
    CHECK(from > 17 && ask("GET /api/graph?have=" + newest.substr(from, newest.find("\r", from) - from)).rfind("HTTP/1.1 20", 0) == 0);

    // What the cables carry: this graph's own at once, a linked one's only when it allows that, and never through a front.
    CHECK(ask("GET /graph-data HTTP/1.1\r\nX-Forwarded-For: 1.2.3.4").rfind("HTTP/1.1 403", 0) == 0 && ask("GET /anywhere/graph-data").rfind("HTTP/1.1 404", 0) == 0);
    std::string carried;
    const auto carries = [&](const char* name) {
        carried = ask("GET /graph-data?columns=64");
        const auto feed = carried.find("{\"name\":\"" + std::string(name) + "\"");
        return feed != std::string::npos && carried.find("\"samples\":[[", feed) < carried.find("]}", feed);
    };
    CHECK(run(20, [&] { return carries(""); }));
    CHECK(!run(6, [&] { return carries("Second"); }) && carried.find("Second") == std::string::npos);
    CHECK(nodus_headless_share_samples(b, "up", 1) && run(20, [&] { return carries("Second"); }));
    CHECK(nodus_headless_share_samples(b, "up", 0) && run(20, [&] { return !carries("Second"); }));
    CHECK(nodus_headless_share_samples(b, "up", 1));

    CHECK(nodus_headless_save_file(b, (work / "b.nodus.txt").string().c_str()));
    const std::string saved = text(work / "b.nodus.txt");
    CHECK(saved.find("nodus.graph.share") != std::string::npos && saved.find("nodus.graph.view") != std::string::npos &&
          saved.find("nodus.graph.sort") != std::string::npos);
    nodus_headless_destroy(b);
    b = nodus_headless_create();
    CHECK(nodus_headless_load_file(b, (work / "b.nodus.txt").string().c_str()));
    CHECK(nodus_headless_share_graph(b, "up"));   // there already, from the file
    nodus_headless_destroy(a);
    nodus_headless_destroy(b);
    std::printf("graph_peer_test: %d failures\n", failures);
    return failures ? 1 : 0;
}
