#include "nodus_link_pack.h"

#include <zlib.h>

namespace nodus::link {
namespace {

// The bytes past the last whole number stay at the end as they are.
void split(const std::vector<uint8_t>& in, uint32_t stride, std::vector<uint8_t>& out) {
    const size_t n = in.size() / stride;
    out.resize(in.size());
    for (uint32_t k = 0; k < stride; ++k) {
        const uint8_t* from = in.data() + k;
        uint8_t* to = out.data() + n * k;
        for (size_t i = 0; i < n; ++i) to[i] = from[i * stride];
    }
    for (size_t i = n * stride; i < in.size(); ++i) out[i] = in[i];
}
void join(const std::vector<uint8_t>& in, uint32_t stride, std::vector<uint8_t>& out) {
    const size_t n = in.size() / stride;
    for (uint32_t k = 0; k < stride; ++k) {
        const uint8_t* from = in.data() + n * k;
        uint8_t* to = out.data() + k;
        for (size_t i = 0; i < n; ++i) to[i * stride] = from[i];
    }
    for (size_t i = n * stride; i < in.size(); ++i) out[i] = in[i];
}

}  // namespace

bool pack_tensor(const std::vector<uint8_t>& raw, const std::vector<uint8_t>& before, uint32_t stride, std::vector<uint8_t>& out, bool& against) {
    against = false;
    if (raw.size() < 256 || raw.size() > (size_t(1) << 30) || !stride) return false;
    std::vector<uint8_t> changed;
    if (before.size() == raw.size()) {
        size_t zero = 0, same = 0;
        for (size_t i = 0; i < raw.size(); ++i) { zero += raw[i] == 0; same += raw[i] == before[i]; }
        if (same > zero + raw.size() / 16) {
            against = true;
            changed.resize(raw.size());
            for (size_t i = 0; i < raw.size(); ++i) changed[i] = uint8_t(raw[i] ^ before[i]);
        }
    }
    const std::vector<uint8_t>* from = against ? &changed : &raw;
    std::vector<uint8_t> planes;
    if (stride > 1) { split(*from, stride, planes); from = &planes; }
    out.resize(raw.size() - raw.size() / 20);
    uLongf n = uLongf(out.size());
    if (compress2(out.data(), &n, from->data(), uLong(from->size()), 1) != Z_OK) return false;
    out.resize(n);
    return true;
}

bool unpack_tensor(const std::vector<uint8_t>& packed, const std::vector<uint8_t>* before, uint32_t stride, std::vector<uint8_t>& raw) {
    if (!stride || (before && before->size() != raw.size())) return false;
    std::vector<uint8_t> planes(raw.size());
    uLongf n = uLongf(planes.size());
    if (uncompress(planes.data(), &n, packed.data(), uLong(packed.size())) != Z_OK || n != planes.size()) return false;
    if (stride > 1) join(planes, stride, raw); else raw = std::move(planes);
    if (before) for (size_t i = 0; i < raw.size(); ++i) raw[i] = uint8_t(raw[i] ^ (*before)[i]);
    return true;
}

}  // namespace nodus::link
