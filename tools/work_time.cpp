// nodus_work_time: times law orders sent to another instance over a cable, by whichever transport the cable's link uses.
//   nodus_work_time <law library> <entry> <program id> <in dtype:NxM,...> <out dtype:NxM,...> <transport> <host> <port>
//                   <link name> <key file> [orders] [waiting at once] [ticks a second, 0 = as fast as it goes]
//                   [pack] [repair] [seal]   the link's options (nodus_headless_set_link_options)
// transport: host (this side listens on 127.0.0.1:port), ws, wss, udp-host, udp-dialer (nodus_headless_open_link_dial).
// hub-udp: a hub link meets the worker's instance at the UDP broker, and the timed cable, a second UDP link, is offered over
// it as "time" (the worker's side: --keep-link HUB:udp-dialer:..., --hub-cable HUB:ID:time, --offer-worker ID:...).
// Every answer is compared with the same law run here, on the same inputs; that run is also the time to compare with.
#include "nodus_work_records.h"   // first: winsock2.h before windows.h
#include "graph_policy.h"
#include "nodus_headless_abi.h"
#include "platform_library.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <sstream>
#include <thread>

using namespace nodus::link;
using Clock = std::chrono::steady_clock;

static std::vector<TensorBytes> buffers(const std::string& text) {
    std::vector<TensorBytes> all;
    std::stringstream list(text);
    for (std::string one; std::getline(list, one, ',');) {
        TensorBytes t;
        const auto colon = one.find(':');
        t.dtype = std::atoi(one.c_str());
        if (colon == std::string::npos || t.dtype != NODUS_DTYPE_F64) throw std::runtime_error("a buffer is 2:NxM (float64), not " + one);
        std::stringstream shape(one.substr(colon + 1));
        size_t n = 8;
        for (std::string extent; std::getline(shape, extent, 'x');) { t.shape.push_back(std::strtoull(extent.c_str(), nullptr, 10)); n *= size_t(t.shape.back()); }
        t.bytes.resize(n);
        all.push_back(std::move(t));
    }
    return all;
}
static double seconds(Clock::duration d) { return std::chrono::duration<double>(d).count(); }

// Every table and path of this side takes all that waits.
static bool take_all(NodusHeadlessGraph* g) {
    namespace policy = nodus::graph_policy;
    policy::Head ask, h;
    policy::Receipt first;
    std::vector<uint8_t> all(size_t(nodus_headless_graph_policy(g, &ask, sizeof(ask), &first, sizeof(first))));
    if (all.size() < sizeof(first) + sizeof(h) || nodus_headless_graph_policy(g, &ask, sizeof(ask), all.data(), int64_t(all.size())) != int64_t(all.size())) return false;
    std::memcpy(&h, all.data() + sizeof(first), sizeof(h));
    std::vector<uint8_t> set(sizeof(h) + h.tables * sizeof(policy::Table) + h.paths * sizeof(policy::Path));
    const uint8_t* from = all.data() + sizeof(first) + sizeof(h);
    uint8_t* to = set.data() + sizeof(h);
    for (uint32_t i = 0; i < h.tables; ++i, from += sizeof(policy::Table), to += sizeof(policy::Table)) {
        policy::Table was, now;
        std::memcpy(&was, from, sizeof(was));
        now.canvas = was.canvas; now.module = was.module; now.batch = 64;
        std::memcpy(to, &now, sizeof(now));
    }
    for (uint32_t i = 0; i < h.paths; ++i, from += sizeof(policy::Path), to += sizeof(policy::Path)) {
        policy::Path was, now;
        std::memcpy(&was, from, sizeof(was));
        now.canvas = was.canvas; now.index = was.index; now.length = 64;
        std::memcpy(to, &now, sizeof(now));
    }
    h.command = uint32_t(policy::Command::apply);
    std::memcpy(set.data(), &h, sizeof(h));
    policy::Receipt r;
    nodus_headless_graph_policy(g, set.data(), int64_t(set.size()), &r, sizeof(r));
    return r.status == 1;
}

int main(int argc, char** argv) try {
    if (argc < 11) { std::puts("nodus_work_time <law library> <entry> <program> <inputs> <outputs> <transport> <host> <port> <name> <key file> [orders] [waiting] [rate]"); return 2; }
    const auto library = platform_library_open(argv[1]);
    const auto law = library ? reinterpret_cast<void (*)(void**, int32_t*)>(platform_library_symbol(library, argv[2])) : nullptr;
    if (!law) throw std::runtime_error("the law could not be opened here");
    const uint64_t program = std::strtoull(argv[3], nullptr, 10);
    auto inputs = buffers(argv[4]), outputs = buffers(argv[5]);
    const std::string transport = argv[6];
    const uint16_t port = uint16_t(std::atoi(argv[8]));
    const size_t orders = argc > 11 ? size_t(std::atoll(argv[11])) : 200, window = argc > 12 ? size_t(std::atoll(argv[12])) : 32;
    const double rate = argc > 13 ? std::atof(argv[13]) : 0.;

    std::mt19937_64 random(7);
    std::uniform_real_distribution<double> spread(0.05, 1.);
    for (auto& t : inputs) for (size_t i = 0; i < t.bytes.size(); i += 8) { const double v = double(float(spread(random))); std::memcpy(t.bytes.data() + i, &v, 8); }   // as scene data has it: float32 values
    std::vector<void*> at;
    for (auto& t : inputs) at.push_back(t.bytes.data());
    for (auto& t : outputs) at.push_back(t.bytes.data());
    law(at.data(), nullptr);
    auto began = Clock::now();
    for (int i = 0; i < 50; ++i) law(at.data(), nullptr);
    const double here = seconds(Clock::now() - began) / 50;

    NodusHeadlessGraph* g = nodus_headless_create();
    const std::string name = argv[9], cable = name + ".work";
    const bool open = transport == "hub-udp" ? nodus_headless_open_link_dial(g, "hub", "udp-host", argv[7], port, argv[9], argv[10]) &&
                                                   nodus_headless_open_link_dial(g, "time", "udp-host", argv[7], port, cable.c_str(), argv[10]) &&
                                                   nodus_headless_hub_offer(g, "hub", "time", "udp", argv[7], port)
                    : transport == "host" ? nodus_headless_open_link_host(g, "time", argv[9], port, 0, argv[10]) > 0
                                          : nodus_headless_open_link_dial(g, "time", transport.c_str(), argv[7], port, argv[9], argv[10]) != 0;
    if (!open || !take_all(g)) throw std::runtime_error("the link was refused");
    if (argc > 16 && !nodus_headless_set_link_options("time", std::atoi(argv[14]), std::atoi(argv[15]), std::atoi(argv[16]))) throw std::runtime_error("the link cannot take these options");
    int32_t state = 0;
    uint64_t counts[16] = {};
    for (began = Clock::now(); state != 1 && seconds(Clock::now() - began) < 60; std::this_thread::sleep_for(std::chrono::milliseconds(2))) {
        nodus_headless_step(g, 1. / 60.);
        nodus_headless_link_report("time", &state, counts);
    }
    char reason[256] = "";
    nodus_headless_link_reason("time", reason, sizeof(reason));
    std::printf("%s: %s after %.1f s %s\n", transport.c_str(), state == 1 ? "linked" : "not linked", seconds(Clock::now() - began), reason);
    if (state != 1) return 1;

    uint64_t next = 1;
    int wrong = 0;
    const auto run = [&](size_t total, size_t most, const char* what) {
        std::map<uint64_t, Clock::time_point> out;
        std::vector<double> trips, busy;
        size_t asked = 0, bytes = 0;
        uint64_t held = 0;
        const auto start = Clock::now();
        auto tick = start;
        while (trips.size() < total && seconds(Clock::now() - start) < 120) {
            while (asked < total && out.size() < most) {
                if (!held) {
                    WorkItem w;
                    w.id = next; w.definition = program; w.inputs = inputs;
                    for (size_t i = 0; i < outputs.size(); ++i) w.outputs.push_back(i + 1);
                    const auto record = encode_work(w);
                    bytes = record.size();
                    held = handle_of(tensor1(NODUS_DTYPE_U8, record));
                }
                NodusHeadlessPublishResult pushed{};
                if (!nodus_headless_push_token_ex(g, "time.send", &held, sizeof(held), &pushed) || !pushed.accepted) break;
                out[next++] = Clock::now(); held = 0; ++asked;
            }
            nodus_headless_step(g, rate > 0 ? 1. / rate : 1. / 60.);
            uint64_t h = 0;
            size_t got = 0;
            while (nodus_headless_pull_token(g, "time.received", &h, sizeof(h), &got) && got == sizeof(h)) {
                if (!h) continue;
                WorkOutputs back;
                const bool read = decode_outputs(tensor_of(h).bytes, back);
                nodus_tensor_destroy(h);
                const auto sent = out.find(back.id);
                if (!read || sent == out.end()) { ++wrong; continue; }
                trips.push_back(seconds(Clock::now() - sent->second)); busy.push_back(back.ms / 1000);
                out.erase(sent);
                bool same = !back.status && back.state.size() == outputs.size();
                for (size_t i = 0; same && i < outputs.size(); ++i) {
                    same = back.state[i].second.size() == outputs[i].bytes.size();
                    for (size_t k = 0; same && k < outputs[i].bytes.size(); k += 8) {
                        double a, b;
                        std::memcpy(&a, back.state[i].second.data() + k, 8); std::memcpy(&b, outputs[i].bytes.data() + k, 8);
                        same = std::abs(a - b) <= 1e-9 * std::max(1., std::abs(b));
                    }
                }
                if (!same) { if (!wrong++) std::printf("order %llu: status %llu\n", (unsigned long long)back.id, (unsigned long long)back.status); }
            }
            if (rate > 0) { tick += std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1. / rate)); std::this_thread::sleep_until(tick); }
            else std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
        const double took = seconds(Clock::now() - start);
        std::sort(trips.begin(), trips.end()); std::sort(busy.begin(), busy.end());
        if (trips.empty()) { std::printf("%s: nothing came back\n", what); return; }
        std::printf("%s: %zu of %zu back, %.0f a second; there and back %.1f ms (middle), %.1f ms (slowest tenth); the law itself %.2f ms there, %.2f ms here; %zu bytes an order\n",
                    what, trips.size(), total, double(trips.size()) / took, trips[trips.size() / 2] * 1000, trips[trips.size() * 9 / 10] * 1000,
                    busy[busy.size() / 2] * 1000, here * 1000, bytes);
    };
    run(std::min<size_t>(orders, 30), 1, "one at a time");
    run(orders, window, "many at once");
    uint64_t t[10] = {};
    nodus_headless_link_traffic("time", t);
    const auto part = [](uint64_t a, uint64_t b) { return b ? 100. * double(a) / double(b) : 100.; };
    std::printf("out %llu bytes went as %.0f%%, packing %.2f ms an order; in %llu went as %.0f%%, %.2f ms; %llu datagrams, %llu sent again, %llu repaired, round trip %.1f ms\n",
                (unsigned long long)t[0], part(t[1], t[0]), double(t[2]) / 1000 / double(std::max<uint64_t>(1, next - 1)), (unsigned long long)t[3], part(t[4], t[3]),
                double(t[5]) / 1000 / double(std::max<uint64_t>(1, next - 1)), (unsigned long long)t[6], (unsigned long long)t[7], (unsigned long long)t[8], double(t[9]) / 1000);
    uint64_t buffer[6] = {};
    nodus_headless_link_buffer("time", buffer);
    std::printf("wrong answers %d; pauses asked %llu, taken %llu\n", wrong, (unsigned long long)buffer[4], (unsigned long long)buffer[5]);
    nodus_headless_destroy(g);
    return wrong ? 1 : 0;
} catch (const std::exception& e) { std::fprintf(stderr, "nodus_work_time: %s\n", e.what()); return 2; }
