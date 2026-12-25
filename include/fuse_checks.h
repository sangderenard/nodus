#pragma once
// Whether the source of a built row is what it was built from: "" when it is, else why not. Asking Git takes a while, and
// a library never changes, so each is asked once and remembered by its library and what its source says now. Whoever
// plans a fused table reads these; the keeper (fuse_keeper.cpp) asks for them beforehand, on a thread of its own, so
// that planning does not hold the graph up. Git is asked with nothing locked.
#include "fuse_source.h"
#include "row_program.h"

#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <utility>

namespace nodus::fused {

struct SourceChecks {
    std::mutex mutex;
    std::map<std::pair<std::string, std::string>, std::string> known;
    static SourceChecks& here() { static SourceChecks c; return c; }
};
inline std::pair<std::string, std::string> source_check_key(const std::string& library, const std::filesystem::path& source) {
    return {library, text_hash(plugin_versions::text_of(source))};
}
inline bool source_checked(const std::string& library, const std::filesystem::path& source, std::string* said = nullptr) {
    const auto key = source_check_key(library, source);
    auto& c = SourceChecks::here();
    std::lock_guard lock(c.mutex);
    const auto at = c.known.find(key);
    if (at != c.known.end() && said) *said = at->second;
    return at != c.known.end();
}
inline std::string source_differs(const std::filesystem::path& repo, const std::string& library, const std::filesystem::path& source) {
    std::string said;
    if (source_checked(library, source, &said)) return said;
    const auto key = source_check_key(library, source);
    if (work::built_from_here(repo, library, said)) said.clear();
    auto& c = SourceChecks::here();
    std::lock_guard lock(c.mutex);
    c.known.emplace(key, said);
    return said;
}

// One row's source built by nodus_row_build. `again`: rows whose names clash when written into one source were marked to be
// called as built, so the group is to be planned again. What the compiler said of a failure is left beside the source.
struct RowBuild { bool good = false, again = false; std::string said; };
inline RowBuild build_row(const std::string& builder, const std::string& source, const std::string& repo, const std::string& what) {
    const auto q = [](const std::string& s) { return "\"" + s + "\""; };
    RowBuild r;
    std::string out;
    const bool ok = plugin_versions::run(q(builder) + " " + q(source) + " " + q("--repo=" + repo) + " --fits --quiet " + q("--note=" + what + " as one row, by the canvas itself"), &out);
    std::istringstream in(out);
    std::string last, error;
    for (std::string l; std::getline(in, l);) {
        while (!l.empty() && l.back() == '\r') l.pop_back();
        if (l.rfind("library ", 0) == 0) { r.said = l.substr(8); r.good = ok; }
        else if (l.rfind("as built ", 0) == 0) { r.again = true; r.said = l; }
        if (error.empty() && l.find("error") != std::string::npos) error = l;
        if (l.find_first_not_of(" \t") != std::string::npos) last = l;
    }
    std::error_code e;
    if (r.good || r.again) { std::filesystem::remove(source + ".txt", e); return r; }
    r.said = (error.empty() ? last : error).substr(0, 300);
    std::ofstream(source + ".txt", std::ios::binary) << out;
    return r;
}

}  // namespace nodus::fused
