#pragma once
// A QR Code (ISO/IEC 18004) symbol of a byte string: model 2, versions 1 to 10, error correction level M, byte mode. The
// module matrix of the symbol (true: a dark module), for a row to draw on a pixel canvas. No tables beyond the standard's
// block counts; the algorithm is the standard's (Reed-Solomon over GF(256) with 0x11D, the eight masks, the BCH-protected
// format and version words).
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace studio::machines {
struct QrCode {
    int size{};                           // modules on a side (0: the text does not fit versions 1 to 10)
    std::vector<std::uint8_t> dark;       // size*size, row 0 first
    bool at(int x, int y) const { return dark[std::size_t(y) * std::size_t(size) + std::size_t(x)] != 0; }
};

namespace qr_detail {
inline constexpr int ecc_per_block[11] = {0, 10, 16, 26, 18, 24, 16, 18, 22, 22, 26};   // level M
inline constexpr int blocks[11] = {0, 1, 1, 1, 2, 2, 4, 4, 4, 5, 5};
inline int raw_modules(int ver) {
    int result = (16 * ver + 128) * ver + 64;
    if (ver >= 2) {
        const int align = ver / 7 + 2;
        result -= (25 * align - 10) * align - 55;
        if (ver >= 7) result -= 36;
    }
    return result;
}
inline int data_codewords(int ver) { return raw_modules(ver) / 8 - ecc_per_block[ver] * blocks[ver]; }
inline std::uint8_t gf_mul(int x, int y) {
    int z = 0;
    for (int i = 7; i >= 0; --i) {
        z = (z << 1) ^ ((z >> 7) * 0x11D);
        z ^= ((y >> i) & 1) * x;
    }
    return std::uint8_t(z);
}
inline std::vector<std::uint8_t> rs_divisor(int degree) {
    std::vector<std::uint8_t> result(std::size_t(degree), 0);
    result.back() = 1;
    int root = 1;
    for (int i = 0; i < degree; ++i) {
        for (int j = 0; j < degree; ++j) {
            result[std::size_t(j)] = gf_mul(result[std::size_t(j)], root);
            if (j + 1 < degree) result[std::size_t(j)] ^= result[std::size_t(j + 1)];
        }
        root = gf_mul(root, 0x02);
    }
    return result;
}
inline std::vector<std::uint8_t> rs_remainder(const std::vector<std::uint8_t>& data, const std::vector<std::uint8_t>& divisor) {
    std::vector<std::uint8_t> result(divisor.size(), 0);
    for (const auto b : data) {
        const std::uint8_t factor = b ^ result.front();
        result.erase(result.begin());
        result.push_back(0);
        for (std::size_t i = 0; i < result.size(); ++i) result[i] ^= gf_mul(divisor[i], factor);
    }
    return result;
}
} // namespace qr_detail

// The data and error correction codewords of the byte string at `ver` (interleaved), or empty when it does not fit.
inline std::vector<std::uint8_t> qr_codewords(const std::string& text, int ver) {
    using namespace qr_detail;
    const int capacity = data_codewords(ver);
    std::vector<std::uint8_t> bits;   // one bit a byte, while building
    const auto append = [&](unsigned value, int count) { for (int i = count - 1; i >= 0; --i) bits.push_back((value >> i) & 1); };
    append(0x4, 4);
    append(unsigned(text.size()), ver >= 10 ? 16 : 8);
    for (const unsigned char c : text) append(c, 8);
    if (bits.size() > std::size_t(capacity) * 8) return {};
    append(0, int(std::min<std::size_t>(4, std::size_t(capacity) * 8 - bits.size())));
    while (bits.size() % 8) bits.push_back(0);
    std::vector<std::uint8_t> data(bits.size() / 8, 0);
    for (std::size_t i = 0; i < bits.size(); ++i) data[i >> 3] |= std::uint8_t(bits[i] << (7 - (i & 7)));
    for (std::uint8_t pad = 0xEC; data.size() < std::size_t(capacity); pad ^= 0xEC ^ 0x11) data.push_back(pad);

    const int count = blocks[ver], ecc = ecc_per_block[ver], raw = raw_modules(ver) / 8;
    const int short_blocks = count - raw % count, short_len = raw / count;
    const auto divisor = rs_divisor(ecc);
    std::vector<std::vector<std::uint8_t>> pieces;
    for (int i = 0, k = 0; i < count; ++i) {
        std::vector<std::uint8_t> block(data.begin() + k, data.begin() + k + short_len - ecc + (i < short_blocks ? 0 : 1));
        k += int(block.size());
        const auto parity = rs_remainder(block, divisor);
        if (i < short_blocks) block.push_back(0);   // a gap, so every block lines up for the interleave
        block.insert(block.end(), parity.begin(), parity.end());
        pieces.push_back(std::move(block));
    }
    std::vector<std::uint8_t> out;
    for (int i = 0; i < short_len + 1; ++i)
        for (int j = 0; j < count; ++j)
            if (i != short_len - ecc || j >= short_blocks) out.push_back(pieces[std::size_t(j)][std::size_t(i)]);
    return out;
}

inline QrCode qr_encode(const std::string& text) {
    using namespace qr_detail;
    int ver = 1;
    while (ver <= 10 && qr_codewords(text, ver).empty()) ++ver;
    if (ver > 10) return {};
    const auto words = qr_codewords(text, ver);
    const int size = ver * 4 + 17;
    std::vector<std::uint8_t> modules(std::size_t(size * size), 0), function(std::size_t(size * size), 0);
    const auto set = [&](int x, int y, bool dark) {
        if (x < 0 || y < 0 || x >= size || y >= size) return;
        modules[std::size_t(y * size + x)] = dark;
        function[std::size_t(y * size + x)] = 1;
    };
    for (int i = 0; i < size; ++i) { set(6, i, i % 2 == 0); set(i, 6, i % 2 == 0); }
    const auto finder = [&](int cx, int cy) {
        for (int dy = -4; dy <= 4; ++dy)
            for (int dx = -4; dx <= 4; ++dx) {
                const int d = std::max(std::abs(dx), std::abs(dy));
                set(cx + dx, cy + dy, d != 2 && d != 4);
            }
    };
    finder(3, 3); finder(size - 4, 3); finder(3, size - 4);
    if (ver >= 2) {
        const int align = ver / 7 + 2;
        const int step = (ver * 4 + align * 2 + 1) / (align * 2 - 2) * 2;
        std::vector<int> at(static_cast<std::size_t>(align), 0);
        at[0] = 6;
        for (int i = align - 1, pos = size - 7; i >= 1; --i, pos -= step) at[std::size_t(i)] = pos;
        for (int i = 0; i < align; ++i)
            for (int j = 0; j < align; ++j) {
                if ((i == 0 && j == 0) || (i == 0 && j == align - 1) || (i == align - 1 && j == 0)) continue;
                for (int dy = -2; dy <= 2; ++dy)
                    for (int dx = -2; dx <= 2; ++dx) set(at[std::size_t(i)] + dx, at[std::size_t(j)] + dy, std::max(std::abs(dx), std::abs(dy)) != 1);
            }
    }
    const auto draw_format = [&](int mask) {
        const unsigned data = (0u << 3) | unsigned(mask);   // level M's format bits are 0
        unsigned rem = data;
        for (int i = 0; i < 10; ++i) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
        const unsigned bits = ((data << 10) | rem) ^ 0x5412;
        const auto bit = [&](int i) { return ((bits >> i) & 1) != 0; };
        for (int i = 0; i <= 5; ++i) set(8, i, bit(i));
        set(8, 7, bit(6)); set(8, 8, bit(7)); set(7, 8, bit(8));
        for (int i = 9; i < 15; ++i) set(14 - i, 8, bit(i));
        for (int i = 0; i < 8; ++i) set(size - 1 - i, 8, bit(i));
        for (int i = 8; i < 15; ++i) set(8, size - 15 + i, bit(i));
        set(8, size - 8, true);
    };
    draw_format(0);   // reserves the format modules; redrawn with the chosen mask
    if (ver >= 7) {
        unsigned rem = unsigned(ver);
        for (int i = 0; i < 12; ++i) rem = (rem << 1) ^ ((rem >> 11) * 0x1F25);
        const unsigned bits = (unsigned(ver) << 12) | rem;
        for (int i = 0; i < 18; ++i) {
            const bool bit = ((bits >> i) & 1) != 0;
            const int a = size - 11 + i % 3, b = i / 3;
            set(a, b, bit);
            set(b, a, bit);
        }
    }
    // The data modules, in the two-column zigzag from the lower right.
    std::size_t bit_at = 0;
    for (int right = size - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int vert = 0; vert < size; ++vert)
            for (int j = 0; j < 2; ++j) {
                const int x = right - j;
                const bool upward = ((right + 1) & 2) == 0;
                const int y = upward ? size - 1 - vert : vert;
                if (!function[std::size_t(y * size + x)] && bit_at < words.size() * 8) {
                    modules[std::size_t(y * size + x)] = (words[bit_at >> 3] >> (7 - (bit_at & 7))) & 1;
                    ++bit_at;
                }
            }
    }
    const auto masked = [&](int mask) {
        auto out = modules;
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x) {
                bool invert = false;
                switch (mask) {
                case 0: invert = (x + y) % 2 == 0; break;
                case 1: invert = y % 2 == 0; break;
                case 2: invert = x % 3 == 0; break;
                case 3: invert = (x + y) % 3 == 0; break;
                case 4: invert = (x / 3 + y / 2) % 2 == 0; break;
                case 5: invert = x * y % 2 + x * y % 3 == 0; break;
                case 6: invert = (x * y % 2 + x * y % 3) % 2 == 0; break;
                default: invert = ((x + y) % 2 + x * y % 3) % 2 == 0; break;
                }
                if (invert && !function[std::size_t(y * size + x)]) out[std::size_t(y * size + x)] ^= 1;
            }
        return out;
    };
    // Penalty: runs of five or more, 2x2 blocks, and the balance of dark and light.
    const auto penalty = [&](const std::vector<std::uint8_t>& m) {
        long score = 0;
        const auto cell = [&](int x, int y) { return m[std::size_t(y * size + x)]; };
        for (int pass = 0; pass < 2; ++pass)
            for (int a = 0; a < size; ++a) {
                int run = 1;
                for (int b = 1; b < size; ++b) {
                    const bool same = (pass ? cell(a, b) : cell(b, a)) == (pass ? cell(a, b - 1) : cell(b - 1, a));
                    run = same ? run + 1 : 1;
                    if (run == 5) score += 3; else if (run > 5) ++score;
                }
            }
        for (int y = 0; y + 1 < size; ++y)
            for (int x = 0; x + 1 < size; ++x)
                if (cell(x, y) == cell(x + 1, y) && cell(x, y) == cell(x, y + 1) && cell(x, y) == cell(x + 1, y + 1)) score += 3;
        long dark = 0;
        for (const auto v : m) dark += v;
        const long total = long(size) * size;
        score += ((std::labs(dark * 20 - total * 10) + total - 1) / total - 1) * 10;
        return score;
    };
    int best = 0;
    long best_score = -1;
    for (int mask = 0; mask < 8; ++mask) {
        const auto score = penalty(masked(mask));
        if (best_score < 0 || score < best_score) { best_score = score; best = mask; }
    }
    modules = masked(best);
    draw_format(best);
    QrCode code;
    code.size = size;
    code.dark = std::move(modules);
    return code;
}
} // namespace studio::machines
