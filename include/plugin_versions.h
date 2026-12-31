// A row's version history. Every row built from source (gp_plugin_build_module_and_load) is recorded as one commit in the
// checkout's own Git, on the ref refs/nodus/rows/<source stem>: the exact bytes of its main source, of every project file
// that goes into it, and of the Python a generated row was made from. No branch, index or working file is touched. The
// commit's parent is the row's last version, and its message names the library, so
//
//     git log refs/nodus/rows/graph_view            the row's versions
//     git diff <version> <version>                  what changed between two
//
// The library file is <stem>-<key>.dll, and <stem>-<key>.version beside it holds its commit. A library built before rows
// were recorded has none; its first record is a starting point: the source as found, which may be newer than the library.
#pragma once

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>
#ifndef _WIN32
#include <sys/wait.h>
#endif

namespace nodus::plugin_versions {
namespace fs = std::filesystem;

inline std::string text_of(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// The main source, then every project file it includes by quoted name, followed through, and every existing source file a
// generated row names in a string (the Python it was made from, and the description beside it).
// `seen` goes from one call to the next where the files of several rows are wanted, each file once.
inline std::vector<fs::path> sources_of(const fs::path& main, const fs::path& repo, std::set<std::string>& seen) {
    static const std::regex include_line("#\\s*include\\s*\"([^\"]+)\""), named("\"([A-Za-z]:[^\"\\n]+\\.py|/[^\"\\n]+\\.py)\"");
    const fs::path search[] = {repo / "include", repo, repo / "module_library" / "source" / "tools", repo / "module_library" / "source"};
    const fs::path first = fs::absolute(main).lexically_normal();
    std::vector<fs::path> out, pending{first};
    std::error_code e;
    const auto add = [&](const fs::path& p) { if (fs::is_regular_file(p, e)) pending.push_back(fs::absolute(p).lexically_normal()); };
    while (!pending.empty()) {
        const fs::path p = pending.back();
        pending.pop_back();
        if (!seen.insert(p.generic_string()).second) continue;
        out.push_back(p);
        if (p.extension() == ".py") continue;
        const std::string text = text_of(p);
        if (p == first) {
            add(fs::path(p).replace_extension(".pyabi"));
            for (std::sregex_iterator m(text.begin(), text.end(), named), end; m != end; ++m) add((*m)[1].str());
        }
        for (std::sregex_iterator m(text.begin(), text.end(), include_line), end; m != end; ++m) {
            const fs::path name = (*m)[1].str();
            if (fs::is_regular_file(p.parent_path() / name, e)) { add(p.parent_path() / name); continue; }
            for (const auto& dir : search) if (fs::is_regular_file(dir / name, e)) { add(dir / name); break; }
        }
    }
    return out;
}
inline std::vector<fs::path> sources_of(const fs::path& main, const fs::path& repo) {
    std::set<std::string> seen;
    return sources_of(main, repo, seen);
}

// What the compiler itself says it read (MSVC /sourceDependencies): the files under `repo` that are not in `files` yet.
inline std::vector<fs::path> unlisted(const fs::path& report, const fs::path& repo, const std::vector<fs::path>& files) {
    const auto lower = [](std::string s) { for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c))); return s; };
    std::set<std::string> have;
    for (const auto& f : files) have.insert(lower(f.generic_string()));
    const std::string root = lower(fs::absolute(repo).lexically_normal().generic_string()) + "/", text = text_of(report);
    static const std::regex quoted("\"((?:[^\"\\\\]|\\\\.)*)\"");
    std::vector<fs::path> out;
    std::error_code e;
    for (std::sregex_iterator m(text.begin(), text.end(), quoted), end; m != end; ++m) {
        const fs::path p = fs::path(std::regex_replace((*m)[1].str(), std::regex("\\\\\\\\"), "/")).lexically_normal();
        const std::string key = lower(p.generic_string());
        if (key.rfind(root, 0) == 0 && fs::is_regular_file(p, e) && have.insert(key).second) out.push_back(p);
    }
    return out;
}

inline bool run(const std::string& command, std::string* out = nullptr) {
#ifdef _WIN32
    FILE* pipe = _popen(("\"" + command + "\"").c_str(), "rb");      // cmd takes the outermost quotes off
#else
    FILE* pipe = popen(command.c_str(), "r");
#endif
    if (!pipe) return false;
    std::string text;
    std::array<char, 4096> part;
    for (size_t n; (n = std::fread(part.data(), 1, part.size(), pipe)) > 0;) text.append(part.data(), n);
#ifdef _WIN32
    const int code = _pclose(pipe);
#else
    const int status = pclose(pipe), code = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
#endif
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    if (out) *out = std::move(text);
    return code == 0;
}

inline std::string ref_of(const std::string& stem) {
    std::string name = stem;
    for (char& c : name) if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-') c = '_';
    return "refs/nodus/rows/" + name;
}

inline std::string external_archive_path(const std::string& source) {
    const auto first = source.find_first_not_of('/');
    std::string path = "outside/" + (first == std::string::npos ? std::string{} : source.substr(first));
    std::erase(path, ':');
    return path;
}

// Records `files` (the main source first) as the row's next version; returns the commit, or "" with why in `error`.
inline std::string record(const fs::path& repo, const std::vector<fs::path>& files, const std::string& library, const std::string& note, std::string& error) {
    const auto fail = [&](const char* why) { error = why; return std::string(); };
    if (files.empty()) return fail("no source");
    const std::string stem = files.front().stem().string(), ref = ref_of(stem), git = "git -C \"" + repo.generic_string() + "\" ";
    static std::atomic<unsigned> serial{0};               // several are recorded at once
    const fs::path scratch = fs::temp_directory_path() / ("nodus_version_" + stem + "_" + std::to_string(std::random_device{}()) + "_" + std::to_string(serial++));
    std::error_code e;
    fs::create_directories(scratch, e);
    struct Clean { fs::path p; ~Clean() { std::error_code x; fs::remove_all(p, x); } } clean{scratch};
    const auto put = [&](const char* name, const std::string& text) { std::ofstream(scratch / name, std::ios::binary) << text; return "\"" + (scratch / name).string() + "\""; };
    std::string list;
    for (const auto& f : files) list += f.generic_string() + "\n";
    std::string hashes;
    if (!run(git + "hash-object -w --no-filters --stdin-paths < " + put("paths", list), &hashes)) return fail("Git could not store the source");
    std::istringstream lines(hashes);
    std::string index;
    for (const auto& f : files) {
        std::string hash;
        if (!std::getline(lines, hash)) return fail("Git stored fewer files than were given");
        if (!hash.empty() && hash.back() == '\r') hash.pop_back();
        std::string at = f.lexically_relative(fs::absolute(repo).lexically_normal()).generic_string();
        // The same checkout by another name (a link to its folder).
        std::error_code e;
        if (at.empty() || at.rfind("..", 0) == 0 || fs::path(at).is_absolute())
            if (const auto same = fs::canonical(f, e).lexically_relative(fs::canonical(repo, e)).generic_string(); !e && !same.empty() && same.rfind("..", 0) != 0 && !fs::path(same).is_absolute()) at = same;
        if (at.empty() || at.rfind("..", 0) == 0 || f.is_absolute() && fs::path(at).is_absolute()) {   // from another checkout
            at = external_archive_path(f.generic_string());
        }
        index += "100644 " + hash + " 0\t" + at + "\n";
    }
#ifdef _WIN32
    const std::string with = "set \"GIT_INDEX_FILE=" + (scratch / "index").string() + "\"&& ";
#else
    const std::string with = "GIT_INDEX_FILE='" + (scratch / "index").string() + "' ";
#endif
    std::string tree, parent, head, commit;
    if (!run(with + git + "update-index --index-info < " + put("index-info", index)) || !run(with + git + "write-tree", &tree)) return fail("Git could not make the version's tree");
    run(git + "rev-parse -q --verify " + ref, &parent);
    run(git + "rev-parse HEAD", &head);
    const std::string message = stem + ": " + note + "\n\nSource: " + files.front().generic_string() + "\nLibrary: " + library + "\nCheckout: " + head + "\n";
    if (!run(git + "-c user.name=\"Nodus row build\" -c user.email=nodus@localhost commit-tree " + tree + (parent.empty() ? "" : " -p " + parent) + " -F " + put("message", message), &commit) ||
        !run(git + "update-ref " + ref + " " + commit + " " + (parent.empty() ? std::string(40, '0') : parent)))
        return fail("Git could not add the version");
    return commit;
}

inline fs::path mark_of(const fs::path& library) { return fs::path(library).replace_extension(".version"); }
// The version a library was built as, or "".
inline std::string version_of(const fs::path& library) {
    std::string v = text_of(mark_of(library));
    return v.substr(0, v.find_first_of(" \r\n"));
}
inline std::string record_library(const fs::path& repo, const std::vector<fs::path>& files, const fs::path& library, const std::string& note, std::string& error) {
    const auto version = record(repo, files, library.filename().string(), note, error);
    if (!version.empty()) std::ofstream(mark_of(library), std::ios::binary) << version << "\n";
    return version;
}
}  // namespace nodus::plugin_versions
