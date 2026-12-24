#pragma once
// Rows as work that travels: what one instance sends another so that a stretch of its rows runs there. A row goes as its
// source (every project file it is made from, as its version record has them, plugin_versions.h) and is compiled where it
// lands, so it runs on whatever processor and system that is. A WorkItem (nodus_work_records.h) says one of three things by
// its `definition`; each is answered under the item's id.
//
//   kDescribeWorker   nothing in; the answer's row_output is a line of text, "os=linux arch=aarch64 threads=4 source=1 gpu=0"
//   kBuildRow         inputs: the row's key (U64[1]), then its parcel (U8), or no parcel to ask whether the row is there
//   kRunRows          inputs: a RowProgram (U8), then the tensors the first row finds on its stack, bottom first;
//                     the answer's row_output is the list of tensors the last row leaves (encode_tensors)
//
// A row that travels keeps nothing between runs that matters: every run gets its saved settings and its inputs, no more.
#include "nodus_work_records.h"
#include "plugin_versions.h"
#include "tool_api.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace nodus::work {
using link::Reader;
using link::TensorBytes;
using link::WorkItem;
using link::WorkOutputs;
using link::Writer;

constexpr uint64_t kDescribeWorker = 0x5F4B524F57534149ull, kBuildRow = 0x5F524F575F544C42ull, kRunRows = 0x5F524F575F4E5552ull;
enum RowStatus : uint64_t { kRowDone = 0, kRowMissing = 2, kRowWrongOrder = 3, kRowFailed = 4, kRowRefused = 5, kRowNotBuilt = 6 };

// One row: `key` is its parcel's, `settings` its saved state.
struct RowSpec { uint64_t key = 0; std::vector<uint8_t> settings; };
struct RowProgram { std::vector<RowSpec> rows; };

inline std::vector<uint8_t> encode_program(const RowProgram& p) {
    Writer w; w.u(0x31475052, 4); w.u(p.rows.size());
    for (const auto& r : p.rows) { w.u(r.key); w.blob(r.settings); }
    return w.b;
}
inline bool decode_program(const std::vector<uint8_t>& b, RowProgram& p) {
    Reader r(b); if (r.u(4) != 0x31475052) return false;
    p = {};
    for (uint64_t i = 0, n = r.u(); i < n && r.ok; ++i) { RowSpec s; s.key = r.u(); s.settings = r.blob(); p.rows.push_back(std::move(s)); }
    return r.ok && r.at == b.size() && !p.rows.empty() && p.rows.size() <= 1024;
}
inline std::vector<uint8_t> encode_tensors(const std::vector<TensorBytes>& all) {
    Writer w; w.u(all.size());
    for (const auto& t : all) link::write_tensor(w, t);
    return w.b;
}
inline bool decode_tensors(const std::vector<uint8_t>& b, std::vector<TensorBytes>& all) {
    Reader r(b); all.clear();
    for (uint64_t i = 0, n = r.u(); i < n && r.ok; ++i) all.push_back(link::read_tensor(r));
    return r.ok && r.at == b.size();
}
inline TensorBytes bytes_tensor(std::vector<uint8_t> b) { TensorBytes t; t.dtype = NODUS_DTYPE_U8; t.shape = {b.size()}; t.bytes = std::move(b); return t; }

// ---- a row's source ------------------------------------------------------------------------------------------------
// `main` and the files' names are relative to the checkout. Line ends are taken out of the question: the same source has
// the same key on every system.
struct RowParcel {
    std::string main;
    std::map<std::string, std::string> files;
    bool ok() const { return !main.empty() && files.count(main); }
    uint64_t key() const {
        const auto b = encode();
        const auto d = link::hmac_sha256(link::Key{}, b.data(), b.size());
        return link::get_le(d.data(), 8) | 1;
    }
    std::vector<uint8_t> encode() const {
        Writer w; w.u(0x31435052, 4); w.str(main); w.u(files.size());
        for (const auto& [name, text] : files) { w.str(name); w.str(text); }
        return w.b;
    }
    bool decode(const std::vector<uint8_t>& b) {
        Reader r(b); if (r.u(4) != 0x31435052) return false;
        *this = {}; main = r.str();
        for (uint64_t i = 0, n = r.u(); i < n && r.ok; ++i) { auto name = r.str(); files[name] = r.str(); }
        return r.ok && r.at == b.size() && ok();
    }
};
// A name that stays inside the folder it is written under.
inline bool row_file_name_ok(const std::string& n) {
    if (n.empty() || n.size() > 400 || n[0] == '/' || n.find_first_of(":\\\r\n\"") != std::string::npos) return false;
    std::string part;
    for (size_t i = 0; i <= n.size(); ++i) {
        if (i < n.size() && n[i] != '/') { part += n[i]; continue; }
        if (part.empty() || part == "." || part == "..") return false;
        part.clear();
    }
    return true;
}
// The parcel of a recorded version: its files out of the checkout's Git, in one read. Empty with why when there is none.
inline RowParcel parcel_of_version(const std::filesystem::path& repo, const std::string& version, std::string& why) {
    RowParcel p;
    const std::string git = "git -C \"" + repo.generic_string() + "\" ";
    if (version.size() != 40 || version.find_first_not_of("0123456789abcdef") != std::string::npos) { why = "the row has no version record"; return p; }
    std::string said, tar;
    if (!plugin_versions::run(git + "log -1 --format=%B " + version, &said) || !plugin_versions::run(git + "archive --format=tar " + version, &tar)) { why = "Git has no version " + version; return p; }
    const size_t at = said.find("Source: ");
    if (at == std::string::npos) { why = "the version names no source"; return p; }
    std::string source = said.substr(at + 8, said.find_first_of("\r\n", at) - at - 8);
    for (size_t i = 0; i + 512 <= tar.size();) {
        const char* h = tar.data() + i;
        if (!h[0]) break;
        std::string name(h, strnlen(h, 100));
        if (h[345]) name = std::string(h + 345, strnlen(h + 345, 155)) + "/" + name;
        const size_t n = size_t(std::strtoull(std::string(h + 124, 12).c_str(), nullptr, 8));
        if (i + 512 + n > tar.size() + 1024) { why = "the version could not be read whole"; return {}; }
        if (h[156] == '0' || !h[156]) {
            std::string text = tar.substr(i + 512, n);
            text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
            // The main source is the file the recorded path ends in; the longest such name is the one meant.
            if (source.size() > name.size() && source.compare(source.size() - name.size(), name.size(), name) == 0 && source[source.size() - name.size() - 1] == '/' && name.size() > p.main.size()) p.main = name;
            p.files[name] = std::move(text);
        }
        i += 512 + (n + 511) / 512 * 512;
    }
    if (!p.ok()) why = "the version lacks its main source";
    return p;
}

// ---- platform region: how this machine's shell takes a quoted command ----
#if defined(_WIN32)
inline std::string quoted_command(const std::string& c) { return "\"" + c + "\""; }   // cmd takes the outermost pair away
#else
inline std::string quoted_command(const std::string& c) { return c; }
#endif
// ---- end platform region ----

// A parcel's files written under `folder`/<its key> and built there by the row builder (nodus_row_build), as a row
// worker builds one: the library it made, or "" with what was said last.
inline std::string build_parcel(const RowParcel& parcel, const std::filesystem::path& folder, const std::string& builder, std::string& said) {
    namespace fs = std::filesystem;
    char name[17];
    std::snprintf(name, sizeof(name), "%016llx", static_cast<unsigned long long>(parcel.key()));
    const fs::path root = fs::absolute(folder) / name;
    std::error_code e;
    for (const auto& [file, text] : parcel.files) {
        if (!row_file_name_ok(file)) { said = "one of its files has no usable name"; return {}; }
        const fs::path at = root / fs::path(file);
        fs::create_directories(at.parent_path(), e);
        std::ofstream out(at, std::ios::binary);
        out << text;
        if (!out) { said = "its source could not be written"; return {}; }
    }
    const bool good = plugin_versions::run(quoted_command("\"" + builder + "\" \"" + (root / parcel.main).generic_string() + "\" \"--repo=" + root.generic_string() + "\" 2>&1"), &said);
    const size_t at = said.rfind("\nlibrary ");
    if (!good || at == std::string::npos) {
        if (said.size() > 6000) said = said.substr(said.size() - 6000);
        return {};
    }
    const size_t from = at + 9;
    return said.substr(from, said.find_first_of("\r\n", from) - from);
}

// Is the source in the checkout what this library was built from? Shared headers may have moved on: they are the host's too.
inline bool built_from_here(const std::filesystem::path& repo, const std::string& library, std::string& why) {
    const auto was = parcel_of_version(repo, plugin_versions::version_of(library), why);
    if (!was.ok()) return false;
    for (const auto& [file, text] : was.files) {
        if (file.rfind("include/", 0) == 0 || (file.size() > 3 && file.compare(file.size() - 3, 3, ".py") == 0)) continue;
        std::string now = plugin_versions::text_of(repo / file);
        now.erase(std::remove(now.begin(), now.end(), '\r'), now.end());
        if (now != text) { why = "it runs an older " + file + " than the one here"; return false; }
    }
    return true;
}

// ---- what a worker lets itself be sent -------------------------------------------------------------------------------
struct RowWorkerSettings {
    static constexpr uint32_t kMagic = 0x31575257u;
    uint32_t threads = 0;         // 0: one for each processor
    uint32_t pending = 64;        // orders held here; the rest wait on their cable
    std::string folder;           // where parcels are unpacked and built, and built rows are kept
    std::string builder;          // the row builder's program (nodus_row_build)
    bool serialize(OutputArchive& out) const {
        const uint32_t head[] = {kMagic, 1, threads, pending, uint32_t(folder.size()), uint32_t(builder.size())};
        return out.write(head, sizeof(head)) && out.write(folder.data(), folder.size()) && out.write(builder.data(), builder.size());
    }
    bool deserialize(InputArchive& in) {
        uint32_t head[6] = {};
        if (!in.read(head, sizeof(head)) || head[0] != kMagic || head[1] != 1 || head[2] > 256 || !head[3] || head[3] > 65536 || !head[4] || head[4] > 4096 || !head[5] || head[5] > 4096) return false;
        RowWorkerSettings s; s.threads = head[2]; s.pending = head[3]; s.folder.resize(head[4]); s.builder.resize(head[5]);
        if (!in.read(s.folder.data(), s.folder.size()) || !in.read(s.builder.data(), s.builder.size())) return false;
        if (s.folder.find_first_of("\"\r\n") != std::string::npos || s.builder.find_first_of("\"\r\n") != std::string::npos) return false;
        *this = std::move(s); return true;
    }
};

// ---- the stretch of rows a table may hand over (work_shift.cpp) --------------------------------------------------------
struct ShiftRow { std::string name, library, version; std::vector<uint8_t> settings; };
struct WorkShiftSettings {
    static constexpr uint32_t kMagic = 0x31465357u;
    std::string repo;             // the checkout whose Git holds the rows' versions
    std::vector<ShiftRow> rows;
    uint32_t pending = 64;        // items held at once, here and away
    uint32_t proofs = 3;          // items run on both sides, and compared, before a stretch is trusted
    double tolerance = 1e-6;      // how far a floating value may differ from this machine's, relative to its size
    double patience_ms = 0;       // longest an item may be away before staying here is preferred; 0: as long as it takes
    uint32_t route = 0;           // 0: away whenever there is room away; 1: by expected wait, away once staying here would take longer
    double lean = 1;              // route 1: above 1 sends away sooner, below 1 keeps work here longer
    // Whether these are the same stretch, rows and limits, whatever the route and lean (those may change under a running shift).
    bool same_stretch(const WorkShiftSettings& o) const {
        if (repo != o.repo || rows.size() != o.rows.size() || pending != o.pending || proofs != o.proofs || tolerance != o.tolerance || patience_ms != o.patience_ms) return false;
        for (size_t i = 0; i < rows.size(); ++i)
            if (rows[i].name != o.rows[i].name || rows[i].library != o.rows[i].library || rows[i].version != o.rows[i].version || rows[i].settings != o.rows[i].settings) return false;
        return true;
    }
    bool serialize(OutputArchive& out) const {
        Writer w; w.u(kMagic, 4); w.u(1, 4); w.str(repo); w.u(rows.size());
        for (const auto& r : rows) { w.str(r.name); w.str(r.library); w.str(r.version); w.blob(r.settings); }
        w.u(pending); w.u(proofs);
        const double v[] = {tolerance, patience_ms, double(route), lean};
        w.blob(v, sizeof(v));
        const uint64_t n = w.b.size();
        return out.write(&n, sizeof(n)) && out.write(w.b.data(), w.b.size());
    }
    bool deserialize(InputArchive& in) {
        uint64_t n = 0;
        if (!in.read(&n, sizeof(n)) || n < 16 || n > (uint64_t(64) << 20)) return false;
        std::vector<uint8_t> b(static_cast<size_t>(n));
        if (!in.read(b.data(), b.size())) return false;
        Reader r(b); WorkShiftSettings s;
        if (r.u(4) != kMagic || r.u(4) != 1) return false;
        s.repo = r.str();
        for (uint64_t i = 0, c = r.u(); i < c && r.ok; ++i) { ShiftRow x; x.name = r.str(); x.library = r.str(); x.version = r.str(); x.settings = r.blob(); s.rows.push_back(std::move(x)); }
        s.pending = uint32_t(r.u()); s.proofs = uint32_t(r.u());
        const auto v = r.blob();
        if (!r.ok || (v.size() != 16 && v.size() != 32) || !s.pending || s.pending > 65536 || s.rows.empty() || s.rows.size() > 1024 || s.repo.find('"') != std::string::npos) return false;
        std::memcpy(&s.tolerance, v.data(), 8); std::memcpy(&s.patience_ms, v.data() + 8, 8);
        if (v.size() == 32) {         // saved before route and lean were added: 16 bytes, route 0, lean 1
            double route = 0, lean = 1;
            std::memcpy(&route, v.data() + 16, 8); std::memcpy(&lean, v.data() + 24, 8);
            if (!(route == 0 || route == 1) || !std::isfinite(lean) || lean <= 0) return false;
            s.route = uint32_t(route); s.lean = lean;
        }
        *this = std::move(s); return true;
    }
};
}  // namespace nodus::work
