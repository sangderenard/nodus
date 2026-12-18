// house_rows_test: every house row in Nodus's catalogue (module_library/source/tools/<name>.cpp, its code in
// tools/house/) builds, is made with no arguments in a table, and its saved settings load back into a fresh row as
// they were -- what a canvas save and load does with it.
//   house_rows_test <work folder> <row name>...
#include "headless_rows.h"
#include "nodus_headless_abi.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;

int main(int argc, char** argv) {
    if (argc < 3) { std::printf("usage: house_rows_test <work folder> <row name>...\n"); return 2; }
    const fs::path lib = fs::path(argv[1]) /
        ("house_rows_" + std::to_string(std::chrono::system_clock::now().time_since_epoch().count() / 1000000)) /
        "module_library";
    int failures = 0;
    for (int a = 2; a < argc; ++a) {
        const std::string name = argv[a];
        const std::string id = headless_rows::build_named(name.c_str(), lib);
        if (id.empty()) { std::printf("FAIL %s did not build\n", name.c_str()); ++failures; continue; }
        NodusHeadlessGraph* g = nodus_headless_create();
        GP_CanvasModuleDesc desc{};
        desc.w = 420; desc.h = 320;
        std::snprintf(desc.label, sizeof(desc.label), "%s", name.c_str());
        const int t = nodus_headless_add_module(g, &desc);
        const GP_CanvasModuleRowDesc rows[2] = {{1, 0, 0, 1, id.c_str()}, {1, 0, 0, 1, id.c_str()}};
        if (t < 0 || !nodus_headless_set_module_rows(g, t, rows, 2) || !nodus_headless_set_module_stack_contract(g, t, 1)) {
            std::printf("FAIL %s: no table holds it\n", name.c_str());
            ++failures;
            nodus_headless_destroy(g);
            continue;
        }
        std::vector<uint8_t> saved(1u << 22), again(1u << 22);
        size_t n = 0, m = 0;
        const bool got = nodus_headless_get_row_state(g, t, 0, saved.data(), saved.size(), &n) != 0;
        const bool set = got && nodus_headless_set_row_state(g, t, 1, saved.data(), n) != 0;
        const bool back = set && nodus_headless_get_row_state(g, t, 1, again.data(), again.size(), &m) != 0;
        const bool same = back && n == m && std::equal(saved.begin(), saved.begin() + n, again.begin());
        // A few ticks with nothing on its ports: a row must take an empty turn.
        for (int k = 0; k < 3; ++k) nodus_headless_step(g, 1.0 / 60.0);
        const bool ok = got && set && same && n > 0;
        if (!ok) ++failures;
        std::printf("%s %s: settings %zu bytes%s\n", ok ? "ok  " : "FAIL", name.c_str(), n,
                    !got ? " (none saved)" : !set ? " (refused on load)" : !same ? " (came back different)" : "");
        nodus_headless_destroy(g);
    }
    std::printf("%d failures\n", failures);
    return failures ? 1 : 0;
}
