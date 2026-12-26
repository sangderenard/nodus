// Build one row from its source, in a process of its own, and record it as a version of that row (plugin_versions.h).
// A running graph takes the library it prints with canvas_hook.h ReplaceRows. Nothing here runs a graph.
//
//   nodus_row_build <source.cpp> [--note=<text>]     build and record; prints "row <id>", "library <file>", "version <commit>"
//   nodus_row_build <source.cpp> --repo=<folder>     against that folder's include/ instead of this build's checkout: a row
//                                                    that came from another instance with its own files (row_worker.cpp)
//   nodus_row_build <source.cpp> --fits              a fused row (include/fused_rows.h) whose rows' sources do not all go
//                                                    together: those that do not are listed to be called as built, "as built
//                                                    <how many>" is printed, and its source is to be written again
//   nodus_row_build <source.cpp> --quiet             at a lower priority than what runs beside it
//   nodus_row_build <source.cpp> --sources           the files the row is made from, the main one first
//   nodus_row_build <source.cpp> --adopt=<library>   begin the history of a row built before rows were recorded: its source
//                                                    as found, which may be newer than that library
//
// A Python row is compiled ahead of the lay from its descriptor (python_row.cpp); the lay takes what is kept, or the Python:
//
//   nodus_row_build <row>.pyabi [--turing=<folder>] [--python=<file>] [--limit=<seconds a try>] [--again] [--bytes=<port>:<n>]
//                                                    compiled whole, or with call-outs to Python, or left Python; prints what
//                                                    each try came to, "row <id>" and "result native|call-outs|stays Python".
//                                                    Its own modules are found beside its source and on PYTHONPATH.
//                                                    A bytes port is given all lengths, or the one --bytes says it takes
#include "nodus_headless_abi.h"
#include "python_row.h"
#include "fuse_source.h"
#include "plugin_versions.h"
#include "tool_registry.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <regex>
#include <string>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace {
// Everything it starts is as quiet: the graph whose row this is goes on running beside it.
void run_quietly() {
#ifdef _WIN32
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
#else
    (void)!nice(10);
#endif
}
// The rows of a fused source whose own source does not go with the others': those the compiler's errors are in, or that
// take in the file they are in.
std::vector<std::string> rows_at_fault(const std::string& said, const std::string& fused, const std::filesystem::path& repo) {
    static const std::regex msvc("([^\\s\"'][^\"'\\n]*?\\.(?:cpp|h|inl))\\(\\d+(?:,\\d+)?\\)\\s*:\\s*(?:fatal )?error"), gnu("([^\\s\"'][^\"'\\n]*?\\.(?:cpp|h|inl)):\\d+:\\d+:\\s*(?:fatal )?error");
    std::set<std::string> files, rows;
    const std::string tools = "module_library/source/tools/";
    for (const auto* form : {&msvc, &gnu})
        for (std::sregex_iterator m(said.begin(), said.end(), *form), end; m != end; ++m) {
            std::string f = (*m)[1].str();
            std::replace(f.begin(), f.end(), '\\', '/');
            if (const auto at = f.find(tools); at != std::string::npos) files.insert(f.substr(at));
        }
    std::istringstream in(fused);
    for (std::string l; std::getline(in, l);) {
        if (l.rfind("// ---- " + tools, 0) != 0) continue;
        const std::string row = l.substr(8);
        if (files.count(row)) { rows.insert(row); continue; }
        const std::string text = nodus::plugin_versions::text_of(repo / row);
        for (const auto& f : files) if (text.find("\"" + f.substr(tools.size()) + "\"") != std::string::npos) rows.insert(row);
    }
    return {rows.begin(), rows.end()};
}
}  // namespace

int main(int argc, char** argv) {
    namespace fs = std::filesystem;
    namespace versions = nodus::plugin_versions;
    std::string source, note, adopt, compare, root = NODUS_REPO_ROOT, turing = NODUS_TURING_ROOT, python = NODUS_PYTHON;
    PythonRowBuild from_python;
    bool list = false, fits = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a.rfind("--note=", 0) == 0) note = a.substr(7);
        else if (a.rfind("--adopt=", 0) == 0) adopt = a.substr(8);
        else if (a.rfind("--repo=", 0) == 0) root = a.substr(7);
        else if (a == "--sources") list = true;
        else if (a == "--fits") fits = true;
        else if (a == "--quiet") run_quietly();
        else if (a.rfind("--turing=", 0) == 0) turing = a.substr(9);
        else if (a.rfind("--python=", 0) == 0) python = a.substr(9);
        else if (a.rfind("--limit=", 0) == 0) from_python.limit = std::atoi(a.c_str() + 8);
        else if (a.rfind("--compare=", 0) == 0) compare = a.substr(10);     // python_row.cpp's own second process
        else if (a == "--again") from_python.again = true;
        else if (const auto of = a.rfind(':'); a.rfind("--bytes=", 0) == 0 && of != std::string::npos) from_python.sizes[a.substr(8, of - 8)] = std::strtoull(a.c_str() + of + 1, nullptr, 10);
        else source = a;
    }
    std::error_code e;
    if (source.empty() || !fs::is_regular_file(source, e)) {
        std::fprintf(stderr, "nodus_row_build <source.cpp> [--note=<text>] [--sources] [--adopt=<library>]\nnodus_row_build <row>.pyabi [--turing=<folder>] [--limit=<seconds>] [--again]\n");
        return 2;
    }
    const fs::path main = fs::absolute(source).lexically_normal(), repo = fs::absolute(root).lexically_normal();
    if (main.extension() == ".pyabi" || main.extension() == ".pyrow") {
        if (!compare.empty()) return compare_python_row(main, fs::absolute(compare), repo, from_python.sizes);
        from_python.descriptor = main; from_python.repo = repo; from_python.python = python;
        from_python.turing = fs::absolute(turing).lexically_normal();
        from_python.program = fs::absolute(argv[0]);
        return build_python_row(from_python);
    }
    if (list) {
        for (const auto& f : versions::sources_of(main, repo)) std::printf("%s\n", f.generic_string().c_str());
        return 0;
    }
    if (fits) {
        std::string said, command = "\"" + fs::absolute(argv[0]).string() + "\" \"" + main.string() + "\" \"--repo=" + repo.string() + "\" \"--note=" + note + "\" 2>&1";
        const bool good = versions::run(command, &said);
        std::erase(said, '\r');                             // printed again as text
        std::printf("%s\n", said.c_str());
        if (good) return 0;
        const auto rows = rows_at_fault(said, versions::text_of(main), repo);
        if (rows.empty()) return 1;
        const fs::path list_file = repo / "module_library" / "source" / "fused" / "as_built.txt";
        std::map<std::string, std::string> kept;
        std::istringstream in(versions::text_of(list_file));
        for (std::string hash, path; in >> hash >> std::ws && std::getline(in, path);) { while (!path.empty() && path.back() == '\r') path.pop_back(); kept[path] = hash; }
        for (const auto& r : rows) kept[r] = nodus::fused::text_hash(versions::text_of(repo / r));
        std::ofstream out(list_file, std::ios::binary);
        for (const auto& [path, hash] : kept) out << hash << " " << path << "\n";
        std::printf("as built %zu\n", rows.size());
        return 3;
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
