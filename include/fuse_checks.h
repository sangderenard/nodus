#pragma once
// Whether the source of a built row is what it was built from: "" when it is, else why not. Asking Git takes a while, and
// a library never changes, so each is asked once and remembered by its library and what its source says now. Whoever
// plans a fused table reads these; the keeper (fuse_keeper.cpp) asks for them beforehand, on a thread of its own, so
// that planning does not hold the graph up. Git is asked with nothing locked.
#include "fuse_source.h"
#include "row_program.h"

#include <map>
#include <mutex>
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

}  // namespace nodus::fused
