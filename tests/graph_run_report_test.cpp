// The interactive report is a disk writer of copied snapshots. This test does not create or advance a graph.
// Build directly: c++ -std=c++20 -I include tests/graph_run_report_test.cpp -o graph_run_report_test
#include "nodus_graph_report.h"

#include <cstdio>

using namespace nodus::canvas_hook;
using nodus::diagnostics::GraphRunReport;
using house_load::GraphDump;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

#define CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "FAILED line %d: %s\n", __LINE__, #condition); return 1; } } while (0)

std::string read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), {}};
}
bool wait_for_text(const fs::path& path, const std::string& key) {
    for (int i = 0; i < 200; ++i) {
        if (read(path).find(key) != std::string::npos) return true;
        std::this_thread::sleep_for(10ms);
    }
    return false;
}
TimingSnapshot sample(double seconds) {
    TimingSnapshot value;
    value.canvases.push_back({-1,-1,-1,1,123});
    TimingTable table;
    table.head.canvas=0; table.head.module=0; table.head.mode=3; table.head.runs=37; table.head.wall_seconds=seconds;
    table.head.flags=timing_table_measured; table.name="GPU";
    value.tables.push_back(table);
    return value;
}
std::string entry(const std::string& page, const std::string& id) {
    const auto at = page.find("PAGES.push({\"id\":\"" + id + "\",");
    if (at == std::string::npos) return {};
    const auto end = page.find('\n', at);
    return page.substr(at, end == std::string::npos ? end : end-at);
}

int python_execution_report() {
    auto original = sample(.1);
    Result result{};
    result.op = static_cast<uint32_t>(Op::TimingSnapshot);
    result.status = 1;
    result.value = 1;
    const auto plain = GraphDump::snapshot_entry("plain", "plain", true, 1., 1, original);
    CHECK(plain.find("\"python\"") == std::string::npos);
    CHECK(plain.find("\"pythonCallout\"") == std::string::npos);
    original.edges.push_back({0,0,0,0,1,0});
    original.edge_readings.emplace_back();
    original.edge_readings[0].metered = true;
    original.edge_readings[0].ssbo = true;
    original.header.flags |= timing_readings;
    original.canvas_meter_ns = {0};
    for (const auto flag : {timing_table_python, timing_table_python_callout, timing_table_gpu_work, timing_table_supercanvas_member}) {
        original.tables[0].head.flags = timing_table_measured | flag;
        std::vector<uint8_t> encoded;
        CHECK(encode_timing_snapshot(result, original, encoded));
        TimingSnapshot decoded;
        Result received{};
        CHECK(decode_timing_snapshot(encoded.data(), encoded.size(), received, decoded));
        CHECK(decoded.tables[0].head.flags == (timing_table_measured | flag));
        CHECK(decoded.edge_readings.size() == 1 && decoded.edge_readings[0].ssbo);
        const auto page = GraphDump::snapshot_entry("python", "python", true, 1., 1, decoded);
        CHECK((page.find("\"python\":true") != std::string::npos) == (flag == timing_table_python));
        CHECK((page.find("\"pythonCallout\":true") != std::string::npos) == (flag == timing_table_python_callout));
        CHECK((page.find("\"supercanvasMember\":true") != std::string::npos) == (flag == timing_table_supercanvas_member));
        CHECK((page.find("\"gpuWork\":true") != std::string::npos) == (flag == timing_table_gpu_work));
        CHECK(page.find("\"edges\":[[0,0,0,1,[17,") != std::string::npos);
    }
    return 0;
}

int play_seat_report() {
    GraphRunReport report("", "portal", "portal");
    const auto start = GraphRunReport::Clock::now();
    CHECK(report.start_clock(start));
    const std::string seat = "play-0123456789abcdef0123456789abcdef-3";
    house_load::GraphPeerLink browser, world;
    browser.here = 53;
    world.here = 32;
    GraphRunReport::Connection first{1}, second{2}, none{};
    const auto published = [&](int tick, bool present) {
        report.offer(sample(tick), start + tick * 1s, tick);
        for (int i = 0; i < 200; ++i) {
            const auto page = report.reading().second;
            if (page && page->find("\"ticks\":" + std::to_string(tick) + ",") != std::string::npos &&
                page->find("True Blank") != std::string::npos && (page->find(seat) != std::string::npos) == present)
                return true;
            std::this_thread::sleep_for(10ms);
        }
        return false;
    };
    CHECK(report.offer_peer("True Blank", sample(.1), world));
    CHECK(report.offer_peer(seat, sample(.2), browser, first));
    CHECK(published(101, true));
    report.observe_play_seat(seat, 53, first);        // renewal or transient transport silence
    report.observe_play_seat(seat, 99, none);         // not this link's table
    CHECK(published(102, true));
    report.observe_play_seat(seat, 53, none);         // confirmed disarm or expiry
    CHECK(!report.offer_peer(seat, sample(.3), browser, none)); // queued late answer
    CHECK(published(103, false));
    CHECK(report.offer_peer(seat, sample(.4), browser, second));
    CHECK(published(104, true));
    report.observe_play_seat(seat, 53, first);        // replacement before a quiet sample
    CHECK(published(105, false));
    CHECK(report.offer_peer(seat, sample(.5), browser, first));
    report.observe_play_seat("True Blank", 32, none); // a normal service peer has no seat lease
    CHECK(published(106, true));
    for (int i = 0; i < 96; ++i)
        CHECK(report.offer_peer("instance " + std::to_string(i), sample(.1), world));
    nodus::graph_peer::Peer selected;
    CHECK(report.peer(0, selected) == 98);
    std::puts("Play seat publication, renewal, disarm, late reply, reconnect and reuse passed");
    return 0;
}

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    if (const int why = python_execution_report()) return why;
    if (const int why = play_seat_report(); why || std::string(argv[1]) == "--play") return why;
    const fs::path path(argv[1]);
    if (argc > 2 && std::string(argv[2]) == "--abrupt") {
        GraphRunReport report(path.string(),"abrupt","Abrupt process test");
        const auto start=GraphRunReport::Clock::now();
        CHECK(report.start_clock(start));
        report.offer(sample(0.999),start+1s,71);
        CHECK(wait_for_text(path,"\"s\":0.999000000"));
        std::quick_exit(42); // Simulate the process disappearing without flushing its normal finish.
    }
    CHECK(GraphDump::write_page(path.string().c_str(),"","earlier headless check","complete",30.,0,"","",false));
    const auto earlier = read(path);
    CHECK(earlier.find("earlier headless check") != std::string::npos);
    {
        house_load::GraphPageLock held(path);
        CHECK(held.held());
        CHECK(!GraphDump::write_page(path.string().c_str(),"busy","busy","partial",0.,0,"","",false));
        CHECK(read(path)==earlier);
    }
    auto temp=path; temp += ".tmp";
    { std::ofstream torn(temp,std::ios::binary); torn<<"interrupted write"; }
    CHECK(read(path)==earlier);
    {
        GraphRunReport report(path.string(),"one","Interactive #1");
        CHECK(wait_for_text(path,"\"status\":\"partial\""));
        CHECK(entry(read(path),"one").find("\"canvases\":[]") != std::string::npos);
        const auto start=GraphRunReport::Clock::now();
        CHECK(report.start_clock(start,11));
        CHECK(!report.start_clock(start+100ms,12));
        CHECK(report.due(start) && !report.due(start+100ms) && report.due(start+2s));
        report.offer(sample(0.001),start+1s,31);
        CHECK(wait_for_text(path,"\"s\":0.001000000"));
        report.offer(sample(0.123),start+4s,48);
        CHECK(wait_for_text(path,"\"s\":0.123000000"));
        report.finish(true);
    }
    {
        // Nobody looks: the looks grow rarer. A window has them as often as it asks, unevenly, but never so often that they
        // take a real share of the time.
        GraphRunReport report("","gaps","gaps");
        auto now=GraphRunReport::Clock::now();
        CHECK(report.start_clock(now));
        const auto gap=[&] { const auto from=now; do now+=10ms; while (!report.due(now)); return now-from; };
        auto last=gap();
        for (int k=0;k<8;++k) last=gap();
        CHECK(last>=48s && last<=65s);
        report.begin_window("w"); report.window_every(1s); report.due(now,true);
        const auto a=gap(), b=gap();
        CHECK(a<=1s && b<=1s && a>=700ms && b>=700ms && a!=b);
        auto dear=sample(1.); dear.observe_ns=20000000;
        report.offer(dear,now,1);
        gap();
        CHECK(gap()>=3s);
        report.finish(true);
    }
    {
        // A table first timed after the window opened begins there: what it counted under an earlier loan is not this one's.
        GraphRunReport report(path.string(),"late","late");
        const auto start=GraphRunReport::Clock::now();
        CHECK(report.start_clock(start));
        report.begin_window("w");
        auto untimed=sample(0.); untimed.tables[0].head.flags=0; untimed.tables[0].head.runs=0;
        report.offer(untimed,start,0);
        report.offer(sample(5.),start+1s,60);
        report.offer(sample(5.25),start+2s,120);
        CHECK(wait_for_text(path,"\"s\":0.250000000"));
        report.end_window();
        report.offer(sample(6.),start+3s,180);      // the run's own entry has no times of one timed for a part of it
        report.finish(true);
        CHECK(!entry(read(path),"late").empty() && read(path).find("\"s\":6.000000000")==std::string::npos);
    }
    const auto page=read(path), current=entry(page,"one");
    CHECK(!current.empty() && current.find("\"status\":\"complete\"")!=std::string::npos &&
          current.find("\"ticks\":37")!=std::string::npos && current.find("\"run\":4.000")!=std::string::npos);
    CHECK(page.find("earlier headless check")!=std::string::npos &&
          page.find("\"s\":0.001000000")==std::string::npos);
    const auto at=page.find("PAGES.push({\"id\":\"one\",");
    CHECK(at!=std::string::npos && page.find("PAGES.push({\"id\":\"one\",",at+1)==std::string::npos);
    CHECK(page.find("interrupted write")==std::string::npos);
    std::puts("Interactive graph checkpoints, replacement, completion and prior-run retention passed");
    return 0;
}
