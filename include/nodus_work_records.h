#pragma once
// Work that carries its own tensors: the records a worker takes and gives back, the same on a FIFO inside one canvas and
// on a link's bulk FIFO between two instances. WorkItem: the program to run (`definition`) and its inputs, in the
// program's order. WorkOutputs: the same id, a status (0 = done) and each output's bytes under the address the item named.
//
// A level (law_worker.h LawLevel) is how far a program is stripped for speed: 0 is the whole program. An item cut to a
// level carries that level's inputs and names that level's outputs, and its answer says the level that was run. The
// level is written after everything else and only when it is not 0, so a record of a whole program is the bytes it
// always was, and a side built before levels reads one as before.
#include "nodus_link.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace nodus::link {

// ---- little-endian records ---------------------------------------------------------------------------------------
struct Writer {
    std::vector<uint8_t> b;
    void u(uint64_t v, int n = 8) { const size_t at = b.size(); b.resize(at + size_t(n)); put_le(b.data() + at, v, size_t(n)); }
    void blob(const void* p, size_t n) { u(n); const auto* c = static_cast<const uint8_t*>(p); b.insert(b.end(), c, c + n); }
    void blob(const std::vector<uint8_t>& v) { blob(v.data(), v.size()); }
    void str(const std::string& s) { blob(s.data(), s.size()); }
    void digest(const std::array<uint8_t, 32>& d) { b.insert(b.end(), d.begin(), d.end()); }
};
struct Reader {
    const std::vector<uint8_t>& b; size_t at = 0; bool ok = true;
    explicit Reader(const std::vector<uint8_t>& v) : b(v) {}
    uint64_t u(int n = 8) { if (at + size_t(n) > b.size()) { ok = false; return 0; } auto v = get_le(b.data() + at, size_t(n)); at += size_t(n); return v; }
    std::vector<uint8_t> blob() { const uint64_t n = u(); if (!ok || at > b.size() || n > b.size() - at) { ok = false; return {}; } const size_t end=at+size_t(n); std::vector<uint8_t> v(b.begin() + ptrdiff_t(at), b.begin() + ptrdiff_t(end)); at=end; return v; }
    std::string str() { auto v = blob(); return std::string(v.begin(), v.end()); }
    std::array<uint8_t, 32> digest() { std::array<uint8_t, 32> d{}; if (at + 32 > b.size()) { ok = false; return d; } std::memcpy(d.data(), b.data() + at, 32); at += 32; return d; }
};

// A tensor as bytes: dtype, shape, contents.
struct TensorBytes { int32_t dtype = 0; std::vector<uint64_t> shape; std::vector<uint8_t> bytes; };
inline void write_tensor(Writer& w, const TensorBytes& t) { w.u(uint32_t(t.dtype), 4); w.u(t.shape.size(), 4); for (auto s : t.shape) w.u(s); w.blob(t.bytes); }
inline TensorBytes read_tensor(Reader& r) { TensorBytes t; t.dtype = int32_t(r.u(4)); const auto n = r.u(4); if(n>NODUS_TENSOR_MAX_RANK){r.ok=false;return t;} for (uint64_t i = 0; i < n && r.ok; ++i) t.shape.push_back(r.u()); t.bytes = r.blob(); return t; }
inline TensorBytes tensor_of(uint64_t handle) {
    TensorBytes t; NodusTensorDesc d{};
    if (nodus_tensor_describe(handle, &d) != NODUS_OK) return t;
    t.dtype = d.dtype; t.shape.assign(d.shape, d.shape + d.rank); t.bytes.resize(size_t(d.total_bytes));
    nodus_tensor_read(handle, 0, t.bytes.data(), t.bytes.size()); return t;
}
inline uint64_t handle_of(const TensorBytes& t) {
    const auto h = nodus_tensor_create(t.dtype, uint32_t(t.shape.size()), t.shape.empty() ? nullptr : t.shape.data());
    if (h && !t.bytes.empty()) nodus_tensor_write(h, 0, t.bytes.data(), t.bytes.size());
    return h;
}
template <class T> TensorBytes tensor1(int32_t dtype, const std::vector<T>& v) {
    TensorBytes t; t.dtype = dtype; t.shape = {v.size()}; t.bytes.resize(v.size() * sizeof(T)); std::memcpy(t.bytes.data(), v.data(), t.bytes.size()); return t;
}

// ---- work ----------------------------------------------------------------------------------------------------------
struct WorkItem {
    uint64_t id = 0, definition = 0, card = 0;
    std::vector<std::pair<uint64_t, TensorBytes>> puts;   // library state written before the row runs
    std::vector<TensorBytes> inputs;                      // pushed in order (work token, then control, ...)
    std::vector<uint64_t> outputs;                        // addresses read back after the row
    uint64_t level = 0;                                   // the level the item is cut to; 0 = the whole program
};
struct WorkOutputs {
    uint64_t id = 0, status = 1;                          // 0 = the row succeeded and its receipt said 0
    TensorBytes row_output;
    std::vector<std::pair<uint64_t, std::vector<uint8_t>>> state;
    double ms = 0;
    uint64_t level = 0;                                   // the level that was run
    bool operator==(const WorkOutputs& o) const {
        if (status != o.status || level != o.level || row_output.dtype != o.row_output.dtype || row_output.shape != o.row_output.shape || state.size() != o.state.size()) return false;
        // a receipt carries timings: compare a U64 receipt's status word only, every other output byte for byte
        const bool receipt = row_output.dtype == NODUS_DTYPE_U64 && row_output.bytes.size() <= 32 * 8 * 16;
        if (receipt ? (row_output.bytes.size() < 8 || o.row_output.bytes.size() < 8 || std::memcmp(row_output.bytes.data(), o.row_output.bytes.data(), 8) != 0)
                    : row_output.bytes != o.row_output.bytes) return false;
        for (size_t i = 0; i < state.size(); ++i) if (state[i] != o.state[i]) return false;
        return true;
    }
};
inline std::vector<uint8_t> encode_work(const WorkItem& w) {
    Writer o; o.u(0x314B5257, 4); o.u(w.id); o.u(w.definition); o.u(w.card);
    o.u(w.puts.size()); for (const auto& [a, t] : w.puts) { o.u(a); write_tensor(o, t); }
    o.u(w.inputs.size()); for (const auto& t : w.inputs) write_tensor(o, t);
    o.u(w.outputs.size()); for (auto a : w.outputs) o.u(a);
    if (w.level) o.u(w.level);
    return o.b;
}
inline bool decode_work(const std::vector<uint8_t>& b, WorkItem& w) {
    Reader r(b); if (r.u(4) != 0x314B5257) return false;
    w = {}; w.id = r.u(); w.definition = r.u(); w.card = r.u();
    for (uint64_t i = 0, n = r.u(); i < n && r.ok; ++i) { const auto a = r.u(); w.puts.push_back({a, read_tensor(r)}); }
    for (uint64_t i = 0, n = r.u(); i < n && r.ok; ++i) w.inputs.push_back(read_tensor(r));
    for (uint64_t i = 0, n = r.u(); i < n && r.ok; ++i) w.outputs.push_back(r.u());
    if (r.ok && r.at < b.size()) w.level = r.u();
    return r.ok;
}
constexpr uint32_t kWorkOutputsMagic = 0x3154554F;   // "OUT1"
inline std::vector<uint8_t> encode_outputs(const WorkOutputs& x) {
    Writer o; o.u(kWorkOutputsMagic, 4); o.u(x.id); o.u(x.status); write_tensor(o, x.row_output);
    o.u(x.state.size()); for (const auto& [a, v] : x.state) { o.u(a); o.blob(v); }
    o.u(uint64_t(x.ms * 1e6));
    if (x.level) o.u(x.level);
    return o.b;
}
inline bool decode_outputs(const std::vector<uint8_t>& b, WorkOutputs& x) {
    Reader r(b); if (r.u(4) != kWorkOutputsMagic) return false;
    x = {}; x.id = r.u(); x.status = r.u(); x.row_output = read_tensor(r);
    for (uint64_t i = 0, n = r.u(); i < n && r.ok; ++i) { const auto a = r.u(); x.state.push_back({a, r.blob()}); }
    x.ms = double(r.u()) / 1e6;
    if (r.ok && r.at < b.size()) x.level = r.u();
    return r.ok && r.at==b.size();
}

}  // namespace nodus::link
