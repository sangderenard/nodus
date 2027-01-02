#include "plugin_manager.h"
#include "plugin_versions.h"
#include <iostream>
#include "plugin_loader.h"
#include "tool_registry.h"
#include "module_library.h"

#include <string>
#include <vector>
#include <sstream>
#include <cstring>
#include <algorithm>
#include <fstream>
#include <filesystem>
#include <chrono>
#include <ctime>
#include <cstdlib>
#include <cctype>
#include <thread>
#include <atomic>
#include <set>
#include <unordered_map>
#include <mutex>
#include <regex>
#include <ctime>
#include <filesystem>

// ---------------------------------------------------------------------------
// Platform region: every OS call in this file lives here.
// ---------------------------------------------------------------------------
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace plugin_mgr_platform {
inline void local_time(const std::time_t& t, std::tm& out) { localtime_s(&out, &t); }

inline std::string shared_library_extension() { return ".dll"; }
inline unsigned long process_id() { return GetCurrentProcessId(); }

// If this process has nodus_tensor_core loaded, point `dir` at the folder it was loaded from (when that folder
// also holds its import library).
inline void adopt_loaded_core_dir(std::filesystem::path& dir) {
    HMODULE core = GetModuleHandleA("nodus_tensor_core.dll");
    wchar_t core_path[MAX_PATH] = {};
    if (core && GetModuleFileNameW(core, core_path, MAX_PATH) > 0) {
        const std::filesystem::path loaded_dir = std::filesystem::path(core_path).parent_path();
        if (std::filesystem::exists(loaded_dir / "nodus_tensor_core.lib")) dir = loaded_dir;
    }
}
}  // namespace plugin_mgr_platform
#else
#include <dlfcn.h>
#include <limits.h>
#include <unistd.h>

namespace plugin_mgr_platform {
inline void local_time(const std::time_t& t, std::tm& out) { localtime_r(&t, &out); }
inline unsigned long process_id() { return static_cast<unsigned long>(getpid()); }

inline std::string shared_library_extension() {
#if defined(__APPLE__)
    return ".dylib";
#else
    return ".so";
#endif
}

// If this process has libnodus_tensor_core loaded, point `dir` at the folder it was loaded from (when that folder
// also holds the library to link against).
inline void adopt_loaded_core_dir(std::filesystem::path& dir) {
#if defined(__APPLE__)
    const char* soname = "libnodus_tensor_core.dylib";
#else
    const char* soname = "libnodus_tensor_core.so";
#endif
    void* core = dlopen(soname, RTLD_NOW | RTLD_NOLOAD);
    if (!core) return;
#if !defined(__APPLE__)
    char origin[PATH_MAX] = {};
    if (dlinfo(core, RTLD_DI_ORIGIN, origin) == 0 && origin[0] != 0) {
        const std::filesystem::path loaded_dir(origin);
        if (std::filesystem::exists(loaded_dir / soname)) dir = loaded_dir;
    }
#endif
    dlclose(core);
}
}  // namespace plugin_mgr_platform
#endif
// ---------------------------------------------------------------------------

static PluginLoader g_plugin_loader;

int gp_plugin_load_from_path(const char* path, char* out_id, int out_id_capacity) {
    if (!path || !out_id || out_id_capacity <= 0) return 0;
    std::string id = g_plugin_loader.load_module(path);
    if (id.empty()) return 0;
    // copy id into out buffer
    int copy_len = static_cast<int>(std::min<size_t>(id.size(), static_cast<size_t>(out_id_capacity - 1)));
    std::memcpy(out_id, id.c_str(), static_cast<size_t>(copy_len));
    out_id[copy_len] = '\0';
    return 1;
}

int gp_plugin_load_from_path_with_host(const char* path, void* host, char* out_id, int out_id_capacity) {
    if (!path || !out_id || out_id_capacity <= 0) return 0;
    std::string id = g_plugin_loader.load_module(path, host);
    if (id.empty()) return 0;
    int copy_len = static_cast<int>(std::min<size_t>(id.size(), static_cast<size_t>(out_id_capacity - 1)));
    std::memcpy(out_id, id.c_str(), static_cast<size_t>(copy_len));
    out_id[copy_len] = '\0';
    return 1;
}

int gp_plugin_library_path(const char* id, char* out, int out_capacity) {
    if (!id) return 0;
    const std::string path = g_plugin_loader.path_of(id);
    if (path.empty()) return 0;
    if (out && out_capacity > 0) std::snprintf(out, static_cast<size_t>(out_capacity), "%s", path.c_str());
    return static_cast<int>(path.size());
}

int gp_plugin_unload(const char* id) {
    if (!id) return 0;
    return g_plugin_loader.unload_module(id) ? 1 : 0;
}

int gp_plugin_list_ids(char* out_buf, int out_buf_capacity) {
    auto ids = g_plugin_loader.loaded_modules();
    std::ostringstream ss;
    for (size_t i = 0; i < ids.size(); ++i) {
        if (i) ss << ',';
        ss << ids[i];
    }
    std::string s = ss.str();
    if (out_buf && out_buf_capacity > 0) {
        int copy_len = static_cast<int>(std::min<size_t>(s.size(), static_cast<size_t>(out_buf_capacity - 1)));
        std::memcpy(out_buf, s.c_str(), static_cast<size_t>(copy_len));
        out_buf[copy_len] = '\0';
    }
    return static_cast<int>(ids.size());
}

static std::string timestamp_string() {
    using namespace std::chrono;
    auto now = system_clock::now();
    std::time_t t = system_clock::to_time_t(now);
    char buf[64];
    std::tm tm;
    plugin_mgr_platform::local_time(t, tm);
    std::strftime(buf, sizeof(buf), "%Y%m%d_%H%M%S", &tm);
    return std::string(buf);
}

static std::string normalize_source_path_for_registry(const std::string& path) {
    if (path.empty()) return {};
    namespace fs = std::filesystem;
    try {
        fs::path p(path);
        if (!p.is_absolute()) return p.generic_string();
        fs::path root = fs::absolute(fs::path(gp_module_library_default_root()));
        fs::path abs_p = fs::absolute(p);
        std::error_code ec;
        fs::path rel = fs::relative(abs_p, root, ec);
        if (!ec) {
            std::string rel_str = rel.generic_string();
            if (!rel_str.empty() && rel_str.rfind("..", 0) != 0) {
                return rel_str;
            }
        }
        return abs_p.generic_string();
    } catch (...) {
        return path;
    }
}

int gp_plugin_build_and_load(const char* build_dir,
                             const char* target,
                             const char* built_relpath,
                             const char* dest_dir,
                             char* out_id,
                             int out_id_capacity) {
    // delegate to host-aware variant with null host
    return gp_plugin_build_and_load_with_host(build_dir, target, built_relpath, dest_dir, nullptr, out_id, out_id_capacity);
}

int gp_plugin_build_and_load_with_host(const char* build_dir,
                                       const char* target,
                                       const char* built_relpath,
                                       const char* dest_dir,
                                       void* host,
                                       char* out_id,
                                       int out_id_capacity) {
    if (!build_dir || !target || !built_relpath || !out_id || out_id_capacity <= 0) return 0;
    namespace fs = std::filesystem;

    std::string builddir = build_dir;
    std::string tgt = target;
    std::string rel = built_relpath;
    std::string dest = dest_dir ? dest_dir : ".";

    std::string cmd = "cmake --build \"" + builddir + "\" --config Release --target \"" + tgt + "\"";
    int rc = std::system(cmd.c_str());
    if (rc != 0) return 0;

    fs::path built = fs::path(builddir) / fs::path(rel);
    if (!fs::exists(built)) return 0;

    try {
        fs::create_directories(dest);
        // Preserve the built library filename (module_name includes the version tag from the generated source)
        fs::path destpath = fs::path(dest) / built.filename();
        fs::copy_file(built, destpath, fs::copy_options::overwrite_existing);
        std::string id = g_plugin_loader.load_module(destpath.string(), host);
        if (id.empty()) return 0;
        int copy_len = static_cast<int>(std::min<size_t>(id.size(), static_cast<size_t>(out_id_capacity - 1)));
        std::memcpy(out_id, id.c_str(), static_cast<size_t>(copy_len));
        out_id[copy_len] = '\0';
        return 1;
    } catch (...) {
        return 0;
    }
}

// The objects of a static library, by name: what a row that took one of them in was made from. A member's hash leaves out the
// time it was compiled at, so an object made again from the same text is the same object.
static std::string member_hash(const std::string& archive_path, const std::string& member) {
    struct Archive { std::int64_t stamp = 0; std::unordered_map<std::string, std::string> members; };
    static std::mutex lock;
    static std::unordered_map<std::string, Archive> known;
    std::lock_guard<std::mutex> held(lock);
    std::error_code e;
    const auto t = std::filesystem::last_write_time(archive_path, e);
    if (e) return "-";
    auto& a = known[archive_path];
    if (const auto stamp = static_cast<std::int64_t>(t.time_since_epoch().count()); a.stamp != stamp || a.members.empty()) {
        a = {stamp, {}};
        std::ifstream in(archive_path, std::ios::binary);
        const std::string all{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        std::string longer;                                                  // the member that holds the long names
        for (std::size_t at = 8; at + 60 <= all.size();) {
            const std::size_t size = std::strtoull(all.substr(at + 48, 10).c_str(), nullptr, 10), from = at + 60;
            std::string name = all.substr(at, 16);
            if (from + size > all.size()) break;
            if (name.rfind("//", 0) == 0) longer = all.substr(from, size);
            else {
                if (name[0] == '/' && std::isdigit(static_cast<unsigned char>(name[1]))) {
                    const std::size_t where = std::strtoull(name.c_str() + 1, nullptr, 10);
                    name = where < longer.size() ? longer.substr(where, longer.find_first_of(std::string("\0\n", 2), where) - where) : std::string();
                } else name = name.substr(0, name.find('/'));
                if (const auto slash = name.find_last_of("/\\"); slash != std::string::npos) name = name.substr(slash + 1);
                // COFF: the time stands at 4, and at 8 in the form with many sections.
                const bool big = size > 12 && all.compare(from, 4, std::string("\0\0\xff\xff", 4)) == 0;
                std::uint64_t h = 1469598103934665603ull;
                for (std::size_t k = 0; k < size; ++k) {
                    if (const std::size_t time = big ? 8 : 4; k >= time && k < time + 4) continue;
                    h ^= static_cast<unsigned char>(all[from + k]); h *= 1099511628211ull;
                }
                if (!name.empty()) a.members[name] += std::to_string(h) + ' ';
            }
            at = from + size + (size & 1);
        }
    }
    const auto found = a.members.find(member);
    return found == a.members.end() ? "-" : found->second;
}

// A row before it is built: what it is made of, and the file its build is kept under.
struct RowPlan {
    std::string name, target;                        // its target's text in a CMakeLists
    std::vector<std::string> libs;
    std::filesystem::path source, repo, cached, uses;
    std::vector<std::filesystem::path> sources;
    bool built() const { std::error_code e; return !cached.empty() && std::filesystem::is_regular_file(cached, e); }
    std::filesystem::path keyed(const std::filesystem::path& folder) const { return folder / cached.filename(); }
    std::filesystem::path read_files() const { return std::filesystem::path(cached.string() + ".read.json"); }
    // Its key with what it took from the static library, once that is known (`uses`, written by its build).
    void settle();
    std::string base;
};
static std::string row_key(const std::string& all) {
    std::uint64_t key = 1469598103934665603ull;
    for (const char c : all) { key ^= static_cast<unsigned char>(c); key *= 1099511628211ull; }
    char hex[32];
    std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(key));
    return hex;
}
void RowPlan::settle() {
    std::string all = base;
#if defined(_WIN32)
    std::ifstream in(uses);
    if (!in) return;
    for (std::string archive, member; std::getline(in, archive, '|') && std::getline(in, member);) {
        for (const auto& l : libs)
            if (std::filesystem::path(l).stem().string() == archive) all += member + ' ' + member_hash(l, member) + '\n';
    }
#endif
    cached = uses.parent_path() / (name + "-" + row_key(all) + plugin_mgr_platform::shared_library_extension());
}

// Records a build of the row, with everything it read, as its next version, and leaves the mark beside `library`.
static void record_row(RowPlan& row, const std::filesystem::path& library) {
    std::error_code ec;
    if (std::filesystem::is_regular_file(row.read_files(), ec))
        for (auto& f : nodus::plugin_versions::unlisted(row.read_files(), row.repo, row.sources)) {
            std::cerr << ("row build: " + row.name + " also reads " + f.generic_string() + "\n");
            row.sources.push_back(std::move(f));
        }
    std::string why;
    const char* said = std::getenv("NODUS_ROW_NOTE");
    if (nodus::plugin_versions::record_library(row.repo, row.sources, library, said && *said ? said : "built", why).empty())
        std::cerr << ("row build: " + row.name + " has no version record: " + why + "\n");
}

static RowPlan plan_row(const std::filesystem::path& src, const char* repo_root) {
    namespace fs = std::filesystem;
    // By its one real name, as every folder below: a checkout reached through a link as well would give a compiler each
    // header twice, once by either name.
    const auto real = [](const fs::path& p) { std::error_code none; auto r = fs::canonical(p, none); return none ? fs::absolute(p) : r; };
    RowPlan row;
    row.source = real(src);
    row.name = src.stem().string();
    row.repo = fs::current_path();
    // Prefer an explicit repo_root when it contains include/tool_api.h; otherwise walk up from the source.
    if (repo_root && repo_root[0] != '\0' && fs::exists(fs::absolute(repo_root) / "include" / "tool_api.h")) row.repo = fs::absolute(repo_root);
    else for (fs::path cur = row.source.parent_path(); !cur.empty(); cur = cur.parent_path()) {
        if (fs::exists(cur / "include" / "tool_api.h")) { row.repo = cur; break; }
        if (cur.parent_path() == cur) break;
    }
    const fs::path& abs_src = row.source;
    const fs::path abs_rr = row.repo = real(row.repo);
    // The row links the tensor core (and canvas tables) THIS process runs with: the directory of the loaded
    // nodus_tensor_core module. A row linked against any other copy would hold tensor handles the host
    // cannot resolve (cmake/auto_sources.cmake). <repo>/build/Release is the fallback when it is unknown.
    std::filesystem::path release_dir = abs_rr / "build" / "Release";
    plugin_mgr_platform::adopt_loaded_core_dir(release_dir);
    // Generated row tools use the shared tensor transport directly.
    // Linking only canvas_tables is insufficient on Windows because
    // that DLL does not re-export nodus_tensor_core's C ABI.
    const std::vector<std::string> tensor_core_libs = {
        (release_dir / "nodus_tensor_core.lib").generic_string(),
        (release_dir / "libnodus_tensor_core.a").generic_string(),
        (release_dir / "libnodus_tensor_core.so").generic_string(),
        (release_dir / "libnodus_tensor_core.dylib").generic_string()
    };
    for (const auto& lib_path : tensor_core_libs) {
        if (std::filesystem::exists(lib_path)) {
            row.libs.push_back(lib_path);
            break;
        }
    }
    const std::vector<std::string> candidate_libs = {
        (release_dir / "canvas_tables.lib").generic_string(),
        (release_dir / "libcanvas_tables.a").generic_string(),
        (release_dir / "canvas_tables.so").generic_string(),
        (release_dir / "libcanvas_tables.so").generic_string(),
        (release_dir / "canvas_tables.dylib").generic_string(),
        (release_dir / "libcanvas_tables.dylib").generic_string()
    };
    for (const auto& lib_path : candidate_libs) {
        // A Windows import library names a DLL. A link of canvas_tables that failed leaves the .lib without
        // it, and a row linked to that compiles and then cannot load: the static library below serves instead.
        const std::filesystem::path lib(lib_path);
        if (lib.extension() == ".lib" && !std::filesystem::exists(std::filesystem::path(lib).replace_extension(".dll")))
            continue;
        if (std::filesystem::exists(lib_path)) {
            row.libs.push_back(lib_path);
            break;
        }
    }
    // canvas_tables exports only its C ABI, but a row uses Nodus's C++ classes (TensorStateLibraryTool's
    // borrow_cpu, record_work_completion): the build-time row loop in CMakeLists.txt links canvas_tables_static
    // for them, and so does this one. Only the members a row references are pulled from it.
    const std::vector<std::string> static_canvas_libs = {
        (release_dir / "canvas_tables_static.lib").generic_string(),
        (release_dir / "libcanvas_tables_static.a").generic_string()
    };
    for (const auto& lib_path : static_canvas_libs) {
        if (std::filesystem::exists(lib_path)) {
            row.libs.push_back(lib_path);
#if defined(NODUS_ROW_LIBTORCH_C10) && defined(NODUS_ROW_LIBTORCH_CPU)
            row.libs.push_back(NODUS_ROW_LIBTORCH_C10);
            row.libs.push_back(NODUS_ROW_LIBTORCH_CPU);
#endif
            break;
        }
    }
    const std::vector<std::string> python_row_libs = {
        (release_dir / "nodus_python_row.lib").generic_string(),
        (release_dir / "libnodus_python_row.a").generic_string(),
        (release_dir / "libnodus_python_row.so").generic_string(),
        (release_dir / "libnodus_python_row.dylib").generic_string()
    };
    for (const auto& lib_path : python_row_libs) {
        if (std::filesystem::exists(lib_path)) {
            row.libs.push_back(lib_path);
            break;
        }
    }
    // Rows that call the headless ABI (a canvas row holds a nested graph; rows that publish onto declared
    // ports) link the headless image this process runs, as the build-time row loop in CMakeLists.txt does.
    // On Windows an unresolved import is a link error; on Linux it resolved at load only by accident.
    const std::vector<std::string> headless_libs = {
        (release_dir / "nodus_headless.lib").generic_string(),
        (release_dir / "libnodus_headless.so").generic_string(),
        (release_dir / "libnodus_headless.dylib").generic_string()
    };
    for (const auto& lib_path : headless_libs) {
        if (std::filesystem::exists(lib_path)) {
            row.libs.push_back(lib_path);
            break;
        }
    }
    std::ostringstream cm;
    cm << "add_library(" << row.name << " SHARED \"" << abs_src.generic_string() << "\")\n";
    // The source's own folder too: a header in a folder below it that names another by the path from here
    // ("house/pose_change.h" inside house/data_dish.h) is found by MSVC through the including source's folder,
    // and by no other compiler unless it is said.
    // Several tables made one row (fuse_source.h) stand in a folder of their own, beside the rows' folder they are made from.
    std::string made_from;
    if (const auto rows = abs_src.parent_path().parent_path() / "tools"; abs_src.parent_path().filename() == "fused" && fs::is_directory(rows)) made_from = " \"" + rows.generic_string() + "\"";
    cm << "target_include_directories(" << row.name << " PRIVATE \"" << abs_src.parent_path().generic_string() << "\"" << made_from << " \"" << abs_rr.generic_string() << "\" \"" << (abs_rr / "include").generic_string() << "\")\n";
    for (const auto& l : row.libs) cm << "target_link_libraries(" << row.name << " PRIVATE \"" << l << "\")\n";
    cm << "set_target_properties(" << row.name << " PROPERTIES CXX_STANDARD 20)\n";
    row.target = cm.str();

    // A row is made once: its build is cached under the key of everything it is made from: the content of its source
    // and of every file it includes by quoted name (followed through), the build description and what it links.
    // Each build is its own library file, <module>-<key>, so a library a loaded canvas holds is never written
    // over: the same key is the same file, already loaded or loaded as is.
    row.sources = nodus::plugin_versions::sources_of(row.source, row.repo);
    static std::mutex memo_lock;
    static std::unordered_map<std::string, std::pair<std::int64_t, std::string>> memo;   // path -> (mtime, text)
    const auto text_of = [&](const fs::path& p) -> const std::string* {
        std::error_code e;
        const auto t = fs::last_write_time(p, e);
        if (e) return nullptr;
        const auto stamp = static_cast<std::int64_t>(t.time_since_epoch().count());
        std::lock_guard<std::mutex> lock(memo_lock);
        auto& entry = memo[p.lexically_normal().string()];
        if (entry.second.empty() || entry.first != stamp) {
            std::ifstream in(p, std::ios::binary);
            entry = {stamp, std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()}};
        }
        return &entry.second;
    };
    static const std::regex include_line("#\\s*include\\s*\"([^\"]+)\"");
    const fs::path search[] = {row.repo / "include", row.repo, row.repo / "module_library" / "source" / "tools",
                               row.repo / "module_library" / "source"};
    std::string all = row.target + '\n';
    std::set<std::string> seen;
    std::vector<fs::path> pending{abs_src};
    while (!pending.empty()) {
        const fs::path p = pending.back();
        pending.pop_back();
        if (!seen.insert(p.lexically_normal().string()).second) continue;
        const std::string* text = text_of(p);
        if (!text) continue;
        all += p.filename().string() + '\n' + *text + '\n';
        for (std::sregex_iterator m(text->begin(), text->end(), include_line), end; m != end; ++m) {
            const fs::path name = (*m)[1].str();
            std::error_code e;
            if (fs::is_regular_file(p.parent_path() / name, e)) { pending.push_back(p.parent_path() / name); continue; }
            for (const auto& dir : search)
                if (fs::is_regular_file(dir / name, e)) { pending.push_back(dir / name); break; }
        }
    }
    // What it links. A library that only names another image's functions is no part of the row, so its name is enough. Of
    // a static one the row holds the objects it uses: which those are, its own build tells (settle).
    for (const auto& l : row.libs) {
        std::error_code e;
#if defined(_WIN32)
        if (fs::path(l).extension() == ".lib") continue;
#endif
        const auto t = fs::last_write_time(fs::path(l), e);
        if (!e) all += std::to_string(t.time_since_epoch().count()) + '\n';
    }
    row.base = std::move(all);
    row.uses = fs::temp_directory_path() / "nodus_row_cache" / (row.name + "-" + row_key(row.base) + ".uses");
#if !defined(_WIN32)
    row.settle();
#else
    if (std::error_code e; fs::is_regular_file(row.uses, e)) row.settle();
#endif
    return row;
}

// Builds rows that are not kept yet, all in one project: configured once, compiled beside each other. Each one that builds
// is kept under its key; one that does not is left out. How many are kept now.
static int build_rows(std::vector<RowPlan*> rows) {
    namespace fs = std::filesystem;
    std::erase_if(rows, [](const RowPlan* r) { return r->built(); });
    if (rows.empty()) return 0;
    // A scratch folder of its own: two builds in one second (two processes, or two rows) never share one.
    static std::atomic<unsigned> scratch_serial{0};
    const std::string ts = timestamp_string() + "_" + std::to_string(plugin_mgr_platform::process_id()) + "_" + std::to_string(scratch_serial.fetch_add(1));
    const fs::path scratch = fs::temp_directory_path() / ("nodus_mod_" + ts), builddir = scratch / "build", made = scratch / "made";
    struct Gone { fs::path at; ~Gone() { std::error_code e; fs::remove_all(at, e); } } gone{scratch};   // only scratch
    fs::create_directories(builddir);
    std::ostringstream cm;
    cm << "cmake_minimum_required(VERSION 3.15)\nproject(" << (rows.size() == 1 ? rows[0]->name : "rows") << " LANGUAGES CXX)\n";
    for (const auto* r : rows) {
        const std::string read = (scratch / (r->name + ".read.json")).generic_string(), map = (scratch / (r->name + ".map")).generic_string();
        cm << r->target << "set_target_properties(" << r->name << " PROPERTIES PREFIX \"\"";
        for (const char* kind : {"RUNTIME", "LIBRARY"}) for (const char* config : {"", "_RELEASE"}) cm << " " << kind << "_OUTPUT_DIRECTORY" << config << " \"" << made.generic_string() << "\"";
        // The compiler reports every file it read, so the record lacks none, and the linker every object it took in.
        cm << ")\nif(MSVC)\n  target_compile_options(" << r->name << " PRIVATE /bigobj \"SHELL:/sourceDependencies \\\"" << read << "\\\"\")\n"
           << "  target_link_options(" << r->name << " PRIVATE \"/MAP:" << map << "\")\nendif()\n";
    }
    {
        std::ofstream ofs(scratch / "CMakeLists.txt");
        ofs << cm.str();
        if (!ofs.good()) return 0;
    }
    // On a new link line cmd sees a quoted first word: both commands begin with a plain one.
    if (std::system(("cmake -S \"" + scratch.string() + "\" -B \"" + builddir.string() + "\" -DCMAKE_BUILD_TYPE=Release").c_str()) != 0) return 0;
    const unsigned beside = std::max(1u, std::thread::hardware_concurrency() / 2);
    (void)std::system(("cmake --build \"" + builddir.string() + "\" --config Release --parallel " + std::to_string(beside)).c_str());   // each by its file

    int kept = 0;
    for (auto* r : rows) {
        std::error_code ec;
        const fs::path built = made / (r->name + plugin_mgr_platform::shared_library_extension());
        if (!fs::is_regular_file(built, ec)) continue;
        fs::create_directories(r->uses.parent_path(), ec);
#if defined(_WIN32)
        {
            // "0001:00000000  symbol  0000000180001000 f  library:object.obj" for what came from a library
            std::set<std::string> took;
            std::ifstream map(scratch / (r->name + ".map"));
            static const std::regex from("\\s([^\\s:]+):([^\\s:]+\\.obj)\\s*$");
            for (std::string line; std::getline(map, line);) {
                std::smatch m;
                if (line.find(".obj") == std::string::npos || !std::regex_search(line, m, from)) continue;
                for (const auto& l : r->libs) if (fs::path(l).stem().string() == m[1].str()) took.insert(m[1].str() + "|" + m[2].str());
            }
            std::ofstream uses(r->uses, std::ios::binary);
            for (const auto& t : took) uses << t << "\n";
        }
#endif
        r->settle();
        const fs::path partial = r->cached.string() + "." + ts;
        if (fs::copy_file(built, partial, fs::copy_options::overwrite_existing, ec)) fs::rename(partial, r->cached, ec);
        if (ec) { fs::remove(partial, ec); continue; }
        fs::copy_file(scratch / (r->name + ".read.json"), r->read_files(), fs::copy_options::overwrite_existing, ec);
        ++kept;
    }
    return kept;
}

int gp_plugin_prepare_modules(const char* const* module_srcs, int count, const char* repo_root) {
    if (!module_srcs || count <= 0) return 0;
    try {
        std::vector<RowPlan> rows;
        std::set<std::string> names;
        for (int i = 0; i < count; ++i)
            if (std::error_code e; module_srcs[i] && std::filesystem::is_regular_file(module_srcs[i], e))
                if (auto row = plan_row(module_srcs[i], repo_root); names.insert(row.name).second) rows.push_back(std::move(row));
        std::vector<RowPlan*> all;
        for (auto& r : rows) all.push_back(&r);
        const int built = build_rows(all);
        // Their versions too, several at a time: a record is half a dozen runs of Git, most of it spent waiting.
        std::atomic<std::size_t> next{0};
        std::vector<std::jthread> hands;
        for (unsigned i = 0; i < std::max(2u, std::thread::hardware_concurrency()); ++i)
            hands.emplace_back([&] {
                for (std::size_t at; (at = next++) < rows.size();) try {
                    if (rows[at].built() && nodus::plugin_versions::version_of(rows[at].cached).empty()) record_row(rows[at], rows[at].cached);
                } catch (...) {}                      // the row's own load tries again, and says why
            });
        hands.clear();
        return built;
    } catch (...) {
        return 0;
    }
}

int gp_plugin_build_module_and_load(const char* module_src,
                                    const char* repo_root,
                                    const char* dest_dir,
                                    void* host,
                                    char* out_id,
                                    int out_id_capacity) {
    if (!module_src || !out_id || out_id_capacity <= 0) return 0;
    namespace fs = std::filesystem;
    try {
        const fs::path src = module_src;
        if (!fs::exists(src)) return 0;
        RowPlan row = plan_row(src, repo_root);
        const fs::path dest = dest_dir ? fs::path(dest_dir) : fs::path(".");
        std::error_code ec;
        // The build of this key is either in the cache or already in the destination library: the library's own
        // keyed file outlasts the cache, which lives in the temporary folder (a host may give each run its own).
        const bool in_library = !row.cached.empty() && fs::is_regular_file(row.keyed(dest), ec);
        if (!in_library && !row.built() && !build_rows({&row})) return 0;
        const fs::path keyed = row.keyed(dest);
        fs::create_directories(dest, ec);
        std::string id = g_plugin_loader.loaded_id_for_path(keyed.string());
        if (id.empty()) {
            // One key is one build: when the library has it already (this build only told its key), it stays, for a host may hold it.
            if (!fs::is_regular_file(keyed, ec) && !fs::copy_file(row.cached, keyed, fs::copy_options::overwrite_existing, ec)) return 0;
            // The plain <module> file too, for whoever looks for the row by its module name; in use, it stays.
            fs::copy_file(keyed, dest / (row.name + keyed.extension().string()), fs::copy_options::overwrite_existing, ec);
            id = g_plugin_loader.load_module(keyed.string(), host);
        }
        if (id.empty()) return 0;
        // Every version of a row is recorded with all of its source (plugin_versions.h). A row that cannot be recorded
        // (no Git here) is still built, and says so.
        if (nodus::plugin_versions::version_of(keyed).empty()) {
            if (nodus::plugin_versions::version_of(row.cached).empty()) record_row(row, keyed);
            else fs::copy_file(nodus::plugin_versions::mark_of(row.cached), nodus::plugin_versions::mark_of(keyed), fs::copy_options::overwrite_existing, ec);
        }
        (void)tool_registry_global().set_source_path(id, normalize_source_path_for_registry(row.source.generic_string()));
        int copy_len = static_cast<int>(std::min<size_t>(id.size(), static_cast<size_t>(out_id_capacity - 1)));
        std::memcpy(out_id, id.c_str(), static_cast<size_t>(copy_len));
        out_id[copy_len] = '\0';
        return 1;
    } catch (...) {
        return 0;
    }
}
