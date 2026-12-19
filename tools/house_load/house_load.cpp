// Load a saved house canvas in a fresh process, as the shell does, and walk it: every canvas a canvas row holds, its
// tables, rows and plugin rows. Rows whose tool the load could not make are reported by the load itself (stderr
// "no registered tool"). Usage: nodus_house_load <house.canvas>
#include "nodus_headless_abi.h"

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
    if (argc != 2) { std::fprintf(stderr, "usage: nodus_house_load <house.canvas>\n"); return 2; }
    const auto start = std::chrono::steady_clock::now();
    auto* top = nodus_headless_create();
    if (!top || !nodus_headless_load_file(top, argv[1])) { std::fprintf(stderr, "house load: cannot load %s\n", argv[1]); return 1; }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    Count c;
    walk(top, c);
    std::printf("house load: %.1f s; %d canvases, %d tables, %d rows, %d plugin rows of %zu tools, %d wires\n", seconds,
                c.canvases, c.tables, c.rows, c.plugin_rows, c.plugins.size(), nodus_headless_wire_count(top));
    return 0;
}
