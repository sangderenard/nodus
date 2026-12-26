// graph_tuning_test <work dir>: what one Nodus graph lets the tuner at the other end of a link do (graph_tuning.h). The tuner is
// played by hand: hook requests go into its end of the link, and answers are read there.
//   1 only what is offered is done: no other hook request, no change that is not a trial, none that is of more than how tables run,
//     and nothing is confirmed where the owner said a finding is only told
//   2 the graph stands still only when its program says so, its links go on, and it goes on again by the tuner's word, by the
//     program's, by itself when the tuner is not heard any more, and before it is saved
//   3 the full kit arrives as it was announced, part by part, and is forgotten when the tuner says it has it
//   4 the findings are on the graph's own port and with its row, also after the graph was saved and loaded
#include "nodus_link.h"          // first: winsock2.h before windows.h
#include "graph_policy.h"
#include "graph_tuning.h"
#include "nodus_work_records.h"
#include "nodus_headless_abi.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
namespace hook = nodus::canvas_hook;
namespace gp = nodus::graph_policy;
namespace tuning = nodus::graph_tuning;
using Clock = std::chrono::steady_clock;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %d %s\n", __LINE__, #c); std::fflush(stdout); ++failures; } } while (0)

static uint64_t tensor(const void* data, size_t n) {
    const uint64_t shape[1] = {n};
    const uint64_t t = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
    nodus_tensor_write(t, 0, data, n);
    return t;
}
static std::vector<uint8_t> bytes_of(uint64_t t) {
    NodusTensorDesc d{};
    std::vector<uint8_t> b;
    if (nodus_tensor_describe(t, &d) == NODUS_OK) { b.resize(size_t(d.total_bytes)); nodus_tensor_read(t, 0, b.data(), b.size()); }
    nodus_tensor_destroy(t);
    return b;
}
static int32_t table(NodusHeadlessGraph* g, const char* label) {
    GP_CanvasModuleDesc d{};
    d.x = 20; d.y = 20; d.w = 200; d.h = 100;
    std::snprintf(d.label, sizeof(d.label), "%s", label);
    return nodus_headless_add_module(g, &d);
}

int main(int argc, char** argv) {
    if (argc != 2 && argc != 3) return 2;
    const fs::path work = fs::absolute(fs::path(argv[1]) / ("graph_tuning_test_" + std::to_string(Clock::now().time_since_epoch().count())));
    fs::create_directories(work);
    nodus::link::Key key{};
    nodus::link::random_bytes(key.data(), key.size());
    const auto key_file = (work / "link.key").string();
    { std::ofstream k(key_file, std::ios::binary); k.write(reinterpret_cast<const char*>(key.data()), key.size()); }

    NodusHeadlessGraph *graph = nodus_headless_create(), *tuner = nodus_headless_create();
    const auto page = (work / "graph.html").string();
    if (argc == 3) CHECK(nodus_headless_graph_report_begin(graph, page.c_str(), "compiled-link", "Compiled link"));
    const int32_t one = table(graph, "one"), two = table(graph, "two"), still = table(graph, "paused by its owner");
    CHECK(one >= 0 && two >= 0 && nodus_headless_set_module_paused(graph, still, 1));
    const int32_t port = nodus_headless_open_link_host(graph, "tuner", "tuning", 0, 0, key_file.c_str());
    CHECK(port > 0 && !nodus_headless_offer_tuning(graph, "nobody", (work / "kit").string().c_str(), 2, 0, 300));
    CHECK(nodus_headless_offer_tuning(graph, "tuner", (work / "kit").string().c_str(), 2, 0, 300));
    CHECK(nodus_headless_open_link_dial(tuner, "tunee", "ws", "127.0.0.1", uint16_t(port), "tuning", key_file.c_str()));

    const auto step = [&] { nodus_headless_step(graph, 1. / 60.); nodus_headless_step(tuner, 1. / 60.); std::this_thread::sleep_for(std::chrono::milliseconds(2)); };
    const auto run = [&](double seconds, auto&& done) {
        for (const auto end = Clock::now() + std::chrono::duration<double>(seconds); Clock::now() < end;) { step(); if (done()) return true; }
        return false;
    };
    struct Answer { hook::Result r; std::string said; bool came = false; };
    uint64_t tag = 100;
    const auto ask = [&](hook::Op op, int row = -1, int a = -1, int b = -1, const std::string& text = "", const std::vector<uint8_t>& data = {}) {
        const auto request = hook::request(op, ++tag, -1, row, a, b, text, data.data(), data.size());
        const uint64_t t = tensor(request.data(), request.size());
        NodusHeadlessPublishResult pushed{};
        CHECK(nodus_headless_push_token_ex(tuner, "tunee.send", &t, sizeof(t), &pushed) && pushed.accepted);
        Answer out;
        run(10, [&] {
            uint64_t h = 0;
            size_t n = 0;
            if (!nodus_headless_pull_token(tuner, "tunee.received", &h, sizeof(h), &n) || n != 8 || !h) return false;
            const auto got = bytes_of(h);
            if (got.size() < sizeof(out.r)) return false;
            std::memcpy(&out.r, got.data(), sizeof(out.r));
            out.said.assign(got.begin() + sizeof(out.r), got.end());
            return out.came = out.r.tag == tag;
        });
        CHECK(out.came);
        return out;
    };
    const auto paused = [&](int32_t m) { int32_t p = -1; nodus_headless_get_module_paused(graph, m, &p); return p == 1; };
    const auto word = [&](uint8_t yes) { const uint64_t t = tensor(&yes, 1); CHECK(nodus_headless_canvas_port_publish(graph, "tuner.may_hold", &t, sizeof(t))); };
    const auto held = [&] {                                         // the last the port said, -1 nothing new
        int last = -1;
        uint64_t h = 0;
        size_t n = 0;
        while (nodus_headless_canvas_port_consume(graph, "tuner.held", &h, sizeof(h), &n) && n == 8 && h) { const auto b = bytes_of(h); last = b.empty() ? -1 : b[0]; h = 0; }
        return last;
    };

    // 1
    const int tables = nodus_headless_get_module_count(graph);
    for (const auto op : {hook::Op::RemoveRow, hook::Op::CopyInstance, hook::Op::GraphPage, hook::Op::RowVersion}) CHECK(ask(op, 0).r.status != 1);
    CHECK(nodus_headless_get_module_count(graph) == tables);
    CHECK(ask(hook::Op::MeterEdges, -1, 120).r.status == 1 && ask(hook::Op::MeterEdges, -1, 100000).r.status != 1);
    {
        const auto now = ask(hook::Op::SetGraphPolicy, -1, -1, -1, "", gp::encode(gp::Policy{}));
        gp::Receipt receipt;
        gp::Policy p;
        CHECK(now.said.size() > sizeof(receipt) && gp::decode(reinterpret_cast<const uint8_t*>(now.said.data()) + sizeof(receipt), now.said.size() - sizeof(receipt), p));
        if (now.said.size() > sizeof(receipt)) std::memcpy(&receipt, now.said.data(), sizeof(receipt));
        gp::Policy change;
        change.head.command = uint32_t(gp::Command::apply);
        change.head.topology = receipt.topology;
        const auto refused = [&](const gp::Policy& what) { const auto a = ask(hook::Op::SetGraphPolicy, -1, -1, -1, "", gp::encode(what)); return a.r.status != 1 && a.said.find("offered only on trial") != std::string::npos; };
        CHECK(refused(change));                                     // not a trial
        change.head.trial_ticks = 100000;
        CHECK(refused(change));
        change.head.trial_ticks = 60;
        gp::Table t;
        t.canvas = 0; t.module = one; t.paused = 1;
        change.tables = {t};
        CHECK(refused(change) && !paused(one));                     // pausing a table is not how it runs
        gp::Policy confirm;
        confirm.head.command = uint32_t(gp::Command::confirm);
        CHECK(ask(hook::Op::SetGraphPolicy, -1, -1, -1, "", gp::encode(confirm)).said == "what is found may not be kept");
    }
    // 2
    CHECK(ask(hook::Op::FuseGroup, -1, 1, 5).r.status != 1);
    CHECK(ask(hook::Op::FuseGroup, -1, 10, tuning::kOriginalTables).r.value == 0 && !paused(one));
    CHECK(ask(hook::Op::Hold, -1, 10).said == "not now" && !paused(one));
    word(1);
    run(.3, [] { return false; });
    const auto original = ask(hook::Op::FuseGroup, -1, 10, tuning::kOriginalTables);
    CHECK(original.r.status == 1 && original.r.value == 10 && !paused(one) && paused(still));
    gp::Policy trial;
    const auto current = ask(hook::Op::SetGraphPolicy, -1, -1, -1, "", gp::encode(trial));
    gp::Receipt current_policy;
    CHECK(current.r.status == 1 && current.said.size() >= sizeof(current_policy));
    if (current.said.size() >= sizeof(current_policy))
        std::memcpy(&current_policy, current.said.data(), sizeof(current_policy));
    trial.head.command = uint32_t(gp::Command::apply);
    trial.head.topology = current_policy.topology;
    trial.head.trial_ticks = tuning::kLongestTrial;
    gp::Table setting;
    setting.canvas = 0; setting.module = one; setting.skip = 1;
    trial.tables = {setting};
    CHECK(ask(hook::Op::SetGraphPolicy, -1, -1, -1, "", gp::encode(trial)).r.status == 1);
    const auto renewed = ask(hook::Op::FuseGroup, -1, 20, tuning::kOriginalTables);
    CHECK(renewed.r.status == 1 && renewed.r.value == 20);
    CHECK(ask(hook::Op::FuseGroup, -1, 0, tuning::kOriginalTables).r.status == 1);
    CHECK(ask(hook::Op::FuseGroup, -1, 10, tuning::kOriginalTables).r.status != 1);
    gp::Policy revert;
    revert.head.command = uint32_t(gp::Command::revert);
    revert.head.topology = current_policy.topology;
    CHECK(ask(hook::Op::SetGraphPolicy, -1, -1, -1, "", gp::encode(revert)).r.status == 1);
    held();
    const auto yes = ask(hook::Op::Hold, -1, 1000);
    CHECK(yes.r.status == 1 && yes.r.value == tuning::kLongestLease && paused(one) && paused(two));
    run(.2, [] { return false; });
    CHECK(held() == 1);
    CHECK(ask(hook::Op::Hold, -1, 0).r.status == 1 && !paused(one) && !paused(two) && paused(still));
    run(.2, [] { return false; });
    CHECK(held() == 0);
    CHECK(ask(hook::Op::Hold, -1, 10).r.status == 1 && paused(one));
    word(0);
    CHECK(run(3, [&] { return !paused(one); }) && !paused(two) && paused(still));       // the program took its word back
    word(1);
    run(.3, [] { return false; });
    CHECK(ask(hook::Op::Hold, -1, 1).r.status == 1 && paused(one));
    CHECK(run(3, [&] { return !paused(one); }) && paused(still));                         // nobody asked again
    CHECK(ask(hook::Op::Hold, -1, 20).r.status == 1 && paused(two));
    const auto saved = (work / "saved.canvas").string();
    CHECK(nodus_headless_save_file(graph, saved.c_str()) && !paused(two));

    // 3
    CHECK(ask(hook::Op::InstanceKit, 0, 2, 0).r.status != 1);         // nothing was asked for
    CHECK(ask(hook::Op::InstanceKit, -1, 0, -1, "C:/anywhere").r.status == 1 && !fs::exists("C:/anywhere"));   // it is written where this graph's owner said
    Answer list;
    CHECK(run(20, [&] { list = ask(hook::Op::InstanceKit, -1, 1); return list.r.status != 1 || list.r.value > 0; }) && list.r.status == 1);
    std::istringstream lines(list.said);
    std::string line;
    CHECK(std::getline(lines, line) && line == tuning::platform());
    int pieces = 0;
    for (; std::getline(lines, line); ++pieces) {
        std::istringstream l(line);
        size_t size = 0;
        std::string hash, name;
        l >> size >> hash >> name;
        std::vector<uint8_t> got;
        for (int k = 0, parts = 1; k < parts; ++k) {
            const auto part = ask(hook::Op::InstanceKit, pieces, 2, k);
            CHECK(part.r.status == 1);
            parts = part.r.status == 1 ? part.r.value : 0;
            got.insert(got.end(), part.said.begin(), part.said.end());
        }
        CHECK(got.size() == size && tuning::piece_hash(got.data(), got.size()) == hash);
        if (!pieces) {
            CHECK(name == tuning::kStateName);
            nodus::link::Reader state(got);
            CHECK(state.u(4) == tuning::kKitMagic);
            bool viewer = false, key = false;
            for (uint64_t i = 0, files = state.u(); i < files && state.ok; ++i) {
                const auto file = state.str();
                const auto data = state.blob();
                if (file == "start.args") {
                    const std::string args(data.begin(), data.end());
                    viewer = args.find("--keep-link\ncopy.Tuning-copy:") != std::string::npos &&
                             args.find("--share-graph\ncopy.Tuning-copy\n") != std::string::npos;
                }
                if (file == "copy-graph.key") key = data.size() == 32;
            }
            CHECK(state.ok && viewer && key);
        }
    }
    CHECK(pieces == list.r.value && pieces > 0);
    CHECK(ask(hook::Op::InstanceKit, -1, 3).r.status == 1 && ask(hook::Op::InstanceKit, 0, 2, 0).r.status != 1);
    CHECK(!fs::exists(work / "kit" / "copy.canvas"));
    // 4
    const std::string found = "{\"answer\":\"a test\"}";
    CHECK(ask(hook::Op::Findings, -1, -1, -1, found).r.status == 1);
    uint64_t h = 0;
    CHECK(run(3, [&] { size_t n = 0; return nodus_headless_canvas_port_consume(graph, "tuner.findings", &h, sizeof(h), &n) && n == 8 && h; }));
    const auto told = h ? bytes_of(h) : std::vector<uint8_t>{};
    CHECK(std::string(told.begin(), told.end()) == found);
    const auto findings = [&](NodusHeadlessGraph* g) { char b[256] = {}; return nodus_headless_tuning_findings(g, "tuner", b, sizeof(b)) >= 0 ? std::string(b) : std::string("no row"); };
    CHECK(findings(graph) == found && nodus_headless_save_file(graph, saved.c_str()));
    const auto malformed = (work / "malformed.canvas").string();
    int32_t receive = -1, fused = -1;
    if (argc == 3) {
        CHECK(nodus_headless_view_graph(graph, "tuner", "Tuner", 500));
        CHECK(nodus_headless_share_graph(tuner, "tunee"));
        for (int32_t m = 0; m < nodus_headless_get_module_count(graph); ++m) {
            GP_CanvasModuleDesc d{};
            if (nodus_headless_get_module_desc(graph, m, &d) && std::string(d.label) == "link tuner bulk receive") receive = m;
        }
        GP_CanvasEdgeDesc old_receive{};
        NodusCableContract old_contract{};
        int32_t old_type = 0, old_edge = -1;
        for (int32_t e = 0; e < nodus_headless_get_edge_count(graph); ++e) {
            if (nodus_headless_get_edge(graph, e, &old_receive, &old_type) && old_receive.a_module == receive &&
                old_receive.a_contact_idx == 0) { old_edge = e; break; }
        }
        CHECK(old_edge >= 0 && nodus_headless_get_edge_contract(graph, old_edge, &old_contract));
        char why[1024] = {};
        fused = receive < 0 ? -1 : nodus_headless_fuse_tables(graph, &receive, 1, argv[2], nullptr, why, sizeof(why));
        std::printf("compiled receive table %d: %s\n", fused, why);
        CHECK(fused >= 0);
        if (fused >= 0) {
            CHECK(ask(hook::Op::Findings, -1, -1, -1, found).r.status == 1);
            CHECK(run(10, [&] {
                std::ifstream in(page, std::ios::binary);
                std::ostringstream html;
                html << in.rdbuf();
                return html.str().find("\"peers\":[{\"name\":\"Tuner\"") != std::string::npos;
            }));
            if (old_edge >= 0) {
                const int32_t duplicate = nodus_headless_add_edge(graph, &old_receive, old_type);
                CHECK(duplicate >= 0 && nodus_headless_set_edge_contract(graph, duplicate, &old_contract));
            }
            CHECK(nodus_headless_set_module_paused(graph, receive, 0));
            CHECK(nodus_headless_save_file(graph, malformed.c_str()));
            CHECK(nodus_headless_set_module_paused(graph, receive, 1));
            CHECK(nodus_headless_unfuse_tables(graph, fused));
            CHECK(ask(hook::Op::Findings, -1, -1, -1, found).r.status == 1);
        }
        nodus_headless_graph_report_finish(graph, 1);
    }
    nodus_headless_destroy(tuner);
    nodus_headless_destroy(graph);
    graph = nodus_headless_create();
    CHECK(nodus_headless_load_file(graph, saved.c_str()) && findings(graph) == found);
    nodus_headless_destroy(graph);
    if (fused >= 0) {
        graph = nodus_headless_create();
        tuner = nodus_headless_create();
        CHECK(nodus_headless_load_file(graph, malformed.c_str()));
        CHECK(!paused(receive) && paused(fused));
        uint64_t counts[16] = {};
        int32_t state = 0;
        CHECK(nodus_headless_link_report("tuner", &state, counts) && counts[0]);
        CHECK(nodus_headless_open_link_dial(tuner, "tunee", "ws", "127.0.0.1", uint16_t(counts[0]), "tuning", key_file.c_str()));
        CHECK(ask(hook::Op::Findings, -1, -1, -1, found).r.status == 1);
        nodus_headless_destroy(tuner);
        nodus_headless_destroy(graph);
    }
    std::printf("%s\n", failures ? "FAILED" : "graph_tuning_test ok");
    return failures != 0;
}
