// link_hub_test <work dir> [<UDP broker host> <port> <its key file>]: cables between two instances, introduced over the hub of the link they already have. Two plain
// Nodus graphs in one process, so the two ends of a link have different ids here.
//   1 a cable opens with no address or key on the asking side, and tensors go both ways on it, not on the hub's link
//   2 a cable that is not offered, or is offered on another hub, does not open
//   3 each side knows how the other end of the cable stands; ordinary control packets still pass the hub
//   4 the hosting side restarts from its file: the hub and then the cable come back by themselves; so does the asking side
//   5 the asking side's file names no key and no address for the cable
//   7 a cable that packs and seals: every tensor whole, fewer bytes sent; the options come back with the file; a side that
//     does not hold the seal gets nothing
//   6 given a broker, a UDP cable: the two sides meet there with a key that came over the hub, then talk directly
//   8 given a broker, a side that holds one rendezvous and no key: it is not renewed while it is linked; when the other side
//     goes and comes back, its next rendezvous links the same tables again, and a cable its hub introduced comes back too
#include "nodus_work_records.h"   // first: winsock2.h before windows.h
#include "nodus_link_udp.h"
#include "nodus_headless_abi.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

namespace fs = std::filesystem;
using namespace nodus::link;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %d %s\n", __LINE__, #c); ++failures; } } while (0)

static std::string key_file(const fs::path& p) {
    Key key{};
    random_bytes(key.data(), key.size());
    std::ofstream k(p, std::ios::binary);
    k.write(reinterpret_cast<const char*>(key.data()), key.size());
    return p.string();
}
static std::string text_of(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::stringstream s; s << in.rdbuf();
    return s.str();
}
static NodusHeadlessGraph *hosts, *asks;
template <class F> static bool until(F&& done, double seconds = 20) {
    const auto from = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - from < std::chrono::duration<double>(seconds)) {
        if (done()) return true;
        nodus_headless_step(hosts, 1. / 60.); nodus_headless_step(asks, 1. / 60.);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
}
static bool carries(NodusHeadlessGraph* from, const char* out, NodusHeadlessGraph* to, const char* in, const std::vector<uint8_t>& bytes) {
    uint64_t h = handle_of(tensor1(NODUS_DTYPE_U8, bytes));
    bool gone = false;
    return until([&] {
        NodusHeadlessPublishResult pushed{};
        if (!gone) gone = nodus_headless_push_token_ex(from, out, &h, sizeof(h), &pushed) && pushed.accepted;
        uint64_t got = 0;
        size_t n = 0;
        while (nodus_headless_pull_token(to, in, &got, sizeof(got), &n) && n == sizeof(got) && got) {
            const bool same = tensor_of(got).bytes == bytes;
            nodus_tensor_destroy(got);
            if (same) return true;
        }
        return false;
    });
}
static int32_t state_of(const char* id) {
    int32_t state = -1; uint64_t c[16] = {};
    return nodus_headless_link_report(id, &state, c) ? state : -1;
}
static uint64_t tensors_sent(const char* id) {
    int32_t state = 0; uint64_t c[16] = {};
    nodus_headless_link_report(id, &state, c);
    return c[6];
}

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const fs::path work = fs::absolute(fs::path(argv[1]) / ("link_hub_test_" + std::to_string(std::time(nullptr))));
    fs::create_directories(work);
    const auto hub_key = key_file(work / "hub.key"), cable_key = key_file(work / "cable.key");
    hosts = nodus_headless_create(); asks = nodus_headless_create();
    const int32_t hub = nodus_headless_open_link_host(hosts, "hub.here", "hub", 0, 0, hub_key.c_str());
    const int32_t cable = nodus_headless_open_link_host(hosts, "jobs", "jobs", 0, 0, cable_key.c_str());
    const int32_t other = nodus_headless_open_link_host(hosts, "secret", "secret", 0, 0, cable_key.c_str());
    CHECK(hub > 0 && cable > 0 && other > 0);
    CHECK(!nodus_headless_hub_offer(hosts, "nowhere", "jobs", "ws", "127.0.0.1", uint16_t(cable)));
    CHECK(!nodus_headless_hub_offer(hosts, "hub.here", "hub.here", "ws", "127.0.0.1", uint16_t(cable)));
    CHECK(!nodus_headless_hub_offer(hosts, "hub.here", "jobs", "udp", "127.0.0.1", uint16_t(cable)));   // it is a web socket link
    CHECK(nodus_headless_hub_offer(hosts, "hub.here", "jobs", "ws", "127.0.0.1", uint16_t(cable)));
    CHECK(nodus_headless_hub_offer(hosts, "jobs", "secret", "ws", "127.0.0.1", uint16_t(other)));       // on another hub
    CHECK(nodus_headless_open_link_dial(asks, "hub.there", "ws", "127.0.0.1", uint16_t(hub), "hub", hub_key.c_str()));
    CHECK(!nodus_headless_hub_cable(asks, "nowhere", "work", "jobs"));
    CHECK(nodus_headless_hub_cable(asks, "hub.there", "work", "jobs"));
    CHECK(nodus_headless_hub_cable(asks, "hub.there", "work", "jobs") && !nodus_headless_hub_cable(asks, "hub.there", "work", "else"));
    CHECK(nodus_headless_hub_cable(asks, "hub.there", "denied", "secret"));
    CHECK(nodus_headless_hub_cable(asks, "hub.there", "missing", "nothing-here"));
    const auto from = std::chrono::steady_clock::now();
    CHECK(until([] { return state_of("work") == 1 && state_of("jobs") == 1; }));
    std::printf("introduced and open in %.2f s\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count());
    const uint64_t on_hub = tensors_sent("hub.here") + tensors_sent("hub.there");
    CHECK(carries(hosts, "jobs.send", asks, "work.received", std::vector<uint8_t>(300000, 7)));
    CHECK(carries(asks, "work.send", hosts, "jobs.received", std::vector<uint8_t>(1000, 8)));
    CHECK(tensors_sent("hub.here") + tensors_sent("hub.there") == on_hub);
    CHECK(state_of("denied") == 0 && state_of("missing") == 0 && state_of("secret") == 0);
    uint64_t peer[9] = {};
    CHECK(until([&] { return nodus_headless_hub_peer("jobs", peer) && peer[0] == 1 && peer[5] == 1 && peer[6] == 1; }, 8));
    CHECK(until([&] { return nodus_headless_hub_peer("work", peer) && peer[0] == 1 && peer[5] == 1 && peer[6] == 1; }, 8));
    {
        ControlPacket p; p.kind = uint16_t(ControlKind::Api); p.seq = 5; p.length = 3;
        std::vector<uint8_t> b(kControlPacketBytes);
        encode_control(p, b.data());
        CHECK(carries(hosts, "hub.here.control", asks, "hub.there.control.received", b));
    }
    // Numbers that hardly change from one tensor to the next, then noise, then a picture-like tensor.
    CHECK(!nodus_headless_set_link_options("jobs", 2, 0, 0) && !nodus_headless_set_link_options("nowhere", 1, 0, 0));
    CHECK(nodus_headless_set_link_options("jobs", 1, 8, 1));
    std::vector<double> numbers(4000);
    for (size_t i = 0; i < numbers.size(); ++i) numbers[i] = 1. + double(i) * .37;
    std::vector<uint8_t> noise(100000);
    random_bytes(noise.data(), noise.size());
    uint64_t was[10] = {}, now[10] = {};
    CHECK(nodus_headless_link_traffic("jobs", was));
    for (int i = 0; i < 6; ++i) {
        numbers[size_t(i) * 7] += .5;
        const auto* p = reinterpret_cast<const uint8_t*>(numbers.data());
        CHECK(carries(hosts, "jobs.send", asks, "work.received", std::vector<uint8_t>(p, p + numbers.size() * 8)));
        CHECK(carries(asks, "work.send", hosts, "jobs.received", std::vector<uint8_t>(p, p + 8000)));
    }
    CHECK(nodus_headless_link_traffic("jobs", now));
    std::printf("packed: %llu bytes went as %llu\n", (unsigned long long)(now[0] - was[0]), (unsigned long long)(now[1] - was[1]));
    CHECK(now[0] - was[0] == 6 * 32000 && now[1] - was[1] < 6 * 32000 / 3);
    CHECK(nodus_headless_link_traffic("work", now) && now[1] < now[0]);                               // the other side answers in kind
    for (int i = 0; i < 12; ++i) CHECK(carries(hosts, "jobs.send", asks, "work.received", noise));
    CHECK(carries(hosts, "jobs.send", asks, "work.received", std::vector<uint8_t>(3 << 20, 5)));
    {
        const int32_t sealed = nodus_headless_open_link_host(hosts, "sealed", "sealed", 0, 0, cable_key.c_str());
        CHECK(sealed > 0 && nodus_headless_set_link_options("sealed", 0, 0, 1));
        const auto own_key = work / "keyless.key";   // the same key in a file of its own: the asking side never names the cable's
        std::filesystem::copy_file(cable_key, own_key);
        CHECK(nodus_headless_open_link_dial(asks, "keyless", "ws", "127.0.0.1", uint16_t(sealed), "sealed", own_key.string().c_str()));
        uint64_t h = handle_of(tensor1(NODUS_DTYPE_U8, noise)), got = 0;
        NodusHeadlessPublishResult pushed{};
        size_t n = 0;
        nodus_headless_push_token_ex(asks, "keyless.send", &h, sizeof(h), &pushed);
        CHECK(!until([&] { return nodus_headless_pull_token(hosts, "sealed.received", &got, sizeof(got), &n) && got; }, 3));
        CHECK(nodus_headless_set_link_options("keyless", 0, 0, 1));
        CHECK(carries(asks, "keyless.send", hosts, "sealed.received", noise));
        CHECK(carries(hosts, "sealed.send", asks, "keyless.received", noise));
    }
    const auto hosts_file = work / "hosts.canvas", asks_file = work / "asks.canvas";
    CHECK(nodus_headless_save_file(hosts, hosts_file.string().c_str()) && nodus_headless_save_file(asks, asks_file.string().c_str()));
    const auto saved = text_of(asks_file);
    CHECK(saved.find("LINK_CABLE hub.there work jobs") != std::string::npos && saved.find("cable.key") == std::string::npos &&
          saved.find("127.0.0.1 " + std::to_string(cable)) == std::string::npos);
    CHECK(text_of(hosts_file).find("LINK_OPTIONS jobs 1 8 1 ") != std::string::npos);
    CHECK(text_of(hosts_file).find("LINK_OFFER hub.here jobs ws 127.0.0.1 " + std::to_string(cable)) != std::string::npos);
    for (int side = 0; side < 2; ++side) {
        auto*& g = side ? asks : hosts;
        nodus_headless_destroy(g);
        g = nodus_headless_create();
        if (!side) {   // it listened on ports the system picked: the same ones, so its offers stay true
            CHECK(nodus_headless_open_link_host(g, "hub.here", "hub", uint16_t(hub), 0, hub_key.c_str()) == hub);
            CHECK(nodus_headless_open_link_host(g, "jobs", "jobs", uint16_t(cable), 0, cable_key.c_str()) == cable);
            CHECK(nodus_headless_open_link_host(g, "sealed", "sealed", 0, 0, cable_key.c_str()) > 0);
            CHECK(nodus_headless_open_link_host(g, "secret", "secret", uint16_t(other), 0, cable_key.c_str()) == other);
        }
        CHECK(nodus_headless_load_file(g, (side ? asks_file : hosts_file).string().c_str()));
        const auto again = std::chrono::steady_clock::now();
        CHECK(carries(hosts, "jobs.send", asks, "work.received", std::vector<uint8_t>(5000, uint8_t(20 + side))));
        CHECK(carries(asks, "work.send", hosts, "jobs.received", std::vector<uint8_t>(5000, uint8_t(30 + side))));
        std::printf("%s restarted from its file: back in both ways after %.1f s\n", side ? "asking side" : "hosting side",
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - again).count());
        int32_t kept[3] = {};
        CHECK(nodus_headless_link_options("jobs", kept) && kept[0] == 1 && kept[1] == 8 && kept[2] == 1);
    }
    if (argc == 5) {
        const uint16_t broker = uint16_t(std::atoi(argv[3]));
        CHECK(nodus_headless_open_link_dial(hosts, "direct", "udp-host", argv[2], broker, "direct", argv[4]));
        CHECK(!nodus_headless_hub_offer(hosts, "hub.here", "direct", "ws", argv[2], broker));
        CHECK(nodus_headless_hub_offer(hosts, "hub.here", "direct", "udp", argv[2], broker));
        CHECK(nodus_headless_hub_cable(asks, "hub.there", "fast", "direct"));
        const auto began = std::chrono::steady_clock::now();
        CHECK(until([] { return state_of("fast") == 1 && state_of("direct") == 1; }, 60));
        std::printf("UDP cable open, back in %.2f s\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count());
        std::vector<uint8_t> large(8 << 20);
        for (size_t i = 0; i < large.size(); ++i) large[i] = uint8_t(i * 31 + (i >> 9));
        const auto sends = std::chrono::steady_clock::now();
        CHECK(carries(hosts, "direct.send", asks, "fast.received", large));
        std::printf("8 MiB over it, back in %.2f s\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - sends).count());
        CHECK(carries(asks, "fast.send", hosts, "direct.received", std::vector<uint8_t>(1000, 9)));

        Key secret{};
        { std::ifstream k(argv[4], std::ios::binary); k.read(reinterpret_cast<char*>(secret.data()), std::streamsize(secret.size())); CHECK(k.gcount() == 32); }
        struct Meeting { LinkId id; uint64_t expires; Key key; };
        const auto issue = [&] {
            Meeting m{new_link_id(), uint64_t(std::time(nullptr)) + 240, {}};
            m.key = rendezvous_key(secret, m.id, Role::Dialer, m.expires, "given");
            return m;
        };
        const auto renew = [&](NodusHeadlessGraph* g, const char* id, const Meeting& m) {
            return nodus_headless_renew_link_udp_dialer(g, id, m.id.data(), m.expires, m.key.data()) != 0;
        };
        const auto opens = [&] {
            CHECK(nodus_headless_open_link_dial(hosts, "given.here", "udp-host", argv[2], broker, "given", argv[4]));
            CHECK(nodus_headless_open_link_dial(hosts, "more", "udp-host", argv[2], broker, "more", argv[4]));
            CHECK(nodus_headless_hub_offer(hosts, "given.here", "more", "udp", argv[2], broker));
        };
        opens();
        const auto first = issue();
        CHECK(nodus_headless_register_link_udp_dialer(asks, "given.there", argv[2], broker, "given", int32_t(Role::Dialer), first.id.data(),
                                                      first.expires, first.key.data(), 0, 0, 0));
        CHECK(nodus_headless_compose_link_tables(asks, "given.there", 0));
        CHECK(!renew(asks, "given.there", issue()));                                                    // still waiting
        CHECK(nodus_headless_hub_cable(asks, "given.there", "extra", "more"));
        CHECK(until([] { return state_of("given.there") == 1 && state_of("extra") == 1 && state_of("more") == 1; }, 60));
        CHECK(carries(asks, "given.there.send", hosts, "given.here.received", std::vector<uint8_t>(5000, 11)));
        CHECK(!renew(asks, "given.there", issue()) && !renew(asks, "extra", issue()));                  // linked
        CHECK(!renew(hosts, "given.there", issue()) && !renew(asks, "nowhere", issue()));               // not this graph's; none
        const int32_t tables = nodus_headless_get_module_count(asks);
        nodus_headless_destroy(hosts);                                                                  // the far side goes
        hosts = nodus_headless_create();
        CHECK(until([] { return state_of("given.there") >= 2; }, 60));
        CHECK(!renew(asks, "extra", issue()));                                                          // its hub introduces it
        opens();                                                                                        // and comes back
        const auto again = std::chrono::steady_clock::now();
        CHECK(renew(asks, "given.there", issue()) && state_of("given.there") == 0);
        CHECK(until([] { return state_of("given.there") == 1 && state_of("extra") == 1 && state_of("more") == 1; }, 90));
        std::printf("renewed with its next rendezvous: the link and the cable on it back in %.2f s\n",
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - again).count());
        CHECK(nodus_headless_get_module_count(asks) == tables);
        CHECK(carries(asks, "given.there.send", hosts, "given.here.received", std::vector<uint8_t>(5000, 12)));
        CHECK(carries(hosts, "given.here.send", asks, "given.there.received", std::vector<uint8_t>(5000, 13)));
        CHECK(carries(hosts, "more.send", asks, "extra.received", std::vector<uint8_t>(5000, 14)));
    }
    nodus_headless_destroy(asks); nodus_headless_destroy(hosts);
    std::printf("link_hub_test: %d failures\n", failures);
    return failures ? 1 : 0;
}
