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

int gp_plugin_build_module_and_load(const char* module_src,
                                    const char* repo_root,
                                    const char* dest_dir,
                                    void* host,
                                    char* out_id,
                                    int out_id_capacity) {
    if (!module_src || !out_id || out_id_capacity <= 0) return 0;
    namespace fs = std::filesystem;
    auto resolve_repo_root = [&](const fs::path& abs_src) -> fs::path {
        // Prefer an explicit repo_root when it contains include/tool_api.h.
        if (repo_root && repo_root[0] != '\0') {
            fs::path rr(repo_root);
            rr = fs::absolute(rr);
            if (fs::exists(rr / "include" / "tool_api.h")) return rr;
        }
        // Otherwise, walk up from module source to find include/tool_api.h.
        fs::path cur = abs_src.parent_path();
        while (!cur.empty()) {
            if (fs::exists(cur / "include" / "tool_api.h")) return cur;
            fs::path parent = cur.parent_path();
            if (parent == cur) break;
            cur = parent;
        }
        // Fallback to current working directory.
        return fs::current_path();
    };
    try {
        fs::path src = fs::path(module_src);
        if (!fs::exists(src)) return 0;

        // A scratch folder of its own: two builds in one second (two processes, or two rows) never share one.
        static std::atomic<unsigned> scratch_serial{0};
        std::string ts = timestamp_string() + "_" + std::to_string(plugin_mgr_platform::process_id()) + "_" +
                         std::to_string(scratch_serial.fetch_add(1));
        fs::path scratch = fs::temp_directory_path() / (std::string("nodus_mod_") + ts);
        fs::create_directories(scratch);
        fs::path builddir = scratch / "build";
        fs::create_directories(builddir);

        // write simple CMakeLists.txt that builds the single source as a shared lib
        std::string module_name = src.stem().string();
        std::ostringstream cm; 
        cm << "cmake_minimum_required(VERSION 3.15)\n";
        cm << "project(" << module_name << " LANGUAGES CXX)\n";
        // By its one real name, as every folder below: a checkout reached through a link as well would give a compiler each
        // header twice, once by either name.
        const auto real = [](const std::filesystem::path& p) { std::error_code none; auto r = std::filesystem::canonical(p, none); return none ? std::filesystem::absolute(p) : r; };
        std::filesystem::path abs_src = real(src);
        std::string abs_src_str = abs_src.generic_string();
        cm << "add_library(" << module_name << " SHARED \"" << abs_src_str << "\")\n";
        {
            std::filesystem::path abs_rr = real(resolve_repo_root(abs_src));
            std::filesystem::path abs_inc = abs_rr / "include";
            // The source's own folder too: a header in a folder below it that names another by the path from here
            // ("house/pose_change.h" inside house/data_dish.h) is found by MSVC through the including source's folder,
            // and by no other compiler unless it is said.
            // Several tables made one row (fuse_source.h) stand in a folder of their own, beside the rows' folder they are made from.
            std::string made_from;
            if (const auto rows = abs_src.parent_path().parent_path() / "tools"; abs_src.parent_path().filename() == "fused" && std::filesystem::is_directory(rows)) made_from = " \"" + rows.generic_string() + "\"";
            cm << "target_include_directories(" << module_name << " PRIVATE \"" << abs_src.parent_path().generic_string() << "\"" << made_from << " \"" << abs_rr.generic_string() << "\" \"" << abs_inc.generic_string() << "\")\n";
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
                    cm << "target_link_libraries(" << module_name << " PRIVATE \"" << lib_path << "\")\n";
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
                    cm << "target_link_libraries(" << module_name << " PRIVATE \"" << lib_path << "\")\n";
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
                    cm << "target_link_libraries(" << module_name << " PRIVATE \"" << lib_path << "\")\n";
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
                    cm << "target_link_libraries(" << module_name << " PRIVATE \"" << lib_path << "\")\n";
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
                    cm << "target_link_libraries(" << module_name << " PRIVATE \"" << lib_path << "\")\n";
                    break;
                }
            }
        }
        cm << "set_target_properties(" << module_name << " PROPERTIES CXX_STANDARD 20)\n";

        // A row is made once: its build is cached under the key of everything it is made from: the content of its source
        // and of every file it includes by quoted name (followed through), the build description and the libraries it
        // names. Each build is its own library file, <module>-<key>, so a library a loaded canvas holds is never written
        // over: the same key is the same file, already loaded or loaded as is.
        const std::string description = cm.str();
        const fs::path cache_dir = fs::temp_directory_path() / "nodus_row_cache";
        const fs::path repo = real(resolve_repo_root(abs_src));
        fs::path cached, keyed;
        char hex[32] = {};
        // Every version of a row is recorded with all of its source (plugin_versions.h). A row that cannot be recorded
        // (no Git here) is still built, and says so.
        std::vector<fs::path> sources = nodus::plugin_versions::sources_of(abs_src, repo);
        const auto record = [&](const char* note) {
            if (!nodus::plugin_versions::version_of(keyed).empty()) return;
            std::string why;
            const char* said = std::getenv("NODUS_ROW_NOTE");
            if (nodus::plugin_versions::record_library(repo, sources, keyed, said && *said ? said : note, why).empty())
                std::cerr << "row build: " << module_name << " has no version record: " << why << "\n";
        };
        {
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
            const fs::path search[] = {repo / "include", repo, repo / "module_library" / "source" / "tools",
                                       repo / "module_library" / "source"};
            std::string all = description + '\n';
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
            static const std::regex quoted_lib("\"([^\"]+\\.(lib|a|so|dylib))\"");
            for (std::sregex_iterator m(description.begin(), description.end(), quoted_lib), end; m != end; ++m) {
                std::error_code e;
                const auto t = fs::last_write_time(fs::path((*m)[1].str()), e);
                if (!e) all += std::to_string(t.time_since_epoch().count()) + '\n';
            }
            std::uint64_t key = 1469598103934665603ull;
            for (const char c : all) { key ^= static_cast<unsigned char>(c); key *= 1099511628211ull; }
            std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(key));
            const auto ext = plugin_mgr_platform::shared_library_extension();
            cached = cache_dir / (module_name + "-" + hex + ext);
            const fs::path dest = dest_dir ? fs::path(dest_dir) : fs::path(".");
            keyed = dest / (module_name + "-" + hex + ext);
            std::error_code ec;
            // The build of this key is either in the cache or already in the destination library: the library's own
            // keyed file outlasts the cache, which lives in the temporary folder (a host may give each run its own).
            const bool in_library = fs::is_regular_file(keyed, ec);
            if (in_library || fs::is_regular_file(cached, ec)) {
                fs::remove_all(scratch, ec);
                fs::create_directories(dest, ec);
                std::string id = g_plugin_loader.loaded_id_for_path(keyed.string());
                if (id.empty()) {
                    if (!in_library) fs::copy_file(cached, keyed, fs::copy_options::overwrite_existing, ec);
                    // The plain <module> file too, for whoever looks for the row by its module name; in use, it stays.
                    fs::copy_file(keyed, dest / (module_name + ext), fs::copy_options::overwrite_existing, ec);
                    id = g_plugin_loader.load_module(keyed.string(), host);
                }
                if (id.empty()) return 0;
                record("built");   // the same key is the same source
                (void)tool_registry_global().set_source_path(id, normalize_source_path_for_registry(abs_src_str));
                int copy_len = static_cast<int>(std::min<size_t>(id.size(), static_cast<size_t>(out_id_capacity - 1)));
                std::memcpy(out_id, id.c_str(), static_cast<size_t>(copy_len));
                out_id[copy_len] = '\0';
                return 1;
            }
        }
        // The compiler reports every file it read, so the record lacks none (it is no part of the key).
        const fs::path read_files = scratch / "read.json";
        cm << "if(MSVC)\n  target_compile_options(" << module_name << " PRIVATE /bigobj \"SHELL:/sourceDependencies \\\"" << read_files.generic_string() << "\\\"\")\nendif()\n";

        fs::path cmake_file = scratch / "CMakeLists.txt";
        {
            std::ofstream ofs(cmake_file);
            if (!ofs.good()) { fs::remove_all(scratch); return 0; }
            ofs << cm.str();
            ofs.close();
        }

        // configure
        std::string cfg_cmd = std::string("cmake -S \"") + scratch.string() + "\" -B \"" + builddir.string() + "\" -DCMAKE_BUILD_TYPE=Release";
        int rc = std::system(cfg_cmd.c_str());
        if (rc != 0) { fs::remove_all(scratch); return 0; }

        // build
        std::string build_cmd = std::string("cmake --build \"") + builddir.string() + "\" --config Release --target \"" + module_name + "\"";
        rc = std::system(build_cmd.c_str());
        if (rc != 0) { fs::remove_all(scratch); return 0; }

        // locate built library
        std::string ext = plugin_mgr_platform::shared_library_extension();
        std::vector<fs::path> candidates = {
            builddir / "Release" / (module_name + ext),
            builddir / (module_name + ext),
            builddir / "Release" / ("lib" + module_name + ext),
            builddir / ("lib" + module_name + ext)
        };
        fs::path built;
        for (auto &p : candidates) if (fs::exists(p)) { built = p; break; }
        if (built.empty()) { fs::remove_all(scratch); return 0; }

        fs::create_directories(dest_dir ? fs::path(dest_dir) : fs::path("."));
        // Preserve the built library filename (module_name includes the version tag from the generated source)
        // The build is its own keyed file (never one a loaded canvas holds); the plain name is refreshed when it is free.
        fs::path destpath = keyed;
        {
            std::error_code ec;
            fs::copy_file(built, destpath, fs::copy_options::overwrite_existing, ec);
            if (ec) { fs::remove_all(scratch, ec); return 0; }
            fs::copy_file(built, fs::path(dest_dir ? dest_dir : ".") / built.filename(), fs::copy_options::overwrite_existing, ec);
        }
        {   // keep the build: the row is made once
            std::error_code ec;
            fs::create_directories(cache_dir, ec);
            const fs::path partial = cached.string() + "." + ts;
            if (fs::copy_file(built, partial, fs::copy_options::overwrite_existing, ec)) fs::rename(partial, cached, ec);
            if (ec) fs::remove(partial, ec);
        }

        std::string id = g_plugin_loader.load_module(destpath.string(), host);
        if (!id.empty()) {
            for (auto& f : nodus::plugin_versions::unlisted(read_files, repo, sources)) {
                std::cerr << "row build: " << module_name << " also reads " << f.generic_string() << "\n";
                sources.push_back(std::move(f));
            }
            record("built");
        }
        {   // the scratch folder is only scratch: a file still held in it never undoes a row that built and loaded
            std::error_code ec;
            fs::remove_all(scratch, ec);
        }
        if (id.empty()) return 0;
        (void)tool_registry_global().set_source_path(id, normalize_source_path_for_registry(abs_src_str));
        int copy_len = static_cast<int>(std::min<size_t>(id.size(), static_cast<size_t>(out_id_capacity - 1)));
        std::memcpy(out_id, id.c_str(), static_cast<size_t>(copy_len));
        out_id[copy_len] = '\0';
        return 1;
    } catch (...) {
        return 0;
    }
}
