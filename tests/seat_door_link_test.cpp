// seat_door_link_test <work dir>: a body walks out of one instance into another while its pilot stays where he is. Two plain Nodus graphs in one
// process, joined by a hub link; the seat's three cables each cross on a link of their own. Both walkers and the pilot are played here.
//   1 at home the door is a cable
//   2 through the door: every order is walked once, in order, by the walker of the level the body is in; every receipt comes back once
//   3 and home again
//   4 the other instance goes while the body is there: it can come home, and walks on
#include "nodus_link_udp.h"   // first: winsock2.h before windows.h
#include "headless_rows.h"
#include "house/seat_door.h"
#include "house/walk_world.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <set>
#include <thread>

namespace fs = std::filesystem;
using namespace studio;
using namespace studio::machines;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %d %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
constexpr int32_t base = GP_CANVAS_ROW_PORT_CONTACT_BASE;
template <class T> bool give(NodusHeadlessGraph* g, const char* port, const T& v) { return nodus_headless_canvas_port_publish(g, port, &v, sizeof(v)) != 0; }
template <class T> bool take(NodusHeadlessGraph* g, const char* port, T& v) {
    size_t n = 0;
    return nodus_headless_canvas_port_consume(g, port, &v, sizeof(v), &n) && n == sizeof(v);
}
struct Walker {          // a level's own, as far as a seat's three cables see it
    NodusHeadlessGraph* level{};
    double x{};
    std::vector<std::int64_t> walked;
    void turn() {
        for (WalkOrder o{}; take(level, "orders_here", o);) {
            if (o.command.operation == WalkOperation::place) x = o.command.parameters[0];
            else { x += .05; walked.push_back(o.ticket); }
            CHECK(give(level, "receipts_here", WalkReceipt{o.ticket, 0}));
        }
        ActorWalkObservation o{};
        o.eye = {x, 1.65, 0.};
        give(level, "observation_here", o);
    }
};
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const fs::path at = fs::absolute(fs::path(argv[1]) / ("seat_door_link_test_" + std::to_string(std::time(nullptr))));
    fs::create_directories(at);
    const auto id = headless_rows::build_named("seat_door", at / "module_library");
    if (id.empty()) return 3;
    NodusHeadlessGraph *home = nodus_headless_create(), *away = nodus_headless_create();
    const auto port = [](NodusHeadlessGraph* g, const char* name, bool in, int32_t table, int32_t pin, int32_t bytes) {
        const int32_t p = nodus_headless_declare_canvas_port(g, name, in ? GP_CANVAS_PORT_IN : GP_CANVAS_PORT_OUT, 0), root = nodus_headless_canvas_root_module(g);
        if (table < 0) return p;
        const GP_CanvasEdgeDesc e{in ? root : table, in ? p : base + pin, in ? table : root, in ? base + pin : p};
        const int32_t edge = nodus_headless_add_edge(g, &e, 0);
        const NodusHeadlessFifoConfig fifo{bytes, 64, 0, bytes == 8 ? nodus_headless_abstract_tensor_type_id() : -1, 2, 0, 0};
        const bool joined = p >= 0 && edge >= 0 && nodus_headless_configure_edge_fifo(g, edge, &fifo);
        if (!joined) std::printf("FAIL port %s is not joined: port %d, cable %d\n", name, p, edge), ++failures;
        return p;
    };
    GP_CanvasModuleDesc d{};
    d.w = 200; d.h = 200;
    std::snprintf(d.label, sizeof(d.label), "Door");
    const int32_t door = nodus_headless_add_module(home, &d), row = nodus_headless_bind_plugin_tool(home, door, id.c_str());
    CHECK(door >= 0 && row == 0 && nodus_headless_set_module_stack_contract(home, door, 1) && nodus_headless_set_module_empty_input(home, door, 1));
    port(home, "seat_orders", true, door, seat_door_orders, sizeof(WalkOrder));
    port(home, "seat_receipts", false, door, seat_door_receipts, sizeof(WalkReceipt));
    port(home, "seat_observation", false, door, seat_door_observation, sizeof(ActorWalkObservation));
    port(home, "crossing", true, door, seat_door_crossing, 8);
    port(home, "side", false, door, seat_door_side, 8);
    port(home, "orders_here", false, door, seat_door_orders_out, sizeof(WalkOrder));
    port(home, "receipts_here", true, door, seat_door_receipts_in, sizeof(WalkReceipt));
    port(home, "observation_here", true, door, seat_door_observation_in, sizeof(ActorWalkObservation));

    // The link the two have, and over it a link for each cable of the seat: the level offers a free seat's three, the door takes them.
    { uint8_t key[32]; nodus::link::random_bytes(key, sizeof(key)); std::ofstream(at / "link.key", std::ios::binary).write(reinterpret_cast<const char*>(key), sizeof(key)); }
    const std::string key = (at / "link.key").string();
    const int32_t hub = nodus_headless_open_link_host(away, "hub", "hub", 0, 0, key.c_str());
    CHECK(hub > 0 && nodus_headless_open_link_dial(home, "level", "ws", "127.0.0.1", uint16_t(hub), "hub", key.c_str()));
    struct Cable { const char* name; int32_t pin; bool outward; int32_t bytes; const char* there; };
    const Cable cables[] = {{"seat.orders", seat_door_orders_out + 1, true, sizeof(WalkOrder), "orders_here"},
                            {"seat.receipts", seat_door_receipts_in + 1, false, sizeof(WalkReceipt), "receipts_here"},
                            {"seat.observation", seat_door_observation_in + 1, false, sizeof(ActorWalkObservation), "observation_here"}};
    for (const auto& c : cables) {
        const int32_t listens = nodus_headless_open_link_host(away, c.name, c.name, 0, 0, key.c_str());
        CHECK(listens > 0 && nodus_headless_hub_offer(away, "hub", c.name, "ws", "127.0.0.1", uint16_t(listens)));
        const int32_t p = port(away, c.there, !c.outward, -1, 0, c.bytes), root = nodus_headless_canvas_root_module(away);
        CHECK(nodus_headless_cross_records(away, c.name, root, p, c.outward ? 0 : 1, c.bytes, 64));
        const std::string mine = std::string("far.") + c.name;
        char why[256] = {};
        CHECK(nodus_headless_hub_cable(home, "level", mine.c_str(), c.name));
        if (!nodus_headless_cross_records_at(home, mine.c_str(), ("Door.0:" + std::to_string(c.pin)).c_str(), c.outward ? 1 : 0, c.bytes, 64, why, sizeof(why)))
            std::printf("FAIL %s\n", why), ++failures;
        CHECK(nodus_headless_cross_records(home, mine.c_str(), door, base + c.pin, c.outward ? 1 : 0, c.bytes, 64));      // asked again: the same one
        CHECK(!nodus_headless_cross_records(home, "nowhere", door, base + c.pin, 1, c.bytes, 64));
    }

    Walker here{home}, there{away};
    there.x = 30.;
    std::int64_t sent = 0, answered = 0;
    std::set<std::int64_t> told;         // a receipt names its order: just after a crossing the last ones of the one level may come among the first of the other
    double eye = 0.;
    int side = -1;
    bool pilot = true;
    const auto step = [&] {
        if (pilot && sent - answered < 16 && give(home, "seat_orders", WalkOrder{sent + 1, {WalkOperation::walk, {.02, 0., 1., 1.4}}})) ++sent;
        nodus_headless_step(home, 1. / 60.);
        if (away) { nodus_headless_step(away, 1. / 60.); there.turn(); }
        here.turn();
        for (WalkReceipt r{}; take(home, "seat_receipts", r);) { CHECK(r.ticket > 0 && r.ticket <= sent && told.insert(r.ticket).second); answered = std::int64_t(told.size()); }
        for (ActorWalkObservation o{}; take(home, "seat_observation", o);) eye = o.eye[0];
        for (std::uint64_t h{}; take(home, "side", h);) { double s = -1.; nodus_tensor_read(h, 0, &s, sizeof(s)); nodus_tensor_destroy(h); side = int(s); }
    };
    const auto until = [&](auto&& done, double seconds = 20.) {
        for (const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds); std::chrono::steady_clock::now() < end;) {
            step();
            if (done()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    };
    const auto cross = [&](double to) {
        const double asked[7]{to, to > .5 ? 10. : 1., 1.65, 0., 0., -50., 0.};
        const uint64_t shape[1]{7}, h = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
        nodus_tensor_write(h, 0, asked, sizeof(asked));
        CHECK(give(home, "crossing", h));
    };
    // 1
    CHECK(until([&] { return answered >= 20; }) && side == 0 && there.walked.empty());
    // 2: asked before the link may even be up: the body goes when the other level answers, and not before
    cross(1.);
    const auto from = std::chrono::steady_clock::now();
    CHECK(until([&] { return side == 1; }));
    std::printf("crossed in %.0f ms, link included\n", 1e3 * std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count());
    const auto left = here.walked.size();
    CHECK(until([&] { return there.walked.size() >= 40 && answered >= std::int64_t(left) + 40; }));
    CHECK(here.walked.size() == left && here.x == 0. && std::abs(eye - there.x) < 2.);
    for (std::size_t k = 0; k < here.walked.size(); ++k) CHECK(here.walked[k] == std::int64_t(k) + 1);
    for (std::size_t k = 0; k < there.walked.size(); ++k) CHECK(there.walked[k] == std::int64_t(left + k) + 1);
    // 3
    cross(0.);
    const auto back = std::chrono::steady_clock::now();
    CHECK(until([&] { return side == 0 && here.walked.size() >= left + 20; }));
    std::printf("home and walking in %.0f ms\n", 1e3 * std::chrono::duration<double>(std::chrono::steady_clock::now() - back).count());
    // 4
    pilot = false;
    until([&] { return answered == sent; });
    CHECK(answered == sent);
    cross(1.);
    CHECK(until([&] { return side == 1; }));
    nodus_headless_destroy(away);
    away = nullptr;
    cross(0.);
    CHECK(until([&] { return side == 0; }));
    const auto again = here.walked.size();
    pilot = true;
    CHECK(until([&] { return here.walked.size() >= again + 20; }));
    nodus_headless_destroy(home);
    std::printf(failures ? "%d failures\n" : "seat door over a link: ok\n", failures);
    return failures ? 1 : 0;
}
