#pragma once
// A picture as a PNG file's bytes and back: 8-bit RGB, top row first, with lines of text in it (tEXt), so that a file says
// itself what it is of. The writer filters each row and packs it with fixed Huffman codes; the reader reads what this
// writer writes and nothing else (a PNG from elsewhere is refused, not guessed at).
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace studio::png {

struct Image {
    int width{}, height{};
    std::vector<std::uint8_t> rgb;
    std::vector<std::pair<std::string, std::string>> text;   // keyword (Latin letters, at most 79), value
};
inline constexpr int largest = 16384;

namespace detail {
inline std::uint32_t crc(const std::uint8_t* p, std::size_t n, std::uint32_t c = 0) {
    static const auto table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; i < 256; ++i) { std::uint32_t v = i; for (int k = 0; k < 8; ++k) v = v & 1 ? 0xedb88320u ^ (v >> 1) : v >> 1; t[i] = v; }
        return t;
    }();
    c = ~c;
    while (n--) c = table[(c ^ *p++) & 255] ^ (c >> 8);
    return ~c;
}
inline std::uint32_t adler(const std::vector<std::uint8_t>& v) {
    std::uint32_t a = 1, b = 0;
    for (std::size_t i = 0; i < v.size();) {
        const auto end = std::min(v.size(), i + 5552);
        for (; i < end; ++i) { a += v[i]; b += a; }
        a %= 65521; b %= 65521;
    }
    return b << 16 | a;
}
inline constexpr int length_base[29]{3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
inline constexpr int length_extra[29]{0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
inline constexpr int distance_base[30]{1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
inline constexpr int distance_extra[30]{0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};

struct Bits {
    std::vector<std::uint8_t> out;
    std::uint64_t held{};
    int count{};
    void put(std::uint32_t value, int bits) {
        held |= std::uint64_t(value) << count;
        for (count += bits; count >= 8; count -= 8, held >>= 8) out.push_back(std::uint8_t(held));
    }
    void code(std::uint32_t value, int bits) {          // a Huffman code goes in from its top bit
        std::uint32_t turned = 0;
        for (int i = 0; i < bits; ++i) turned |= (value >> i & 1u) << (bits - 1 - i);
        put(turned, bits);
    }
    void symbol(int s) {
        if (s < 144) code(std::uint32_t(48 + s), 8);
        else if (s < 256) code(std::uint32_t(400 + s - 144), 9);
        else if (s < 280) code(std::uint32_t(s - 256), 7);
        else code(std::uint32_t(192 + s - 280), 8);
    }
};
inline std::vector<std::uint8_t> deflate(const std::vector<std::uint8_t>& in) {
    constexpr int window = 32768, hashes = 1 << 15, tries = 24;
    Bits b;
    b.out = {0x78, 0x9c};
    b.put(1, 1); b.put(1, 2);
    std::vector<int> head(hashes, -1), before(window, -1);
    const int n = int(in.size());
    const auto hash = [&](int i) { return ((in[std::size_t(i)] << 10) ^ (in[std::size_t(i) + 1] << 5) ^ in[std::size_t(i) + 2]) & (hashes - 1); };
    const auto remember = [&](int i) { if (i + 2 < n) { auto& h = head[std::size_t(hash(i))]; before[std::size_t(i & (window - 1))] = h; h = i; } };
    for (int i = 0; i < n;) {
        int best = 0, from = 0;
        if (i + 2 < n) {
            const int most = std::min(258, n - i);
            int at = head[std::size_t(hash(i))];
            for (int k = 0; k < tries && at >= 0 && i - at < window; ++k) {
                if (!best || in[std::size_t(at + best)] == in[std::size_t(i + best)]) {
                    int l = 0;
                    while (l < most && in[std::size_t(at + l)] == in[std::size_t(i + l)]) ++l;
                    if (l > best) { best = l; from = at; if (l == most) break; }
                }
                const int older = before[std::size_t(at & (window - 1))];
                if (older >= at) break;
                at = older;
            }
        }
        if (best < 3) { b.symbol(in[std::size_t(i)]); remember(i++); continue; }
        int l = 28; while (length_base[l] > best) --l;
        b.symbol(257 + l); b.put(std::uint32_t(best - length_base[l]), length_extra[l]);
        const int distance = i - from;
        int d = 29; while (distance_base[d] > distance) --d;
        b.code(std::uint32_t(d), 5); b.put(std::uint32_t(distance - distance_base[d]), distance_extra[d]);
        for (const int end = i + best; i < end;) remember(i++);
    }
    b.symbol(256);
    b.put(0, 7);
    const auto sum = adler(in);
    for (int s = 24; s >= 0; s -= 8) b.out.push_back(std::uint8_t(sum >> s));
    return std::move(b.out);
}
inline std::optional<std::vector<std::uint8_t>> inflate(const std::vector<std::uint8_t>& in, std::size_t size) {
    std::vector<std::uint8_t> out;
    out.reserve(size);
    std::size_t bit = 16;
    const auto take = [&](int n) { std::uint32_t v = 0; for (int i = 0; i < n; ++i, ++bit) if (bit >> 3 < in.size()) v |= std::uint32_t(in[bit >> 3] >> (bit & 7) & 1) << i; return v; };
    const auto more = [&](std::uint32_t c, int n) { while (n--) c = c << 1 | take(1); return c; };
    if (in.size() < 7 || in[0] != 0x78 || take(3) != 3) return {};
    while (bit >> 3 < in.size()) {
        std::uint32_t c = more(0, 7);
        int s;
        if (c < 24) s = int(256 + c);
        else if (c = more(c, 1); c < 192) s = int(c - 48);
        else if (c < 200) s = int(280 + c - 192);
        else s = int(144 + more(c, 1) - 400);
        if (s < 256) { out.push_back(std::uint8_t(s)); }
        else if (s == 256) {
            if (out.size() != size) return {};
            return out;
        } else {
            if (s > 285) return {};
            const int length = length_base[s - 257] + int(take(length_extra[s - 257]));
            const auto d = more(0, 5);
            if (d > 29) return {};
            const auto distance = std::size_t(distance_base[d]) + take(distance_extra[d]);
            if (distance > out.size()) return {};
            for (int i = 0; i < length; ++i) out.push_back(out[out.size() - distance]);
        }
        if (out.size() > size) return {};
    }
    return {};
}
inline std::uint8_t paeth(int a, int b, int c) {
    const int p = a + b - c, x = std::abs(p - a), y = std::abs(p - b), z = std::abs(p - c);
    return std::uint8_t(x <= y && x <= z ? a : y <= z ? b : c);
}
inline int guess(int filter, int a, int b, int c) { return filter == 0 ? 0 : filter == 1 ? a : filter == 2 ? b : filter == 3 ? (a + b) / 2 : paeth(a, b, c); }
inline void four(std::vector<std::uint8_t>& out, std::uint32_t v) { for (int s = 24; s >= 0; s -= 8) out.push_back(std::uint8_t(v >> s)); }
inline std::uint32_t four(const std::uint8_t* p) { return std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[2]) << 8 | p[3]; }
inline void chunk(std::vector<std::uint8_t>& out, const char* name, const std::vector<std::uint8_t>& body) {
    four(out, std::uint32_t(body.size()));
    const auto start = out.size();
    out.insert(out.end(), name, name + 4);
    out.insert(out.end(), body.begin(), body.end());
    four(out, crc(out.data() + start, out.size() - start));
}
inline constexpr std::uint8_t mark[8]{0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
}  // namespace detail

inline std::vector<std::uint8_t> write(const Image& image) {
    using namespace detail;
    const std::size_t row = std::size_t(image.width) * 3;
    if (image.width < 1 || image.height < 1 || image.width > largest || image.height > largest || image.rgb.size() != row * std::size_t(image.height)) return {};
    std::vector<std::uint8_t> lines, tried(row), best;
    lines.reserve((row + 1) * std::size_t(image.height));
    const std::vector<std::uint8_t> none(row);
    for (int y = 0; y < image.height; ++y) {
        const auto* now = image.rgb.data() + row * std::size_t(y);
        const auto* above = y ? now - row : none.data();
        std::uint64_t least = ~0ull;
        int chosen = 0;
        for (int filter = 0; filter < 5; ++filter) {
            std::uint64_t sum = 0;
            for (std::size_t x = 0; x < row; ++x) {
                const int a = x >= 3 ? now[x - 3] : 0, c = x >= 3 ? above[x - 3] : 0;
                tried[x] = std::uint8_t(now[x] - guess(filter, a, above[x], c));
                sum += std::uint64_t(std::abs(int(std::int8_t(tried[x]))));
            }
            if (sum < least) { least = sum; chosen = filter; best = tried; }
        }
        lines.push_back(std::uint8_t(chosen));
        lines.insert(lines.end(), best.begin(), best.end());
    }
    std::vector<std::uint8_t> out(mark, mark + 8), head;
    four(head, std::uint32_t(image.width)); four(head, std::uint32_t(image.height));
    head.insert(head.end(), {8, 2, 0, 0, 0});
    chunk(out, "IHDR", head);
    for (const auto& [key, value] : image.text) {
        std::vector<std::uint8_t> body(key.begin(), key.end());
        body.push_back(0);
        body.insert(body.end(), value.begin(), value.end());
        chunk(out, "tEXt", body);
    }
    chunk(out, "IDAT", deflate(lines));
    chunk(out, "IEND", {});
    return out;
}
// The picture and its text; with `pixels` false only its size and text.
inline std::optional<Image> read(const std::vector<std::uint8_t>& file, bool pixels = true) {
    using namespace detail;
    if (file.size() < 8 || std::memcmp(file.data(), mark, 8)) return {};
    Image image;
    std::vector<std::uint8_t> data;
    bool ended = false;
    for (std::size_t at = 8; at + 12 <= file.size() && !ended;) {
        const std::size_t size = four(file.data() + at);
        if (size > file.size() - at - 12 || four(file.data() + at + 8 + size) != crc(file.data() + at + 4, size + 4)) return {};
        const std::string name(reinterpret_cast<const char*>(file.data() + at + 4), 4);
        const auto* body = file.data() + at + 8;
        if (name == "IHDR") {
            if (size != 13 || body[8] != 8 || body[9] != 2 || body[12]) return {};
            const auto w = four(body), h = four(body + 4);
            if (!w || !h || w > unsigned(largest) || h > unsigned(largest)) return {};
            image.width = int(w); image.height = int(h);
        } else if (name == "tEXt") {
            const std::string all(reinterpret_cast<const char*>(body), size);
            if (const auto cut = all.find('\0'); cut != std::string::npos) image.text.emplace_back(all.substr(0, cut), all.substr(cut + 1));
        } else if (name == "IDAT" && pixels) data.insert(data.end(), body, body + size);
        ended = name == "IEND";
        at += size + 12;
    }
    if (!ended || !image.width) return {};
    if (!pixels) return image;
    const std::size_t row = std::size_t(image.width) * 3;
    const auto lines = inflate(data, (row + 1) * std::size_t(image.height));
    if (!lines) return {};
    image.rgb.resize(row * std::size_t(image.height));
    for (int y = 0; y < image.height; ++y) {
        const auto* from = lines->data() + (row + 1) * std::size_t(y);
        auto* now = image.rgb.data() + row * std::size_t(y);
        if (from[0] > 4) return {};
        for (std::size_t x = 0; x < row; ++x)
            now[x] = std::uint8_t(from[x + 1] + guess(from[0], x >= 3 ? now[x - 3] : 0, y ? now[std::ptrdiff_t(x) - std::ptrdiff_t(row)] : 0, x >= 3 && y ? now[std::ptrdiff_t(x) - std::ptrdiff_t(row) - 3] : 0));
    }
    return image;
}

}  // namespace studio::png
