// link_udp_test: a UDP link over a path with a slowest point, a short queue, a delay and random loss, in this process.
// A stand-in broker introduces each side to a relay socket instead of to the other side; the relay is the path.
//   1 every message arrives once, in order and whole, both ways, on both channels
//   2 bulk keeps moving when far more waits than the path holds
//   3 a small control message does not wait for the bulk ahead of it
#include "nodus_link_udp.h"

#include <chrono>
#include <cstdio>
#include <deque>
#include <random>
#include <thread>

using namespace nodus::link;
using Clock = std::chrono::steady_clock;

static int failures = 0;
#define CHECK(x) do { if (!(x)) { ++failures; std::printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

struct Path {
    double packets_a_ms, delay_ms, loss;
    size_t queue;
};

// One direction of the path.
struct Way {
    struct Packet { Clock::time_point at; std::vector<uint8_t> bytes; };
    std::deque<Packet> going;
    Clock::time_point free{};
    size_t dropped = 0, carried = 0;
    void take(const uint8_t* p, size_t n, const Path& path, std::mt19937& random) {
        const auto now = Clock::now();
        const auto each = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(1 / path.packets_a_ms));
        if (free < now) free = now;
        if ((free - now) / each >= long(path.queue) || std::uniform_real_distribution<>(0, 1)(random) < path.loss) { ++dropped; return; }
        free += each; ++carried;
        going.push_back({free + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(path.delay_ms)),
                         std::vector<uint8_t>(p, p + n)});
    }
};

static std::vector<uint8_t> message(size_t n, int which) {
    std::vector<uint8_t> m(n);
    for (size_t i = 0; i < n; ++i) m[i] = uint8_t(i * 7 + (i >> 8) + size_t(which) * 31);
    return m;
}

static void over(const char* name, const Path& path, double least_part, int repair = 0) {
    const uint32_t here = 0x0100007F;   // 127.0.0.1 in network order
    UdpSocket broker, relay[2];
    Key keys[2]; LinkId ids[2], pair;
    std::mt19937 random(5);
    for (auto* b : {keys[0].data(), keys[1].data()}) for (int i = 0; i < 32; ++i) b[i] = uint8_t(random());
    for (int k = 0; k < 2; ++k) for (auto& b : ids[k]) b = uint8_t(random());
    for (auto& b : pair) b = uint8_t(random());
    uint8_t session[32]; for (auto& b : session) b = uint8_t(random());

    std::unique_ptr<UdpCore> side[2];
    for (int k = 0; k < 2; ++k) {
        UdpTarget t;
        t.broker_host = "127.0.0.1"; t.broker_port = broker.local_port(); t.prefix = "path";
        t.role = k ? Role::Dialer : Role::Host; t.link_id = ids[k]; t.key = keys[k];
        side[k] = std::make_unique<UdpCore>(t, 1 << 20, 64 << 20);
    }
    side[0]->repair(repair);
    uint16_t ports[2] = {};
    Way way[2];
    const auto pump = [&] {
        uint8_t d[2048]; uint32_t ip; uint16_t port;
        for (int n; (n = broker.receive(d, sizeof(d), ip, port)) > 0;) {
            if (n < 38) continue;
            const int k = std::memcmp(d + 8, ids[0].data(), 16) == 0 ? 0 : 1;
            ports[k] = port;
            uint8_t plain[62] = {}, out[24 + 12 + 62 + 16] = {};
            const uint16_t to = relay[k].local_port();   // side k sends to relay[k]; relay[k] is also where the other's packets come from
            std::memcpy(plain, &here, 4); put_le(plain + 4, to, 2);
            plain[6] = uint8_t(k ? Role::Host : Role::Dialer);
            std::memcpy(plain + 8, pair.data(), 16); std::memcpy(plain + 24, session, 32);
            put_le(out, kRendezvousMagic, 4); out[4] = uint8_t(UdpKind::Intro);
            std::memcpy(out + 8, ids[k].data(), 16);
            for (int i = 0; i < 12; ++i) out[24 + i] = uint8_t(random());
            Aead seal(keys[k].data());
            if (seal.seal(out + 24, out, 24, plain, 62, out + 36)) broker.send(ip, port, out, sizeof(out));
        }
        for (int k = 0; k < 2; ++k) {
            for (int n; (n = relay[k].receive(d, sizeof(d), ip, port)) > 0;) way[k].take(d, size_t(n), path, random);
            auto& g = way[k].going;
            for (; !g.empty() && g.front().at <= Clock::now(); g.pop_front())
                if (ports[1 - k]) relay[1 - k].send(here, ports[1 - k], g.front().bytes.data(), g.front().bytes.size());
        }
        side[0]->pump(); side[1]->pump();
        std::this_thread::yield();
    };
    auto began = Clock::now();
    const auto since = [&] { return std::chrono::duration<double>(Clock::now() - began).count(); };
    while (since() < 15 && !(side[0]->open() && side[1]->open())) pump();
    CHECK(side[0]->open() && side[1]->open());
    if (!side[0]->open() || !side[1]->open()) return;

    const int count = 240; const size_t each = 36000;
    for (int i = 0; i < count; ++i) CHECK(side[0]->queue(1, message(each, i).data(), each, nullptr, 0));
    for (int i = 0; i < 20; ++i) CHECK(side[1]->queue(1, message(12000, i).data(), 12000, nullptr, 0));
    began = Clock::now();
    int got = 0, back = 0, asked = 0, told = 0;
    double slowest = 0; Clock::time_point said{};
    std::vector<uint8_t> m;
    while (since() < 90 && (got < count || back < 20)) {
        if (asked == told && got < count) { const uint8_t note[20] = {uint8_t(asked)}; side[0]->queue(0, note, 20, nullptr, 0); ++asked; said = Clock::now(); }
        pump();
        while (side[1]->next(1, m)) { CHECK(m == message(each, got)); ++got; }
        while (side[0]->next(1, m)) { CHECK(m == message(12000, back)); ++back; }
        while (side[1]->next(0, m)) { CHECK(m.size() == 20 && m[0] == uint8_t(told)); ++told; slowest = std::max(slowest, std::chrono::duration<double, std::milli>(Clock::now() - said).count()); }
    }
    const double took = since(), full = count * each / 1200. / path.packets_a_ms / 1000;
    std::printf("%s: %d of %d back in %.2f s, %.0f%% of what the path can carry; %zu packets lost of %zu; slowest control message %.0f ms\n",
                name, got, count, took, 100 * full / took, way[0].dropped, way[0].dropped + way[0].carried, slowest);
    const auto sent = side[0]->traffic(), taken = side[1]->traffic();
    std::printf("    %llu datagrams, %llu sent again, %llu made from repairs, round trip %.0f ms\n", (unsigned long long)sent[0],
                (unsigned long long)sent[1], (unsigned long long)taken[2], double(sent[3]) / 1000);
    CHECK((taken[2] > 0) == (repair > 0 && way[0].dropped > 10));
    CHECK(got == count && back == 20 && told > 3);
    CHECK(full / took >= least_part);
}

// A side with no peer yet goes on saying hello to the broker for as long as its rendezvous lives, whatever its punch
// timeout is; past that it closes. (Two sides that each gave up after their timeout and came back later in turns never
// met: each found only the other's abandoned attempt.)
static void waits() {
    UdpSocket broker;
    const auto side = [&](uint64_t life) {
        UdpTarget t;
        t.broker_host = "127.0.0.1"; t.broker_port = broker.local_port(); t.prefix = "wait";
        t.role = Role::Host; t.timeout_ms = 300; t.expires_at = uint64_t(std::time(nullptr)) + life;
        for (auto& b : t.link_id) b = uint8_t(life);
        return std::make_unique<UdpCore>(t, 1 << 20, 64 << 20);
    };
    auto patient = side(60), brief = side(2);
    int hellos = 0;
    const auto began = Clock::now();
    const auto since = [&] { return std::chrono::duration<double>(Clock::now() - began).count(); };
    bool patient_at_one = false, brief_at_one = false;
    while (since() < 4.5) {
        uint8_t d[2048]; uint32_t ip; uint16_t port;
        for (int n; (n = broker.receive(d, sizeof(d), ip, port)) > 0;) if (n >= 38 && d[8] == 60) ++hellos;
        patient->pump(); brief->pump();
        if (since() > 1.0 && since() < 1.2) { patient_at_one = !patient->closed(); brief_at_one = !brief->closed(); }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    std::printf("waiting at the broker: after 1 s (punch timeout 0.3 s) both sides still say hello: %d %d; %d hellos in 4.5 s; "
                "the 2 s rendezvous closed: %d, the 60 s one: %d\n", patient_at_one, brief_at_one, hellos, brief->closed(), patient->closed());
    CHECK(patient_at_one && brief_at_one && hellos >= 6 && brief->closed() && !patient->closed());
}

int main() {
    waits();
    over("clean, 30 ms each way", {4, 30, 0, 200}, 0.5);
    over("short queue", {4, 30, 0, 40}, 0.4);
    over("one in 200 lost", {4, 30, 0.005, 200}, 0.25);
    over("one in 200 lost, repairs", {4, 30, 0.005, 200}, 0.25, 8);
    over("one in 30 lost", {4, 30, 0.033, 200}, 0.02);
    over("one in 30 lost, repairs", {4, 30, 0.033, 200}, 0.02, 8);
    over("near", {40, 0.5, 0, 400}, 0.2);
    std::printf("link_udp_test: %d failures\n", failures);
    return failures ? 1 : 0;
}
