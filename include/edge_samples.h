#pragma once
// What the cables of a graph carry right now: the start of the newest packet on each, copied once each time somebody asks.
// Core Nodus: nothing here knows what a canvas is for.
//
// It is apart from the graph's readings (canvas_timing_snapshot.h) because it costs far more and because it shows what the
// packets say, not only how many there are. Nothing is copied unless it is asked for (canvas_hook.h EdgeSamples), each ask copies
// one packet of a cable at most, and over a link only an instance that allows it answers (graph_share.cpp).
//
// The bytes: Head, then its feeds. A feed is an instance's name ("" for this one), and its samples. A sample is a Sample and
// its values as the publisher had them. A tensor of one or two rows gives the first `columns` of each, which for a signal is its
// real waveform; one of more rows gives a small even grid of it, with up to four channels when that is its last dimension. A
// picture (bytes, three or four channels) gives a grid as wide as asked for, without its fourth channel; as the same picture runs
// over several cables, only the first of an instance's keeps that size in one answer (thin_pictures).
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace nodus::edge_samples {

inline constexpr uint32_t kMagic = 0x3153454Eu;          // "NES1"
inline constexpr int32_t kLeast = 16, kMost = 512;       // columns
inline constexpr uint32_t kGrid = 24;                    // rows and columns of a grid
inline constexpr uint32_t kPicture = 320;                // rows and columns of a picture
inline constexpr uint32_t kMostBytes = kPicture * kPicture * 3;   // of one sample; two rows of the widest type are less
inline constexpr size_t kMostAnswer = size_t(4) << 20;   // of one instance's samples; what does not fit is left out, and said

struct Head { uint32_t magic = kMagic, feeds = 0; };
struct Sample {
    int32_t canvas = 0, edge = 0;           // as the graph's readings number them
    int32_t dtype = 0;                      // NodusDType; 0: a plain packet's own bytes
    uint32_t rows = 0, columns = 0, channels = 1;   // what is here
    uint64_t all_rows = 0, all_columns = 0;         // what the packet has
    uint32_t bytes = 0, reserved = 0;
};
static_assert(sizeof(Sample) == 48);
struct Taken { Sample head; std::vector<uint8_t> bytes; };
struct Feed { std::string name; uint32_t left_out = 0; std::vector<Taken> samples; };

inline uint32_t size_of(int32_t dtype) {
    switch (dtype) {
        case NODUS_DTYPE_F32: case NODUS_DTYPE_I32: case NODUS_DTYPE_U32: case NODUS_DTYPE_BYTES4: return 4;
        case NODUS_DTYPE_F64: case NODUS_DTYPE_I64: case NODUS_DTYPE_U64: case NODUS_DTYPE_BYTES8: case NODUS_DTYPE_PTR: return 8;
        case NODUS_DTYPE_I16: case NODUS_DTYPE_U16: case NODUS_DTYPE_BYTES2: return 2;
        case NODUS_DTYPE_I8: case NODUS_DTYPE_U8: case NODUS_DTYPE_BYTES: case NODUS_DTYPE_BOOL: return 1;
        default: return 0;
    }
}

// Copies the start of `tensor` into `out`. The caller owns the handle, so its storage stays.
inline bool take_tensor(uint64_t tensor, uint32_t columns, Taken& out) {
    NodusTensorDesc d{};
    if (!tensor || nodus_tensor_describe(tensor, &d) != NODUS_OK || !d.element_count || d.rank > NODUS_TENSOR_MAX_RANK) return false;
    const uint64_t each = size_of(d.dtype);
    if (!each || d.element_bytes != each) return false;
    uint64_t expect = 1;                                // only what lies in one piece, row after row; no strides given says that too
    for (uint32_t i = d.rank; i-- > 0;) { if (d.shape[i] > 1 && d.strides[i] && d.strides[i] != expect) return false; expect *= d.shape[i]; }
    const uint64_t channels = d.rank >= 3 && d.shape[d.rank - 1] <= 4 ? std::max<uint64_t>(1, d.shape[d.rank - 1]) : 1;
    const uint64_t cols = channels > 1 ? d.shape[d.rank - 2] : d.rank ? d.shape[d.rank - 1] : 1;
    if (!cols) return false;
    const uint64_t rows = d.element_count / (cols * channels);
    void* base = nullptr;
    uint64_t held = 0;
    if (nodus_tensor_map(tensor, &base, &held) != NODUS_OK) return false;
    const bool whole = base && held >= d.element_count * each;
    if (whole) {
        const bool grid = rows > 2, picture = grid && channels >= 3 && each == 1;
        auto& h = out.head;
        h.dtype = d.dtype; h.channels = uint32_t(channels); h.all_rows = rows; h.all_columns = cols;
        h.rows = uint32_t(std::min<uint64_t>(rows, grid ? kGrid : 2));
        h.columns = uint32_t(std::min<uint64_t>(cols, grid || channels > 1 ? kGrid : columns));
        if (picture) {
            const uint64_t widest = std::min<uint64_t>(columns, kPicture), most = std::max(rows, cols);
            h.channels = 3;
            h.rows = uint32_t(most <= widest ? rows : std::max<uint64_t>(1, rows * widest / most));
            h.columns = uint32_t(most <= widest ? cols : std::max<uint64_t>(1, cols * widest / most));
        }
        h.bytes = uint32_t(uint64_t(h.rows) * h.columns * h.channels * each);
        out.bytes.resize(h.bytes);
        const auto* from = static_cast<const uint8_t*>(base);
        auto* to = out.bytes.data();
        const uint64_t cell = channels * each;
        for (uint32_t r = 0; r < h.rows; ++r) {
            const uint8_t* row = from + (rows * r / h.rows) * cols * cell;
            if (picture) for (uint32_t c = 0; c < h.columns; ++c, to += 3) std::memcpy(to, row + (cols * c / h.columns) * cell, 3);
            else if (h.columns == cols || (!grid && channels == 1)) { std::memcpy(to, row, h.columns * cell); to += h.columns * cell; }
            else for (uint32_t c = 0; c < h.columns; ++c, to += cell) std::memcpy(to, row + (cols * c / h.columns) * cell, cell);
        }
    }
    nodus_tensor_unmap(tensor);
    return whole;
}

inline bool is_picture(const Sample& h) { return h.channels == 3 && size_of(h.dtype) == 1 && h.rows > 2; }
// Every picture after an instance's first becomes a small grid.
inline void thin_pictures(Feed& feed) {
    bool first = true;
    for (auto& s : feed.samples) {
        auto& h = s.head;
        if (!is_picture(h) || std::exchange(first, false)) continue;
        const uint32_t rows = std::min(h.rows, kGrid), cols = std::min(h.columns, kGrid);
        std::vector<uint8_t> small(size_t(rows) * cols * 3);
        for (uint32_t r = 0; r < rows; ++r) for (uint32_t c = 0; c < cols; ++c)
            std::memcpy(&small[(size_t(r) * cols + c) * 3], &s.bytes[(size_t(h.rows * r / rows) * h.columns + h.columns * c / cols) * 3], 3);
        h.rows = rows; h.columns = cols; h.bytes = uint32_t(small.size());
        s.bytes = std::move(small);
    }
}

inline void take_bytes(const void* packet, size_t length, Taken& out) {
    auto& h = out.head;
    h.dtype = 0; h.channels = 1; h.all_rows = 1; h.all_columns = length;
    h.rows = 1; h.columns = h.bytes = uint32_t(std::min<size_t>(length, 64));
    out.bytes.assign(static_cast<const uint8_t*>(packet), static_cast<const uint8_t*>(packet) + h.bytes);
}

// ---- as bytes: what a hook port answers and a link carries --------------------------------------------------------------
inline void put(std::vector<uint8_t>& out, const void* p, size_t n) { const auto* b = static_cast<const uint8_t*>(p); out.insert(out.end(), b, b + n); }
inline void append(std::vector<uint8_t>& out, const Feed& feed) {
    const uint32_t head[3] = {uint32_t(feed.name.size()), feed.left_out, uint32_t(feed.samples.size())};
    put(out, head, sizeof(head)); put(out, feed.name.data(), feed.name.size());
    for (const auto& s : feed.samples) { put(out, &s.head, sizeof(s.head)); put(out, s.bytes.data(), s.bytes.size()); }
}
inline std::vector<uint8_t> encode(const std::vector<Feed>& feeds) {
    std::vector<uint8_t> out;
    const Head head{kMagic, uint32_t(feeds.size())};
    put(out, &head, sizeof(head));
    for (const auto& f : feeds) append(out, f);
    return out;
}
// Everything is checked: a linked instance wrote it.
inline bool decode(const uint8_t* bytes, size_t length, std::vector<Feed>& feeds) {
    size_t at = 0;
    const auto take = [&](void* to, size_t n) { if (n > length - at) return false; std::memcpy(to, bytes + at, n); at += n; return true; };
    Head head;
    if (!take(&head, sizeof(head)) || head.magic != kMagic || head.feeds > 64) return false;
    std::vector<Feed> all;
    for (uint32_t f = 0; f < head.feeds; ++f) {
        uint32_t n[3]{};
        Feed feed;
        if (!take(n, sizeof(n)) || n[0] > 200 || n[2] > (length - at) / sizeof(Sample)) return false;
        feed.name.resize(n[0]); feed.left_out = n[1];
        if (!take(feed.name.data(), n[0])) return false;
        for (uint32_t i = 0; i < n[2]; ++i) {
            Taken s;
            if (!take(&s.head, sizeof(s.head))) return false;
            const auto& h = s.head;
            const uint32_t each = h.dtype ? size_of(h.dtype) : 1;
            if (h.canvas < 0 || h.edge < 0 || !each || !h.rows || h.rows > (h.channels == 3 && each == 1 ? kPicture : kGrid) || !h.columns || h.columns > uint32_t(kMost) || !h.channels || h.channels > 4 ||
                h.bytes > kMostBytes || uint64_t(h.rows) * h.columns * h.channels * each != h.bytes) return false;
            s.bytes.resize(h.bytes);
            if (!take(s.bytes.data(), h.bytes)) return false;
            feed.samples.push_back(std::move(s));
        }
        all.push_back(std::move(feed));
    }
    if (at != length) return false;
    feeds = std::move(all);
    return true;
}

// ---- as the page has it -------------------------------------------------------------------------------------------------
inline double value_at(const Taken& s, size_t i) {
    const auto as = [&](auto v) { std::memcpy(&v, s.bytes.data() + i * sizeof(v), sizeof(v)); return double(v); };
    switch (s.head.dtype) {
        case NODUS_DTYPE_F32: return as(float{});
        case NODUS_DTYPE_F64: return as(double{});
        case NODUS_DTYPE_I8: return as(int8_t{});
        case NODUS_DTYPE_I16: return as(int16_t{});
        case NODUS_DTYPE_I32: return as(int32_t{});
        case NODUS_DTYPE_I64: return as(int64_t{});
        case NODUS_DTYPE_U16: case NODUS_DTYPE_BYTES2: return as(uint16_t{});
        case NODUS_DTYPE_U32: case NODUS_DTYPE_BYTES4: return as(uint32_t{});
        case NODUS_DTYPE_U64: case NODUS_DTYPE_BYTES8: case NODUS_DTYPE_PTR: return as(uint64_t{});
        default: return as(uint8_t{});
    }
}
inline void base64(std::string& out, const uint8_t* p, size_t n) {
    static constexpr char code[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (size_t i = 0; i < n; i += 3) {
        const uint32_t v = uint32_t(p[i]) << 16 | (i + 1 < n ? uint32_t(p[i + 1]) << 8 : 0u) | (i + 2 < n ? uint32_t(p[i + 2]) : 0u);
        out += code[v >> 18]; out += code[v >> 12 & 63]; out += i + 1 < n ? code[v >> 6 & 63] : '='; out += i + 2 < n ? code[v & 63] : '=';
    }
}
// {"feeds":[{"name":..,"left_out":n,"samples":[[canvas,edge,dtype,rows,columns,channels,all rows,all columns,least,most,not finite,"values"],..]},..]}
// The values are 16 bit little-endian, 0 at `least` and 65535 at `most`; a plain packet's and a byte tensor's are its bytes.
inline std::string to_json(const std::vector<Feed>& feeds) {
    std::string out = "{\"feeds\":[";
    bool more = false;
    for (const auto& f : feeds) {
        out += more ? ",{\"name\":\"" : "{\"name\":\"";
        more = true;
        for (const char c : f.name) {
            if (c == '"' || c == '\\') { out += '\\'; out += c; }
            else if (uint8_t(c) < 0x20) { char hex[8]; std::snprintf(hex, sizeof(hex), "\\u%04x", unsigned(uint8_t(c))); out += hex; }
            else out += c;
        }
        out += "\",\"left_out\":" + std::to_string(f.left_out) + ",\"samples\":[";
        bool next = false;
        for (const auto& s : f.samples) {
            const auto& h = s.head;
            const size_t n = size_t(h.rows) * h.columns * h.channels;
            const bool plain = !h.dtype || h.dtype == NODUS_DTYPE_U8 || h.dtype == NODUS_DTYPE_BYTES || h.dtype == NODUS_DTYPE_BOOL;
            double least = plain ? 0. : std::numeric_limits<double>::infinity(), most = plain ? 255. : -least;
            size_t lost = 0;
            if (!plain) {
                for (size_t i = 0; i < n; ++i) { const double v = value_at(s, i); if (std::isfinite(v)) { least = std::min(least, v); most = std::max(most, v); } else ++lost; }
                if (!(least <= most)) least = most = 0.;
            }
            char numbers[256];
            std::snprintf(numbers, sizeof(numbers), "%s[%d,%d,%d,%u,%u,%u,%llu,%llu,%.9g,%.9g,%zu,\"", next ? "," : "", h.canvas, h.edge, h.dtype, h.rows, h.columns, h.channels,
                          (unsigned long long)h.all_rows, (unsigned long long)h.all_columns, least, most, lost);
            next = true;
            out += numbers;
            if (plain) base64(out, s.bytes.data(), s.bytes.size());
            else {
                std::vector<uint8_t> v(n * 2);
                for (size_t i = 0; i < n; ++i) {
                    const double x = value_at(s, i);
                    const uint32_t q = std::isfinite(x) && most > least ? uint32_t(std::lround(65535. * ((x - least) / (most - least)))) : 0u;
                    v[2 * i] = uint8_t(q); v[2 * i + 1] = uint8_t(q >> 8);
                }
                base64(out, v.data(), v.size());
            }
            out += "\"]";
        }
        out += "]}";
    }
    return out + "]}";
}

// What an instance keeps of it: until when somebody wants samples, and what the instances it looks at last gave.
struct Desk {
    int32_t columns = 0;
    uint64_t until_ns = 0;                  // on the steady clock; nobody asking, nothing is copied or sent
    struct Peer { uint64_t came_ns = 0; Feed feed; };
    std::map<std::string, Peer> peers;
    static constexpr uint64_t kWanted = 6'000'000'000ull, kStale = 6'000'000'000ull;
    void want(int32_t n, uint64_t now) { columns = now < until_ns ? std::max(columns, n) : n; until_ns = now + kWanted; }
    int32_t wanted(uint64_t now) { if (now >= until_ns) { columns = 0; peers.clear(); } return columns; }
};

}  // namespace nodus::edge_samples
