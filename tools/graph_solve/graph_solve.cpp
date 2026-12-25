// The graph solver's own small canvas: the solver row (module_library/source/tools/house/graph_solver.cpp) and its link to
// the running house. This program is only its host: it lays the two rows, runs their canvas on its own clock, and writes
// down what comes off the record port. It reaches the house only through that link.
//   nodus_graph_solve --nodus-root=<checkout> --module-library-root=<library> --out=<folder>
//                     [--minutes=20] [--window=2] [--settle=0.4] [--seed=1] [--start=<best.txt>]... [--keep] [--players]
//                     [--from=<table>] [--to=<table>] [--policy-port=<the graph's solver port, 18831>]
//                     [--stand] [--model] [--yield=<from|to|packets a second>]... [--save=<canvas>]
// --model lays the row that learns from the record beside the solver (graph_model.py) and gives it the solver's suggestions
// pin. --stand never ends: the solver rests when it is done and searches again when a tick comes to cost something else, and
// leaves the graph alone while a path a --yield names carries more than its quiet number of packets. --save writes the canvas
// and ends: the native host runs it from there as an instance of its own (tools/native_host.h).
// --start may be given many times: each file is a state the search starts from. With --players, standard input carries what
// players' inputs waited for their cameras, one number of milliseconds a line (graph_solve_players.py), and a state is
// scored by that; --from and --to end the names of the tables an input comes in at and its camera goes out at.
// The folder gets record.jsonl (every reading) and best.txt (the best state so far: canvas module mode skip clock name).
#include "../house_build/policy_port.h"
#include "house/row_settings.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

namespace {
struct Start { std::int32_t state, canvas, module, mode, skip, clock; };   // a line of best.txt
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
    bool keep = false, players = false, good = true;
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
        else good = false;
    }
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
    auto* g = nodus_headless_create();
    const auto build = [&](const char* name) {
        char id[1024]{};
        if (!nodus_headless_build_plugin_source((library + "/source/tools/" + name + ".cpp").c_str(), root.c_str(), library.c_str(), id, sizeof id))
            throw std::runtime_error(std::string("cannot build ") + name);
        return std::string(id);
    };
    try {
        MemoryOutputArchive settings;
        house::Writer w{settings};
        if (!house::open_settings(w, house::magic("GSLV"), 3) ||
            !w(minutes * 60)(window)(settle)(seed)(std::uint8_t(keep))(from)(from_table)(to_table)(std::uint8_t(players))(std::uint8_t(stand))(yields).ok)
            throw std::runtime_error("cannot write the settings");
        auto to = house_build::solver_policy;
        if (policy_port) to.port = std::uint16_t(policy_port);
        const auto [solver, row] = house_build::lay_row(g, "Graph solver", build("graph_solver").c_str(), settings.bytes);
        const auto [link, stream] = house_build::lay_policy_stream(g, to, build("tcp_byte_stream").c_str(), true);
        const auto contact = [](int r, int pin) { return GP_CANVAS_ROW_PORT_CONTACT_BASE + r * GP_CANVAS_ROW_PORT_STRIDE + pin; };
        const auto cable = [&](GP_CanvasEdgeDesc desc, int slots) {
            const NodusHeadlessFifoConfig tensors{8, slots, 0, nodus_headless_abstract_tensor_type_id(), 2, 0, 0};
            const auto edge = nodus_headless_add_edge(g, &desc, 0);
            if (edge < 0 || !nodus_headless_configure_edge_fifo(g, edge, &tensors)) throw std::runtime_error("cannot cable the solver");
        };
        const int port = save.empty() ? nodus_headless_declare_canvas_port(g, "record", GP_CANVAS_PORT_OUT, 1) : -1;
        cable({solver, contact(row, 1), link, contact(stream, 0)}, 4);
        cable({link, contact(stream, 1), solver, contact(row, 0)}, 4);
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
            !nodus_headless_set_port_empty(g, link, contact(stream, 0), nodus::kPortEmptySkip) ||
            !nodus_headless_set_module_empty_input(g, solver, 1) || !nodus_headless_set_module_empty_input(g, link, 1))
            throw std::runtime_error("cannot clock the solver");
        if (!save.empty()) {
            if (!nodus_headless_save_file(g, save.c_str())) throw std::runtime_error("cannot save " + save);
            std::printf("saved %s\n", save.c_str());
            nodus_headless_destroy(g);
            return 0;
        }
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
                    if (std::sscanf(body.c_str() + p, "[%d,%d,%d,%d,%d", &s.canvas, &s.module, &s.mode, &s.skip, &s.clock) != 5) break;
                    const auto name = body.find('"', p) + 1, name_end = body.find("\"]", name);
                    best << s.canvas << ' ' << s.module << ' ' << s.mode << ' ' << s.skip << ' ' << s.clock << ' ' << body.substr(name, name_end - name) << '\n';
                    p = body.find('[', name_end);
                }
                std::printf("%5.0f s  %s: %d tables changed, %s tried, %s restarts, gain %s +- %s, noise %s\n", at, kind.c_str(), tables, value(line, "tried").c_str(),
                            value(line, "restarts").c_str(), value(line, "gain").c_str(), value(line, "doubt").c_str(), value(line, "noise").c_str());
            }
            if (kind == "end" || kind == "kept") {
                std::printf("%5.0f s  %s\n", at, line.c_str());
                over = true;
                status = kind == "kept" ? value(line, "done") != "true" : !value(line, "why").empty();
            }
            std::fflush(stdout);
        }
        if (now - heard > std::chrono::seconds(90)) { std::fprintf(stderr, "graph solve: nothing heard from the house for 90 s\n"); over = true; }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(500));   // the last undo goes out
    nodus_headless_clock_stop(g);
    if (players) std::_Exit(status);   // the input thread may still hold the canvas
    nodus_headless_destroy(g);
    return status;
}
