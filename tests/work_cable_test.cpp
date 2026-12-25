// work_cable_test <work dir> <scale_law library>: work over a cable that leaves the instance. Two plain Nodus graphs in one
// process; the cable between them is a link of its own. One offers a law worker on it, the other sends it orders.
//   1 every order comes back once, computed, under the address it named, many at a time
//   2 a law the worker was not given, inputs of another shape, and bytes that are no order run nothing
//   3 a side that falls behind has the other pause, and nothing is lost
//   4 the asking instance goes away and comes back: the other dials again by itself and the work goes on
//   5 the worker and its cables are saved with the canvas and laid once however often it is offered; no tensor is left
#include "nodus_work_records.h"   // first: winsock2.h before windows.h
#include "graph_policy.h"
#include "law_worker.h"
#include "nodus_headless_abi.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <thread>

namespace fs = std::filesystem;
using namespace nodus::link;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %d %s\n", __LINE__, #c); ++failures; } } while (0)

static int live_tensors() {
    int n = 0;
    for (uint64_t id = 1; id <= (1u << 16); ++id) { NodusTensorDesc d{}; if (nodus_tensor_describe(id, &d) == NODUS_OK) ++n; }
    return n;
}
static uint64_t order(uint64_t id, uint64_t program, double factor, size_t values = 4096) {
    std::vector<double> in(values);
    for (size_t i = 0; i < values; ++i) in[i] = double(id) + double(i) * .5;
    WorkItem w;
    w.id = id; w.definition = program; w.outputs = {900 + id};
    w.inputs = {tensor1(NODUS_DTYPE_F64, in), tensor1(NODUS_DTYPE_F64, std::vector<double>{factor})};
    return handle_of(tensor1(NODUS_DTYPE_U8, encode_work(w)));
}

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    const fs::path work = fs::absolute(fs::path(argv[1]) / ("work_cable_test_" + std::to_string(std::time(nullptr))));
    fs::create_directories(work);
    Key key{};
    random_bytes(key.data(), key.size());
    { std::ofstream k(work / "link.key", std::ios::binary); k.write(reinterpret_cast<const char*>(key.data()), key.size()); }
    NodusHeadlessGraph *asks = nodus_headless_create(), *works = nodus_headless_create();
    const int32_t port = nodus_headless_open_link_host(asks, "jobs", "jobs", 0, 0, (work / "link.key").string().c_str());
    CHECK(port > 0);

    nodus::work::LawWorkerSettings settings;
    settings.pending = 1;   // it falls behind on purpose
    settings.programs.push_back({41, fs::absolute(argv[2]).string(), "scale_law", {{NODUS_DTYPE_F64, {4096}}, {NODUS_DTYPE_F64, {1}}},
                                 {{NODUS_DTYPE_F64, {4096}}}, true});
    MemoryOutputArchive saved;
    CHECK(settings.serialize(saved));
    const auto& bytes = saved.bytes;
    CHECK(!nodus_headless_offer_worker(works, "home", bytes.data(), bytes.size()));   // no such cable yet
    CHECK(!nodus_headless_open_link_dial(works, "home", "post", "127.0.0.1", uint16_t(port), "jobs", (work / "link.key").string().c_str()));
    CHECK(nodus_headless_open_link_dial(works, "home", "ws", "127.0.0.1", uint16_t(port), "jobs", (work / "link.key").string().c_str()));
    CHECK(nodus_headless_offer_worker(works, "home", bytes.data(), bytes.size()));
    const int32_t modules = nodus_headless_get_module_count(works), edges = nodus_headless_get_edge_count(works);
    CHECK(nodus_headless_offer_worker(works, "home", bytes.data(), bytes.size()));
    CHECK(nodus_headless_get_module_count(works) == modules && nodus_headless_get_edge_count(works) == edges);

    // The asking side's own port and tables likewise take all that waits, set as a person sets them in the graph view.
    {
        namespace policy = nodus::graph_policy;
        policy::Head ask;
        policy::Receipt first;
        std::vector<uint8_t> all(size_t(nodus_headless_graph_policy(asks, &ask, sizeof(ask), &first, sizeof(first))));
        CHECK(nodus_headless_graph_policy(asks, &ask, sizeof(ask), all.data(), int64_t(all.size())) == int64_t(all.size()));
        policy::Head h;
        std::memcpy(&h, all.data() + sizeof(policy::Receipt), sizeof(h));
        std::vector<uint8_t> set(sizeof(h) + h.tables * sizeof(policy::Table) + h.paths * sizeof(policy::Path));
        const uint8_t* from = all.data() + sizeof(policy::Receipt) + sizeof(h);
        for (uint32_t i = 0; i < h.tables; ++i) {
            policy::Table was, now;
            std::memcpy(&was, from + i * sizeof(was), sizeof(was));
            now.canvas = was.canvas; now.module = was.module; now.batch = 64;
            std::memcpy(set.data() + sizeof(h) + i * sizeof(now), &now, sizeof(now));
        }
        for (uint32_t i = 0; i < h.paths; ++i) {
            policy::Path was, now;
            std::memcpy(&was, from + h.tables * sizeof(policy::Table) + i * sizeof(was), sizeof(was));
            now.canvas = was.canvas; now.index = was.index; now.length = 64;
            std::memcpy(set.data() + sizeof(h) + h.tables * sizeof(policy::Table) + i * sizeof(now), &now, sizeof(now));
        }
        h.command = uint32_t(policy::Command::apply);
        std::memcpy(set.data(), &h, sizeof(h));
        policy::Receipt r;
        nodus_headless_graph_policy(asks, set.data(), int64_t(set.size()), &r, sizeof(r));
        std::printf("batching %u tables, %u paths: %d\n", h.tables, h.paths, r.status);
        CHECK(r.status == 1);
    }
    CHECK(nodus_headless_set_link_buffer("home", 1 << 20, 1 << 20) && !nodus_headless_set_link_buffer("home", 1, 1) &&
          !nodus_headless_set_link_buffer("nowhere", 1 << 20, 1 << 20));
    const int before = live_tensors();
    std::vector<uint64_t> waiting;
    for (uint64_t k = 1; k <= 200; ++k) waiting.push_back(order(k, 41, double(k)));
    waiting.push_back(order(301, 42, 1.));
    waiting.push_back(order(302, 41, 1., 7));
    waiting.push_back(handle_of(tensor1(NODUS_DTYPE_U8, std::vector<uint8_t>(64, 9))));
    std::map<uint64_t, WorkOutputs> back;
    size_t sent = 0;
    int doubled = 0, steps = 0;
    const auto began = std::chrono::steady_clock::now();
    while (back.size() < 202 && std::chrono::steady_clock::now() - began < std::chrono::seconds(40)) {
        for (NodusHeadlessPublishResult pushed{}; sent < waiting.size() &&
             nodus_headless_push_token_ex(asks, "jobs.send", &waiting[sent], sizeof(uint64_t), &pushed) && pushed.accepted;) ++sent;
        nodus_headless_step(asks, 1. / 60.); nodus_headless_step(works, 1. / 60.);
        ++steps;
        uint64_t h = 0;
        size_t got = 0;
        while (nodus_headless_pull_token(asks, "jobs.received", &h, sizeof(h), &got) && got == sizeof(h)) {
            if (!h) continue;
            const auto t = tensor_of(h);
            WorkOutputs out;
            CHECK(decode_outputs(t.bytes, out));
            if (!back.emplace(out.id, out).second) ++doubled;
            nodus_tensor_destroy(h);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    std::printf("%zu of 202 back in %.2f s, %d steps\n", back.size(), seconds, steps);
    uint64_t here[6] = {}, there[6] = {};
    CHECK(nodus_headless_link_buffer("jobs", here) && nodus_headless_link_buffer("home", there));
    std::printf("back in: pauses asked %llu, taken %llu; held at the end %llu %llu %llu %llu\n", (unsigned long long)there[4],
                (unsigned long long)here[5], (unsigned long long)here[2], (unsigned long long)here[3], (unsigned long long)there[2], (unsigned long long)there[3]);
    CHECK(there[4] > 0 && here[5] > 0 && !here[2] && !here[3] && !there[2] && !there[3]);
    CHECK(sent == waiting.size() && back.size() == 202 && !doubled);
    int wrong = 0;
    for (uint64_t k = 1; k <= 200; ++k) {
        const auto& out = back[k];
        if (out.status || out.state.size() != 1 || out.state[0].first != 900 + k || out.state[0].second.size() != 4096 * 8) { ++wrong; continue; }
        const auto* v = reinterpret_cast<const double*>(out.state[0].second.data());
        for (int i = 0; i < 4096; ++i) if (v[i] != (double(k) + i * .5) * double(k) + i) { ++wrong; break; }
    }
    CHECK(!wrong);
    CHECK(back[301].status == 2 && back[301].state.empty() && back[302].status == 3 && back[302].state.empty());
    for (int i = 0; i < 30; ++i) { nodus_headless_step(asks, 1. / 60.); nodus_headless_step(works, 1. / 60.); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
    const int after = live_tensors();
    std::printf("tensors alive %d before, %d after\n", before, after);
    CHECK(after <= before);
    const fs::path file = work / "works.canvas";
    CHECK(nodus_headless_save_file(works, file.string().c_str()));
    std::ifstream in(file, std::ios::binary);
    std::stringstream text; text << in.rdbuf();
    CHECK(text.str().find("nodus.law.worker") != std::string::npos);
    CHECK(text.str().find("LINK_DIAL home ws 127.0.0.1 " + std::to_string(port) + " jobs ") != std::string::npos);
    // The asking instance restarts on the same address; the worker's instance is loaded from its file, which opens the
    // link again, and then stays as it is through another restart.
    for (int restart = 0; restart < 2; ++restart) {
        if (!restart) {
            nodus_headless_destroy(works);
            works = nodus_headless_create();
        }
        nodus_headless_destroy(asks);
        asks = nodus_headless_create();
        CHECK(nodus_headless_open_link_host(asks, "jobs", "jobs", uint16_t(port), 0, (work / "link.key").string().c_str()) == port);
        if (!restart) CHECK(nodus_headless_load_file(works, file.string().c_str()));
        uint64_t one = order(400 + uint64_t(restart), 41, 2.);
        bool came = false, gone = false;
        const auto from = std::chrono::steady_clock::now();
        while (!came && std::chrono::steady_clock::now() - from < std::chrono::seconds(20)) {
            NodusHeadlessPublishResult pushed{};
            if (!gone) gone = nodus_headless_push_token_ex(asks, "jobs.send", &one, sizeof(one), &pushed) && pushed.accepted;
            nodus_headless_step(asks, 1. / 60.); nodus_headless_step(works, 1. / 60.);
            uint64_t h = 0;
            size_t got = 0;
            while (nodus_headless_pull_token(asks, "jobs.received", &h, sizeof(h), &got) && got == sizeof(h) && h) {
                WorkOutputs out;
                came = decode_outputs(tensor_of(h).bytes, out) && out.id == 400 + uint64_t(restart) && !out.status;
                nodus_tensor_destroy(h);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        std::printf("%s: work goes on after %.1f s\n", restart ? "asking side restarted" : "both restarted, the worker from its file",
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count());
        CHECK(came);
    }
    nodus_headless_destroy(works); nodus_headless_destroy(asks);
    std::printf("work_cable_test: %d failures\n", failures);
    return failures ? 1 : 0;
}
