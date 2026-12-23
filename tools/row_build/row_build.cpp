// Build one row from its source, in a process of its own, and record it as a version of that row (plugin_versions.h).
// A running graph takes the library it prints with canvas_hook.h ReplaceRows. Nothing here runs a graph.
//
//   nodus_row_build <source.cpp> [--note=<text>]     build and record; prints "row <id>", "library <file>", "version <commit>"
//   nodus_row_build <source.cpp> --repo=<folder>     against that folder's include/ instead of this build's checkout: a row
//                                                    that came from another instance with its own files (row_worker.cpp)
//   nodus_row_build <source.cpp> --sources           the files the row is made from, the main one first
//   nodus_row_build <source.cpp> --adopt=<library>   begin the history of a row built before rows were recorded: its source
//                                                    as found, which may be newer than that library
#include "nodus_headless_abi.h"
#include "plugin_versions.h"
#include "tool_registry.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>

int main(int argc, char** argv) {
    namespace fs = std::filesystem;
    namespace versions = nodus::plugin_versions;
    std::string source, note, adopt, root = NODUS_REPO_ROOT;
    bool list = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a.rfind("--note=", 0) == 0) note = a.substr(7);
        else if (a.rfind("--adopt=", 0) == 0) adopt = a.substr(8);
        else if (a.rfind("--repo=", 0) == 0) root = a.substr(7);
        else if (a == "--sources") list = true;
        else source = a;
    }
    std::error_code e;
    if (source.empty() || !fs::is_regular_file(source, e)) {
        std::fprintf(stderr, "nodus_row_build <source.cpp> [--note=<text>] [--sources] [--adopt=<library>]\n");
        return 2;
    }
    const fs::path main = fs::absolute(source).lexically_normal(), repo = fs::absolute(root).lexically_normal();
    if (list) {
        for (const auto& f : versions::sources_of(main, repo)) std::printf("%s\n", f.generic_string().c_str());
        return 0;
    }
    if (!adopt.empty()) {
        std::string version = versions::version_of(adopt), why;
        if (version.empty()) {
            const auto files = versions::sources_of(main, repo);
            const auto built = fs::last_write_time(adopt, e);
            const bool newer = std::any_of(files.begin(), files.end(), [&](const fs::path& f) { return fs::last_write_time(f, e) > built; });
            version = versions::record_library(repo, files, adopt, newer ? "found running; some of this source is newer than the library" : "found running", why);
        }
        if (version.empty()) { std::fprintf(stderr, "%s\n", why.c_str()); return 1; }
        std::printf("version %s\n", version.c_str());
        return 0;
    }
#ifdef _WIN32
    if (!note.empty()) _putenv_s("NODUS_ROW_NOTE", note.c_str());
#else
    if (!note.empty()) setenv("NODUS_ROW_NOTE", note.c_str(), 1);
#endif
    char id[1024] = {};
    if (!nodus_headless_build_plugin_source(main.string().c_str(), repo.string().c_str(), (repo / "module_library").string().c_str(), id, sizeof(id))) return 1;
    const auto* row = tool_registry_global().find(id);
    if (!row) return 1;
    const std::string name = id;
    std::printf("row %s\nlibrary %s\nversion %s\n", name.substr(0, name.rfind("_ver_")).c_str(),
                fs::path(row->library_path).generic_string().c_str(), versions::version_of(row->library_path).c_str());
    return 0;
}
