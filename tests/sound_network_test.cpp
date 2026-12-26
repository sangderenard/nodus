// The open-space network (sound_network.h) live, on Nodus's own graph page from its first tick, with what its listener
// found every two seconds. The page's path is in MOCK_PAGE.
//
//   sound_network_test <work folder> <seconds> [step]
#include "sound_network.h"

#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <thread>

namespace {
using Clock = std::chrono::steady_clock;
struct Found { space::Heard heard; std::vector<space::Score> scores; };
int table(NodusHeadlessGraph* net, const char* name) {
    for (int m = 0; m < nodus_headless_get_module_count(net); ++m) {
        char is[256]{};
        if (nodus_headless_module_identity(net, m, is, sizeof(is)) && !std::strcmp(is, name)) return m;
    }
    return -1;
}
Found found(NodusHeadlessGraph* net) {
    const int m = table(net, "listener");
    std::size_t size = 0;
    nodus_headless_get_row_state(net, m, 0, nullptr, 0, &size);
    std::vector<std::uint8_t> bytes(size + 4096);
    Found f;
    if (m < 0 || !size || !nodus_headless_get_row_state(net, m, 0, bytes.data(), bytes.size(), &size)) return f;
    bytes.resize(size);
    MemoryInputArchive in(bytes);
    house::Reader r{in};
    std::string folder;
    if (!house::open_settings(r, space::kListenerTag, 1) || !r(folder)(f.heard)(f.scores).ok) f = {};
    return f;
}
// What the graph holds and where its time goes: live tensors, the tables that took longest since the last call, and the
// fullest cables.
void tell(NodusHeadlessGraph* net, std::vector<double>& before, long ticks) {
    NodusArenaStats a{};
    nodus_tensor_arena_stats(&a);
    std::printf("    %llu tensors alive, %.1f MB |", (unsigned long long)a.active_leases, double(a.active_leased_bytes) / 1048576);
    const int n = nodus_headless_get_module_count(net);
    before.resize(std::size_t(n));
    std::vector<std::pair<double, int>> took;
    const auto name = [&](int m) { char is[256]{}; nodus_headless_module_identity(net, m, is, sizeof(is)); return std::string(is); };
    for (int m = 0; m < n; ++m) {
        std::uint64_t runs = 0;
        double s = 0;
        nodus_headless_get_module_timing(net, m, &runs, &s);
        took.push_back({s - before[std::size_t(m)], m});
        before[std::size_t(m)] = s;
    }
    std::sort(took.rbegin(), took.rend());
    for (int k = 0; k < 5; ++k) std::printf(" %s %.2f", name(took[std::size_t(k)].second).c_str(), 1e3 * took[std::size_t(k)].first / double(ticks));
    std::vector<std::pair<int, int>> full;
    for (int e = 0; e < nodus_headless_get_edge_count(net); ++e) {
        std::int32_t unread = 0;
        if (nodus_headless_get_edge_unread(net, e, &unread)) full.push_back({unread, e});
    }
    std::sort(full.rbegin(), full.rend());
    std::printf(" ms |");
    for (std::size_t k = 0; k < std::min<std::size_t>(4, full.size()); ++k) std::printf(" cable %d holds %d", full[k].second, full[k].first);
    std::printf("\n");
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) { std::printf("usage: sound_network_test <work folder> <seconds> [step]\n"); return 2; }
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    namespace fs = std::filesystem;
    const fs::path folder = argv[1], work = folder / "sound";
    const int seconds = std::atoi(argv[2]);
    fs::create_directories(work);
    try {
        const auto rows = sound::rows_of(folder);
        sound::Setting set;
        set.folder = work.generic_string();
        if (argc > 3) set.step = std::atof(argv[3]);
        auto* top = mock::held(sound::lay(rows, set), rows.id.at("canvas_row"), work.string());
        auto* net = mock::inside(top);
        std::printf("%d tables, %d cables\n", nodus_headless_get_module_count(net), nodus_headless_get_edge_count(net));
        const char* page = std::getenv("MOCK_PAGE");
        if (page && !nodus_headless_graph_report_begin(top, page, "open-space", "open space, live")) std::printf("no page\n");
        const auto began = Clock::now();
        auto due = began;
        nodus_headless_step(top, 1. / 60);
        nodus_headless_meter_edges(top, 60 * (seconds + 60), "open space, live");
        std::size_t told = 0;
        double busy = 0;
        long ticks = 0;
        std::vector<double> before;
        nodus_headless_set_module_timing_enabled(net, 1);
        for (bool ok = true; ok && Clock::now() - began < std::chrono::seconds(seconds);) {
            std::this_thread::sleep_until(due);
            due = std::max(due + std::chrono::microseconds(16667), Clock::now());
            const auto a = Clock::now();
            ok = nodus_headless_step(top, 1. / 60) != 0;
            busy += std::chrono::duration<double, std::milli>(Clock::now() - a).count();
            if (++ticks % 60) continue;
            const auto f = found(net);
            for (; told < f.scores.size(); ++told) {
                const auto& s = f.scores[told];
                std::printf("%6.1f s | mic %5.1f %5.1f %5.1f dB | found %5.1f %5.1f %5.1f dB (outputs %u %u %u) | a tick %.2f ms | %.0f ms later | %llu gaps in %llu\n", s.seconds, s.before[0], s.before[1],
                            s.before[2], s.after[0], s.after[1], s.after[2], s.output[0] + 1, s.output[1] + 1, s.output[2] + 1, busy / double(ticks), f.heard.late_ms, (unsigned long long)f.heard.gaps, (unsigned long long)f.heard.packets);
            }
            if (ticks % 300 == 0) tell(net, before, 300);
            if (ticks % 600 == 0 && told == 0) std::printf("%ld ticks, %.2f ms each, %llu packets out\n", ticks, busy / double(ticks), (unsigned long long)f.heard.packets);
        }
        nodus_headless_meter_edges(top, 0, "");
        if (page) nodus_headless_graph_report_finish(top, 1);
        nodus_headless_destroy(top);
        std::printf("done, %zu scores\n", told);
        return told ? 0 : 1;
    } catch (const std::exception& e) { std::printf("FAIL %s\n", e.what()); return 1; }
}
