// Load a saved house canvas in a fresh process, as the shell does, and walk it: every canvas a canvas row holds, its
// tables, rows and plugin rows. Rows whose tool the load could not make are reported by the load itself (stderr
// "no registered tool"). Usage: nodus_house_load <house.canvas> [--save=<house.canvas>] [--run=<seconds>]
// --save writes the loaded house to another file (the current canvas format), for a house saved by an older Nodus.
// --run runs the house on its own clock (60 Hz) for that long, as the shell does: it puts a 1280x720 focused window,
// the clock, the adapter and the input on the shell ports, and takes the frames off shell.display, then reports how
// many frames came, their size, and when the first came. In the second half it holds W with the pointer captured,
// so the walker walks (its physics law runs). The house is not saved after a run.
#include "nodus_headless_abi.h"
#include "graph_dump.h"
#include "nodus_shell_contract.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <cstdio>
#include <map>
#include <string>
#include <utility>
#include <vector>
#include <thread>

namespace {
struct Count { int canvases = 0, tables = 0, rows = 0, plugin_rows = 0; std::map<std::string, int> plugins; };
void walk(NodusHeadlessGraph* g, Count& c) {
    ++c.canvases;
    const int modules = nodus_headless_get_module_count(g);
    for (int m = 0; m < modules; ++m) {
        ++c.tables;
        const int rows = nodus_headless_get_module_row_count(g, m);
        for (int r = 0; r < rows; ++r) {
            ++c.rows;
            GP_CanvasModuleRowInfo info{};
            char id[512] = {};
            if (nodus_headless_get_module_row(g, m, r, &info, id, sizeof(id)) && id[0]) { ++c.plugin_rows; ++c.plugins[id]; }
            if (auto* held = nodus_headless_row_canvas(g, m, r); held && held != g) walk(held, c);
        }
    }
}
// Every canvas port of the tree whose name has "fault" in it: where the boards say why they stopped.
void fault_ports(NodusHeadlessGraph* g, std::vector<std::pair<NodusHeadlessGraph*, std::string>>& out) {
    char name[128];
    const int32_t ports = nodus_headless_canvas_port_count(g);
    for (int32_t i = 0; i < ports; ++i)
        if (nodus_headless_canvas_port_at(g, i, name, sizeof(name), nullptr, nullptr, nullptr) &&
            std::string(name).find("fault") != std::string::npos)
            out.emplace_back(g, name);
    const int32_t modules = nodus_headless_get_module_count(g);
    for (int32_t m = 0; m < modules; ++m)
        for (int32_t r = 0, rows = nodus_headless_get_module_row_count(g, m); r < rows; ++r)
            if (auto* nested = nodus_headless_row_canvas(g, m, r); nested && nested != g) fault_ports(nested, out);
}
// A fault port's packets: text (a U8 tensor's bytes), or the raw token when it is not a tensor.
void read_faults(const std::vector<std::pair<NodusHeadlessGraph*, std::string>>& ports, std::map<std::string, std::string>& said) {
    for (const auto& [g, name] : ports) {
        std::uint64_t token = 0;
        std::size_t written = 0;
        while (nodus_headless_canvas_port_consume(g, name.c_str(), &token, sizeof(token), &written)) {
            std::string text;
            NodusTensorDesc desc{};
            if (written == sizeof(token) && token && nodus_tensor_describe(token, &desc) == NODUS_OK &&
                desc.dtype == NODUS_DTYPE_U8 && desc.total_bytes < 4096) {
                text.resize(std::size_t(desc.total_bytes));
                nodus_tensor_read(token, 0, text.data(), text.size());
                nodus_tensor_destroy(token);
            } else text = "token " + std::to_string(token);
            auto& line = said[name];
            if (line != text) {
                line = text;
                std::printf("house run: fault %s: %s\n", name.c_str(), text.c_str());
                std::fflush(stdout);
            }
        }
    }
}
// The watched names (HOUSE_RUN_WATCH, comma-separated): a table whose name holds one is reported.
bool watched(const std::string& name) {
    const char* watch = std::getenv("HOUSE_RUN_WATCH");
    if (!watch || !*watch) return false;
    std::string list = watch;
    for (std::size_t at = 0; at <= list.size();) {
        const auto comma = std::min(list.find(',', at), list.size());
        const auto word = list.substr(at, comma - at);
        if (!word.empty() && name.find(word) != std::string::npos) return true;
        at = comma + 1;
    }
    return false;
}
std::string table_name(NodusHeadlessGraph* g, int m) {
    char id[256] = {};
    if (m >= 0 && nodus_headless_module_identity(g, m, id, sizeof(id)) && id[0]) return std::string(id);
    return "#" + std::to_string(m);
}
// Wall-time counters on every canvas of the tree, so a run counts each table's runs.
void time_tables(NodusHeadlessGraph* g) {
    nodus_headless_set_module_timing_enabled(g, 1);
    for (int32_t m = 0, modules = nodus_headless_get_module_count(g); m < modules; ++m)
        for (int32_t r = 0, rows = nodus_headless_get_module_row_count(g, m); r < rows; ++r)
            if (auto* nested = nodus_headless_row_canvas(g, m, r); nested && nested != g) time_tables(nested);
}
// HOUSE_RUN_MODES: every table of the tree with its execution mode (-1 inherits: Pooled), runs and time, the Free
// tables and the busiest first.
struct TableMode { std::string name; int32_t mode; std::uint64_t runs; double seconds; };
void table_modes(NodusHeadlessGraph* g, const std::string& path, std::vector<TableMode>& out) {
    for (int32_t m = 0, modules = nodus_headless_get_module_count(g); m < modules; ++m) {
        TableMode t{path + table_name(g, m), -1, 0, 0.0};
        nodus_headless_get_module_exec_mode(g, m, &t.mode);
        nodus_headless_get_module_timing(g, m, &t.runs, &t.seconds);
        out.push_back(t);
        for (int32_t r = 0, rows = nodus_headless_get_module_row_count(g, m); r < rows; ++r)
            if (auto* nested = nodus_headless_row_canvas(g, m, r); nested && nested != g)
                table_modes(nested, t.name + " > ", out);
    }
}
void report_modes(NodusHeadlessGraph* top) {
    if (!std::getenv("HOUSE_RUN_MODES")) return;
    std::vector<TableMode> all;
    table_modes(top, "", all);
    std::sort(all.begin(), all.end(), [](const TableMode& a, const TableMode& b) {
        return (a.mode == 3) != (b.mode == 3) ? a.mode == 3 : a.runs > b.runs;
    });
    std::size_t free = 0;
    for (const auto& t : all) free += t.mode == 3;
    std::printf("house run: %zu tables, %zu Free\n", all.size(), free);
    for (std::size_t i = 0; i < all.size() && (all[i].mode == 3 || i < free + 40); ++i)
        std::printf("house run: mode %2d  runs %10llu  %8.3f s  %s\n", all[i].mode, (unsigned long long)all[i].runs,
                    all[i].seconds, all[i].name.c_str());
}
// The watched tables' runs and time.
void table_runs(NodusHeadlessGraph* g) {
    for (int32_t m = 0, modules = nodus_headless_get_module_count(g); m < modules; ++m) {
        const auto name = table_name(g, m);
        std::uint64_t runs = 0;
        double seconds = 0.0;
        if (watched(name) && nodus_headless_get_module_timing(g, m, &runs, &seconds)) {
            std::printf("house run: runs %8llu  %8.3f s  %s", (unsigned long long)runs, seconds, name.c_str());
            // HOUSE_RUN_FIELDS (comma-separated): each named float64 field of the table's object, its first value.
            if (const char* fields = std::getenv("HOUSE_RUN_FIELDS"); fields && *fields) {
                const std::string list = fields;
                for (std::size_t at = 0; at <= list.size();) {
                    const auto comma = std::min(list.find(',', at), list.size());
                    const auto field = list.substr(at, comma - at);
                    std::uint64_t count = 0;
                    const char* storage = nullptr;
                    if (auto* data = nodus_headless_module_object_field(g, m, field.c_str(), &count, &storage);
                        data && count && storage) {
                        if (std::string(storage) == "float64") std::printf("  %s=%g", field.c_str(), *static_cast<const double*>(data));
                        else if (std::string(storage) == "int64")
                            std::printf("  %s=%lld", field.c_str(), (long long)*static_cast<const std::int64_t*>(data));
                    }
                    at = comma + 1;
                }
            }
            int32_t mode = -1, skip = -1, paused = -1, empty = -1;
            nodus_headless_get_module_exec_mode(g, m, &mode);
            nodus_headless_get_module_exec_skip_count(g, m, &skip);
            nodus_headless_get_module_paused(g, m, &paused);
            nodus_headless_get_module_empty_input(g, m, &empty);
            int32_t loopback = -1, addressed = -1, contract = -1;
            nodus_headless_get_module_stack_loopback(g, m, &loopback);
            nodus_headless_get_module_stack_addressed(g, m, &addressed);
            nodus_headless_get_module_stack_contract(g, m, &contract);
            std::printf("  [mode %d skip %d paused %d empty %d loopback %d addressed %d contract %d] rows:", mode, skip,
                        paused, empty, loopback, addressed, contract);
            for (int32_t r = 0, rows = nodus_headless_get_module_row_count(g, m); r < rows; ++r) {
                GP_CanvasModuleRowInfo info{};
                char tool[256] = {};
                nodus_headless_get_module_row(g, m, r, &info, tool, sizeof(tool));
                std::string t = tool;
                if (auto v = t.find("_ver_"); v != std::string::npos) t.resize(v);
                std::printf(" %s", t.empty() ? (info.kind == 0 ? "IN" : info.kind == 2 ? "OUT" : "?") : t.c_str());
            }
            std::printf("\n");
        }
        for (int32_t r = 0, rows = nodus_headless_get_module_row_count(g, m); r < rows; ++r)
            if (auto* nested = nodus_headless_row_canvas(g, m, r); nested && nested != g) table_runs(nested);
    }
}
// The tree's wires with a watched end.
void wires(NodusHeadlessGraph* top) {
    for (int32_t w = 0, count = nodus_headless_wire_count(top); w < count; ++w) {
        NodusHeadlessGraph *from = nullptr, *to = nullptr;
        int32_t fm = -1, fc = -1, tm = -1, tc = -1;
        if (!nodus_headless_wire_ends(top, w, &from, &fm, &fc, &to, &tm, &tc)) continue;
        const auto a = table_name(from, fm), b = table_name(to, tm);
        if (watched(a) || watched(b)) std::printf("house run: wire %4d  %s.%d > %s.%d\n", w, a.c_str(), fc, b.c_str(), tc);
    }
}
// Every edge of the tree still holding unread packets: where data stopped moving. Its two ends by table identity
// and contact (a row's own port is a contact of GP_CANVAS_ROW_PORT_CONTACT_BASE and up).
void backlog(NodusHeadlessGraph* g) {
    const auto name = [&](int m) {
        char id[256] = {};
        if (m >= 0 && nodus_headless_module_identity(g, m, id, sizeof(id)) && id[0]) return std::string(id);
        // No identity: the table by its rows (the first plugin rows' tools) and how it runs.
        std::string text = "#" + std::to_string(m) + "[";
        for (int32_t r = 0, rows = m < 0 ? 0 : nodus_headless_get_module_row_count(g, m), shown = 0; r < rows && shown < 4; ++r) {
            GP_CanvasModuleRowInfo info{};
            char tool[256] = {};
            if (nodus_headless_get_module_row(g, m, r, &info, tool, sizeof(tool)) && tool[0]) {
                text += (shown++ ? " " : "") + std::string(tool);
            } else text += (shown++ ? " " : "") + std::string(info.kind == 0 ? "IN" : info.kind == 2 ? "OUT" : "row");
        }
        int32_t mode = -1;
        nodus_headless_get_module_exec_mode(g, m, &mode);
        return text + "] mode " + std::to_string(mode);
    };
    for (int32_t e = 0, edges = nodus_headless_get_edge_count(g); e < edges; ++e) {
        GP_CanvasEdgeDesc d{};
        int32_t type = 0, unread = 0;
        if (!nodus_headless_get_edge(g, e, &d, &type)) continue;
        nodus_headless_get_edge_unread(g, e, &unread);
        if (watched(name(d.a_module)) || watched(name(d.b_module)))
            std::printf("house run: edge    %3d  %s.%d > %s.%d\n", unread, name(d.a_module).c_str(), d.a_contact_idx,
                        name(d.b_module).c_str(), d.b_contact_idx);
        if (unread < 1) continue;
        std::printf("house run: backlog %3d  %s.%d > %s.%d\n", unread, name(d.a_module).c_str(), d.a_contact_idx,
                    name(d.b_module).c_str(), d.b_contact_idx);
    }
    for (int32_t m = 0, modules = nodus_headless_get_module_count(g); m < modules; ++m)
        for (int32_t r = 0, rows = nodus_headless_get_module_row_count(g, m); r < rows; ++r)
            if (auto* nested = nodus_headless_row_canvas(g, m, r); nested && nested != g) backlog(nested);
}
}  // namespace

int main(int argc, char** argv) {
    std::string save_to;
    double run_seconds = 0.0;
    for (int k = 2; k < argc; ++k) {
        const std::string a = argv[k];
        if (a.rfind("--save=", 0) == 0) save_to = a.substr(7);
        else if (a.rfind("--run=", 0) == 0) run_seconds = std::atof(a.c_str() + 6);
        else argc = 0;
    }
    if (argc < 2) {
        std::fprintf(stderr, "usage: nodus_house_load <house.canvas> [--save=<house.canvas>] [--run=<seconds>]\n");
        return 2;
    }
    const auto start = std::chrono::steady_clock::now();
    auto* top = nodus_headless_create();
    if (!top || !nodus_headless_load_file(top, argv[1])) { std::fprintf(stderr, "house load: cannot load %s\n", argv[1]); return 1; }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    Count c;
    walk(top, c);
    std::printf("house load: %.1f s; %d canvases, %d tables, %d rows, %d plugin rows of %zu tools, %d wires\n", seconds,
                c.canvases, c.tables, c.rows, c.plugin_rows, c.plugins.size(), nodus_headless_wire_count(top));
    // HOUSE_RUN_PORTS=<place>: the canvas a canvas row there holds, its ports in the row's order (its row port numbers:
    // hooks and the ring ports have none), and the wires that end on that row.
    if (const char* place = std::getenv("HOUSE_RUN_PORTS"); place && *place) {
        NodusHeadlessGraph* canvas = nullptr;
        const int32_t table = nodus_headless_find_place(top, place, &canvas);
        NodusHeadlessGraph* inner = table >= 0 ? nodus_headless_row_canvas(canvas, table, 0) : nullptr;
        if (!inner) std::printf("house run: ports of %s: no canvas row there\n", place);
        for (int32_t i = 0, row_port = 0; inner && i < nodus_headless_canvas_port_count(inner); ++i) {
            char name[128] = {};
            int32_t direction = 0, contact = 0, up = 0;
            if (!nodus_headless_canvas_port_at(inner, i, name, sizeof(name), &direction, &contact, &up)) continue;
            const bool none = direction == 2 || std::string(name) == "ring_in" || std::string(name) == "ring_out";
            std::printf("house run: port %2d %-24s direction %d  row port %s\n", i, name, direction,
                        none ? "-" : std::to_string(row_port++).c_str());
        }
        for (int32_t w = 0; table >= 0 && w < nodus_headless_wire_count(top); ++w) {
            NodusHeadlessGraph *from = nullptr, *to = nullptr;
            int32_t fm = -1, fc = -1, tm = -1, tc = -1;
            if (!nodus_headless_wire_ends(top, w, &from, &fm, &fc, &to, &tm, &tc)) continue;
            if ((from == canvas && fm == table) || (to == canvas && tm == table))
                std::printf("house run: wire %d  %s contact %d  plugged %d\n", w, from == canvas && fm == table ? "out of" : "into",
                            from == canvas && fm == table ? fc : tc, nodus_headless_wire_plugged(top, w));
        }
    }
    // HOUSE_RUN_UNPLUG=<place>:<contact>: unplug every wire that ends at that contact before the run (a cable pulled, to
    // test whether what it carries is what stops a machine).
    if (const char* pull = std::getenv("HOUSE_RUN_UNPLUG"); pull && *pull) {
        const std::string text = pull;
        const auto colon = text.rfind(':');
        NodusHeadlessGraph* canvas = nullptr;
        const int32_t table = colon == std::string::npos ? -1 : nodus_headless_find_place(top, text.substr(0, colon).c_str(), &canvas);
        const int32_t contact = colon == std::string::npos ? -1 : std::atoi(text.c_str() + colon + 1);
        for (int32_t w = 0; table >= 0 && w < nodus_headless_wire_count(top); ++w) {
            NodusHeadlessGraph *from = nullptr, *to = nullptr;
            int32_t fm = -1, fc = -1, tm = -1, tc = -1;
            if (!nodus_headless_wire_ends(top, w, &from, &fm, &fc, &to, &tm, &tc)) continue;
            if (to == canvas && tm == table && tc == contact)
                std::printf("house run: unplugged wire %d into %s: %d\n", w, pull, nodus_headless_set_wire_plugged(top, w, 0));
        }
    }
    // The shell contract's ports, wherever the tree declares them (the shell finds them the same way).
    // shell.input and shell.display are what makes it a game the shell can play; the others are optional.
    int missing = 0;
    for (const char* port : {nodus_shell_input, nodus_shell_display_info, nodus_shell_display, nodus_shell_clock,
                             nodus_shell_gpu, nodus_shell_timing, nodus_shell_audio}) {
        const bool declared = nodus::shell::find_port(top, port) != nullptr;
        std::printf("house load: %-18s %s\n", port, declared ? "declared" : "not declared");
        if (!declared && (port == nodus_shell_input || port == nodus_shell_display)) ++missing;
    }
    if (run_seconds > 0.0 && !missing) {
        auto* input = nodus::shell::find_port(top, nodus_shell_input);
        auto* info = nodus::shell::find_port(top, nodus_shell_display_info);
        auto* display = nodus::shell::find_port(top, nodus_shell_display);
        auto* clock = nodus::shell::find_port(top, nodus_shell_clock);
        auto* gpu = nodus::shell::find_port(top, nodus_shell_gpu);
        // The Phong board's work report (issued, generation, finished, failures, last status), as raw words.
        auto* phong_state = nodus::shell::find_port(top, "phong_work_state");
        std::uint64_t phong_words[5]{};
        std::vector<std::pair<NodusHeadlessGraph*, std::string>> faults;
        fault_ports(top, faults);
        std::map<std::string, std::string> said;
        std::printf("house run: %zu fault ports\n", faults.size());
        time_tables(top);
        if (!nodus_headless_run_start(top, 60.0)) { std::fprintf(stderr, "house run: the graph would not start its clock\n"); return 1; }
        const auto began = std::chrono::steady_clock::now();
        const auto since = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count(); };
        bool gpu_sent = !gpu;
        std::uint64_t frames = 0, odd = 0;
        double first = -1.0, last = -1.0;
        std::uint64_t width = 0, height = 0;
        double next_report = 1.0;
        std::uint64_t frames_at_report = 0;
        while (since() < run_seconds) {
            // HOUSE_RUN_WALK=0: stand still the whole run.
            const char* walk_env = std::getenv("HOUSE_RUN_WALK");
            const bool walking = !(walk_env && walk_env[0] == '0') && since() > run_seconds / 2;
            if (input) {
                NodusShellInput record{};
                if (walking) record.keys[26 >> 6] |= std::uint64_t(1) << (26 & 63);   // W (USB HID 26)
                record.mouse_captured = walking ? 1.0 : 0.0;
                nodus_headless_canvas_port_publish(input, nodus_shell_input, &record, sizeof(record));
            }
            if (info) {
                const NodusShellDisplayInfo window{1280, 720, 1, 1, 60.0};
                nodus_headless_canvas_port_publish(info, nodus_shell_display_info, &window, sizeof(window));
            }
            if (clock) {
                NodusShellClock now{};
                now.unix_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count();
                now.monotonic_ns = std::uint64_t(since() * 1e9);
                nodus_headless_canvas_port_publish(clock, nodus_shell_clock, &now, sizeof(now));
            }
            if (!gpu_sent) {
                NodusShellGpu adapter{};
                std::snprintf(adapter.adapter, sizeof(adapter.adapter), "house run");
                gpu_sent = nodus_headless_canvas_port_publish(gpu, nodus_shell_gpu, &adapter, sizeof(adapter)) != 0;
            }
            read_faults(faults, said);
            if (phong_state) {
                std::uint8_t record[512];
                std::size_t got = 0;
                while (nodus_headless_canvas_port_consume(phong_state, "phong_work_state", record, sizeof(record), &got))
                    if (got >= sizeof(phong_words)) std::memcpy(phong_words, record, sizeof(phong_words));
            }
            std::uint64_t handle = 0;
            std::size_t written = 0;
            while (nodus_headless_canvas_port_consume(display, nodus_shell_display, &handle, sizeof(handle), &written)) {
                if (written != sizeof(handle) || !handle) { ++odd; continue; }
                NodusTensorDesc desc{};
                if (nodus_tensor_describe(handle, &desc) == NODUS_OK && desc.rank == 3) {
                    height = desc.shape[0]; width = desc.shape[1];
                    // HOUSE_RUN_SAVE=<file.ppm>: the newest frame, written as a PPM (rows top first, RGB).
                    if (const char* save = std::getenv("HOUSE_RUN_SAVE"); save && *save && desc.dtype == NODUS_DTYPE_U8) {
                        const std::size_t channels = desc.shape[2];
                        std::vector<std::uint8_t> px(desc.total_bytes);
                        if (channels >= 3 && nodus_tensor_read(handle, 0, px.data(), px.size()) == std::int64_t(px.size())) {
                            // The newest frame at the path, and the first one beside it (<path>.first.ppm).
                            const std::string first_path = std::string(save) + ".first.ppm";
                            for (const char* path : {save, frames == 0 ? first_path.c_str() : nullptr})
                                if (path)
                                    if (FILE* out = std::fopen(path, "wb")) {
                                        std::fprintf(out, "P6\n%llu %llu\n255\n", (unsigned long long)width, (unsigned long long)height);
                                        for (std::size_t i = 0; i < std::size_t(width * height); ++i) std::fwrite(&px[i * channels], 1, 3, out);
                                        std::fclose(out);
                                    }
                        }
                    }
                }
                else ++odd;
                nodus_tensor_destroy(handle);
                ++frames;
                last = since();
                if (first < 0) first = last;
            }
            if (since() >= next_report) {
                std::printf("house run: %4.1f s  %llu frames (+%llu)%s  phong issued %llu finished %llu failures %llu status %llu\n",
                            since(), (unsigned long long)frames, (unsigned long long)(frames - frames_at_report),
                            walking ? "  holding W" : "", (unsigned long long)phong_words[0],
                            (unsigned long long)phong_words[2], (unsigned long long)phong_words[3],
                            (unsigned long long)phong_words[4]);
                std::fflush(stdout);
                frames_at_report = frames;
                next_report += 1.0;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
        nodus_headless_run_stop(top);
        backlog(top);
        table_runs(top);
        report_modes(top);
        if (const char* graph = std::getenv("HOUSE_RUN_GRAPH"); graph && *graph) {
            house_load::GraphDump dump;
            std::printf("house run: graph %s %s\n", graph, dump.write(top, since(), graph) ? "written" : "NOT written");
        }
        wires(top);
        NodusHeadlessStepCensus census{};
        nodus_headless_step_census(&census);
        std::printf("house run: %.1f s, %llu frames on shell.display (%llux%llu), first at %.2f s, last at %.2f s, %llu not "
                    "a frame; steps by content %llu\n", run_seconds, (unsigned long long)frames, (unsigned long long)width,
                    (unsigned long long)height, first, last, (unsigned long long)odd, (unsigned long long)census.in_rows);
        if (!frames) std::fprintf(stderr, "house run: no frame reached shell.display\n");
        return frames ? 0 : 1;
    }
    if (!save_to.empty()) {
        const auto saving = std::chrono::steady_clock::now();
        if (!nodus_headless_save_file(top, save_to.c_str())) { std::fprintf(stderr, "house load: cannot save %s\n", save_to.c_str()); return 1; }
        std::printf("house load: saved %s in %.1f s\n", save_to.c_str(),
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - saving).count());
    }
    if (missing) std::fprintf(stderr, "house load: the house declares no %s\n", "shell.input or shell.display");
    return missing ? 1 : 0;
}
