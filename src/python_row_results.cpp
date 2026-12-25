#include "python_row_results.h"

#include "fuse_source.h"
#include "plugin_versions.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <sstream>

namespace nodus::python_row {
namespace fs = std::filesystem;

fs::path results_library(const fs::path& nodus_root) { return fs::absolute(nodus_root) / "module_library" / "products" / "python_rows"; }

std::string row_name(const Descriptor& descriptor) {
    if (descriptor.tool_id.empty()) return descriptor.module_name;
    std::uint32_t h = 2166136261u;                                   // FNV-1a
    for (const char c : descriptor.tool_id) { h ^= static_cast<unsigned char>(c); h *= 16777619u; }
    char hex[16];
    std::snprintf(hex, sizeof(hex), "__%08x", h);
    return descriptor.module_name + hex;
}

std::string file_hash(const fs::path& file) {
    std::error_code e;
    return fs::is_regular_file(file, e) ? fused::text_hash(plugin_versions::text_of(file)) : std::string();
}

std::string row_hash(const Descriptor& descriptor) {
    std::ostringstream text;
    text << descriptor.abi_version << '\n' << descriptor.tool_id << '\n' << descriptor.tool_name << '\n' << descriptor.module_name << '\n' << descriptor.callable_name << '\n';
    for (const auto& p : descriptor.inputs) text << "in " << p.name << ' ' << primitive_type_name(p.type) << '\n';
    for (const auto& p : descriptor.outputs) text << "out " << p.name << ' ' << primitive_type_name(p.type) << '\n';
    text << plugin_versions::text_of(descriptor.source_path);
    return fused::text_hash(text.str());
}

std::string compiler_version(const fs::path& turing_root, const fs::path& nodus_root) {
    static std::mutex one;
    static std::map<std::string, std::string> known;
    const std::string root = fs::absolute(turing_root).lexically_normal().generic_string();
    std::lock_guard lock(one);
    if (const auto it = known.find(root); it != known.end()) return it->second;
    const std::string git = "git -c safe.directory=* -C \"" + root + "\" ";
    std::string commit, changed, version;
    std::error_code e;
    if (fs::is_directory(root, e) && plugin_versions::run(git + "rev-parse HEAD", &commit) &&
        plugin_versions::run(git + "diff HEAD -- src extraction_contracts", &changed))
        version = commit + "+" + fused::text_hash(changed + "\n" + plugin_versions::text_of(nodus_root / "tools" / "turing_row_tool_compiler.py"));
    return known[root] = version;
}

bool write_result(const fs::path& folder, const Result& r) {
    std::error_code e;
    fs::create_directories(folder, e);
    std::ofstream out(folder / "result.txt", std::ios::binary | std::ios::trunc);
    out << "NODUS PYTHON ROW RESULT V1\nVERDICT " << r.verdict << "\nROW " << r.row << "\nCOMPILER " << r.compiler << ' ' << std::quoted(r.turing) << '\n';
    if (!r.wrapper.empty()) out << "WRAPPER " << std::quoted(r.wrapper) << '\n';
    if (!r.library.empty()) out << "LIBRARY " << std::quoted(r.library) << '\n';
    if (!r.compared.empty()) out << "COMPARED " << std::quoted(r.compared) << '\n';
    for (const auto& [hash, path] : r.sources) out << "SOURCE " << hash << ' ' << std::quoted(path) << '\n';
    for (std::string note : r.notes) {
        std::replace(note.begin(), note.end(), '\n', ' ');
        out << "NOTE " << note << '\n';
    }
    out.close();
    return out.good();
}

namespace {
std::optional<Result> read_result(const fs::path& file) {
    std::istringstream in(plugin_versions::text_of(file));
    std::string line;
    if (!std::getline(in, line) || line != "NODUS PYTHON ROW RESULT V1") return std::nullopt;
    Result r;
    while (std::getline(in, line)) {
        std::istringstream row(line);
        std::string tag;
        row >> tag;
        if (tag == "VERDICT") row >> r.verdict;
        else if (tag == "ROW") row >> r.row;
        else if (tag == "COMPILER") row >> r.compiler >> std::quoted(r.turing);
        else if (tag == "WRAPPER") row >> std::quoted(r.wrapper);
        else if (tag == "LIBRARY") row >> std::quoted(r.library);
        else if (tag == "COMPARED") row >> std::quoted(r.compared);
        else if (tag == "SOURCE") { auto& s = r.sources.emplace_back(); row >> s.first >> std::quoted(s.second); }
        else if (tag == "NOTE") r.notes.push_back(line.substr(5));
        else return std::nullopt;
        if (!row && tag != "NOTE") return std::nullopt;
    }
    return r;
}
}  // namespace

std::optional<Result> current_result(const Descriptor& descriptor, const fs::path& nodus_root, std::string* why) {
    std::string first;                                                // of the newest record: the older ones are history
    const auto not_it = [&](const std::string& reason) { if (first.empty()) first = reason; };
    std::error_code e;
    std::vector<fs::path> folders;
    for (fs::directory_iterator it(results_library(nodus_root) / "products" / row_name(descriptor), e), end; !e && it != end; it.increment(e)) folders.push_back(it->path());
    std::sort(folders.rbegin(), folders.rend());                      // named by when they were made: the newest first
    const std::string row = row_hash(descriptor);
    for (const auto& folder : folders) {
        auto r = read_result(folder / "result.txt");
        if (!r) continue;                                             // a build that has not finished
        const auto changed = std::find_if(r->sources.begin(), r->sources.end(), [](const auto& s) { return s.first.empty() || file_hash(s.second) != s.first; });
        if (r->row != row) not_it("its source or ports changed since it was compiled");
        else if (changed != r->sources.end()) not_it(changed->second + " changed since it was compiled");
        else if (r->compiler.empty() || r->compiler != compiler_version(r->turing, nodus_root)) not_it("the Turing in " + r->turing + " is not the one that compiled it");
        else if (r->verdict != "python" && r->compared.empty()) not_it("its compiled row was not compared with the Python");
        else if (r->verdict != "python" && !(fs::is_regular_file(r->wrapper, e) && fs::is_regular_file(r->library, e))) not_it("its compiled row's files are gone");
        else return r;
    }
    if (why) *why = first.empty() ? "it was not compiled ahead (nodus_row_build)" : first;
    return std::nullopt;
}

}  // namespace nodus::python_row
