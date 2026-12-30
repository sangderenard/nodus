#pragma once
// Looking at another Nodus instance's graph over a link. Core Nodus: nothing here knows what a canvas is for.
//
// The instance that looks sends a Look on the link's bulk FIFO; the one looked at answers with its TimingSnapshot
// (canvas_timing_snapshot.h), the same bytes its own hook port gives, with its own tick count. Three rows, one duty each:
//   nodus.graph.sort    in the link's receive table: takes these two records off the arrivals, leaves the rest
//   nodus.graph.share   in the send table of the instance looked at: a Look in, the snapshot out. No other request can
//                       be made through it: it writes the hook requests itself and never passes on a peer's bytes.
//                       An instance without this row shares nothing
//                       Started with --share-control it also takes one order: how the instance fuses and encapsidates
//                       itself (instance_policy.h). Only the order's text is taken, into a request this row writes
//                       After its own snapshot it passes on those of the instances this one looks at over links of its
//                       own, one step and no further, so no graph goes round
//   nodus.graph.view    in the send table of the instance that looks: sends the Looks, hands the answers to its report
#include "canvas_timing_snapshot.h"
#include "instance_policy.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <cstdint>
#include <array>
#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

namespace nodus::graph_peer {

inline constexpr uint32_t kLookMagic = 0x314C474Eu;   // "NGL1"
inline constexpr uint32_t kVersion = 1;
inline constexpr uint32_t kMostSeconds = 600;
inline constexpr size_t kMostOrder = instance_policy::kMostOrder;
// Legacy Look readers echo the tag unchanged. Only a viewer setting this capability receives
// the optional connection records, which legacy TimingSnapshot readers cannot decode.
inline constexpr uint64_t kLookLinkTopology = uint64_t{1} << 63;

// This instance's end of the link a peer's graph came over: the root table that sends on it, and the link's counters
// (control packets, bulk bytes and bulk tensors, each sent then received; then refused control, refused and dropped bulk).
struct Link {
    int32_t here = -1;
    std::array<uint64_t, 9> counts{};
    std::string via;            // the peer that looks at it and passed it on, whose end and counters these are; empty: this instance
};

struct Look {
    uint32_t magic = kLookMagic, version = kVersion;
    uint64_t tag = 0;
    uint32_t seconds = 10;      // how long the paths are listened to after this look; 0 asks for the graph without readings
    uint32_t columns = 0;       // not 0: only what its cables carry right now, that wide (edge_samples.h), and no graph. An
                                // instance that does not allow it says nothing
};
static_assert(sizeof(Look) == 24);

enum class Kind { other, look, answer, passed, samples, order, ordered };

// What an arrived tensor is, by its first bytes. Its contents are checked by whoever reads it.
inline Kind kind_of(uint64_t handle) {
    NodusTensorDesc d{};
    uint32_t head[2]{};
    if (!handle || nodus_tensor_describe(handle, &d) != NODUS_OK || d.dtype != NODUS_DTYPE_U8 || d.rank != 1 ||
        d.total_bytes < sizeof(Look) || nodus_tensor_read(handle, 0, head, sizeof(head)) != int64_t(sizeof(head)))
        return Kind::other;
    if (head[0] == kLookMagic && d.total_bytes == sizeof(Look)) return Kind::look;
    if (head[0] == canvas_hook::kRequestMagic && d.total_bytes >= sizeof(canvas_hook::RequestHead) && d.total_bytes <= sizeof(canvas_hook::RequestHead) + kMostOrder) {
        uint32_t op = 0;
        return nodus_tensor_read(handle, offsetof(canvas_hook::RequestHead, op), &op, sizeof(op)) == int64_t(sizeof(op)) &&
               op == uint32_t(canvas_hook::Op::InstancePolicy) ? Kind::order : Kind::other;
    }
    if (head[0] != canvas_hook::kResultMagic) return Kind::other;
    return head[1] == uint32_t(canvas_hook::Op::TimingSnapshot) ? Kind::answer : head[1] == uint32_t(canvas_hook::Op::PeerGraph) ? Kind::passed :
           head[1] == uint32_t(canvas_hook::Op::EdgeSamples) ? Kind::samples :
           head[1] == uint32_t(canvas_hook::Op::InstancePolicy) ? Kind::ordered : Kind::other;
}

inline bool read_look(uint64_t handle, Look& look) {
    return nodus_tensor_read(handle, 0, &look, sizeof(look)) == int64_t(sizeof(look)) && look.magic == kLookMagic &&
           look.version == kVersion && look.seconds <= kMostSeconds &&
           (!look.columns || (look.columns >= 16 && look.columns <= 512));
}

inline uint64_t tensor_of(const void* bytes, size_t size) {
    const uint64_t shape[1] = {size};
    const uint64_t t = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
    if (t && nodus_tensor_write(t, 0, bytes, size) == int64_t(size)) return t;
    if (t) nodus_tensor_destroy(t);
    return 0;
}

// A peer's newest snapshot as this instance's own hook port gives it (Op::PeerGraph, a = -2, row = which one): a result
// whose value is how many peers there are, then, when there is that one, its name, the link and its snapshot as it came.
// The same record goes over a link when it is passed on.
struct Peer {
    std::string name;
    Link link;
    canvas_hook::TimingSnapshot snapshot;
};
inline bool encode_peer(const canvas_hook::Result& result, const Peer& peer, std::vector<uint8_t>& out) {
    canvas_hook::Result inner;
    inner.op = uint32_t(canvas_hook::Op::TimingSnapshot);
    inner.status = 1;
    inner.value = int32_t(peer.snapshot.tables.size());
    std::vector<uint8_t> body;
    if (!canvas_hook::encode_timing_snapshot(inner, peer.snapshot, body)) return false;
    out.clear();
    const auto put = [&](const void* p, size_t n) { const auto* b = static_cast<const uint8_t*>(p); out.insert(out.end(), b, b + n); };
    const uint32_t name = uint32_t(peer.name.size()), via = uint32_t(peer.link.via.size());
    put(&result, sizeof(result)); put(&name, 4); put(&peer.link.here, 4); put(peer.link.counts.data(), sizeof(peer.link.counts));
    put(&via, 4); put(peer.link.via.data(), via);
    put(peer.name.data(), name); put(body.data(), body.size());
    return true;
}
inline bool decode_peer(const uint8_t* bytes, size_t length, Peer& peer) {
    size_t at = sizeof(canvas_hook::Result);
    uint32_t name = 0, via = 0;
    if (length < at + 12 + sizeof(peer.link.counts)) return false;
    std::memcpy(&name, bytes + at, 4); std::memcpy(&peer.link.here, bytes + at + 4, 4);
    std::memcpy(peer.link.counts.data(), bytes + at + 8, sizeof(peer.link.counts));
    at += 8 + sizeof(peer.link.counts);
    std::memcpy(&via, bytes + at, 4);
    at += 4;
    if (via > length - at) return false;
    peer.link.via.assign(reinterpret_cast<const char*>(bytes + at), via);
    at += via;
    if (name > length - at) return false;
    peer.name.assign(reinterpret_cast<const char*>(bytes + at), name);
    canvas_hook::Result inner;
    return canvas_hook::decode_timing_snapshot(bytes + at + name, length - at - name, inner, peer.snapshot);
}

}  // namespace nodus::graph_peer
