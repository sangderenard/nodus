// native_host.h: the native Nodus canvas host, stage A of docs/NODUS_NATIVE_HOST_PLAN_2026-11-23.md.
//
// Owner, 2026-11-23: "I want us moving fully out of run canvas and the headless run, nodus must run with the rasterizer
// and fully native, and still have all features it has now." This is what tools/run_canvas.py does as a process, done
// natively inside frontend_shell, on the headless ABI compiled into the same image (NODUS_HEADLESS_STATIC): one copy of
// the engine, every canvas-file record loaded and saved, contract pairs, links, compile hosts and cron attached in
// run_canvas's order, the same ready line on stdout, the same fixed-rate step, signals, shutdown order and exit codes.
//
// The command line is run_canvas's, in its "--name value" form or the shell's "--name=value":
//   --canvas PATH (host mode)  --rate F (60)  --ticks N  --acquire PREFIX:CAPACITY[:LOAN_TICKS]  (repeatable)
//   --compile-host PREFIX:HOST_ID:JOBS_DIR  --compile-python EXE  --turing-root DIR  --module-library-root DIR
//   --prebuilt-tools NODUSPKG  register a tools-only binary package before loading the canvas (repeatable)
//   --port-shift N      moves every fixed port this instance listens on by N, so it can run beside another of the same canvas
//   --row-library PATH  load a row library before the canvas, so its rows come from it (repeatable)
//   --compile-adopt  --cron PREFIX:ENGINE_ID:JOBS_DIR  --link-host ID:PREFIX:PORT:KEYFILE  (repeatable)
//   --console-port N  --console-token-file PATH   the canvas console on 127.0.0.1 (tools/native_console.h; 0: the system
//                     picks the port, reported as console_port in the ready line)
//   --offscreen   no window: no SDL video and no GL. The rasterizer draws only when something asks for a frame.
//   --save-state-on-exit   save current canvas state on orderly host shutdown, even without a topology change.
//   --nodus-root DIR   the Nodus checkout the compile host builds against (default: this build's source tree)
//   --open-link ID:PREFIX:PORT:KEYFILE   a link declared in the canvas once it is loaded, unless the canvas has it already
//   --open-routed-link ID:PREFIX:PORT:KEYFILE   the same, and its line is kept in the front's route map (--link-route-map)
//   --keep-link ID:TRANSPORT:HOST:PORT:PREFIX:KEYFILE   a link this side dials and dials again whenever it closes; TRANSPORT
//   is ws, wss, udp-host or udp-dialer (nodus_headless_open_link_dial)
//   --hub-offer HUB:ID:TRANSPORT:HOST:PORT   the peer of link HUB may have link ID, dialed there; TRANSPORT is ws, wss or udp
//   --hub-cable HUB:ID:OFFERED   opens link ID here as the one the peer of link HUB offers as OFFERED: no address, no key
//   (nodus_headless_hub_offer, nodus_headless_hub_cable; both are saved with the canvas)
//   --cross-records ID:BYTES:out|in:PLACE   joins the port PLACE (@table.row:port, in the top canvas) to link ID: plain records of BYTES each,
//   sent from there or arriving there (nodus_headless_cross_records_at); saved with the canvas
//   --link-options ID:PACK:REPAIR:SEAL   what link ID does to what it carries (nodus_headless_set_link_options)
//   --offer-worker ID:FILE.json   offers this machine's processors on link ID for the laws FILE lists: one program, or a
//   list of them, each {id, library, entry, inputs, outputs[, concurrent]} with the library beside the file
//   --offer-rows ID:FOLDER   lets the peer of link ID send rows as source, compiled here into FOLDER by the nodus_row_build
//   beside this program, and run them (nodus_headless_offer_rows)
//   --new-canvas   starts from an empty canvas when the --canvas file does not exist yet
//   --fuse-itself CHECKOUT  gets the table that compiles it, from its first seconds on (nodus_headless_fuse_itself)
//   --fuse-hold NAME        a table whose name begins so stands still while a group is timed; may be repeated
//   --tune-first MINUTES:PORT:FOLDER   deprecated, do not use (docs/GRAPH_TUNER.md); the start-up's order: the tuner beside this program (nodus_graph_solve, docs/GRAPH_TUNER.md)
//   is called in as the graph starts, links over PORT, searches that long and keeps what is better; what fuses and compiles the
//   graph (--fuse-itself) stands still until the tuner has ended, with an answer or without one
//   --rest-unwatched TABLE   that table of the top canvas rests while nobody looks at this graph, on its page or over a link,
//   and the host then steps it at most 20 times a second; it all goes on when somebody looks; repeatable   --watched-by TABLE   packets that table sends (a game window's input) count as somebody
//   --watched-display PLACE=WxH   a camera's display-info input (@table.row:port), told of a display that size while somebody looks but the window is closed
//   --supercanvas OUTPUT   host a new root around copies of --canvas; never overwrite the source
//   --canvas-copies N       the number of independent child canvases (default 1)
//   --copy-run-mode MODE    its holders' initial mode (sequential, pooled, slip, free; default free)
//   --supercanvas-routes FILE   fifo "pair" "contract", link member "port" "id" slots,
//      or trunk "id" slots member "send" "receive" local-address remote-address (one line per lobe).
//      Both ends of a trunk declare reciprocal addresses. Empty port strings disable that direction.
//   --serve-graph PORT      serves this graph's page, and those of the instances it looks at, on 127.0.0.1 (nodus_headless_serve_graph)
//   --offer-tuning ID:HOLD:KEEP:SECONDS:FOLDER   deprecated, do not use (docs/GRAPH_TUNER.md); lets the peer of link ID tune this graph (nodus_headless_offer_tuning). HOLD: never,
//   asked or program; KEEP: keep or report; SECONDS: the longest it stands still; FOLDER: for its state on the way there
//   --share-control ID   the same as --share-graph, and lets it say how this one fuses and encapsidates itself (include/instance_policy.h)
//   --may-fuse CHECKOUT     what it would fuse itself with once an administrator switches that on; it starts nothing by itself
//   --share-samples ID   the same as --share-graph, and lets it see what the cables carry, which slows this graph while it looks
//   --share-graph ID   lets the peer of link ID look at this graph   --view-graph ID:PERIOD_MS:NAME   shows that peer's
//   graph in this one's report under NAME (include/graph_peer.h); both are saved with the canvas
//   --link-route-map PATH   the front's route map (RewriteMap txt:): a routed LINK_HOST of the canvas writes its line there
// Links are declared in the canvas (LINK_HOST records, nodus_headless_abi.h) and restored as it loads; --link-host
// registers one for this run only, as run_canvas did.
// With a window, the window draws the hosted canvas and gives it input; a change made there is saved through the
// headless file path (every record kept), at most every 2 s, between steps. Closing the window stops the host.
#pragma once

#include "native_console.h"
#include "exec_pipe.h"
#include "nodus_headless_abi.h"
#include "nodus_shell_contract.h"
#include "native_shell_gpu.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <array>
#include <optional>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#include <io.h>
#include <process.h>
#else
#include <unistd.h>
#endif

#ifndef NODUS_REPO_ROOT
#define NODUS_REPO_ROOT "."
#endif

namespace nodus::host {

// A change made through the window (the shell's input calls set it); the stepping thread saves it.
inline std::atomic<bool>& canvas_changed() { static std::atomic<bool> v{false}; return v; }
inline std::atomic<bool>& stop_requested() { static std::atomic<bool> v{false}; return v; }
// One rasterization of the canvas at a time: the window's draw and the console's FRAME both call gp_canvas_raster_rgba,
// which updates the canvas's scroll and palette state as it draws.
inline std::mutex& raster_mutex() { static std::mutex m; return m; }

struct Acquire { std::string prefix; int32_t capacity = 0; uint64_t loan = 0; };   // loan 0: the native default (60)
struct CompileHost { std::string prefix; uint64_t id = 0; std::string jobs; };
struct Cron { std::string prefix; uint64_t engine = 0; std::string jobs; };
struct LinkHost { std::string id, prefix; uint16_t port = 0; std::string key_file; bool routed = false; };
struct LinkDial { std::string id, transport, host; uint16_t port = 0; std::string prefix, key_file; };

inline constexpr const char* kTunerLink = "tuner";   // the link the start-up's tuner comes in by (--tune-first)

struct Options {
    bool enabled = false;                 // --canvas given
    std::string canvas;
    double rate = 60.0;
    long long ticks = -1;                 // -1: until a signal
    std::vector<Acquire> acquires;
    std::vector<CompileHost> compile_hosts;
    std::vector<Cron> crons;
    std::vector<LinkHost> link_hosts, open_links;
    std::vector<LinkDial> keep_links;
    struct HubOffer { std::string hub, id, transport, host; uint16_t port = 0; };
    struct HubCable { std::string hub, id, offered; };
    struct LinkOptions { std::string id; int v[3]; };
    std::vector<LinkOptions> link_options;
    std::vector<HubOffer> hub_offers;
    std::vector<HubCable> hub_cables;
    struct CrossRecords { std::string link; int32_t bytes = 0; bool outward = false; std::string place; };
    std::vector<CrossRecords> cross_records;
    std::vector<std::pair<std::string, std::string>> offer_rows;      // link id, the folder rows are built in
    std::string beside;                                               // the folder this program stands in
    std::vector<std::pair<std::string, std::string>> offer_workers;   // link id, the file naming the laws
    struct Tuning { std::string id, folder; int may_hold = 0, keep = 0, most = 0; };
    std::string tune_folder;            // --tune-first
    int tune_minutes = 0, tune_port = 0;
    std::vector<Tuning> offer_tunings;
    std::vector<std::string> share_graphs, share_samples, share_control;
    std::string may_fuse;
    std::string fuse_itself, fuse_hold;
    int serve_graph = 0;
    std::string rest_unwatched, watched_by;      // tables, a line each
    std::string watched_display;                 // the place, and how large
    uint32_t watched_width = 0, watched_height = 0;
    struct ViewGraph { std::string id, name; int period_ms; };
    std::vector<ViewGraph> view_graphs;
    std::vector<std::string> prebuilt_tool_packages;
    std::vector<std::string> row_libraries;
    std::string compile_python, turing_root, module_library_root, nodus_root = NODUS_REPO_ROOT;
    bool compile_adopt = false;
    std::string link_route_map;           // --link-route-map: the front's route map for routed links (LINK_HOST flag 1)
    long long console_port = -1;          // --console-port (0: the system picks); -1: no console
    std::string console_token_file;
    std::vector<std::string> photo_commands;
    std::optional<std::array<std::int32_t, 2>> photo_dim;
    std::int64_t photo_delay_ticks{};
    bool offscreen = false;
    bool save_state_on_exit=false;
    bool new_canvas = false;
    std::string supercanvas, supercanvas_routes;
    int32_t canvas_copies = 1;
    int32_t copy_run_mode = 3;
};

namespace detail {

inline bool digits(const std::string& s) {
    if (s.empty() || s.size() > 19) return false;
    for (char c : s) if (c < '0' || c > '9') return false;
    return true;
}
// Splits on the first `n` colons only: the last field may hold a drive colon (C:/jobs), as in run_canvas.
inline std::vector<std::string> split_first(const std::string& s, size_t n) {
    std::vector<std::string> out;
    size_t at = 0;
    for (size_t i = 0; i < n; ++i) {
        const size_t c = s.find(':', at);
        if (c == std::string::npos) break;
        out.push_back(s.substr(at, c - at));
        at = c + 1;
    }
    out.push_back(s.substr(at));
    return out;
}
inline Acquire parse_acquire(const std::string& text) {   // run_canvas _parse_acquire
    std::vector<std::string> parts;
    for (size_t at = 0;;) {
        const size_t c = text.find(':', at);
        parts.push_back(text.substr(at, c == std::string::npos ? std::string::npos : c - at));
        if (c == std::string::npos) break;
        at = c + 1;
    }
    Acquire a;
    if (parts.size() >= 3 && digits(parts.back()) && digits(parts[parts.size() - 2])) {
        a.loan = std::stoull(parts.back());
        parts.pop_back();
        if (!a.loan) throw std::invalid_argument("--acquire LOAN_TICKS must be > 0, got '" + text + "'");
    }
    std::string prefix;
    for (size_t i = 0; i + 1 < parts.size(); ++i) prefix += (i ? ":" : "") + parts[i];
    if (parts.size() < 2 || prefix.empty() || !digits(parts.back()) || std::stoull(parts.back()) > 0x7FFFFFFF)
        throw std::invalid_argument("--acquire expects PREFIX:CAPACITY[:LOAN_TICKS], got '" + text + "'");
    a.prefix = prefix;
    a.capacity = static_cast<int32_t>(std::stoull(parts.back()));
    return a;
}
template <class T>
T parse_engine(const std::string& text, const char* flag, const char* what) {   // PREFIX:ID:JOBS_DIR, ID non-zero
    const auto p = split_first(text, 2);
    if (p.size() != 3 || p[0].empty() || !digits(p[1]) || std::stoull(p[1]) == 0 || p[2].empty())
        throw std::invalid_argument(std::string(flag) + " expects PREFIX:" + what + ":JOBS_DIR (" + what + " non-zero), got '" + text + "'");
    return T{p[0], std::stoull(p[1]), p[2]};
}
inline LinkHost parse_link_host(const std::string& text) {
    const auto p = split_first(text, 3);
    if (p.size() != 4 || p[0].empty() || p[1].empty() || !digits(p[2]) || std::stoull(p[2]) == 0 || std::stoull(p[2]) > 65535 || p[3].empty())
        throw std::invalid_argument("--link-host expects ID:PREFIX:PORT:KEYFILE (PORT 1-65535), got '" + text + "'");
    return LinkHost{p[0], p[1], static_cast<uint16_t>(std::stoull(p[2])), p[3]};
}
inline std::string json_string(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) { char b[8]; std::snprintf(b, sizeof(b), "\\u%04x", c); out += b; }
                else out += static_cast<char>(c);
        }
    }
    return out + "\"";
}

}  // namespace detail

// True when the command line asks for host mode (--canvas). Throws std::invalid_argument on a malformed host option,
// with run_canvas's message; the caller prints it and exits 2.
inline bool parse(int argc, char** argv, Options& o) {
    static const std::set<std::string> kValued = {"--canvas", "--rate", "--ticks", "--acquire", "--compile-host", "--cron",
        "--link-host", "--open-link", "--open-routed-link", "--keep-link", "--hub-offer", "--hub-cable", "--link-options", "--offer-worker", "--offer-rows", "--offer-tuning", "--tune-first", "--fuse-itself", "--fuse-hold", "--rest-unwatched", "--watched-by", "--watched-display", "--serve-graph", "--share-graph", "--share-samples", "--share-control", "--may-fuse", "--view-graph", "--compile-python", "--turing-root", "--module-library-root", "--console-port", "--console-token-file",
        "--nodus-root", "--link-route-map", "--prebuilt-tools", "--row-library", "--port-shift", "--photo-command",
        "--photo-dim", "--photo-delay-ticks", "--supercanvas", "--canvas-copies", "--copy-run-mode", "--supercanvas-routes"};
    static const std::set<std::string> kFlags = {"--compile-adopt", "--offscreen","--save-state-on-exit", "--new-canvas"};
    bool any = false;
    if (argc > 0 && argv[0]) o.beside = std::filesystem::absolute(argv[0]).parent_path().string();
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i] ? argv[i] : "", value;
        const size_t eq = arg.find('=');
        std::string name = arg.substr(0, eq);
        if (kFlags.count(name)) {
            if (eq != std::string::npos) throw std::invalid_argument(name + " takes no value");
            if (name == "--compile-adopt") o.compile_adopt = true;
            else if(name=="--save-state-on-exit")o.save_state_on_exit=true;
            else if (name == "--new-canvas") o.new_canvas = true;
            else o.offscreen = true;
            continue;
        }
        if (!kValued.count(name)) continue;   // the shell's own options are read by the shell
        if (eq != std::string::npos) value = arg.substr(eq + 1);
        else if (i + 1 < argc) value = argv[++i];
        else throw std::invalid_argument(name + " needs a value");
        any = true;
        if (name == "--canvas") { o.canvas = value; o.enabled = true; }
        else if (name == "--supercanvas") o.supercanvas = value;
        else if (name == "--supercanvas-routes") o.supercanvas_routes = value;
        else if (name == "--canvas-copies") {
            size_t used = 0;
            o.canvas_copies = std::stoi(value, &used);
            if (used != value.size() || o.canvas_copies < 1)
                throw std::invalid_argument("--canvas-copies needs a positive integer");
        }
        else if (name == "--copy-run-mode") {
            if (value == "sequential") o.copy_run_mode = 0;
            else if (value == "pooled") o.copy_run_mode = 1;
            else if (value == "slip") o.copy_run_mode = 2;
            else if (value == "free") o.copy_run_mode = 3;
            else throw std::invalid_argument("--copy-run-mode needs sequential, pooled, slip or free");
        }
        else if (name == "--rate") { o.rate = std::stod(value); }
        else if (name == "--ticks") { o.ticks = std::stoll(value); }
        else if (name == "--acquire") o.acquires.push_back(detail::parse_acquire(value));
        else if (name == "--compile-host") o.compile_hosts.push_back(detail::parse_engine<CompileHost>(value, "--compile-host", "HOST_ID"));
        else if (name == "--cron") o.crons.push_back(detail::parse_engine<Cron>(value, "--cron", "ENGINE_ID"));
        else if (name == "--link-host") o.link_hosts.push_back(detail::parse_link_host(value));
        else if (name == "--open-link") o.open_links.push_back(detail::parse_link_host(value));
        else if (name == "--open-routed-link") { o.open_links.push_back(detail::parse_link_host(value)); o.open_links.back().routed = true; }
        else if (name == "--keep-link") {
            const auto p = detail::split_first(value, 5);
            if (p.size() != 6 || p[5].empty() || !detail::digits(p[3]) || std::stoull(p[3]) == 0 || std::stoull(p[3]) > 65535)
                throw std::invalid_argument("--keep-link expects ID:TRANSPORT:HOST:PORT:PREFIX:KEYFILE, got '" + value + "'");
            o.keep_links.push_back({p[0], p[1], p[2], uint16_t(std::stoull(p[3])), p[4], p[5]});
        }
        else if (name == "--hub-offer") {
            const auto p = detail::split_first(value, 4);
            if (p.size() != 5 || !detail::digits(p[4]) || std::stoull(p[4]) == 0 || std::stoull(p[4]) > 65535)
                throw std::invalid_argument("--hub-offer expects HUB:ID:TRANSPORT:HOST:PORT, got '" + value + "'");
            o.hub_offers.push_back({p[0], p[1], p[2], p[3], uint16_t(std::stoull(p[4]))});
        }
        else if (name == "--hub-cable") {
            const auto p = detail::split_first(value, 2);
            if (p.size() != 3) throw std::invalid_argument("--hub-cable expects HUB:ID:OFFERED, got '" + value + "'");
            o.hub_cables.push_back({p[0], p[1], p[2]});
        }
        else if (name == "--cross-records") {
            const auto p = detail::split_first(value, 3);
            if (p.size() != 4 || !detail::digits(p[1]) || std::stoull(p[1]) < 1 || std::stoull(p[1]) > (1u << 20) || (p[2] != "out" && p[2] != "in") || p[3].empty())
                throw std::invalid_argument("--cross-records expects ID:BYTES:out|in:PLACE, got '" + value + "'");
            o.cross_records.push_back({p[0], int32_t(std::stoull(p[1])), p[2] == "out", p[3]});
        }
        else if (name == "--link-options") {
            const auto p = detail::split_first(value, 3);
            Options::LinkOptions l;
            if (p.size() != 4) throw std::invalid_argument("--link-options expects ID:PACK:REPAIR:SEAL, got '" + value + "'");
            l.id = p[0];
            for (int i = 0; i < 3; ++i) l.v[i] = std::stoi(p[size_t(i) + 1]);
            o.link_options.push_back(l);
        }
        else if (name == "--offer-worker") {
            const auto p = detail::split_first(value, 1);
            if (p.size() != 2 || p[0].empty() || p[1].empty()) throw std::invalid_argument("--offer-worker expects ID:FILE, got '" + value + "'");
            o.offer_workers.push_back({p[0], p[1]});
        }
        else if (name == "--offer-rows") {
            const auto p = detail::split_first(value, 1);
            if (p.size() != 2 || p[0].empty() || p[1].empty()) throw std::invalid_argument("--offer-rows expects ID:FOLDER, got '" + value + "'");
            o.offer_rows.push_back({p[0], p[1]});
        }
        else if (name == "--offer-tuning") {
            const auto p = detail::split_first(value, 4);
            const int hold = p.size() != 5 ? -1 : p[1] == "never" ? 0 : p[1] == "asked" ? 1 : p[1] == "program" ? 2 : -1;
            if (hold < 0 || p[0].empty() || p[4].empty() || (p[2] != "keep" && p[2] != "report"))
                throw std::invalid_argument("--offer-tuning expects ID:never|asked|program:keep|report:SECONDS:FOLDER, got '" + value + "'");
            o.offer_tunings.push_back({p[0], p[4], hold, p[2] == "keep", std::stoi(p[3])});
        }
        else if (name == "--tune-first") {
            const auto p = detail::split_first(value, 2);
            if (p.size() != 3 || !detail::digits(p[0]) || !detail::digits(p[1]) || p[2].empty() || std::stoull(p[0]) > 120 || std::stoull(p[1]) < 1 ||
                std::stoull(p[1]) > 65535) throw std::invalid_argument("--tune-first expects MINUTES:PORT:FOLDER, got '" + value + "'");
            o.tune_minutes = std::stoi(p[0]); o.tune_port = std::stoi(p[1]);
            o.tune_folder = std::filesystem::absolute(p[2]).generic_string();
            o.open_links.push_back({kTunerLink, "tuning", uint16_t(o.tune_port), o.tune_folder + "/tuner.key"});
            o.offer_tunings.push_back({kTunerLink, o.tune_folder + "/graph", 1, 1, 30});
        }
        else if (name == "--fuse-itself") o.fuse_itself = value;
        else if (name == "--rest-unwatched") o.rest_unwatched += value + "\n";
        else if (name == "--watched-display") {
            const auto at = value.rfind('=');
            if (at == std::string::npos || std::sscanf(value.c_str() + at + 1, "%ux%u", &o.watched_width, &o.watched_height) != 2 || !o.watched_width || !o.watched_height ||
                o.watched_width > 8192 || o.watched_height > 8192) throw std::runtime_error("--watched-display is a place=WIDTHxHEIGHT");
            o.watched_display = value.substr(0, at);
        }
        else if (name == "--watched-by") o.watched_by += value + "\n";
        else if (name == "--serve-graph") o.serve_graph = std::stoi(value);
        else if (name == "--photo-command") o.photo_commands.emplace_back(value);
        else if (name == "--photo-dim") {
            int lamp{}, step{};
            char trailing{};
            if (std::sscanf(value.c_str(), "%d:%d%c", &lamp, &step, &trailing) != 2 ||
                lamp < 0 || lamp >= 4096 || step < -6 || step > 6 || !step)
                throw std::invalid_argument("--photo-dim requires a lamp index and signed step count, e.g. 1:-1");
            o.photo_dim = std::array<std::int32_t, 2>{lamp, step};
        }
        else if (name == "--photo-delay-ticks") {
            o.photo_delay_ticks = std::stoll(value);
            if (o.photo_delay_ticks < 0) throw std::invalid_argument("--photo-delay-ticks must be nonnegative");
        }
        else if (name == "--fuse-hold") o.fuse_hold += value + "\n";
        else if (name == "--share-graph") o.share_graphs.push_back(value);
        else if (name == "--share-samples") o.share_samples.push_back(value);
        else if (name == "--share-control") o.share_control.push_back(value);
        else if (name == "--may-fuse") o.may_fuse = value;
        else if (name == "--view-graph") {
            const size_t a = value.find(':'), b = a == std::string::npos ? a : value.find(':', a + 1);
            if (b == std::string::npos || !a || b + 1 == value.size()) throw std::invalid_argument("--view-graph expects ID:PERIOD_MS:NAME, got '" + value + "'");
            o.view_graphs.push_back({value.substr(0, a), value.substr(b + 1), std::stoi(value.substr(a + 1, b - a - 1))});
        }
        else if (name == "--compile-python") o.compile_python = value;
        else if (name == "--turing-root") o.turing_root = value;
        else if (name == "--module-library-root") o.module_library_root = value;
        else if (name == "--nodus-root") o.nodus_root = value;
        else if (name == "--console-port") o.console_port = std::stoll(value);
        else if (name == "--link-route-map") o.link_route_map = value;
        else if (name == "--prebuilt-tools") o.prebuilt_tool_packages.push_back(value);
        else if (name == "--row-library") o.row_libraries.push_back(value);
        else if (name == "--port-shift") {
#if defined(_WIN32)
            _putenv_s("NODUS_PORT_SHIFT", value.c_str());
#else
            setenv("NODUS_PORT_SHIFT", value.c_str(), 1);
#endif
        }
        else o.console_token_file = value;
    }
    if (!o.enabled) {
        if (any || o.compile_adopt || o.offscreen || o.save_state_on_exit) throw std::invalid_argument("host options need --canvas");
        return false;
    }
    if (!(o.rate > 0.0)) throw std::invalid_argument("--rate must be positive");
    if (o.ticks < -1) throw std::invalid_argument("--ticks must not be negative");
    if (o.console_port >= 0 && o.console_token_file.empty()) throw std::invalid_argument("--console-port requires --console-token-file");
    if (o.console_port > 65535) throw std::invalid_argument("--console-port must be 0..65535");
    std::set<std::string> acquired;
    for (const auto& a : o.acquires) acquired.insert(a.prefix);
    std::set<std::pair<std::string, uint64_t>> seen;
    for (const auto& c : o.compile_hosts) {
        if (!acquired.count(c.prefix)) throw std::invalid_argument("--compile-host prefix '" + c.prefix + "' must also be given to --acquire");
        if (!seen.insert({c.prefix, c.id}).second) throw std::invalid_argument("--compile-host PREFIX:HOST_ID given twice");
    }
    if (!o.compile_hosts.empty() && o.compile_python.empty())
        throw std::invalid_argument("--compile-host needs --compile-python (the Python that runs the Turing compile driver)");
    std::set<std::string> link_ids;
    for (const auto& l : o.link_hosts)
        if (!link_ids.insert(l.id).second) throw std::invalid_argument("--link-host ID given twice");
    seen.clear();
    for (const auto& c : o.crons) {
        if (!acquired.count(c.prefix)) throw std::invalid_argument("--cron prefix '" + c.prefix + "' must also be given to --acquire");
        if (!seen.insert({c.prefix, c.engine}).second) throw std::invalid_argument("--cron PREFIX:ENGINE_ID given twice");
    }
    if (!o.supercanvas_routes.empty() && o.supercanvas.empty())
        throw std::invalid_argument("--supercanvas-routes needs --supercanvas");
    if (!o.supercanvas.empty() && o.new_canvas)
        throw std::invalid_argument("--supercanvas needs an existing saved program");
    if (o.turing_root.empty()) o.turing_root = o.nodus_root + "/../turing";
    if (o.module_library_root.empty()) o.module_library_root = o.canvas + ".modules";
    return true;
}

// One hosted canvas. start() does run_canvas's startup and prints the ready line; run() steps at the rate until a signal,
// --ticks or request_stop(); finish() detaches in run_canvas's order, destroys the graph and prints {"ticks": n}.
class Host {
public:
    explicit Host(Options o) : o_(std::move(o)) {}
    ~Host() { if (g_) nodus_headless_destroy(g_); if (out_) std::fclose(out_); }

    NodusHeadlessGraph* graph() const { return g_; }

    // 0, or 2 after printing the reason (run_canvas's exit codes).
    int start() {
        try {
            std::string token;
            if (o_.console_port >= 0) {   // run_canvas: the first line, "\r\n" stripped, must not be empty
                std::ifstream in(o_.console_token_file, std::ios::binary);
                if (!in) throw std::runtime_error("console token file could not be read: " + o_.console_token_file);
                std::getline(in, token);
                while (!token.empty() && (token.back() == '\r' || token.back() == '\n')) token.pop_back();
                if (token.empty()) throw std::runtime_error("console token file is empty");
            }
            install_signals();
            claim_stdout();
            if (o_.console_port >= 0) {   // before the graph, as run_canvas starts its ConsoleServer
                nodus::console::Context context;
                context.canvas_name = std::filesystem::path(o_.canvas).filename().string();
                context.canvas_path = o_.canvas;
                context.rate = o_.rate;
                context.started = std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
                context.ticks = [this] { return ticks_; };
                context.frame = [this](std::string& rgba, int& width, int& height) {   // FRAME: what the window would show
                    GP_CanvasContext* ctx = nodus_headless_canvas_context(g_);
                    std::lock_guard<std::mutex> lk(raster_mutex());
                    if (!ctx || !gp_canvas_get_size(ctx, &width, &height) || width <= 0 || height <= 0) return false;
                    rgba.assign(size_t(width) * size_t(height) * 4, '\0');
                    return gp_canvas_raster_rgba(ctx, reinterpret_cast<uint8_t*>(rgba.data()), int32_t(rgba.size())) != 0;
                };
                console_ = std::make_unique<nodus::console::Server>(token, std::move(context));
                console_port_ = console_->start(static_cast<uint16_t>(o_.console_port));
            }
            if (!o_.link_route_map.empty()) nodus_headless_set_link_route_map(o_.link_route_map.c_str());   // before LINK_HOST loads
            g_ = nodus_headless_create();
            if (!g_) throw std::runtime_error("native graph creation failed");
            if(const char* graph=std::getenv("HOUSE_RUN_GRAPH");graph&&*graph)
                graph_report_=nodus_headless_graph_report_begin(g_,graph,std::getenv("HOUSE_RUN_ID"),std::getenv("HOUSE_RUN_LABEL"))!=0;
            for (const auto& package : o_.prebuilt_tool_packages) {
                if (!nodus_headless_ingest_prebuilt_tools(g_, package.c_str()))
                    throw std::runtime_error("prebuilt tool package refused: " + package);
            }
            for (const auto& library : o_.row_libraries)
                if (!nodus_headless_load_row_library(library.c_str(), nullptr, 0)) throw std::runtime_error("row library refused: " + library);
            if (!nodus_headless_set_scheduler_mode(g_, 1)) throw std::runtime_error("native scheduler mode refused");
            for (const auto& a : o_.acquires) {
                const int32_t ok = a.loan ? nodus_headless_acquire_contract_pair_with_loan(a.prefix.c_str(), a.capacity, a.loan)
                                          : nodus_headless_acquire_contract_pair(a.prefix.c_str(), a.capacity);
                if (!ok) throw std::runtime_error("native contract pair acquire refused: " + a.prefix);
            }
            for (const auto& l : o_.link_hosts) {   // before the load: the canvas binds the rows
                std::ifstream in(l.key_file, std::ios::binary);
                std::string key((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                if (key.size() != 32) throw std::invalid_argument("the link key is 32 bytes: " + l.key_file);
                const int32_t bound = nodus_headless_register_link_host(g_, l.id.c_str(), l.prefix.c_str(), l.port,
                                                                        reinterpret_cast<const uint8_t*>(key.data()), 0);
                if (bound <= 0) throw std::runtime_error("native link host registration refused: " + l.id);
                links_.push_back({l, bound});
            }
            if (o_.new_canvas && !std::filesystem::exists(o_.canvas)) {
                if (!nodus_headless_save_file(g_, o_.canvas.c_str())) throw std::runtime_error("the new canvas could not be written: " + o_.canvas);
            }
            if (o_.tune_port) make_tuner_key();
            if (!o_.supercanvas.empty()) {
                if (std::filesystem::exists(o_.supercanvas) || std::filesystem::exists(o_.supercanvas + ".modules"))
                    throw std::runtime_error("The supercanvas output already exists: " + o_.supercanvas);
                char why[256]{};
                if (!nodus_headless_load_supercanvas(g_, o_.canvas.c_str(), o_.canvas_copies, o_.copy_run_mode, why, sizeof(why)))
                    throw std::runtime_error(why);
                o_.canvas = o_.supercanvas;  // autosave must never write over the program being copied
            } else if (!nodus_headless_load_file(g_, o_.canvas.c_str())) {
                throw std::runtime_error("native load failed: " + o_.canvas);
            }
            for (const auto& l : o_.open_links) {
                int32_t state = 0;
                uint64_t counts[16] = {};
                if (nodus_headless_link_report(l.id.c_str(), &state, counts)) continue;   // recorded in the canvas
                if (nodus_headless_open_link_host(g_, l.id.c_str(), l.prefix.c_str(), l.port, l.routed ? NODUS_LINK_ROUTE : 0, l.key_file.c_str()) <= 0)
                    throw std::runtime_error("the link could not be opened: " + l.id);
            }
            for (const auto& l : o_.keep_links) {
                int32_t state = 0;
                uint64_t counts[16] = {};
                if (nodus_headless_link_report(l.id.c_str(), &state, counts)) continue;   // recorded in the canvas
                if (!nodus_headless_open_link_dial(g_, l.id.c_str(), l.transport.c_str(), l.host.c_str(), l.port, l.prefix.c_str(), l.key_file.c_str()))
                    throw std::runtime_error("the link could not be opened: " + l.id);
            }
            for (const auto& h : o_.hub_offers)
                if (!nodus_headless_hub_offer(g_, h.hub.c_str(), h.id.c_str(), h.transport.c_str(), h.host.c_str(), h.port))
                    throw std::runtime_error("link " + h.id + " could not be offered on hub " + h.hub);
            for (const auto& h : o_.hub_cables)
                if (!nodus_headless_hub_cable(g_, h.hub.c_str(), h.id.c_str(), h.offered.c_str()))
                    throw std::runtime_error("link " + h.id + " could not be opened over hub " + h.hub);
            for (const auto& c : o_.cross_records) {
                char why[256] = {};
                if (!nodus_headless_cross_records_at(g_, c.link.c_str(), c.place.c_str(), c.outward ? 1 : 0, c.bytes, 64, why, sizeof(why)))
                    throw std::runtime_error(why);
            }
            if (!o_.supercanvas_routes.empty()) {
                std::ifstream routes(o_.supercanvas_routes);
                if (!routes) throw std::runtime_error("Cannot read the supercanvas routes");
                struct Lobe {
                    int32_t member = 0;
                    std::string send, receive;
                    uint64_t local = 0, remote = 0;
                };
                struct Trunk { int32_t slots = 0; std::vector<Lobe> lobes; };
                std::map<std::string, Trunk> trunks;
                int line_number = 0;
                for (std::string line; std::getline(routes, line);) {
                    ++line_number;
                    std::istringstream fields(line);
                    std::string kind;
                    if (!(fields >> kind) || kind.starts_with('#')) continue;
                    const auto fail = [&] { return std::runtime_error("Refused supercanvas route at line " + std::to_string(line_number)); };
                    if (kind == "fifo") {
                        std::string pair, contract, extra;
                        if (!(fields >> std::quoted(pair) >> std::quoted(contract)) || fields >> extra) throw fail();
                        char why[256]{};
                        if (nodus_headless_lay_cable(g_, pair.c_str(), contract.c_str(), nullptr, why, sizeof(why)) < 0)
                            throw std::runtime_error(std::string(fail().what()) + ": " + why);
                    } else if (kind == "link") {
                        int32_t copy = 0, slots = 0;
                        std::string port, link, extra;
                        if (!(fields >> copy >> std::quoted(port) >> std::quoted(link) >> slots) ||
                            copy < 1 || copy > o_.canvas_copies || fields >> extra ||
                            !nodus_headless_supercanvas_link(g_, copy - 1, port.c_str(), link.c_str(), slots))
                            throw fail();
                    } else if (kind == "trunk") {
                        Lobe lobe;
                        std::string link, local, remote, extra;
                        int32_t slots = 0;
                        const auto address = [](const std::string& text, uint64_t& value) {
                            const auto end = text.data() + text.size();
                            const auto parsed = std::from_chars(text.data(), end, value);
                            return parsed.ec == std::errc{} && parsed.ptr == end;
                        };
                        if (!(fields >> std::quoted(link) >> slots >> lobe.member >> std::quoted(lobe.send) >> std::quoted(lobe.receive)
                              >> local >> remote) || fields >> extra || !address(local, lobe.local) || !address(remote, lobe.remote) ||
                            slots < 1 || slots > 65536 ||
                            lobe.member < 1 || lobe.member > o_.canvas_copies) throw fail();
                        --lobe.member;
                        auto& trunk = trunks[link];
                        if (trunk.slots && trunk.slots != slots) throw fail();
                        trunk.slots = slots;
                        trunk.lobes.push_back(std::move(lobe));
                    } else throw fail();
                }
                if (routes.bad()) throw std::runtime_error("Cannot read the complete supercanvas routes file");
                for (const auto& [link, trunk] : trunks) {
                    std::vector<NodusSupercanvasLobe> lobes;
                    for (const auto& l : trunk.lobes)
                        lobes.push_back({l.member, l.send.c_str(), l.receive.c_str(), l.local, l.remote});
                    if (!nodus_headless_supercanvas_trunk(g_, link.c_str(), lobes.data(), int32_t(lobes.size()), trunk.slots))
                        throw std::runtime_error("Refused supercanvas bulk trunk on " + link);
                }
            }
            for (const auto& l : o_.link_options)
                if (!nodus_headless_set_link_options(l.id.c_str(), l.v[0], l.v[1], l.v[2])) throw std::runtime_error("link " + l.id + " cannot take these options");
            for (const auto& [link, file] : o_.offer_workers) {
                std::ifstream in(file, std::ios::binary);
                const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                nodus::console::Json laws;
                if (!nodus::console::Parser(text).parse(laws)) throw std::runtime_error("no list of laws could be read from " + file);
                if (laws.t != nodus::console::Json::T::Arr) { auto list = nodus::console::Json::array(); list.a.push_back(laws); laws = list; }
                nodus::console::offer_worker(g_, link, nodus::console::Json::object().set("programs", laws),
                                             std::filesystem::absolute(file).parent_path().string());
            }
            for (const auto& [link, folder] : o_.offer_rows) {
#if defined(_WIN32)
                const auto builder = std::filesystem::path(o_.beside) / "nodus_row_build.exe";
#else
                const auto builder = std::filesystem::path(o_.beside) / "nodus_row_build";
#endif
                if (!nodus_headless_offer_rows(g_, link.c_str(), folder.c_str(), builder.string().c_str(), 0))
                    throw std::runtime_error("rows could not be offered on link " + link + " (is " + builder.string() + " there?)");
            }
            if (!o_.may_fuse.empty()) {
#if defined(_WIN32)
                const auto builder = std::filesystem::path(o_.beside) / "nodus_row_build.exe";
#else
                const auto builder = std::filesystem::path(o_.beside) / "nodus_row_build";
#endif
                if (!nodus_headless_may_fuse(g_, o_.may_fuse.c_str(), builder.generic_string().c_str())) throw std::runtime_error("--may-fuse expects a Nodus checkout");
            }
            if (!o_.fuse_itself.empty()) {
#if defined(_WIN32)
                const auto builder = std::filesystem::path(o_.beside) / "nodus_row_build.exe";
#else
                const auto builder = std::filesystem::path(o_.beside) / "nodus_row_build";
#endif
                char why[512]{};
                const int32_t keeper = nodus_headless_fuse_itself(g_, o_.fuse_itself.c_str(), builder.generic_string().c_str(), o_.fuse_hold.c_str(), why, sizeof(why));
                if (keeper < 0)
                    throw std::runtime_error(std::string("the canvas cannot fuse itself: ") + why);
                int32_t off = 0;
                char place[512]{};
                if (o_.tune_port && nodus_headless_get_module_paused(g_, keeper, &off) && !off && nodus_headless_place_of(g_, keeper, place, sizeof(place)) > 0) {
                    keeper_ = place;                     // one that was switched off stays off
                    let_fuse(false);
                }
            }
            if (o_.serve_graph) {
                char why[512]{};
                if (nodus_headless_serve_graph(g_, o_.serve_graph, why, sizeof(why)) < 0) throw std::runtime_error(std::string("the graph's page cannot be served: ") + why);
            }
            for (const auto& t : o_.offer_tunings)
                if (!nodus_headless_offer_tuning(g_, t.id.c_str(), t.folder.c_str(), t.may_hold, t.keep, t.most))
                    throw std::runtime_error("tuning could not be offered on link " + t.id);
            if (!o_.rest_unwatched.empty()) {
                char why[512]{};
                if (nodus_headless_rest_unwatched(g_, o_.rest_unwatched.c_str(), o_.watched_by.c_str(), why, sizeof(why)) < 0) throw std::runtime_error(std::string("nothing can rest until it is watched: ") + why);
                if (!o_.watched_display.empty()) {
                    const NodusShellDisplayInfo come{o_.watched_width, o_.watched_height, 1, 1, 30.}, gone{};
                    if (!nodus_headless_tell_viewer(g_, o_.watched_display.c_str(), &come, &gone, int32_t(sizeof(come)), why, sizeof(why))) throw std::runtime_error(std::string("no camera can be told of a viewer: ") + why);
                }
            }
            for (const auto& id : o_.share_samples)
                if (!nodus_headless_share_samples(g_, id.c_str(), 1)) throw std::runtime_error("graph could not be shared on link " + id);
            for (const auto& id : o_.share_control)
                if (!nodus_headless_share_control(g_, id.c_str(), 1)) throw std::runtime_error("the graph could not be shared on link " + id);
            for (const auto& id : o_.share_graphs)
                if (!nodus_headless_share_graph(g_, id.c_str())) throw std::runtime_error("the graph could not be shared on link " + id);
            for (const auto& v : o_.view_graphs)
                if (!nodus_headless_view_graph(g_, v.id.c_str(), v.name.c_str(), v.period_ms))
                    throw std::runtime_error("the graph on link " + v.id + " could not be looked at");
            if (o_.tune_port) call_tuner();
            clock_port_=nodus::shell::find_port(g_,nodus_shell_clock);
            gpu_port_=nodus::shell::find_port(g_,nodus_shell_gpu);
            if (!o_.photo_commands.empty()) {
                photo_port_ = nodus::shell::find_port(g_, "house.photo_command");
                if (!photo_port_ || std::any_of(o_.photo_commands.begin(), o_.photo_commands.end(),
                    [&](const auto& cmd) { return cmd.size() >= sizeof(photo_command_); }))
                    throw std::runtime_error("The canvas has no photo command port, or the command exceeds 127 bytes");
            }
            if (o_.photo_dim) {
                photo_dim_port_ = nodus::shell::find_port(g_, "house.photo_dim");
                photo_started_port_ = nodus::shell::find_port(g_, "house.photo_exposure_started");
                if (!photo_dim_port_ || !photo_started_port_)
                    throw std::runtime_error("--photo-dim needs the firing camera's timed Fresnel ports");
            }
            if (gpu_port_) gpu_ = nodus::shell::native_gpu();
            check_edges();
            try {
                for (const auto& c : o_.compile_hosts) {
                    if (!nodus_headless_attach_compile_host(c.prefix.c_str(), c.id, o_.compile_python.c_str(), o_.nodus_root.c_str(),
                                                            o_.turing_root.c_str(), o_.module_library_root.c_str(), c.jobs.c_str(),
                                                            o_.compile_adopt ? 1 : 0))
                        throw std::runtime_error("native compile host attach refused: " + c.prefix + " host " + std::to_string(c.id));
                    attached_.push_back({c.prefix, c.id});
                }
            } catch (...) {
                for (const auto& [prefix, id] : attached_) nodus_headless_detach_compile_host(prefix.c_str(), id);
                attached_.clear();
                throw;
            }
            std::ostringstream cron;
            for (const auto& c : o_.crons) {   // after the load: the engine joins the restored negotiator
                // A cron tool that cannot start is reported and left off; it must not take the host down with it.
                cron << (cron.tellp() > 0 ? "," : "") << "{\"prefix\": " << detail::json_string(c.prefix) << ", \"engine\": " << c.engine;
                if (nodus_headless_attach_cron(c.prefix.c_str(), c.engine, c.jobs.c_str())) {
                    scheduled_.push_back({c.prefix, c.engine});
                    cron << ", \"attached\": true}";
                } else {
                    const std::string why = "native cron attach refused: " + c.prefix + " engine " + std::to_string(c.engine) +
                        " (no acquired pair, the id is already an engine, or cron.table is missing or malformed; see " + c.jobs + "/cron.log)";
                    std::fprintf(stderr, "nodus: %s\n", why.c_str());
                    cron << ", \"attached\": false, \"reason\": " << detail::json_string(why) << "}";
                }
            }
            if (console_) {
                std::vector<std::string> link_ids;
                for (const auto& l : links_) link_ids.push_back(l.first.id);
                console_->set_context(g_, attached_, link_ids);
            }
            ready_line(cron.str());
            return 0;
        } catch (const std::exception& e) {
            if(graph_report_&&g_)nodus_headless_graph_report_finish(g_,0);
            std::fprintf(stderr, "nodus: %s\n", e.what());
            std::fflush(stderr);
            return 2;
        }
    }

    // The fixed-rate loop: an absolute deadline; behind it, the deadline resets (no catch-up burst), as in run_canvas.
    void run() {
        const auto period = std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(1.0 / o_.rate));
        const double dt = 1.0 / o_.rate;
        auto next = std::chrono::steady_clock::now();
        const auto start=next;
        auto save_after = next;
        while (!stop_requested().load() && (o_.ticks < 0 || ticks_ < o_.ticks)) {
            if (photo_port_ && ticks_ >= o_.photo_delay_ticks) {
                const auto& line = o_.photo_commands[photo_index_];
                std::memset(photo_command_, 0, sizeof(photo_command_));
                std::memcpy(photo_command_, line.data(), line.size());
                if (nodus_headless_canvas_port_publish(photo_port_, "house.photo_command", photo_command_, sizeof(photo_command_)) &&
                    ++photo_index_ == o_.photo_commands.size()) photo_port_ = nullptr;
            }
            if (photo_dim_port_) {
                std::uint64_t ticket{};
                std::size_t bytes{};
                photo_started_ = photo_started_ || (nodus_headless_canvas_port_consume(
                    photo_started_port_, "house.photo_exposure_started", &ticket, sizeof(ticket), &bytes) &&
                    bytes == sizeof(ticket));
                if (photo_started_ && nodus_headless_canvas_port_publish(
                    photo_dim_port_, "house.photo_dim", o_.photo_dim->data(), sizeof(*o_.photo_dim)))
                    photo_dim_port_ = nullptr;
            }
            if(gpu_port_ && !gpu_sent_ && gpu_.adapter[0])
                gpu_sent_=nodus_headless_canvas_port_publish(gpu_port_,nodus_shell_gpu,&gpu_,sizeof(gpu_))!=0;
            nodus::shell::give_clock(clock_port_,
                std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count(),
                std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-start).count()));
            if (!nodus_headless_step(g_, dt)) { std::fprintf(stderr, "nodus: native graph step failed\n"); failed_ = true; break; }
            ++ticks_;
            if (tuner_) see_tuner();
            if (console_) console_->service();   // the console's views and ACTIONs, between steps
            const auto now = std::chrono::steady_clock::now();
            if (const uint64_t told = nodus_headless_policy_told(g_); told != policy_told_) { policy_told_ = told; canvas_changed().store(true); }
            if (nodus_headless_stop_asked(g_)) {       // an administrator's order; its answer still has to leave over the link
                if (stop_at_ == std::chrono::steady_clock::time_point{}) { stop_at_ = now + std::chrono::seconds(2); std::fprintf(stderr, "nodus: told to stop\n"); }
                else if (now >= stop_at_) request_stop();
            }
            if (canvas_changed().load() && now >= save_after) { save(); save_after = now + std::chrono::seconds(2); }
            next += nodus_headless_resting(g_) ? std::max<decltype(period)>(period, std::chrono::milliseconds(50)) : period;   // nobody looks: 20 a second at most
            if (next > now) std::this_thread::sleep_until(next);
            else next = now;
        }
        stop_requested().store(true);
    }
    void request_stop() { stop_requested().store(true); }

    // Detaches cron, then compile hosts (a running compile cancelled, its thread joined) before any pair is released;
    // saves a change the window made; destroys the graph; prints {"ticks": n}. Returns the exit code.
    int finish() {
        for (const auto& [prefix, engine] : scheduled_)
            if (!nodus_headless_detach_cron(prefix.c_str(), engine)) std::fprintf(stderr, "nodus: native cron detach refused: %s\n", prefix.c_str());
        for (const auto& [prefix, id] : attached_)
            if (!nodus_headless_detach_compile_host(prefix.c_str(), id)) std::fprintf(stderr, "nodus: native compile host detach refused: %s\n", prefix.c_str());
        if (tuner_) { tuner_.reset(); let_fuse(true); }  // still at work: it ends with this program, and what it tried undoes itself
        if (canvas_changed().load() || o_.save_state_on_exit) {
            if(!save()&&o_.save_state_on_exit)failed_=true;
        }
        if(graph_report_)nodus_headless_graph_report_finish(g_,failed_?0:1);
        nodus_headless_destroy(g_);
        g_ = nullptr;
        if (console_) console_->close();   // after the graph, as run_canvas closes its console
        if (out_) { std::fprintf(out_, "{\"ticks\": %lld}\n", ticks_); std::fflush(out_); }
        std::fflush(stderr);
        return failed_ ? 2 : 0;
    }

private:
    static void on_signal(int) { stop_requested().store(true); }
    static void install_signals() {
        std::signal(SIGINT, on_signal);
        std::signal(SIGTERM, on_signal);
#if defined(SIGBREAK)
        std::signal(SIGBREAK, on_signal);   // the supervisor's CTRL_BREAK_EVENT
#endif
    }
    // The native library writes diagnostics to fd 1; the real stdout is kept for the JSON lines only (run_canvas _claim_stdout).
    void claim_stdout() {
        std::fflush(stdout);
#if defined(_WIN32)
        const int keep = _dup(1);
        _dup2(2, 1);
        out_ = keep >= 0 ? _fdopen(keep, "w") : nullptr;
#else
        const int keep = dup(1);
        dup2(2, 1);
        out_ = keep >= 0 ? fdopen(keep, "w") : nullptr;
#endif
        if (!out_) throw std::runtime_error("stdout could not be kept for the ready line");
    }
    // Graph.step's guard (nodus_graph/native.py): every edge of the loaded canvas must carry its FIFO config.
    void check_edges() {
        const int32_t n = nodus_headless_get_edge_count(g_);
        if (n < 0) throw std::runtime_error("native edge enumeration failed after load");
        std::string missing;
        for (int32_t e = 0; e < n; ++e) {
            NodusHeadlessFifoConfig c{};
            if (!nodus_headless_get_edge_fifo_config(g_, e, &c)) missing += (missing.empty() ? "" : ", ") + std::to_string(e);
        }
        if (!missing.empty())
            throw std::runtime_error("native execution requires an explicit FIFO config on edges [" + missing + "]");
    }
    void ready_line(const std::string& cron) {
        std::ostringstream s;
        s << "{\"canvas\": " << detail::json_string(o_.canvas) << ", \"contract_ports\": [";
        const int32_t n = nodus_headless_get_contract_port_count(g_);
        for (int32_t i = 0; i < n; ++i) {
            char prefix[1024] = {};
            int32_t capacity = 0, edge = 0, declared = 0, port = 0, hosts = 0, engines = 0;
            if (!nodus_headless_get_contract_port_at(g_, i, prefix, sizeof(prefix), &capacity, &edge, &declared))
                throw std::runtime_error("native contract port " + std::to_string(i) + " query failed");
            const bool bound = nodus_headless_get_contract_port(g_, prefix, &port, &hosts, &engines) != 0;
            s << (i ? ", " : "") << "{\"prefix\": " << detail::json_string(prefix) << ", \"listen_port\": " << (bound ? port : declared)
              << ", \"capacity\": " << capacity << ", \"edge\": " << edge << "}";
        }
        s << "], \"links\": [";
        for (size_t i = 0; i < links_.size(); ++i)
            s << (i ? ", " : "") << "{\"id\": " << detail::json_string(links_[i].first.id) << ", \"prefix\": "
              << detail::json_string(links_[i].first.prefix) << ", \"listen_port\": " << links_[i].second << "}";
#if defined(_WIN32)
        const long pid = static_cast<long>(_getpid());
#else
        const long pid = static_cast<long>(getpid());
#endif
        s << "], \"pid\": " << pid << ", \"console_port\": " << (console_ ? std::to_string(console_port_) : std::string("null"))
          << ", \"cron\": [" << cron << "]}";
        std::fprintf(out_, "%s\n", s.str().c_str());
        std::fflush(out_);
    }
    // The start-up's order (--tune-first): tuned first, then fused and compiled. The tuner is a program of its own that dials
    // in; its end is the one sign that always comes, so that is what the rest waits for.
    void make_tuner_key() {
        std::filesystem::create_directories(o_.tune_folder + "/graph");
        const std::string file = o_.tune_folder + "/tuner.key";
        if (std::filesystem::exists(file)) return;
        std::random_device random;
        std::ofstream out(file, std::ios::binary);
        for (int i = 0; i < 8; ++i) { const uint32_t v = random(); out.write(reinterpret_cast<const char*>(&v), sizeof(v)); }
        if (!out) throw std::runtime_error("no key could be written for the tuner: " + file);
    }
    void let_fuse(bool on) {
        if (keeper_.empty()) return;
        NodusHeadlessGraph* at = nullptr;
        const int32_t table = nodus_headless_find_place(g_, keeper_.c_str(), &at);
        if (table < 0 || !nodus_headless_set_module_paused(at, table, on ? 0 : 1))
            std::fprintf(stderr, "nodus: start-up: what fuses the graph could not be %s\n", on ? "started" : "held");
    }
    void call_tuner() {
        // The tuner asks for the original tables before measuring, even when this save already contains fused units.
#if defined(_WIN32)
        const auto program = std::filesystem::path(o_.beside) / "nodus_graph_solve.exe";
#else
        const auto program = std::filesystem::path(o_.beside) / "nodus_graph_solve";
#endif
        tuner_since_ = std::chrono::steady_clock::now();
        tuner_ = std::make_unique<nodus::exec::Child>();
        std::string why;
        const auto root = std::filesystem::absolute(o_.nodus_root).generic_string();
        const bool there = std::filesystem::exists(program);
        std::vector<std::string> arguments{
            "--nodus-root=" + root, "--module-library-root=" + root + "/module_library",
            "--out=" + o_.tune_folder, "--keep", "--minutes=" + std::to_string(o_.tune_minutes),
            "--within=" + std::to_string(o_.tune_minutes ? o_.tune_minutes * 2 + 2 : 0),
            "--rate=" + std::to_string(int(o_.rate)),
            "--keep-link=ws:127.0.0.1:" + std::to_string(o_.tune_port) + ":tuning:" + o_.tune_folder + "/tuner.key"
        };
        if (!o_.tune_minutes) arguments.push_back("--detached-copy");
        if (there && tuner_->start({program.string(), std::move(arguments), o_.tune_folder, {}, {}}, why, true)) {
            if (o_.tune_minutes)
                std::fprintf(stderr, "nodus: start-up: the tuner is called in, for %d minutes of search and %d in all; fusing waits for it\n", o_.tune_minutes, o_.tune_minutes * 2 + 2);
            else std::fprintf(stderr, "nodus: start-up: the tuner is called in to cover the graph without a timer; fusing waits for it\n");
            return;
        }
        std::fprintf(stderr, "nodus: start-up: no tuner (%s); on with the start\n", there ? why.c_str() : (program.string() + " is not there").c_str());
        tuner_.reset();
        let_fuse(true);
    }
    void see_tuner() {
        if (tuner_->running()) return;
        const auto took = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - tuner_since_).count();
        std::fprintf(stderr, "nodus: start-up: the tuner ended after %lld s %s; now fusing\n", static_cast<long long>(took),
                     tuner_->exit_code() == 0 ? "with an answer" : "without one, and the graph has its own settings");
        tuner_.reset();
        let_fuse(true);
    }

    // What fuses the graph is saved as it is meant to be, not as the wait for the tuner has it.
    bool save() {
        canvas_changed().store(false);
        if (tuner_) let_fuse(true);
        const bool saved = nodus_headless_save_file(g_,o_.canvas.c_str()) != 0;
        if (tuner_) let_fuse(false);
        if (saved) return true;
        std::fprintf(stderr,"nodus: native save failed: %s\n",o_.canvas.c_str());
        return false;
    }

    Options o_;
    std::chrono::steady_clock::time_point stop_at_{};
    uint64_t policy_told_ = 0;         // orders about fusing and encapsidation that are saved already
    std::unique_ptr<nodus::console::Server> console_;
    uint16_t console_port_ = 0;
    NodusHeadlessGraph* g_ = nullptr;
    NodusHeadlessGraph* clock_port_=nullptr;
    NodusHeadlessGraph* gpu_port_=nullptr;
    NodusHeadlessGraph* photo_port_=nullptr;
    NodusHeadlessGraph* photo_dim_port_=nullptr;
    NodusHeadlessGraph* photo_started_port_=nullptr;
    bool photo_started_{};
    std::size_t photo_index_{};
    char photo_command_[128]{};
    NodusShellGpu gpu_{};
    bool gpu_sent_=false;
    bool graph_report_=false;
    FILE* out_ = nullptr;
    long long ticks_ = 0;
    bool failed_ = false;
    std::unique_ptr<nodus::exec::Child> tuner_;          // while it is here (--tune-first)
    std::chrono::steady_clock::time_point tuner_since_{};
    std::string keeper_;                                 // the place of the table that fuses the graph, held until the tuner has ended
    std::vector<std::pair<LinkHost, int32_t>> links_;
    std::vector<std::pair<std::string, uint64_t>> attached_, scheduled_;
};

}  // namespace nodus::host
