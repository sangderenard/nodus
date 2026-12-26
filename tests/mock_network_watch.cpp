// The mock networks run live with their timing lent, and Nodus's own graph page (HOUSE_RUN_GRAPH's) showing them: every
// table's time and what goes along every cable. One entry a network on one page, written again every few seconds.
//
//   mock_network_watch <rows folder> <page> <seconds> [network]...
#include "mock_networks.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <set>
#include <thread>

int main(int argc, char** argv) {
    if (argc < 4) { std::printf("usage: mock_network_watch <rows folder> <page> <seconds> [network]...\n"); return 2; }
    namespace fs = std::filesystem;
    using Clock = std::chrono::steady_clock;
    const fs::path folder = argv[1], work = folder / ("watch_" + std::to_string(std::chrono::system_clock::now().time_since_epoch().count()));
    const int seconds = std::atoi(argv[3]);
    const std::set<std::string> only(argv + 4, argv + argc);
    fs::create_directories(work);
    const mock::Rows rows{headless_rows::build_named("mock_station", folder / "module_library"), headless_rows::build_named("canvas_row", folder / "module_library")};
    if (rows.station.empty() || rows.canvas.empty()) { std::printf("FAIL a row did not build\n"); return 1; }
    std::vector<std::thread> running;
    for (const auto& n : mock::networks()) {
        if (!only.empty() && !only.count(n.name)) continue;
        NodusHeadlessGraph* top = nullptr;
        try { top = mock::build(n, rows, work.string()); } catch (const std::exception& e) { std::printf("FAIL %s: %s\n", n.name.c_str(), e.what()); continue; }
        const std::string id = "mock-" + std::to_string(running.size() + 1);
        if (!nodus_headless_graph_report_begin(top, argv[2], id.c_str(), n.name.c_str())) std::printf("FAIL %s has no page\n", n.name.c_str());
        running.emplace_back([top, seconds] {
            const auto began = Clock::now();
            auto due = began;
            nodus_headless_step(top, 1. / 60);
            nodus_headless_meter_edges(top, 60 * (seconds + 60), "timing");
            for (bool ok = true; ok && Clock::now() - began < std::chrono::seconds(seconds);) {
                std::this_thread::sleep_until(due);
                due = std::max(due + std::chrono::microseconds(16667), Clock::now());
                ok = nodus_headless_step(top, 1. / 60) != 0;
            }
            nodus_headless_meter_edges(top, 0, "");
            nodus_headless_graph_report_finish(top, 1);
            nodus_headless_destroy(top);
        });
    }
    std::printf("%d networks\n", int(running.size()));
    std::fflush(stdout);
    for (auto& t : running) t.join();
}
