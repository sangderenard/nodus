// The tuner: a small Nodus canvas of its own, whose whole work is to tune another instance. This program is only its host: it
// lays the solver row (module_library/source/tools/house/graph_solver.cpp) and its link, runs their canvas on its own clock, and
// writes down what comes off the record port.
//
// It dials the instance it is to tune (--keep-link) or is dialled by it (--open-link); that instance offers itself with
// nodus_headless_offer_tuning (include/graph_tuning.h). Once linked it looks at the graph once, asks for the full kit, lays that
// in a child instance of its own (this program again, --child, at the lowest priority) and tries every state there, in bursts of
// a few dozen ticks, while the graph stands still if it lets itself be held (--no-hold does not ask). What is clearly better
// there is put on the running graph in turns with what it had, each time undoing itself, and kept only with --keep, only where
// the graph lets it be, and only when it was better every time. The findings go to the graph and the child is shut down.
// --direct tries every state on the running graph itself, as before there were copies, over its policy port; the players' waits
// and the model need that.
//   nodus_graph_solve --nodus-root=<checkout> --module-library-root=<library> --out=<folder>
//                     --keep-link=<ws, wss, udp-host or udp-dialer>:<host>:<port>:<name>:<key file>   or
//                     --open-link=<name>:<port>:<key file>   (both are the native host's, tools/native_host.h, without the link's id: it is "tunee")
//                     [--no-hold] [--rate=<the graph's ticks a second, 60>] [--page=<a Nodus graph page>] [--label=<name>]
//                     [--within=<minutes for the whole visit>] [--minutes=20] [--window=2] [--settle=0.4] [--seed=1] [--start=<best.txt>]... [--keep]
//                     [--direct] [--players] [--from=<table>] [--to=<table>] [--policy-port=<the graph's solver port, 18831>]
//                     [--stand] [--model] [--yield=<from|to|packets a second>]... [--save=<canvas>]
// --model lays the row that learns from the record beside the solver (graph_model.py) and gives it the solver's suggestions
// pin. --stand never ends: the solver rests when it is done and searches again when a tick comes to cost something else, and
// leaves the graph alone while a path a --yield names carries more than its quiet number of packets. --save writes the canvas
// and ends: the native host runs it from there as an instance of its own (tools/native_host.h).
// --start may be given many times: each file is a state the search starts from. With --players, standard input carries what
// players' inputs waited for their cameras, one number of milliseconds a line (graph_solve_players.py), and a state is
// scored by that; --from and --to end the names of the tables an input comes in at and its camera goes out at.
// The folder gets record.jsonl (every reading) and best.txt (the best state so far: canvas module mode skip clock [b=batch] [w=threads] name).
// --page puts the solver's own canvas and each burst of the copy on that page (HOUSE_RUN_GRAPH's).
// It ends with 0 when it came to an answer, "leave it as it is" among them, and 1 when it did not, a copy that is not like the graph
// among those, or when --within ran out: linked or not, it leaves then, and what was on trial undoes itself.
#include "../house_build/policy_port.h"
#include "house/row_settings.h"
#include "graph_policy.h"
#include "nodus_shell_contract.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <optional>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

// ---- platform region: this program's own path, its priority, and its standard output for itself ----
#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <windows.h>
static std::string own_path() { char p[4096]{}; const auto n = GetModuleFileNameA(nullptr, p, sizeof p); return n && n < sizeof p ? std::string(p, n) : std::string(); }
static void give_way() { SetPriorityClass(GetCurrentProcess(), IDLE_PRIORITY_CLASS); }
static void set_variable(const char* name, const std::string& value) { _putenv_s(name, value.c_str()); }
static std::FILE* keep_output() {
    const int mine = _dup(1);
    if (mine < 0 || !std::freopen("NUL", "w", stdout)) return nullptr;
    _setmode(mine, _O_BINARY);
    _setmode(0, _O_BINARY);
    return _fdopen(mine, "wb");
}
#else
#include <unistd.h>
static std::string own_path() { std::error_code e; return std::filesystem::canonical("/proc/self/exe", e).string(); }
static void give_way() { (void)!nice(19); }
static void set_variable(const char* name, const std::string& value) { setenv(name, value.c_str(), 1); }
static std::FILE* keep_output() {
    const int mine = dup(1);
    return mine >= 0 && std::freopen("/dev/null", "w", stdout) ? fdopen(mine, "wb") : nullptr;
}
#endif
// ---- end platform region ----

namespace {
bool burst(const std::string& canvas, const std::vector<std::uint8_t>& settings, int settling, int ticks, double rate, const std::string& page, const std::string& label,
           std::vector<std::uint8_t>& first, std::vector<std::uint8_t>& last) {
    namespace gp = nodus::graph_policy;
    struct Graph { NodusHeadlessGraph* g = nodus_headless_create(); ~Graph() { nodus_headless_destroy(g); } } held;
    auto* g = held.g;
    if (!nodus_headless_load_file(g, canvas.c_str())) return false;
    if (!page.empty()) nodus_headless_graph_report_begin(g, page.c_str(), (label + ", child").c_str(), (label + ", child").c_str());
    if (!settings.empty()) {
        gp::Policy p, ask;
        if (!gp::decode(settings.data(), settings.size(), p)) return false;
        std::vector<std::uint8_t> out(std::size_t(1) << 22);
        const auto put = [&](const gp::Policy& what) {
            gp::Receipt r;
            const auto bytes = gp::encode(what);
            if (nodus_headless_graph_policy(g, bytes.data(), std::int64_t(bytes.size()), out.data(), std::int64_t(out.size())) < std::int64_t(sizeof r)) return gp::Receipt{};
            std::memcpy(&r, out.data(), sizeof r);
            return r;
        };
        p.head.topology = put(ask).topology;
        p.head.command = std::uint32_t(gp::Command::apply);
        p.head.trial_ticks = 0;
        if (put(p).status != std::int32_t(gp::Status::done)) return false;
    }
    using Clock = std::chrono::steady_clock;
    const auto apart = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1 / rate));
    auto due = Clock::now();
    bool good = true;
    // This is the copy's host, so it gives it what a host gives: the time, here as the copy's own ticks make it.
    auto* clock = nodus::shell::find_port(g, nodus_shell_clock);
    const std::int64_t began = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    std::uint64_t ran = 0;
    const auto tick = [&] {
        nodus::shell::give_clock(clock, began + std::int64_t(ran), ran);
        ran += std::uint64_t(1e9 / rate);
        good &= nodus_headless_step(g, 1 / rate) != 0;
    };
    const auto step = [&] {
        std::this_thread::sleep_until(due);
        due = std::max(due + apart, Clock::now());
        tick();
    };
    const auto look = [&] {
        std::vector<std::uint8_t> bytes(std::size_t(1) << 20);
        for (int k = 0; good && k < 60; ++k, step()) {
            const auto n = nodus_headless_timing_reading(g, bytes.data(), std::int64_t(bytes.size()));
            if (n > 0 && std::size_t(n) <= bytes.size()) { bytes.resize(std::size_t(n)); return bytes; }
            if (n > 0) bytes.resize(std::size_t(n) * 2);
        }
        good = false;
        return std::vector<std::uint8_t>{};
    };
    // A long settling is run through as fast as it goes, and only its end at the graph's own pace.
    for (int k = 0; k + 8 < settling; ++k) tick();
    due = Clock::now();
    for (int k = 0; k < std::min(settling, 8); ++k) step();
    good &= nodus_headless_meter_edges(g, ticks + 600, (label + ", child, measured").c_str()) >= 0;
    step();
    first = look();
    for (int k = 0; k < ticks; ++k) step();
    last = look();
    if (!page.empty()) nodus_headless_graph_report_finish(g, 1);
    return good;
}
struct Start { std::int32_t state, canvas, module, mode, skip, clock, batch, workers; };   // a line of best.txt
// The child: the state from its file, the row libraries named one a line in `rows`, and then a burst for each order that comes in,
// from that same state every time. An order is the settings (a graph policy, or nothing) after their length in 8 bytes. A burst is
// `settling` ticks, a reading, `ticks` more, a reading; both go to standard output (the solver row's handed_back). Between bursts
// there is no graph and it waits. It ends when its input does.
int child(const std::string& canvas, const std::string& rows, int settling, int ticks, double rate, const std::string& page, const std::string& label) {
    std::FILE* back = keep_output();           // what the rows print is not to get in between
    if (!back) return 3;
    give_way();
    {   // beside the graph it is a copy of: its fixed ports are moved
        std::ifstream start(std::filesystem::path(canvas).parent_path() / "start.args");
        for (std::string line; std::getline(start, line);) if (line == "--port-shift" && std::getline(start, line)) set_variable("NODUS_PORT_SHIFT", line);
    }
    {   // loaded before the canvas, so its rows come from these and not from where they were at home
        std::ifstream list(rows);
        for (std::string line; std::getline(list, line);) if (!line.empty() && !nodus_headless_load_row_library(line.c_str(), nullptr, 0)) return 4;
    }
    for (;;) {
        std::uint64_t n = 0;
        if (std::fread(&n, sizeof n, 1, stdin) != 1) return 0;
        std::vector<std::uint8_t> settings(std::size_t(std::min<std::uint64_t>(n, std::uint64_t(1) << 26)));
        if (settings.size() != n || (n && std::fread(settings.data(), 1, settings.size(), stdin) != settings.size())) return 5;
        std::vector<std::uint8_t> first, last;
        const bool good = burst(canvas, settings, settling, ticks, rate, page, label, first, last);
        std::fwrite(good ? "NGSB" : "NGSX", 1, 4, back);
        if (good) for (const auto* bytes : {&first, &last}) {
            const std::uint64_t size = bytes->size();
            std::fwrite(&size, sizeof size, 1, back);
            std::fwrite(bytes->data(), 1, bytes->size(), back);
        }
        std::fflush(back);
    }
}
std::string value(const std::string& line, const char* key) {
    const auto name = std::string("\"") + key + "\":";
    const auto at = line.find(name);
    if (at == std::string::npos) return {};
    const auto from = at + name.size();
    if (line[from] == '"') return line.substr(from + 1, line.find('"', from + 1) - from - 1);
    return line.substr(from, line.find_first_of(",}", from) - from);
}
}  // namespace

int main(int argc, char** argv) {
    int policy_port = 0;
    std::string root, library, out, from_table = "network/playback_events", to_table = "network/data_map_state";
    std::vector<std::string> starts, yields;
    std::string save;
    bool stand = false, model = false;
    double minutes = 20, window = 2, settle = .4;
    std::uint64_t seed = 1;
    bool keep = false, players = false, good = true, direct = false;
    double rate = 60;
    bool hold = true;
    double within = 0;                                                       // minutes for the whole visit, 0 no limit
    std::string page, label = "graph solver", copy, rows, dial, listen;      // `copy`: the child's canvas
    int settling = 8, ticks = 36;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i], name = a.substr(0, a.find('=')), v = a.substr(std::min(a.size(), name.size() + 1));
        if (name == "--nodus-root") root = v;
        else if (name == "--module-library-root") library = v;
        else if (name == "--out") out = v;
        else if (name == "--minutes") minutes = std::atof(v.c_str());
        else if (name == "--window") window = std::atof(v.c_str());
        else if (name == "--settle") settle = std::atof(v.c_str());
        else if (name == "--seed") seed = std::strtoull(v.c_str(), nullptr, 10);
        else if (name == "--start") starts.push_back(v);
        else if (name == "--keep") keep = true;
        else if (name == "--stand") stand = true;
        else if (name == "--model") model = true;
        else if (name == "--yield") yields.push_back(v);
        else if (name == "--save") save = v;
        else if (name == "--players") players = true;
        else if (name == "--from") from_table = v;
        else if (name == "--to") to_table = v;
        else if (name == "--policy-port") policy_port = std::atoi(v.c_str());
        else if (name == "--direct") direct = true;
        else if (name == "--rate") rate = std::atof(v.c_str());
        else if (name == "--page") page = v;
        else if (name == "--label") label = v;
        else if (name == "--no-hold") hold = false;
        else if (name == "--within") within = std::atof(v.c_str());
        else if (name == "--keep-link") dial = v;
        else if (name == "--open-link") listen = v;
        else if (name == "--child") copy = v;
        else if (name == "--rows") rows = v;
        else if (name == "--settling") settling = std::atoi(v.c_str());
        else if (name == "--ticks") ticks = std::atoi(v.c_str());
        else good = false;
    }
    if (good && !copy.empty()) return rate >= 1 && settling >= 0 && ticks > 0 ? child(copy, rows, settling, ticks, rate, page, label) : 2;
    if (!direct && (players || model || out.empty() || dial.empty() == listen.empty())) {
        std::fprintf(stderr, "players and a model need --direct; a child needs --out, and one of --keep-link and --open-link\n");
        return 2;
    }
    const auto fields = [](const std::string& s, int most) {      // at the first `most` - 1 colons: a key file's own stays in it
        std::vector<std::string> f;
        std::size_t at = 0;
        for (std::size_t c; int(f.size()) + 1 < most && (c = s.find(':', at)) != std::string::npos; at = c + 1) f.push_back(s.substr(at, c - at));
        f.push_back(s.substr(at));
        return f;
    };
    if (!good || root.empty() || library.empty() || (out.empty() && save.empty())) { std::fprintf(stderr, "see the top of graph_solve.cpp\n"); return 2; }
    std::vector<std::string> from;
    for (const auto& start : starts) {
        std::ifstream f(start);
        if (!f) { std::fprintf(stderr, "cannot read %s\n", start.c_str()); return 2; }
        for (std::string line; std::getline(f, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty()) from.push_back(std::to_string(&start - starts.data()) + " " + line);
        }
    }
    std::ofstream record;
    if (save.empty()) { std::filesystem::create_directories(out); record.open(out + "/record.jsonl", std::ios::binary); }
    std::string folder;
    if (!direct) {
        folder = std::filesystem::absolute(std::filesystem::path(out) / "child").generic_string();
        std::filesystem::create_directories(folder);
        if (!page.empty()) page = std::filesystem::absolute(page).generic_string();
    }
    auto* g = nodus_headless_create();
    const auto build = [&](const char* name) {
        char id[1024]{};
        // Two that start at once build the same row at once, and one finds its file in use: a moment later it is there for both.
        for (int tries = 3; !nodus_headless_build_plugin_source((library + "/source/tools/" + name + ".cpp").c_str(), root.c_str(), library.c_str(), id, sizeof id);) {
            if (!--tries) throw std::runtime_error(std::string("cannot build ") + name);
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
        return std::string(id);
    };
    try {
        MemoryOutputArchive settings;
        house::Writer w{settings};
        if (!house::open_settings(w, house::magic("GSLV"), 5) ||
            !w(minutes * 60)(window)(settle)(seed)(std::uint8_t(keep))(from)(from_table)(to_table)(std::uint8_t(players))(std::uint8_t(stand))(yields)
             (std::uint8_t(!direct))(folder)(own_path())(page)(label)(rate)(std::uint8_t(hold)).ok)
            throw std::runtime_error("cannot write the settings");
        auto to = house_build::solver_policy;
        if (policy_port) to.port = std::uint16_t(policy_port);
        const auto [solver, row] = house_build::lay_row(g, "Graph solver", build("graph_solver").c_str(), settings.bytes);
        const auto contact = [](int r, int pin) { return GP_CANVAS_ROW_PORT_CONTACT_BASE + r * GP_CANVAS_ROW_PORT_STRIDE + pin; };
        const auto cable = [&](GP_CanvasEdgeDesc desc, int slots) {
            const NodusHeadlessFifoConfig tensors{8, slots, 0, nodus_headless_abstract_tensor_type_id(), 2, 0, 0};
            const auto edge = nodus_headless_add_edge(g, &desc, 0);
            if (edge < 0 || !nodus_headless_configure_edge_fifo(g, edge, &tensors)) throw std::runtime_error("cannot cable the solver");
        };
        const int port = save.empty() ? nodus_headless_declare_canvas_port(g, "record", GP_CANVAS_PORT_OUT, 1) : -1;
        if (direct) {
            const auto [link, stream] = house_build::lay_policy_stream(g, to, build("tcp_byte_stream").c_str(), true);
            cable({solver, contact(row, 1), link, contact(stream, 0)}, 4);
            cable({link, contact(stream, 1), solver, contact(row, 0)}, 4);
            if (!nodus_headless_set_port_empty(g, link, contact(stream, 0), nodus::kPortEmptySkip) || !nodus_headless_set_module_empty_input(g, link, 1))
                throw std::runtime_error("cannot clock the solver's link");
        } else {
            const auto f = dial.empty() ? fields(listen, 3) : fields(dial, 5);
            if (dial.empty()) {
                const int bound = f.size() == 3 ? nodus_headless_open_link_host(g, "tunee", f[0].c_str(), std::uint16_t(std::atoi(f[1].c_str())), 0, f[2].c_str()) : 0;
                if (bound <= 0) throw std::runtime_error("the link could not be opened; --open-link=<name>:<port>:<key file>");
                std::printf("waiting to be dialled on port %d\n", bound);
                std::fflush(stdout);
            } else if (f.size() != 5 || !nodus_headless_open_link_dial(g, "tunee", f[0].c_str(), f[1].c_str(), std::uint16_t(std::atoi(f[2].c_str())), f[3].c_str(), f[4].c_str()))
                throw std::runtime_error("the link could not be opened; --keep-link=<transport>:<host>:<port>:<name>:<key file>");
            if (!nodus_headless_cross_cable(g, "tunee", solver, contact(row, 1), 1, 4) || !nodus_headless_cross_cable(g, "tunee", solver, contact(row, 0), 0, 4))
                throw std::runtime_error("cannot cable the solver to its link");
        }
        if (save.empty()) {
            const int waits = nodus_headless_declare_canvas_port(g, "player_waits", GP_CANVAS_PORT_IN, 1);
            if (port < 0 || waits < 0) throw std::runtime_error("cannot open the canvas's ports");
            cable({solver, contact(row, 2), nodus_headless_canvas_root_module(g), port}, 16);
            cable({nodus_headless_canvas_root_module(g), waits, solver, contact(row, 3)}, 64);
        }
        if (model) {
            // A table of its own that runs when a line has come and takes the time it takes; the solver never waits for it.
            char chip[1024]{};
            GP_PythonRowDeploymentReport report{};
            if (!nodus_headless_deploy_python_row((library + "/source/tools/house/graph_model.pyrow").c_str(), "cpython", nullptr, nullptr, nullptr, nullptr,
                                                  root.c_str(), library.c_str(), &report, chip, sizeof chip, nullptr, 0, nullptr, 0))
                throw std::runtime_error("cannot deploy the model");
            GP_CanvasModuleDesc desc{};
            desc.x = 480; desc.w = 420; desc.h = 320;
            std::snprintf(desc.label, sizeof desc.label, "Graph model");
            char given[256]{};
            const int table = nodus_headless_add_module(g, &desc);
            if (table < 0 || !nodus_headless_claim_module_identity(g, table, "Graph model", given, sizeof given) ||
                !nodus_headless_set_module_stack_contract(g, table, 1) || nodus_headless_bind_plugin_tool(g, table, chip) != 0)
                throw std::runtime_error("cannot lay the model");
            GP_CanvasModuleRowInfo info{};
            char id[1024]{};
            if (!nodus_headless_get_module_row(g, table, 0, &info, id, sizeof id)) throw std::runtime_error("cannot read the model's row");
            const GP_CanvasModuleRowDesc rows[]{{0, 0, 1, 0, nullptr}, {info.kind, info.tool, info.attachment_count, info.tool_origin, id}, {2, 0, 1, 0, nullptr}};
            if (!nodus_headless_set_module_rows(g, table, rows, 3) || !nodus_headless_set_module_empty_input(g, table, 1) ||
                !nodus_headless_set_module_exec_mode(g, table, 3))
                throw std::runtime_error("cannot give the model its input and output");
            cable({solver, contact(row, 5), table, 0}, 64);
            cable({table, 1, solver, contact(row, 4)}, 4);
            if (!nodus_headless_set_port_empty(g, solver, contact(row, 4), nodus::kPortEmptySkip)) throw std::runtime_error("cannot clock the suggestions");
        }
        if (!nodus_headless_set_port_empty(g, solver, contact(row, 0), nodus::kPortEmptySkip) ||
            (save.empty() && !nodus_headless_set_port_empty(g, solver, contact(row, 3), nodus::kPortEmptySkip)) ||
            !nodus_headless_set_module_empty_input(g, solver, 1))
            throw std::runtime_error("cannot clock the solver");
        if (!save.empty()) {
            if (!nodus_headless_save_file(g, save.c_str())) throw std::runtime_error("cannot save " + save);
            std::printf("saved %s\n", save.c_str());
            nodus_headless_destroy(g);
            return 0;
        }
        if (!page.empty() && !nodus_headless_graph_report_begin(g, page.c_str(), label.c_str(), label.c_str())) throw std::runtime_error("no page " + page);
        if (!nodus_headless_clock_start(g, 1. / 60, .1)) throw std::runtime_error("the canvas's clock did not start");
    } catch (const std::exception& e) { std::fprintf(stderr, "graph solve: %s\n", e.what()); return 1; }
    // Input goes on its port as it comes. The thread ends with the program: a read of standard input cannot be called off.
    if (players) std::thread([g] {
        char line[64];
        while (std::fgets(line, sizeof line, stdin)) {
            double heard[2]{};   // the wait and the pace
            const std::uint64_t shape[1]{2};
            const auto h = std::sscanf(line, "%lf %lf", &heard[0], &heard[1]) == 2 && heard[0] > 0 ? nodus_tensor_create(NODUS_DTYPE_F64, 1, shape) : 0;
            if (!h) continue;
            nodus_tensor_write(h, 0, heard, sizeof heard);
            if (!nodus_headless_canvas_port_publish(g, "player_waits", &h, sizeof h)) nodus_tensor_destroy(h);
        }
    }).detach();
    const auto began = std::chrono::steady_clock::now();
    auto told = began, heard = began;
    int windows = 0, status = 1;
    for (bool over = false; !over;) {
        std::uint64_t handle = 0;
        std::size_t size = 0;
        const auto now = std::chrono::steady_clock::now();
        const double at = std::chrono::duration<double>(now - began).count();
        while (nodus_headless_canvas_port_consume(g, "record", &handle, sizeof handle, &size) && size == sizeof handle) {
            heard = now;
            NodusTensorDesc d{};
            std::string line;
            if (nodus_tensor_describe(handle, &d) == NODUS_OK && d.rank == 1) {
                line.resize(std::size_t(d.shape[0]));
                nodus_tensor_read(handle, 0, line.data(), line.size());
            }
            nodus_tensor_destroy(handle);
            record << line << '\n';
            record.flush();
            const auto kind = value(line, "kind");
            windows += kind == "window";
            if (kind == "window" && now - told > std::chrono::seconds(20)) {
                told = now;
                std::printf("%5.0f s  %d windows  %s  cost %s  tick %s ms  input to camera %s ms  frame %s ms  %s\n", at, windows, value(line, "phase").c_str(),
                            value(line, "cost").c_str(), value(line, "tick").c_str(), value(line, "response").c_str(), value(line, "frame").c_str(), value(line, "why").c_str());
            }
            if (kind == "best" || kind == "result") {
                std::ofstream best(out + "/best.txt");
                int tables = 0;
                const auto body = line.substr(std::min(line.size(), line.find("\"set\":[") + 7));
                for (std::size_t p = body.find('['); p != std::string::npos; ++tables) {
                    Start s{0};
                    const int numbers = std::sscanf(body.c_str() + p, "[%d,%d,%d,%d,%d,%d,%d", &s.canvas, &s.module, &s.mode, &s.skip, &s.clock, &s.batch, &s.workers);
                    if (numbers < 5) break;
                    const auto name = body.find('"', p) + 1, name_end = body.find("\"]", name);
                    best << s.canvas << ' ' << s.module << ' ' << s.mode << ' ' << s.skip << ' ' << s.clock;
                    if (numbers == 7 && s.batch != nodus::graph_policy::kLeave) best << " b=" << s.batch;
                    if (numbers == 7 && s.workers != nodus::graph_policy::kLeave) best << " w=" << s.workers;
                    best << ' ' << body.substr(name, name_end - name) << '\n';
                    p = body.find('[', name_end);
                }
                std::printf("%5.0f s  %s: %d tables changed, %s tried, %s restarts, gain %s +- %s, noise %s\n", at, kind.c_str(), tables, value(line, "tried").c_str(),
                            value(line, "restarts").c_str(), value(line, "gain").c_str(), value(line, "doubt").c_str(), value(line, "noise").c_str());
            }
            if (kind == "hold") std::printf("%5.0f s  the graph %s %s\n", at, value(line, "held") == "true" ? "stands still" : "goes on", value(line, "why").c_str());
            if (kind == "turns")
                std::printf("%5.0f s  on the running graph: %s, gain %s +- %s, better in %s of %s %s\n", at, value(line, "proved") == "true" ? "proved" : "not proved", value(line, "gain").c_str(),
                            value(line, "doubt").c_str(), value(line, "better").c_str(), value(line, "pairs").c_str(), value(line, "why").c_str());
            if (kind == "end" || kind == "kept") {
                std::printf("%5.0f s  %s\n", at, line.c_str());
                over = true;
                status = kind == "kept" ? value(line, "done") != "true" : !value(line, "why").empty();
            }
            std::fflush(stdout);
        }
        // With a child its lines are as far apart as its bursts, and one of those is given 15 minutes. It waits as long to be linked.
        if (now - heard > std::chrono::seconds(direct ? 90 : 3600)) { std::fprintf(stderr, "graph solve: nothing heard from the house for 90 s\n"); over = true; }
        // Called in by something that waits for it to be over: linked or not, it leaves in time. A change on trial and a hold end by themselves.
        if (!over && within > 0 && at > within * 60) { std::fprintf(stderr, "graph solve: no answer within %g minutes\n", within); over = true; }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(500));   // the last undo goes out
    nodus_headless_clock_stop(g);
    if (!page.empty()) nodus_headless_graph_report_finish(g, status == 0);
    if (players) std::_Exit(status);   // the input thread may still hold the canvas
    nodus_headless_destroy(g);
    return status;
}
