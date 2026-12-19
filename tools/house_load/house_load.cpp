// Load a saved house canvas in a fresh process, as the shell does, and walk it: every canvas a canvas row holds, its
// tables, rows and plugin rows. Rows whose tool the load could not make are reported by the load itself (stderr
// "no registered tool"). Usage: nodus_house_load <house.canvas> [--save=<house.canvas>]
// --save writes the loaded house to another file (the current canvas format), for a house saved by an older Nodus.
#include "nodus_headless_abi.h"
#include "nodus_shell_contract.h"

#include <chrono>
#include <cstdio>
#include <map>
#include <string>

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
}  // namespace

int main(int argc, char** argv) {
    std::string save_to;
    if (argc == 3 && std::string(argv[2]).rfind("--save=", 0) == 0) save_to = argv[2] + 7;
    else if (argc != 2) { std::fprintf(stderr, "usage: nodus_house_load <house.canvas> [--save=<house.canvas>]\n"); return 2; }
    const auto start = std::chrono::steady_clock::now();
    auto* top = nodus_headless_create();
    if (!top || !nodus_headless_load_file(top, argv[1])) { std::fprintf(stderr, "house load: cannot load %s\n", argv[1]); return 1; }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    Count c;
    walk(top, c);
    std::printf("house load: %.1f s; %d canvases, %d tables, %d rows, %d plugin rows of %zu tools, %d wires\n", seconds,
                c.canvases, c.tables, c.rows, c.plugin_rows, c.plugins.size(), nodus_headless_wire_count(top));
    // The shell contract's ports, wherever the tree declares them (the shell finds them the same way).
    // shell.input and shell.display are what makes it a game the shell can play; the others are optional.
    int missing = 0;
    for (const char* port : {nodus_shell_input, nodus_shell_display_info, nodus_shell_display, nodus_shell_clock,
                             nodus_shell_gpu, nodus_shell_timing, nodus_shell_audio}) {
        const bool declared = nodus::shell::find_port(top, port) != nullptr;
        std::printf("house load: %-18s %s\n", port, declared ? "declared" : "not declared");
        if (!declared && (port == nodus_shell_input || port == nodus_shell_display)) ++missing;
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
