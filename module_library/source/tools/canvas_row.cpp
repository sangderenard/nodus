// canvas_row: a table row that holds a whole canvas (include/canvas_row_tool.h). The row tool's source, in the module
// library: the Menu lists it, the canvas compiler inlines it, and it builds as its own plugin.
// docs/MESH_CANVAS_UP_PORTS_2026-11-21.md, stage 3.
#include "canvas_row_tool.h"
#include "nodus_headless_abi.h"
#include "stack_pack.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace nodus::canvas_row {

namespace {
// Saved state: magic "NCR1". Version 3: role (u32), publish interval (u32), mesh (u32 0/1), reader count (u32) and
// reader kids (32 bytes each), writer kid length (u32, 0 or 32) and kid, last generation taken (u64), snapshot byte
// count (u64), the snapshot (CanvasRow::snapshot). Read only: version 2 (role, interval, snapshot) and version 1 (a
// bare canvas file, a host).
constexpr uint32_t kCanvasRowMagic = 0x3152434E, kCanvasRowVersion = 4;   // v4: v3, then the held tokens
constexpr size_t kKidBytes = 32;
constexpr uint32_t kMaxReaders = 4096;
constexpr uint32_t kSnapshotMagic = 0x3153434E, kSnapshotVersion = 2;
constexpr uint64_t kCanvasRowMaxBytes = uint64_t(1) << 32;
constexpr int32_t kMetaRecordWords = 16;            // GP_META_RECORD_WORDS
constexpr int32_t kMetaRecordsKept = 1024;          // a group FIFO's ring (table_abi_meta_feed.inl)

// The canvas file the headless graph reads and writes, in a private scratch name for this one call: this process's too,
// since a library stands at the same address in every process that has it.
std::filesystem::path scratch_path() {
    static std::atomic<uint64_t> serial{0};
    std::error_code ec;
    auto dir = std::filesystem::temp_directory_path(ec);
    if (ec) dir = std::filesystem::current_path();
#ifdef _WIN32
    const int process = _getpid();
#else
    const int process = static_cast<int>(getpid());
#endif
    char name[112];
    std::snprintf(name, sizeof(name), "nodus_canvas_row_%d_%p_%llu.nodus.txt", process, static_cast<void*>(&serial),
                  static_cast<unsigned long long>(serial.fetch_add(1)));
    return dir / name;
}

// A save writes the canvas file and, beside it, <file>.modules/ (its tables' serialized state: the container table's
// rope ids, which a meta group's members resolve through). A snapshot carries both; these move the folder in and out.
std::filesystem::path modules_of(const std::filesystem::path& file) { return file.string() + ".modules"; }
void remove_saved(const std::filesystem::path& file) {
    std::error_code ec;
    std::filesystem::remove(file, ec);
    std::filesystem::remove_all(modules_of(file), ec);
}

// A table file a snapshot names, kept inside the modules folder it is written to. The name comes from a peer, so it
// must be relative with no root name ("D:") and no root directory ("\x", "/x"): on Windows those are not
// is_absolute(), yet base / rel leaves base (review eba4505a). No component may climb out, no ':' may name a stream,
// and the joined path must still begin with the base.
bool contained_in(const std::filesystem::path& base, const std::string& name) {
    // Snapshot names are written with '/' (generic_string); a backslash is a separator on Windows and a name character
    // elsewhere, so a peer's name holding one is refused everywhere: what stays inside on Linux escapes on Windows.
    if (name.empty() || name.find_first_of(std::string(":\\") + char(0)) != std::string::npos) return false;
    const std::filesystem::path rel(name);
    if (rel.is_absolute() || rel.has_root_name() || rel.has_root_directory()) return false;
    for (const auto& part : rel) if (part == "..") return false;
    const auto b = base.lexically_normal();
    const auto t = (base / rel).lexically_normal();
    const auto [bi, ti] = std::mismatch(b.begin(), b.end(), t.begin(), t.end());
    return bi == b.end() && ti != t.end();
}

template <typename T> void put(std::vector<uint8_t>& out, const T& v) {
    const auto* b = reinterpret_cast<const uint8_t*>(&v);
    out.insert(out.end(), b, b + sizeof(T));
}
struct Reader {
    const std::vector<uint8_t>& bytes;
    size_t at = 0;
    template <typename T> bool get(T& v) {
        if (sizeof(T) > bytes.size() - at) return false;
        std::memcpy(&v, bytes.data() + at, sizeof(T));
        at += sizeof(T);
        return true;
    }
    bool take(size_t n, const uint8_t*& p) {
        if (n > bytes.size() - at) return false;
        p = bytes.data() + at;
        at += n;
        return true;
    }
};
}  // namespace

CanvasRow::CanvasRow() = default;
CanvasRow::~CanvasRow() { release(); }

void CanvasRow::release() {
    if (canvas_) nodus_headless_destroy(canvas_);
    canvas_ = nullptr;
    for (const Port& p : ports_) {          // a held tensor is the row's: freed with it
        uint64_t h = 0;
        if (p.tensor && p.held.size() == sizeof(h)) { std::memcpy(&h, p.held.data(), sizeof(h)); if (h) nodus_tensor_destroy(h); }
    }
    ports_.clear();
    if (held_state_) nodus_tensor_destroy(held_state_);
    held_state_ = 0;
}

void CanvasRow::initialize(const ToolInitContext& ctx) {
    if (ctx.serialized_path && ctx.serialized_path[0] != '\0') {
        FileInputArchive in(ctx.serialized_path);
        if (in.ok()) deserialize(in);
    }
}

void CanvasRow::shutdown() { release(); }

// The canvas's snapshot: its file, and every meta group's records still in its ring, oldest first.
std::vector<uint8_t> CanvasRow::snapshot() const {
    if (!canvas_) return held_snapshot_;
    std::vector<uint8_t> canvas;
    const auto path = scratch_path();
    std::vector<std::pair<std::string, std::vector<uint8_t>>> files;
    if (nodus_headless_save_file(canvas_, path.string().c_str())) {
        {
            std::ifstream in(path, std::ios::binary);
            canvas.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        std::error_code ec;
        const auto dir = modules_of(path);
        for (std::filesystem::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            if (!it->is_regular_file(ec)) continue;
            std::ifstream in(it->path(), std::ios::binary);
            files.emplace_back(std::filesystem::relative(it->path(), dir, ec).generic_string(),
                               std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()));
        }
    }
    remove_saved(path);
    if (canvas.empty()) return held_snapshot_;
    std::vector<uint8_t> out;
    put(out, kSnapshotMagic);
    put(out, kSnapshotVersion);
    put(out, static_cast<uint64_t>(canvas.size()));
    out.insert(out.end(), canvas.begin(), canvas.end());
    put(out, static_cast<uint32_t>(files.size()));
    for (const auto& f : files) {
        put(out, static_cast<uint32_t>(f.first.size()));
        out.insert(out.end(), f.first.begin(), f.first.end());
        put(out, static_cast<uint64_t>(f.second.size()));
        out.insert(out.end(), f.second.begin(), f.second.end());
    }
    const int32_t groups = std::max(0, nodus_headless_meta_count(canvas_));
    put(out, static_cast<uint32_t>(groups));
    std::vector<uint64_t> words(static_cast<size_t>(kMetaRecordsKept) * kMetaRecordWords);
    for (int32_t g = 0; g < groups; ++g) {
        const uint64_t id = nodus_headless_meta_id_at(canvas_, g);
        uint64_t head = 0;
        const int32_t n = id ? nodus_headless_meta_read_records(canvas_, id, 0, words.data(), kMetaRecordsKept, &head) : 0;
        const uint32_t kept = static_cast<uint32_t>(std::max(0, n));
        put(out, id);
        put(out, kept);
        const auto* b = reinterpret_cast<const uint8_t*>(words.data());
        out.insert(out.end(), b, b + static_cast<size_t>(kept) * kMetaRecordWords * sizeof(uint64_t));
    }
    return out;
}

// A snapshot becomes the canvas this row holds: a nested graph of its own, its meta groups carrying the snapshot's
// records; a host's canvas ports become the row's ports.
bool CanvasRow::adopt(const std::vector<uint8_t>& snap) {
    Reader r{snap};
    uint32_t magic = 0, version = 0;
    uint64_t canvas_size = 0;
    const uint8_t* canvas_bytes = nullptr;
    if (!r.get(magic) || magic != kSnapshotMagic || !r.get(version) || version != kSnapshotVersion ||
        !r.get(canvas_size) || !canvas_size || !r.take(static_cast<size_t>(canvas_size), canvas_bytes))
        return false;
    const auto path = scratch_path();
    bool loaded = false;
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(canvas_bytes), static_cast<std::streamsize>(canvas_size));
        loaded = out.good();
    }
    uint32_t file_count = 0;
    if (!r.get(file_count)) loaded = false;
    for (uint32_t f = 0; loaded && f < file_count; ++f) {
        uint32_t name_size = 0;
        uint64_t size = 0;
        const uint8_t* name = nullptr;
        const uint8_t* bytes = nullptr;
        if (!r.get(name_size) || name_size > 4096 || !r.take(name_size, name) || !r.get(size) ||
            !r.take(static_cast<size_t>(size), bytes)) { loaded = false; break; }
        const std::string rel(reinterpret_cast<const char*>(name), name_size);
        if (!contained_in(modules_of(path), rel)) { loaded = false; break; }
        const auto target = modules_of(path) / std::filesystem::path(rel);
        std::error_code ec;
        std::filesystem::create_directories(target.parent_path(), ec);
        std::ofstream out(target, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes), static_cast<std::streamsize>(size));
        loaded = out.good();
    }
    NodusHeadlessGraph* graph = loaded ? nodus_headless_create() : nullptr;
    if (graph) loaded = nodus_headless_load_file(graph, path.string().c_str()) != 0;
    remove_saved(path);
    if (!graph) return false;
    uint32_t groups = 0;
    if (!loaded || !r.get(groups)) { nodus_headless_destroy(graph); return false; }
    for (uint32_t g = 0; g < groups; ++g) {
        uint64_t id = 0;
        uint32_t n = 0;
        const uint8_t* recs = nullptr;
        if (!r.get(id) || !r.get(n) || !r.take(static_cast<size_t>(n) * kMetaRecordWords * sizeof(uint64_t), recs)) {
            nodus_headless_destroy(graph);
            return false;
        }
        if (n) {
            std::vector<uint64_t> words(static_cast<size_t>(n) * kMetaRecordWords);
            std::memcpy(words.data(), recs, words.size() * sizeof(uint64_t));
            nodus_headless_meta_append_records(graph, id, words.data(), static_cast<int32_t>(n));
        }
    }
    std::vector<Port> ports;
    if (role_ == CanvasRowRole::Host) {
        const int32_t n = nodus_headless_canvas_port_count(graph);
        for (int32_t i = 0; i < n; ++i) {
            char name[128] = {};
            int32_t direction = 0, contact = 0, up = 0;
            if (!nodus_headless_canvas_port_at(graph, i, name, sizeof(name), &direction, &contact, &up)) continue;
            if (direction == 2) continue;       // GP_CANVAS_PORT_HOOK: the canvas's own, served by its host; no row port
            if (is_ring_port(name)) continue;   // the stack's way in and out (ring_in, ring_out): no row port
            Port p;
            p.name = name;
            p.contact = contact;
            p.into_canvas = direction == 1;     // GP_CANVAS_PORT_IN
            p.tensor = nodus_headless_canvas_port_carries_tensors(graph, name) == 1;
            ports.push_back(std::move(p));
        }
        if (ports.size() > 63) { nodus_headless_destroy(graph); return false; }   // GP_CANVAS_ROW_PORT_STRIDE, less "state"
    }
    release();
    canvas_ = graph;
    ports_ = std::move(ports);
    ports_seen_ = role_ == CanvasRowRole::Host ? nodus_headless_canvas_port_count(graph) : 0;
    held_snapshot_ = snap;
    return true;
}

void* CanvasRow::nested_canvas() {
    if (role_ != CanvasRowRole::Host || !canvas_) return nullptr;
    if (publish_every_) return canvas_;     // "state" follows the canvas ports: they stay as adopted
    const int32_t n = nodus_headless_canvas_port_count(canvas_);
    for (; ports_seen_ < n && ports_.size() < 63; ++ports_seen_) {
        char name[128] = {};
        int32_t direction = 0, contact = 0, up = 0;
        if (!nodus_headless_canvas_port_at(canvas_, ports_seen_, name, sizeof(name), &direction, &contact, &up)) break;
        if (direction == 2) continue;       // GP_CANVAS_PORT_HOOK: no row port
        if (is_ring_port(name)) continue;   // the stack's way in and out: no row port
        Port p;
        p.name = name;
        p.contact = contact;
        p.into_canvas = direction == 1;     // GP_CANVAS_PORT_IN
        p.tensor = nodus_headless_canvas_port_carries_tensors(canvas_, name) == 1;
        ports_.push_back(std::move(p));
    }
    return canvas_;
}

bool CanvasRow::serialize(OutputArchive& out) const {
    // Rebuilt from the canvas held, a replica's too: its meta groups hold the records the snapshot carried. A replica
    // that has received nothing yet saves its role alone.
    const std::vector<uint8_t> snap = snapshot();
    if (snap.empty() && role_ == CanvasRowRole::Host) {               // a host that holds no canvas has nothing to save
        if (canvas_) std::fprintf(stderr, "[canvas row] THE CANVAS THIS ROW HOLDS COULD NOT BE SAVED: the file being written will not have it\n");
        return false;
    }
    const uint32_t head[4] = {kCanvasRowMagic, kCanvasRowVersion, static_cast<uint32_t>(role_), publish_every_};
    const uint32_t mesh[2] = {mesh_ ? 1u : 0u, static_cast<uint32_t>(readers_.size() / kKidBytes)};
    const uint32_t writer_size = static_cast<uint32_t>(writer_.size());
    const uint64_t size = snap.size();
    return out.write(head, sizeof(head)) && out.write(mesh, sizeof(mesh)) && out.write(readers_.data(), readers_.size()) &&
           out.write(&writer_size, sizeof(writer_size)) && out.write(writer_.data(), writer_.size()) &&
           out.write(&last_generation_, sizeof(last_generation_)) && out.write(&size, sizeof(size)) &&
           out.write(snap.data(), snap.size()) && [&] {
               std::vector<uint8_t> held;
               return write_held(held) && out.write(held.data(), held.size());
           }();
}

bool CanvasRow::deserialize(InputArchive& in) {
    uint32_t head[2] = {};
    if (!in.read(head, sizeof(head)) || head[0] != kCanvasRowMagic || head[1] < 1 || head[1] > kCanvasRowVersion) return false;
    uint32_t role = 0, every = 0;
    if (head[1] >= 2 && (!in.read(&role, sizeof(role)) || !in.read(&every, sizeof(every)) || role > 1)) return false;
    bool mesh = false;
    std::vector<uint8_t> readers, writer;
    uint64_t last_generation = 0;
    if (head[1] >= 3) {
        uint32_t m[2] = {};
        uint32_t writer_size = 0;
        if (!in.read(m, sizeof(m)) || m[0] > 1 || m[1] > kMaxReaders) return false;
        readers.resize(static_cast<size_t>(m[1]) * kKidBytes);
        if (!in.read(readers.data(), readers.size()) || !in.read(&writer_size, sizeof(writer_size)) ||
            (writer_size != 0 && writer_size != kKidBytes)) return false;
        writer.resize(writer_size);
        if (!in.read(writer.data(), writer.size()) || !in.read(&last_generation, sizeof(last_generation))) return false;
        mesh = m[0] == 1;
    }
    uint64_t size = 0;
    if (!in.read(&size, sizeof(size)) || size > kCanvasRowMaxBytes) return false;
    if (!size) {                            // a replica that has received nothing yet, or holds no readable canvas
        if (head[1] < 2 || role != static_cast<uint32_t>(CanvasRowRole::Replica)) return false;
        release();
        held_snapshot_.clear();
        role_ = CanvasRowRole::Replica;
        publish_every_ = 0;
        mesh_ = false;
        readers_.clear();
        writer_ = std::move(writer);
        last_generation_ = last_generation;
        readable_ = false;
        return true;
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    if (!in.read(bytes.data(), bytes.size())) return false;
    std::vector<uint8_t> held;              // v4: the tokens in custody, read whole and parsed after the adopt
    if (head[1] >= 4) {
        uint32_t ports = 0;
        if (!in.read(&ports, sizeof(ports)) || ports > 64) return false;
        put(held, ports);
        for (uint32_t i = 0; i < ports; ++i) {
            uint8_t kind = 0;
            if (!in.read(&kind, 1) || kind > 2) return false;
            held.push_back(kind);
            if (kind == 1) {
                uint32_t n = 0;
                if (!in.read(&n, sizeof(n)) || n > 4096) return false;
                put(held, n);
                const size_t at = held.size();
                held.resize(at + n);
                if (!in.read(held.data() + at, n)) return false;
            } else if (kind == 2) {
                int32_t dtype = 0;
                uint32_t rank = 0;
                if (!in.read(&dtype, sizeof(dtype)) || !in.read(&rank, sizeof(rank)) || rank > 8) return false;
                put(held, dtype);
                put(held, rank);
                for (uint32_t r = 0; r < rank; ++r) {
                    uint64_t d = 0;
                    if (!in.read(&d, sizeof(d))) return false;
                    put(held, d);
                }
                uint64_t n = 0;
                if (!in.read(&n, sizeof(n)) || n > kCanvasRowMaxBytes) return false;
                put(held, n);
                const size_t at = held.size();
                held.resize(at + static_cast<size_t>(n));
                if (!in.read(held.data() + at, static_cast<size_t>(n))) return false;
            }
        }
    }
    if (head[1] == 1) {                     // a bare canvas file: a host snapshot with no records
        std::vector<uint8_t> snap;
        put(snap, kSnapshotMagic);
        put(snap, kSnapshotVersion);
        put(snap, size);
        snap.insert(snap.end(), bytes.begin(), bytes.end());
        put(snap, uint32_t(0));             // no table files
        put(snap, uint32_t(0));             // no meta groups
        bytes = std::move(snap);
    }
    const CanvasRowRole previous_role = role_;
    const uint32_t previous_every = publish_every_;
    role_ = static_cast<CanvasRowRole>(role);
    publish_every_ = every;
    if (adopt(bytes)) {
        mesh_ = mesh;
        readers_ = std::move(readers);
        writer_ = std::move(writer);
        last_generation_ = last_generation;
        readable_ = role_ == CanvasRowRole::Replica;
        if (!held.empty() && !restore_held(held)) return false;
        return true;
    }
    role_ = previous_role;
    publish_every_ = previous_every;
    return false;
}

// The tokens in custody. A held tensor is saved as its contents; if it cannot be described or read whole the save
// fails, rather than writing a process-local handle or invented bytes (review eba4505a).
bool CanvasRow::write_held(std::vector<uint8_t>& out) const {
    put(out, static_cast<uint32_t>(ports_.size()));
    for (const Port& p : ports_) {
        uint64_t h = 0;
        NodusTensorDesc d{};
        if (p.held.empty()) { out.push_back(0); continue; }
        if (p.tensor) {
            // A tensor in custody that can no longer be read (its maker took it back), or is too large to keep, is not
            // saved: the port is saved as holding nothing. It was once the whole row that was not saved, and with it
            // the canvas it holds, after which the file would not load (2026-12-24).
            if (p.held.size() == sizeof(h)) std::memcpy(&h, p.held.data(), sizeof(h));
            if (!h || nodus_tensor_describe(h, &d) != NODUS_OK || d.rank > 8 || d.total_bytes > kCanvasRowMaxBytes) {
                std::fprintf(stderr, "[canvas row] port %s: the tensor it held could not be saved, so the port is saved empty\n", p.name.c_str());
                out.push_back(0);
                continue;
            }
            out.push_back(2);
            put(out, static_cast<int32_t>(d.dtype));
            put(out, static_cast<uint32_t>(d.rank));
            for (uint32_t r = 0; r < d.rank; ++r) put(out, static_cast<uint64_t>(d.shape[r]));
            put(out, static_cast<uint64_t>(d.total_bytes));
            const size_t at = out.size();
            out.resize(at + static_cast<size_t>(d.total_bytes));
            if (d.total_bytes && nodus_tensor_read(h, 0, out.data() + at, static_cast<size_t>(d.total_bytes)) !=
                                     static_cast<int64_t>(d.total_bytes))
                return false;      // read part way: what is written so far cannot be taken back
            continue;
        }
        out.push_back(1);
        put(out, static_cast<uint32_t>(p.held.size()));
        out.insert(out.end(), p.held.begin(), p.held.end());
    }
    return true;
}

bool CanvasRow::restore_held(const std::vector<uint8_t>& held) {
    Reader r{held};
    uint32_t ports = 0;
    if (!r.get(ports)) return false;
    for (uint32_t i = 0; i < ports; ++i) {
        uint8_t kind = 0;
        if (!r.get(kind)) return false;
        Port* p = i < ports_.size() ? &ports_[i] : nullptr;   // a port the canvas no longer has: its token is dropped
        if (kind == 1) {
            uint32_t n = 0;
            const uint8_t* b = nullptr;
            if (!r.get(n) || !r.take(n, b)) return false;
            if (p) p->held.assign(b, b + n);
        } else if (kind == 2) {
            int32_t dtype = 0;
            uint32_t rank = 0;
            if (!r.get(dtype) || !r.get(rank) || rank > 8) return false;
            uint64_t shape[8] = {};
            for (uint32_t k = 0; k < rank; ++k) if (!r.get(shape[k])) return false;
            uint64_t n = 0;
            const uint8_t* b = nullptr;
            if (!r.get(n) || !r.take(static_cast<size_t>(n), b)) return false;
            if (!p) continue;
            const uint64_t t = nodus_tensor_create(dtype, rank, shape);
            if (!t || (n && nodus_tensor_write(t, 0, b, static_cast<size_t>(n)) != static_cast<int64_t>(n))) {
                if (t) nodus_tensor_destroy(t);
                return false;
            }
            p->held.resize(sizeof(t));
            std::memcpy(p->held.data(), &t, sizeof(t));
        }
    }
    return true;
}

int32_t CanvasRow::row_port_count() const {
    if (role_ == CanvasRowRole::Replica) return 1;
    return static_cast<int32_t>(ports_.size()) + (publish_every_ ? 1 : 0);
}

ToolRowPort CanvasRow::row_port(int32_t index) const {
    const int32_t count = row_port_count();
    if (index < 0 || index >= count) return ToolRowPort{};
    const float y = (static_cast<float>(index) + 0.5f) / static_cast<float>(count);
    if (role_ == CanvasRowRole::Replica) return ToolRowPort{ToolPortKind::Argument, 0.0f, y, "state", 8};
    if (index == static_cast<int32_t>(ports_.size())) return ToolRowPort{ToolPortKind::Return, 1.0f, y, "state", 8};
    const auto& p = ports_[static_cast<size_t>(index)];
    return ToolRowPort{p.into_canvas ? ToolPortKind::Argument : ToolPortKind::Return, p.into_canvas ? 0.0f : 1.0f, y,
                       p.name.c_str(), 0};
}

void CanvasRow::execute_stack(ToolStackContext& context) {
    context.succeeded = false;
    if (role_ == CanvasRowRole::Replica) replicate(context);
    else if (canvas_) host(context);
}

// A declared canvas boundary forwards the token extent of its actual
// child-side FIFO. The cached index is checked against the declared root
// contact because graph editing can move or replace edges. Query its current
// configured width so a contract change is reflected without a new row.
size_t CanvasRow::token_bytes(Port& p) const {
    const auto root=nodus_headless_canvas_root_module(canvas_);
    const auto matches=[&](int32_t edge) {
        GP_CanvasEdgeDesc desc{};
        int32_t type{};
        return edge>=0 && nodus_headless_get_edge(canvas_,edge,&desc,&type) &&
            (p.into_canvas?(desc.a_module==root && desc.a_contact_idx==p.contact):
                           (desc.b_module==root && desc.b_contact_idx==p.contact));
    };
    if(!matches(p.edge)) {
        p.edge=-1;
        for(int32_t edge=0,n=nodus_headless_get_edge_count(canvas_);edge<n;++edge)
            if(matches(edge)){p.edge=edge;break;}
    }
    NodusHeadlessFifoConfig fifo{};
    if(p.edge<0 || !nodus_headless_get_edge_fifo_config(canvas_,p.edge,&fifo) || fifo.token_bytes<=0)return 0;
    return static_cast<size_t>(fifo.token_bytes);
}
void CanvasRow::host(ToolStackContext& context) {
    const ToolRowPortAccess* rp = context.row_ports;
    // The table's stack into the canvas (its ring_in): packed whole, one tensor, as an 8228 lobe hands a machine the
    // ring. A canvas with no ring ports is not on the ring: the stack goes on past this row untouched.
    RawStackFrame* stack = context.stack.raw;
    const bool ring = stack && nodus_headless_canvas_port_carries_tensors(canvas_, "ring_in") == 1 &&
                      nodus_headless_canvas_port_carries_tensors(canvas_, "ring_out") == 1;
    if (ring) {
        uint64_t packed = 0;
        std::string why;
        if (nodus::stack_pack::pack(*stack, packed, why) &&
            !nodus_headless_canvas_port_publish(canvas_, "ring_in", &packed, sizeof(packed))) {
            // The machine cannot take it this tick: the stack stays as it was and goes on.
            if (!nodus::stack_pack::unpack(*stack, packed, why)) return;
            nodus_tensor_destroy(packed);
            ++ring_refused_;
        }
    }
    // Into the canvas: what waits on each Argument port, while the canvas takes it.
    for (size_t i = 0; i < ports_.size(); ++i) {
        Port& p = ports_[i];
        if (!p.into_canvas || !rp || !rp->consume) continue;
        const auto capacity=token_bytes(p);
        for (;;) {
            if (p.held.empty()) {
                if (!capacity) break;
                p.held.resize(capacity);
                size_t got = 0;
                if (!rp->consume(rp->host, static_cast<int32_t>(i), p.held.data(), capacity, &got) || !got) {
                    p.held.clear();
                    break;
                }
                p.held.resize(got);
            }
            if (!nodus_headless_canvas_port_publish(canvas_, p.name.c_str(), p.held.data(), p.held.size())) break;
            p.held.clear();
        }
    }
    // The tick this row was given goes on to the canvas it holds: its tables step on it, or free-run on their own workers
    // if their exec mode is Free (the canvas's own choice, saved with it). The step returns once that tick has run.
    if (!nodus_headless_step(canvas_, context.dt)) return;
    ++executions_;
    // The canvas's stack back onto the table's (its ring_out), in the order it left; a machine that runs Free hands it
    // back on a later tick. Each packed tensor is the row's once taken, and destroyed once unpacked.
    if (ring) {
        for (;;) {
            uint64_t packed = 0;
            size_t got = 0;
            if (!nodus_headless_canvas_port_consume(canvas_, "ring_out", &packed, sizeof(packed), &got) ||
                got != sizeof(packed))
                break;
            if (!packed) continue;
            std::string why;
            if (!nodus::stack_pack::unpack(*stack, packed, why)) { ++ring_refused_; continue; }
            nodus_tensor_destroy(packed);
        }
    }
    // Out of the canvas: what reached each OUT port, while the row's Return port edge can take it.
    for (size_t i = 0; i < ports_.size(); ++i) {
        Port& p = ports_[i];
        if (p.into_canvas || !rp || !rp->publish || !rp->can_publish ||
            !rp->can_publish(rp->host, static_cast<int32_t>(i), 1)) continue;
        const auto capacity=token_bytes(p);
        while (rp->can_publish(rp->host, static_cast<int32_t>(i), 1)) {
            if (p.held.empty()) {
                if (!capacity) break;
                p.held.resize(capacity);
                size_t got = 0;
                if (!nodus_headless_canvas_port_consume(canvas_, p.name.c_str(), p.held.data(), capacity, &got) || !got) {
                    p.held.clear();
                    break;
                }
                p.held.resize(got);
            }
            if (!rp->publish(rp->host, static_cast<int32_t>(i), p.held.data(), p.held.size())) break;   // held for next time
            p.held.clear();
        }
    }
    // The snapshot for the mesh, on "state", between ticks of the canvas (it is quiescent here). One waits at a time:
    // a refused one is offered again, and no newer one is taken until it is gone.
    const int32_t state_port = static_cast<int32_t>(ports_.size());
    if (publish_every_ && rp && rp->publish && rp->can_publish && (held_state_ || executions_ % publish_every_ == 0) &&
        rp->can_publish(rp->host, state_port, 1)) {
        if (!held_state_) {
            std::vector<uint8_t> snap = snapshot();
            if (mesh_ && !snap.empty()) {       // for the seal row: its readers, then the snapshot
                std::vector<uint8_t> request;
                put(request, uint32_t(0x3153524E));                       // "NRS1"
                put(request, static_cast<uint32_t>(readers_.size() / kKidBytes));
                request.insert(request.end(), readers_.begin(), readers_.end());
                request.insert(request.end(), snap.begin(), snap.end());
                snap = std::move(request);
            }
            const uint64_t shape[1] = {static_cast<uint64_t>(snap.size())};
            const uint64_t t = snap.empty() ? 0 : nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
            if (t && nodus_tensor_write(t, 0, snap.data(), snap.size()) == static_cast<int64_t>(snap.size())) held_state_ = t;
            else if (t) nodus_tensor_destroy(t);
        }
        if (held_state_ && rp->publish(rp->host, state_port, &held_state_, sizeof(held_state_))) held_state_ = 0;
    }
    context.succeeded = true;
}

// A replica: each snapshot that arrives on "state" replaces the canvas; it is never stepped. The arrived tensor is the
// row's: it is destroyed once read. A snapshot that cannot be adopted leaves the previous replica.
void CanvasRow::replicate(ToolStackContext& context) {
    const ToolRowPortAccess* rp = context.row_ports;
    context.succeeded = true;
    if (!rp || !rp->consume) return;
    for (;;) {
        uint64_t t = 0;
        size_t got = 0;
        if (!rp->consume(rp->host, 0, &t, sizeof(t), &got) || got != sizeof(t)) break;
        if (!t) continue;
        NodusTensorDesc d{};
        std::vector<uint8_t> snap;
        if (nodus_tensor_describe(t, &d) == NODUS_OK && d.total_bytes && d.total_bytes <= kCanvasRowMaxBytes) {
            snap.resize(static_cast<size_t>(d.total_bytes));
            if (nodus_tensor_read(t, 0, snap.data(), snap.size()) != static_cast<int64_t>(snap.size())) snap.clear();
        }
        nodus_tensor_destroy(t);
        if (snap.empty()) { context.succeeded = false; continue; }
        if (!take(snap)) context.succeeded = false;
    }
}

// What a replica takes. From the open row: "NMO1" | writer kid | generation u64 | readable u8 | snapshot -- only its
// one writer, only a later generation; an unreadable one (this node is no reader) records only that the writer exists.
// A plain snapshot only when no writer is named (the unsecured mesh).
bool CanvasRow::take(const std::vector<uint8_t>& arrived) {
    constexpr size_t kHead = 4 + kKidBytes + 8 + 1;
    if (arrived.size() >= kHead && std::memcmp(arrived.data(), "NMO1", 4) == 0) {
        if (writer_.size() != kKidBytes || std::memcmp(arrived.data() + 4, writer_.data(), kKidBytes) != 0)
            return false;                   // another node's canvas, or this replica names no writer: never adopted
        uint64_t generation = 0;
        std::memcpy(&generation, arrived.data() + 4 + kKidBytes, sizeof(generation));
        if (generation <= last_generation_) return false;                  // an old or replayed snapshot
        const bool readable = arrived[4 + kKidBytes + 8] == 1;
        if (readable) {
            if (!adopt(std::vector<uint8_t>(arrived.begin() + kHead, arrived.end()))) return false;
        } else {
            release();                      // no reader here: what it holds is only that the writer exists
            held_snapshot_.clear();
        }
        last_generation_ = generation;
        readable_ = readable;
        return true;
    }
    if (!writer_.empty()) return false;     // a named writer is only ever taken signed
    return adopt(arrived);
}

}  // namespace nodus::canvas_row

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new nodus::canvas_row::CanvasRow(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* tool) { delete tool; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
