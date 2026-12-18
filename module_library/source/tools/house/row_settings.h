#pragma once
// A house row's settings: what it was set up with, saved in the canvas with the row (ITool::serialize) and restored
// when the canvas loads (ITool::deserialize). A row is made with no arguments; everything it was once constructed
// with is a setting here, or arrives on its ports or its stack.
//
// Each row's settings start with its own four-byte magic and a version; a setting that does not read back whole is
// refused, and the row keeps what it had.
#include "tool_api.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>
#include <vector>

namespace house {

struct Writer {
    OutputArchive& out;
    bool ok = true;
    template <class T> Writer& operator()(const T& v) {
        static_assert(std::is_trivially_copyable_v<T>, "a setting is plain bytes, a string or a vector of them");
        ok = ok && out.write(&v, sizeof(T));
        return *this;
    }
    Writer& operator()(const std::string& s) {
        (*this)(static_cast<std::uint64_t>(s.size()));
        ok = ok && (s.empty() || out.write(s.data(), s.size()));
        return *this;
    }
    template <class T> Writer& operator()(const std::vector<T>& v) {
        (*this)(static_cast<std::uint64_t>(v.size()));
        for (const auto& e : v) (*this)(e);
        return *this;
    }
};

struct Reader {
    InputArchive& in;
    bool ok = true;
    static constexpr std::uint64_t kMaxCount = 1u << 26;
    template <class T> Reader& operator()(T& v) {
        static_assert(std::is_trivially_copyable_v<T>, "a setting is plain bytes, a string or a vector of them");
        ok = ok && in.read(&v, sizeof(T));
        return *this;
    }
    Reader& operator()(std::string& s) {
        std::uint64_t n = 0;
        (*this)(n);
        ok = ok && n <= kMaxCount;
        if (!ok) return *this;
        s.assign(static_cast<std::size_t>(n), '\0');
        ok = n == 0 || in.read(s.data(), static_cast<std::size_t>(n));
        return *this;
    }
    template <class T> Reader& operator()(std::vector<T>& v) {
        std::uint64_t n = 0;
        (*this)(n);
        ok = ok && n <= kMaxCount;
        if (!ok) return *this;
        v.assign(static_cast<std::size_t>(n), T{});
        for (auto& e : v) (*this)(e);
        return *this;
    }
};

// The four bytes that open a row's settings, from a four-letter tag.
constexpr std::uint32_t magic(const char (&tag)[5]) {
    return std::uint32_t(std::uint8_t(tag[0])) | std::uint32_t(std::uint8_t(tag[1])) << 8 |
           std::uint32_t(std::uint8_t(tag[2])) << 16 | std::uint32_t(std::uint8_t(tag[3])) << 24;
}

// Opens a row's settings: its magic and version.
inline bool open_settings(Writer& w, std::uint32_t tag, std::uint32_t version) { return w(tag)(version).ok; }
inline bool open_settings(Reader& r, std::uint32_t tag, std::uint32_t version) {
    std::uint32_t m = 0, v = 0;
    return r(m)(v).ok && m == tag && v == version;
}

}  // namespace house

// A house row's plugin: the row, made with no arguments, in the catalogue by its source's name.
#define HOUSE_ROW_PLUGIN(EXPR)                                                                                        \
    extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return (EXPR); }                              \
    extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }                             \
    extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
