#pragma once
// The source of one row made of several tables' rows (fused_rows.h). Each different row's own source is taken in whole, by
// name, inside a namespace of its own, so two rows may use the same names. What a row includes is included once outside.
#include "fused_rows.h"
#include "plugin_versions.h"

#include <cctype>
#include <map>
#include <set>

namespace nodus::fused {
namespace fs = std::filesystem;

struct PortText { bool output; std::string name; uint32_t bytes; };
struct FieldText { std::string name, storage; uint64_t count, itemsize, offset; };
struct ObjectText { std::string identity; std::vector<FieldText> fields; uint64_t bytes = 0; };   // no identity: no class
struct Group {                                // what is to be fused; indices as in Plan
    std::vector<fs::path> sources;            // the different rows
    std::vector<int32_t> rows;                // each row's source; -1: it is called as built, by its name in `built`
    std::vector<std::string> built;
    std::vector<Cable> cables;
    std::vector<Step> steps;
    std::vector<Pin> pins;
    std::vector<PortText> ports;
    std::vector<ObjectText> objects;          // one per table, in the order the steps name them
    std::vector<Gate> gates;
    std::vector<int32_t> keeps;               // one per table
    int32_t tables = 0;
    std::string label;
    bool python_callout = false, gpu_work = false;
};

// C++ text with comments and what raw strings hold taken out (a shader's own # lines are not this file's), lines kept.
inline std::string code_of(const std::string& t, bool strings_too) {
    std::string out;
    const auto blank = [&](size_t from, size_t to) { for (size_t i = from; i < to && i < t.size(); ++i) if (t[i] == '\n') out += '\n'; };
    for (size_t i = 0; i < t.size();) {
        if (t.compare(i, 2, "//") == 0) { while (i < t.size() && t[i] != '\n') ++i; continue; }
        if (t.compare(i, 2, "/*") == 0) { const size_t e = t.find("*/", i + 2), to = e == std::string::npos ? t.size() : e + 2; blank(i, to); out += ' '; i = to; continue; }
        if (t.compare(i, 2, "R\"") == 0 && (i == 0 || !std::isalnum(static_cast<unsigned char>(t[i - 1])))) {
            const size_t p = t.find('(', i);
            if (p == std::string::npos) break;
            const std::string close = ")" + t.substr(i + 2, p - i - 2) + "\"";
            const size_t e = t.find(close, p), to = e == std::string::npos ? t.size() : e + close.size();
            out += "\"\""; blank(i, to); i = to; continue;
        }
        const bool quote = t[i] == '"' || (t[i] == '\'' && (i == 0 || !std::isalnum(static_cast<unsigned char>(t[i - 1]))));
        if (quote) {
            const char q = t[i];
            size_t e = i + 1;
            while (e < t.size() && t[e] != q && t[e] != '\n') e += t[e] == '\\' ? 2 : 1;
            e = std::min(t.size(), e + (e < t.size() && t[e] == q));
            if (!strings_too) out.append(t, i, e - i);
            i = e; continue;
        }
        out += t[i++];
    }
    return out;
}

// units: the implementation files the row takes in, as `house/camera_rack.cpp` behind its several rows. They define what a
// header declares, so they stand outside every namespace, and once for all the rows that take them in.
// exports: every name the row gives its library. Each row in one library has its own (create_tool_7), so no two are the same:
// the three a row must have (tool_api.h, by whatever macro they are written), and any other its own text exports.
struct Outside { std::string includes; std::set<std::string> macros, spaces, exports{"create_tool", "destroy_tool", "plugin_source_path"}; std::vector<std::string> units; };
// What of a row's source belongs outside its namespace: its includes, with the conditions and macros they stand under. A
// quoted file that has no include guard is part of the row's own text, and is looked through as such.
inline bool look_outside(const fs::path& file, const fs::path& repo, Outside& out, std::string& why, int depth = 0) {
    if (depth > 16) { why = "its sources include each other"; return false; }
    const std::string text = plugin_versions::text_of(file);
    if (text.empty()) { why = "no source at " + file.generic_string(); return false; }
    std::istringstream lines(code_of(text, false));
    static const std::regex include("^\\s*#\\s*include\\s*([<\"])([^>\"]+)[>\"]"), define("^\\s*#\\s*define\\s+(\\w+)"), kept("^\\s*#\\s*(if|ifdef|ifndef|elif|else|endif|undef|define)\\b");
    const fs::path search[] = {file.parent_path(), repo / "include", repo};
    for (std::string line; std::getline(lines, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::smatch m;
        if (std::regex_search(line, m, include)) {
            fs::path found;
            std::error_code e;
            if (m[1] == "\"") for (const auto& d : search) if (fs::is_regular_file(d / m[2].str(), e)) { found = fs::absolute(d / m[2].str()).lexically_normal(); break; }
            if (found.empty()) { out.includes += line + "\n"; continue; }
            const std::string head = code_of(plugin_versions::text_of(found), true);
            static const std::regex guard("^\\s*#\\s*(pragma\\s+once|ifndef\\s+(\\w+)\\s*\\n\\s*#\\s*define\\s+\\2)");
            const auto at = found.lexically_relative(repo).generic_string();
            if (!std::regex_search(head, guard, std::regex_constants::match_continuous)) {
                if (!depth && found.extension() == ".cpp" && out.macros.empty() && !at.empty() && at.rfind("..", 0) != 0) { out.units.push_back(at); continue; }
                if (!look_outside(found, repo, out, why, depth + 1)) return false;
                continue;
            }
            out.includes += "#include \"" + (at.empty() || at.rfind("..", 0) == 0 ? found.generic_string() : at) + "\"\n";
        } else if (std::regex_search(line, m, kept)) {
            std::smatch d;
            if (std::regex_search(line, d, define)) out.macros.insert(d[1]);
            out.includes += line + "\n";
            while (!line.empty() && line.back() == '\\' && std::getline(lines, line)) { if (!line.empty() && line.back() == '\r') line.pop_back(); out.includes += line + "\n"; }
        }
    }
    const std::string bare = code_of(text, true);
    static const std::regex exported("\\b(?:NODUS_PLUGIN_EXPORT|__declspec\\s*\\(\\s*dllexport\\s*\\))[^;{}()=]*?\\b([A-Za-z_]\\w*)\\s*[(=;]");
    for (std::sregex_iterator at(bare.begin(), bare.end(), exported), end; at != end; ++at)
        if (const std::string name = (*at)[1]; name.rfind("NODUS_PLUGIN_", 0) != 0) out.exports.insert(name);
    // Namespaces the row opens: inside its own namespace they are new ones, and are told to look in the real ones too.
    static const std::regex opening("\\bnamespace\\s+([A-Za-z_][\\w:]*)\\s*$");
    std::vector<std::string> open;
    std::string since;
    for (const char c : bare) {
        if (c == '{') {
            std::smatch m;
            const std::string name = std::regex_search(since, m, opening) ? m[1].str() : std::string();
            std::string whole;
            for (const auto& o : open) if (!o.empty()) whole += o + "::";
            // A member of an unnamed namespace has no global namespace to import.
            if (!name.empty() && std::find(open.begin(), open.end(), std::string{}) == open.end()) {
                const std::string full = whole + name;
                for (size_t at = full.find("::"); at != std::string::npos; at = full.find("::", at + 2)) out.spaces.insert(full.substr(0, at));
                out.spaces.insert(full);
            }
            open.push_back(name); since.clear();
        } else if (c == '}') { if (!open.empty()) open.pop_back(); since.clear(); }
        else if (c == ';') since.clear();
        else if (since.size() < 400) since += c;
        else since.erase(0, 200);
    }
    return true;
}

// A row's text with its includes taken out, for one whose includes all stand outside.
inline std::string without_includes(const std::string& text) {
    static const std::regex include("^\\s*#\\s*include\\b");
    std::istringstream lines(text);
    std::string out;
    for (std::string line; std::getline(lines, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        out += (std::regex_search(line, include) ? std::string() : line) + "\n";
    }
    return out;
}
// Sources that were tried and do not compile inside another file: "<hash> <path in the checkout>", a line each, in
// module_library/source/fused/as_built.txt. Such a row is called as built. One that was changed since is tried again.
inline std::string text_hash(const std::string& text) {
    uint64_t h = 14695981039346656037ull;
    for (const unsigned char c : text) if (c != '\r') { h ^= c; h *= 1099511628211ull; }
    char b[17];
    std::snprintf(b, sizeof(b), "%016llx", static_cast<unsigned long long>(h));
    return b;
}
inline std::set<std::string> kept_as_built(const fs::path& repo) {
    std::set<std::string> out;
    std::istringstream in(plugin_versions::text_of(repo / "module_library/source/fused/as_built.txt"));
    for (std::string hash, path; in >> hash >> std::ws && std::getline(in, path);) {
        if (!path.empty() && path.back() == '\r') path.pop_back();
        if (text_hash(plugin_versions::text_of(repo / path)) == hash) out.insert(path);
    }
    return out;
}

inline std::string quoted(const std::string& s) { std::string o = "\""; for (const char c : s) { if (c == '"' || c == '\\') o += '\\'; if (c >= ' ') o += c; } return o + "\""; }

// The whole source, or "" with why. The same group gives the same text, and the same id, wherever it is written.
inline std::string source_of(const Group& g, const fs::path& checkout, std::string& id, std::string& why) {
    // Module source paths can use a junction to keep the build paths short.
    std::error_code error;
    const auto repo = fs::canonical(checkout, error);
    if (error) { why = "Cannot resolve the fusing checkout " + checkout.generic_string(); return {}; }
    std::ostringstream o;
    o << "// Several tables as one row (include/fused_rows.h). Written by nodus_headless_fuse_tables; made again, not edited.\n";
    // Some member rows include Windows headers before others use sockets.
    o << "#if defined(_WIN32)\n#ifndef NOMINMAX\n#define NOMINMAX\n#endif\n#include <winsock2.h>\n#include <ws2tcpip.h>\n#endif\n";
    o << "#include \"fused_rows.h\"\n\n";
    std::set<std::string> units;
    for (size_t i = 0; i < g.sources.size(); ++i) {
        Outside out;
        const auto file = fs::canonical(g.sources[i], error);
        if (error) { why = "Cannot resolve row source " + g.sources[i].generic_string(); return {}; }
        if (!look_outside(file, repo, out, why)) return {};
        const std::string at = file.lexically_relative(repo).generic_string(), n = std::to_string(i);
        if (at.empty() || at.rfind("..", 0) == 0) { why = file.generic_string() + " is outside the checkout"; return {}; }
        o << "// ---- " << at << "\n" << out.includes;
        for (const auto& u : out.units) if (units.insert(u).second) o << "#include \"" << u << "\"\n";
        const auto forget = [&] { for (const auto& m : out.macros) o << "#undef " << m << "\n"; };
        forget();
        for (const auto& s : out.spaces) o << "namespace " << s << " {}\n";
        o << "namespace row_" << n << " {\n";
        for (const auto& s : out.spaces) o << "namespace " << s << " { using namespace ::" << s << "; }\n";
        for (const auto& r : out.exports) o << "#undef " << r << "\n#define " << r << " " << r << "_" << n << "\n";
        if (out.units.empty()) o << "#include \"" << at << "\"\n";
        else o << "#line 1 \"" << at << "\"\n" << without_includes(plugin_versions::text_of(file)) << "\n#line 1 \"the stitching\"\n";
        for (const auto& r : out.exports) o << "#undef " << r << "\n";
        o << "}\n";
        forget();
        o << "\n";
    }
    std::ostringstream p;
    p << "namespace {\nusing namespace nodus::fused;\nconst Row kRows[] = {";
    for (size_t i = 0; i < g.rows.size(); ++i) {
        const int32_t r = g.rows[i];
        if (r < 0) p << "{nullptr, nullptr, " << quoted(g.built[i]) << "}, ";
        else p << "{row_" << r << "::create_tool_" << r << ", row_" << r << "::destroy_tool_" << r << "}, ";
    }
    p << "};\nconst char* const kBuiltRows[] = {";
    for (size_t i = 0; i < g.rows.size(); ++i) if (g.rows[i] < 0) p << quoted(g.built[i]) << ", ";
    p << "nullptr};\nconst Cable kCables[] = {";
    for (const auto& c : g.cables) {
        p << "{" << c.port << ", " << c.bytes << "u, " << c.slots << "u, " << c.carries;
        if (c.keep || c.does) p << ", " << c.keep << "u, " << c.does;
        p << "}, ";
    }
    if (g.cables.empty()) p << "{}";
    p << "};\nconst Step kSteps[] = {";
    for (const auto& s : g.steps) {
        p << "{" << s.table << ", Do(" << int(s.what) << "), " << s.a;
        if (s.what == Do::In) p << ", " << s.empty;
        p << "}, ";
    }
    p << "};\nconst Pin kPins[] = {";
    for (const auto& x : g.pins) p << "{" << x.row << ", " << x.port << ", " << x.cable << ", " << (x.output ? "true" : "false") << "}, ";
    if (g.pins.empty()) p << "{}";
    p << "};\nconst ToolRowPort kPorts[] = {";
    int32_t in = 0, out = 0, ins = 0, outs = 0;
    for (const auto& x : g.ports) (x.output ? outs : ins)++;
    for (const auto& x : g.ports) {
        const int32_t k = x.output ? out++ : in++, of = x.output ? outs : ins;
        p << "{ToolPortKind::" << (x.output ? "Return, 1.f, " : "Argument, 0.f, ") << (k + 1) << ".f / " << (of + 1) << ".f, " << quoted(x.name) << ", " << x.bytes << "u}, ";
    }
    if (g.ports.empty()) p << "{}";
    p << "};\nconst Field kFields[] = {";
    size_t fields = 0;
    for (const auto& x : g.objects) for (const auto& f : x.fields) { p << "{" << quoted(f.name) << ", " << quoted(f.storage) << ", " << f.count << "u, " << f.itemsize << "u, " << f.offset << "u}, "; ++fields; }
    if (!fields) p << "{}";
    p << "};\nconst Object kObjects[] = {";
    size_t first = 0;
    for (int32_t t = 0; t < g.tables; ++t) {
        const ObjectText none, &x = size_t(t) < g.objects.size() ? g.objects[size_t(t)] : none;
        if (x.identity.empty()) p << "{nullptr, nullptr, 0, 0u}, ";
        else p << "{" << quoted(x.identity) << ", kFields + " << first << ", " << x.fields.size() << ", " << x.bytes << "u}, ";
        first += x.fields.size();
    }
    p << "};\nconst Gate kGates[] = {";
    for (const auto& x : g.gates) p << "{" << x.table << ", " << x.row << ", " << x.port << ", " << x.empty << "}, ";
    if (g.gates.empty()) p << "{}";
    p << "};\nconst int32_t kKeeps[] = {";
    for (int32_t t = 0; t < g.tables; ++t) p << (size_t(t) < g.keeps.size() ? g.keeps[size_t(t)] : 0) << ", ";
    p << "};\n";
    const std::string body = o.str() + p.str();
    // The name follows from what is inside: FNV-1a over the text.
    uint64_t h = 1469598103934665603ull;
    for (const unsigned char c : body + g.label + (g.python_callout ? " [Python callout]" : "") + (g.gpu_work ? " [GPU work]" : "")) h = (h ^ c) * 1099511628211ull;
    char hex[17]; std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(h));
    id = std::string("nodus.fused.") + hex;
    std::ostringstream e;
    e << "const Plan kPlan{" << quoted(id) << ", " << quoted(g.label) << ", kRows, " << g.rows.size() << ", kCables, " << g.cables.size() << ", kSteps, " << g.steps.size()
      << ", kPins, " << g.pins.size() << ", kPorts, " << g.ports.size() << ", " << g.tables << ", kObjects, kGates, " << g.gates.size() << ", kKeeps, " << (g.python_callout ? "true" : "false") << ", " << (g.gpu_work ? "true" : "false") << "};\n}  // namespace\n"
      << "extern \"C\" NODUS_PLUGIN_EXPORT ITool* create_tool() { return new nodus::fused::FusedRow(kPlan); }\n"
      << "extern \"C\" NODUS_PLUGIN_EXPORT void destroy_tool(ITool* t) { delete t; }\n"
      << "extern \"C\" NODUS_PLUGIN_EXPORT const char* const* nodus_fused_rows() { return kBuiltRows; }\n"      // row_process.cpp loads them with it
      << "extern \"C\" NODUS_PLUGIN_EXPORT void nodus_fused_exchange(ITool* t, int32_t row, void* other) { static_cast<nodus::fused::FusedRow*>(t)->exchange(row, *static_cast<std::unique_ptr<ITool, std::function<void(ITool*)>>*>(other)); }\n"
      << "extern \"C\" NODUS_PLUGIN_EXPORT void nodus_fused_lend_object(ITool* t, int32_t table, void* at) { static_cast<nodus::fused::FusedRow*>(t)->lend_object(table, at); }\n"
      << "extern \"C\" NODUS_PLUGIN_EXPORT const char* plugin_source_path() { return __FILE__; }\n";
    return body + e.str();
}

// The rows' settings and the tables' objects as FusedRow reads them.
inline bool write_states(const std::vector<std::vector<uint8_t>>& all, const std::vector<std::vector<uint8_t>>& objects, OutputArchive& out) {
    const uint64_t head[2] = {kStateMagic, all.size()};
    bool good = out.write(head, sizeof(head));
    for (const auto& one : all) { const uint64_t n = one.size(); good = good && out.write(&n, sizeof(n)) && (!n || out.write(one.data(), one.size())); }
    const uint64_t tail[2] = {kObjectsMagic, objects.size()};
    good = good && out.write(tail, sizeof(tail));
    for (const auto& one : objects) { const uint64_t n = one.size(); good = good && out.write(&n, sizeof(n)) && (!n || out.write(one.data(), one.size())); }
    return good;
}
// The two parts after them: which tables these were, as the caller wrote it, and what waits in each inside cable, packets
// end to end.
inline bool write_members(const std::vector<uint8_t>& members, const std::vector<std::vector<uint8_t>>& waiting, const std::vector<Cable>& cables, OutputArchive& out) {
    if (waiting.size() != cables.size()) return false;
    const uint64_t head[2] = {kMembersMagic, members.size()}, next[2] = {kWaitingMagic, waiting.size()};
    bool good = out.write(head, sizeof(head)) && (members.empty() || out.write(members.data(), members.size())) && out.write(next, sizeof(next));
    for (size_t c = 0; c < waiting.size(); ++c) {
        const uint64_t n = cables[c].bytes ? waiting[c].size() / cables[c].bytes : 0;
        good = good && out.write(&n, sizeof(n)) && (!n || out.write(waiting[c].data(), size_t(n) * cables[c].bytes));
    }
    return good;
}
// The same read back: what each row and each table's object is set to now. False when the bytes are not that.
// `members`: which tables these were, when that is asked for and is there.
inline bool read_states(const uint8_t* at, size_t size, std::vector<std::vector<uint8_t>>& all, std::vector<std::vector<uint8_t>>& objects,
                        std::vector<uint8_t>* members = nullptr) {
    size_t i = 0;
    const auto u64 = [&](uint64_t& v) { if (size - i < 8) return false; std::memcpy(&v, at + i, 8); i += 8; return true; };
    const auto list = [&](uint64_t magic, std::vector<std::vector<uint8_t>>& out) {
        uint64_t m = 0, n = 0;
        if (!u64(m) || m != magic || !u64(n) || n > 65536) return false;
        out.resize(size_t(n));
        for (auto& one : out) { uint64_t b = 0; if (!u64(b) || b > size - i) return false; one.assign(at + i, at + i + b); i += size_t(b); }
        return true;
    };
    all.clear(); objects.clear();
    if (!at || !list(kStateMagic, all)) return false;
    if (i == size) return true;
    if (!list(kObjectsMagic, objects)) return false;
    uint64_t magic = 0, n = 0;
    if (i == size || !members) return true;
    if (!u64(magic) || magic != kMembersMagic || !u64(n) || n > size - i) return false;
    members->assign(at + i, at + i + n);
    i += size_t(n);
    return true;
}
// What waits, of a state that has its members: each inside cable's packets end to end. The packet sizes are the plan's.
inline bool read_waiting(const uint8_t* at, size_t size, const std::vector<Cable>& cables, std::vector<std::vector<uint8_t>>& waiting) {
    std::vector<std::vector<uint8_t>> rows, objects;
    std::vector<uint8_t> members;
    MemoryOutputArchive before;
    if (!read_states(at, size, rows, objects, &members) || !write_states(rows, objects, before)) return false;
    size_t i = before.bytes.size() + 16 + members.size();
    const auto u64 = [&](uint64_t& v) { if (i > size || size - i < 8) return false; std::memcpy(&v, at + i, 8); i += 8; return true; };
    uint64_t magic = 0, n = 0;
    if (!u64(magic) || magic != kWaitingMagic || !u64(n) || n != cables.size()) return false;
    waiting.assign(cables.size(), {});
    for (size_t c = 0; c < cables.size(); ++c) {
        if (!u64(n) || n > cables[c].slots || n * cables[c].bytes > size - i) return false;
        waiting[c].assign(at + i, at + i + size_t(n) * cables[c].bytes);
        i += size_t(n) * cables[c].bytes;
    }
    return true;
}
}  // namespace nodus::fused
