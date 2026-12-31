#pragma once
// The Nodus link's shared endpoint: the host listener or dialer and the bulk/control pumps that the two rows
// <id>.control and <id>.bulk share (include/nodus_link_rows.h). Used by module_library/source/tools/nodus_link.cpp
// (the row) and src/nodus_link_rows.cpp (the registration). Research case 98d49cb8520e44d092c5d134c37c3c32, stage 2.
#include "nodus_link_rows.h"
#include "nodus_link_pack.h"
#include "graph_peer.h"

#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <deque>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

namespace nodus::link {
namespace {

// Bulk descriptor carried by Begin: magic "NLD1" u32 | dtype u32 | rank u32 | flags u32 | shape u64[rank]. Flag 1: the
// sender knows Pause and Resume (an older one leaves it 0 and is never sent them; its socket simply goes unread). Flag 2:
// it can read packed tensors. Flag 4: this one is packed; 8: against the one kept before it; 16: keep this one for that.
constexpr uint32_t kDescriptorMagic = 0x31444C4E;
constexpr uint32_t kKnowsPauses = 1, kKnowsPacked = 2, kPacked = 4, kAgainst = 8, kKeep = 16;
constexpr size_t kMostKept = size_t(4) << 20;       // the largest tensor kept to take the next one against

inline std::vector<uint8_t> encode_descriptor(const NodusTensorDesc& d, uint32_t flags = 0) {
    std::vector<uint8_t> b(16 + 8 * size_t(d.rank));
    put_le(b.data(), kDescriptorMagic, 4); put_le(b.data() + 4, d.dtype, 4); put_le(b.data() + 8, d.rank, 4); put_le(b.data() + 12, kKnowsPauses | kKnowsPacked | flags, 4);
    for (uint32_t i = 0; i < d.rank; ++i) put_le(b.data() + 16 + 8 * i, d.shape[i], 8);
    return b;
}
inline bool decode_descriptor(const std::vector<uint8_t>& b, int32_t& dtype, uint32_t& rank, uint64_t* shape) {
    if (b.size() < 16 || get_le(b.data(), 4) != kDescriptorMagic) return false;
    dtype = int32_t(get_le(b.data() + 4, 4)); rank = uint32_t(get_le(b.data() + 8, 4));
    if (rank == 0 || rank > NODUS_TENSOR_MAX_RANK || b.size() != 16 + 8 * size_t(rank)) return false;
    for (uint32_t i = 0; i < rank; ++i) shape[i] = get_le(b.data() + 16 + 8 * i, 8);
    return true;
}

// Bytes of one number. A plain run of bytes is mostly a record of 8-byte numbers (nodus_work_records.h); a picture is not.
inline uint32_t pack_stride(int32_t dtype, uint32_t rank) {
    const size_t n = nodus_tensor_dtype_size(dtype);
    return n == 1 && rank == 1 ? 8 : uint32_t(std::clamp<size_t>(n, 1, 16));
}

}  // namespace

class LinkEndpoint {
public:
    explicit LinkEndpoint(LinkHostConfig c) : maximum_(c.maximum_bulk_bytes) {
        key_ = c.key; prefix_ = c.prefix;
        ListenerConfig lc; lc.port = c.port; lc.prefix = c.prefix; lc.key = c.key;
        if (c.id.starts_with("play-") || c.prefix.starts_with("play-") || c.id.starts_with("run-") || c.prefix.starts_with("run-")) {
            if (c.id != c.prefix || !leased_link_name(c.id)) throw std::invalid_argument("invalid leased link");
            play_ = true;
            // The public front closes each idle socket after 60 s, even
            // when its partner is busy and the seat has renewed its lease.
            lc.idle_ping = std::chrono::seconds(25);
            lc.admit = [this](const Ticket& t, uint64_t now) {
                return play_until_ > now && t.expires_at > now && t.role == Role::Dialer &&
                       t.link_id == play_id_ && t.account == play_account_;
            };
        }
        listener_ = std::make_unique<LinkListener>(std::move(lc));
        report_.listen_port = listener_->port();
    }
    explicit LinkEndpoint(LinkDialConfig c) : maximum_(c.maximum_bulk_bytes), target_(std::move(c.target)), wss_target_(std::move(c.wss_target)),
        udp_target_(std::move(c.udp_target)), key_(c.key), keyed_(c.keyed), over_udp_(c.udp),
        hub_(std::move(c.hub)), offered_(std::move(c.offered)) {
        if (!offered_.empty()) { asking_ = true; return; }
        if (keyed_) { dial_keyed(); return; }
        if (c.udp) udp_ = std::make_unique<UdpDialer>(udp_target_);
        else if (c.wss) wss_ = std::make_unique<WssDialer>(wss_target_, c.control_ticket, c.bulk_ticket);
        else dialer_ = std::make_unique<LinkDialer>(target_, c.control_ticket, c.bulk_ticket);
    }
    // The caller holds mutex(). Existing rows retain this endpoint and completed tensors.
    bool renew(const TicketBytes& control, const TicketBytes& bulk) {
        if (report_.state != EndpointState::Closed && report_.state != EndpointState::Failed) return false;
        if (dialer_) dialer_ = std::make_unique<LinkDialer>(target_, control, bulk);
        else if (wss_) wss_ = std::make_unique<WssDialer>(wss_target_, control, bulk);
        else return false;
        renewed();
        return true;
    }
    // The same for a side that meets its peer at a UDP broker with a rendezvous it was given: the next rendezvous, for the
    // same broker, prefix and role. A side that holds the broker's key, or that a hub introduced, gets its own.
    bool renew(const LinkId& id, uint64_t expires_at, const Key& key) {
        if (report_.state != EndpointState::Closed && report_.state != EndpointState::Failed) return false;
        if (!udp_ || keyed_ || !offered_.empty()) return false;
        UdpTarget next = udp_target_;
        next.link_id = id; next.expires_at = expires_at; next.key = key;
        udp_ = std::make_unique<UdpDialer>(next);
        udp_target_ = std::move(next);
        renewed();
        return true;
    }
    ~LinkEndpoint() {
        for (auto& p : partial_) nodus_tensor_destroy(p.second.handle);
        for (const auto& c : completed_) nodus_tensor_destroy(c.first);
    }
    uint16_t listen_port() const { return report_.listen_port; }
    std::mutex& mutex() { return mutex_; }

    // The host owns this seat. A renewal cannot install, reclaim or transfer it.
    // Keep the listener and its one-use ticket ledger across changes of occupant.
    bool arm_play(const LinkId& id, uint64_t account, uint64_t until, bool renew) {
        const auto now = uint64_t(std::time(nullptr));
        if (!play_ || !listener_ || !account || id == LinkId{} || until <= now || until - now > 300) return false;
        if (renew) {
            if (id != play_id_ || account != play_account_ || play_until_ <= now || !linked()) return false;
            play_until_ = std::max(play_until_, until);
            return true;
        }
        if (id == play_id_) return false;
        clear_play();
        play_id_ = id;
        play_account_ = account;
        play_until_ = until;
        return true;
    }
    bool disarm_play(const LinkId& id) {
        if (!play_ || !play_until_ || play_id_ != id) return false;
        clear_play();
        return true;
    }

    // Advance whichever side this is, then the link and the bulk pumps. Caller holds mutex().
    void poll() {
        if (!offered_.empty() && !asking_ && (report_.state == EndpointState::Closed || report_.state == EndpointState::Failed)) {
            asking_ = true;                                   // the hub's row asks for another introduction
            again_ = std::chrono::steady_clock::now() + std::chrono::seconds(pause_);
            pause_ = std::min(pause_ * 2, 30);
        }
        if (keyed_ && (report_.state == EndpointState::Closed || report_.state == EndpointState::Failed)) {
            const auto now = std::chrono::steady_clock::now();
            if (!waiting_) { waiting_ = true; again_ = now + std::chrono::seconds(pause_); pause_ = std::min(pause_ * 2, 30); }
            if (now < again_) return;
            waiting_ = false;
            dial_keyed();
        }
        if (listener_) {
            const auto now = uint64_t(std::time(nullptr));
            if (play_until_ && now >= play_until_) clear_play();
            listener_->poll(now);
            while (auto l = listener_->take()) {
                if (link_ && !link_->closed()) { l->close(1008); ++report_.peers_refused; continue; }
                adopt(std::move(l));
            }
        } else if (dialer_ && !link_) {
            dialer_->poll();
            if (dialer_->failed()) report_.state = EndpointState::Failed;
            else if (dialer_->ready()) adopt(dialer_->take());
        } else if (udp_ && !link_) {
            udp_->poll();
            if (udp_->failed()) { report_.state = EndpointState::Failed; if (udp_->reason()) report_.reason = udp_->reason(); }
            else if (udp_->ready()) adopt(udp_->take());
        } else if (wss_ && !link_) {
            wss_->poll();
            if (wss_->failed()) { report_.state = EndpointState::Failed; if (wss_->reason()) report_.reason = wss_->reason(); }
            else if (wss_->ready()) adopt(wss_->take());
        }
        if (!link_) return;
        link_->poll();
        pump_out(); pump_in();
        link_->poll();
        report_.link = link_->stats();
        report_.traffic = link_->traffic();
        if (link_->closed()) { report_.state = EndpointState::Closed; drop_partials(); }
    }
    // The link is over for good: its connection closed, nothing listening or dialling, no offer on a hub, nothing kept to
    // send. Rows that still hold this endpoint find it not linked. The caller holds mutex().
    void shut() {
        if (link_) link_->close(1000);
        link_.reset(); listener_.reset(); dialer_.reset(); wss_.reset(); udp_.reset();
        keyed_ = false; waiting_ = false; offers_ = false; asking_ = false;
        hub_.clear(); offered_.clear();
        out_.clear(); report_.held_out = 0;
        drop_partials();
        report_.state = EndpointState::Closed; report_.reason = "closed here";
    }
    bool linked() const { return link_ && !link_->closed(); }

    bool send_control(const ControlPacket& p) { return !play_ && linked() && link_->send_control(p); }
    // The link's own buffer (owner, 2026-12-23: "the link can have its own buffer of considerable size to accommodate
    // handling these sustains ... with the larger buffer have time to negotiate pauses"): the most bytes of tensors it holds
    // each way. Only what is held is allocated. One tensor larger than the buffer still passes, alone.
    void set_buffer(uint64_t out, uint64_t in) { report_.buffer_out = out; report_.buffer_in = in; }
    int32_t arrivals() const { return int32_t(completed_.size()); }   // whole tensors no row has taken yet
    bool receive_control(ControlPacket& p) { return !play_ && link_ && link_->receive_control(p); }

    bool queue_bulk(const NodusTensorDesc& d, std::vector<uint8_t> bytes) {
        if (!linked() || (!out_.empty() && report_.held_out + bytes.size() > report_.buffer_out)) return false;
        if (play_ && (d.dtype != NODUS_DTYPE_U8 || d.rank != 1 || bytes.size() != sizeof(graph_peer::Look) ||
                      get_le(bytes.data(), 4) != graph_peer::kLookMagic)) return false;
        report_.held_out += bytes.size();
        Out o; o.desc = d; o.bytes = std::move(bytes); out_.push_back(std::move(o)); return true;
    }
    uint64_t take_bulk() {
        if (completed_.empty()) return 0;
        const auto [h, bytes] = completed_.front(); completed_.pop_front();
        report_.held_in -= bytes; return h;
    }
    // Hubs (nodus_link_rows.h). The caller holds mutex().
    bool offer(std::string hub, uint8_t kind, std::string host, uint16_t port) {
        if (play_) return false;
        const bool udp = keyed_ && over_udp_ && udp_target_.role == Role::Host;
        if (kind > 2 || (kind == 2 ? !udp : !listener_)) return false;
        hub_ = std::move(hub); offer_.kind = kind; offer_.host = std::move(host); offer_.port = port;
        offer_.prefix = udp ? udp_target_.prefix : prefix_;
        offers_ = true;
        return true;
    }
    const std::string& hub() const { return hub_; }
    const std::string& offered() const { return offered_; }
    bool offers() const { return offers_; }
    const LinkOptions& options() const { return options_; }
    bool set_options(const LinkOptions& o) {
        if (o.seal && !keyed_ && !listener_ && offered_.empty()) return false;   // a dialer with bare tickets holds no key
        // Sealing holds for a whole connection: a change ends this one, so that nothing is handed to it any more.
        const bool anew = o.seal != options_.seal && link_ && !udp_ && !link_->closed();
        options_ = o;
        if (anew) link_->close(1000);
        if (link_) link_->repair(o.repair);
        return true;
    }
    LinkIntroduction introduction() {
        LinkIntroduction to = offer_;
        const uint64_t now = uint64_t(std::time(nullptr)), life = 120;
        to.expires_at = now + life;
        to.link_id = new_link_id();
        if (to.kind == 2) {
            to.key = rendezvous_key(key_, to.link_id, Role::Dialer, to.expires_at, to.prefix);
            again_ = {}; pause_ = 1;                          // this side says hello to the broker now, not after its pause
        } else {
            if (options_.seal) { to.sealed = true; to.key = seal_key(key_, to.link_id); }
            to.control = sign_ticket(make_ticket(Channel::Control, Role::Dialer, to.link_id, to.prefix, 0, now, life), key_);
            to.bulk = sign_ticket(make_ticket(Channel::Bulk, Role::Dialer, to.link_id, to.prefix, 0, now, life), key_);
        }
        return to;
    }
    bool wanted() {                                           // ask now; and again in 2 s if no answer comes
        const auto now = std::chrono::steady_clock::now();
        if (!asking_ || now < again_) return false;
        again_ = now + std::chrono::seconds(2);
        return true;
    }
    void introduce(const LinkIntroduction& to) {
        if (!asking_) return;
        link_.reset(); wss_.reset(); udp_.reset(); drop_partials();
        asking_ = false;
        sealed_ = to.kind != 2 && to.sealed; seal_key_ = to.key;
        if (to.kind == 2) {
            udp_target_ = {};
            udp_target_.broker_host = to.host; udp_target_.broker_port = to.port; udp_target_.prefix = to.prefix;
            udp_target_.link_id = to.link_id; udp_target_.expires_at = to.expires_at; udp_target_.key = to.key;
            udp_ = std::make_unique<UdpDialer>(udp_target_);
        } else {
            wss_target_ = {};
            wss_target_.host = to.host; wss_target_.port = to.port; wss_target_.prefix = to.prefix; wss_target_.secure = to.kind == 1;
            wss_ = std::make_unique<WssDialer>(wss_target_, to.control, to.bulk);
        }
        report_.state = EndpointState::Waiting;
    }
    void refused() { if (asking_) report_.reason = "the peer does not offer this cable"; }
    LinkPeerState standing() const {
        LinkPeerState s;
        s.state = report_.state;
        s.counts = {report_.held_out, report_.held_in, report_.pauses_sent, report_.pauses_received, report_.bulk_tensors_sent,
                    report_.bulk_tensors_received, report_.bulk_refused, report_.bulk_dropped};
        return s;
    }
    std::optional<LinkPeerState> peer;                        // what the other end last said of this cable

    uint64_t maximum() const { return maximum_; }
    EndpointReport& report() { return report_; }
    EndpointTransport transport() const {
        if (udp_ || over_udp_) return EndpointTransport::Udp;
        if (listener_ || wss_ || dialer_) return EndpointTransport::Tcp;
        return EndpointTransport::Unresolved;
    }

private:
    void clear_play() {
        play_until_ = play_account_ = 0;
        if (link_) link_->close(1008);
        renewed();
        for (const auto& entry : completed_) nodus_tensor_destroy(entry.first);
        completed_.clear();
        report_.held_in = 0;
        report_.connection = {};
        kept_in_.clear();
        kept_out_.clear();
    }
    struct Out {
        NodusTensorDesc desc{};
        std::vector<uint8_t> bytes, descriptor, packed;      // the last two are made when it is its turn to leave
        uint64_t stream = 0; size_t written = 0;
        bool ready = false;
        const std::vector<uint8_t>& wire() const { return packed.empty() ? bytes : packed; }
    };
    struct Partial { uint64_t handle = 0, total = 0; bool dropped = false; uint32_t flags = 0, stride = 1; std::vector<uint8_t> packed; };

    // The tensor as it travels. What one is taken against is always the last one both ends kept, on this connection.
    void prepare(Out& o) {
        o.ready = true;
        uint32_t flags = 0;
        o.packed.clear();
        const bool may = options_.pack == 1 ? peer_unpacks_ || peer.has_value() : options_.pack < 0 && peer_packs_;
        const auto began = std::chrono::steady_clock::now();
        if (may && skip_) --skip_;
        else if (may) {
            bool against = false;
            if (pack_tensor(o.bytes, kept_out_, pack_stride(o.desc.dtype, o.desc.rank), o.packed, against)) flags = kPacked | (against ? kAgainst : 0);
            else { o.packed.clear(); skip_ = 8; }            // not this kind of data: look again some tensors later
            if (o.bytes.size() <= kMostKept) { flags |= kKeep; kept_out_ = o.bytes; }
        }
        report_.pack_us += uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - began).count());
        o.descriptor = encode_descriptor(o.desc, flags);
    }
    // All of a packed tensor is here: its bytes go into its handle.
    bool unpack(Partial& p) {
        const auto began = std::chrono::steady_clock::now();
        std::vector<uint8_t> raw(p.total);
        const bool good = p.flags & kPacked ? unpack_tensor(p.packed, p.flags & kAgainst ? &kept_in_ : nullptr, p.stride, raw)
                                            : nodus_tensor_read(p.handle, 0, raw.data(), raw.size()) == int64_t(raw.size());
        if (good && (p.flags & kPacked) && nodus_tensor_write(p.handle, 0, raw.data(), raw.size()) != int64_t(raw.size())) return false;
        if (p.flags & kKeep) { if (good) kept_in_ = std::move(raw); else kept_in_.clear(); }
        report_.unpack_us += uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - began).count());
        return good;
    }

    void renewed() {                                         // a new dial has begun: nothing of the old connection is kept
        link_.reset();
        drop_partials();
        out_.clear();
        report_.held_out = 0;
        report_.state = EndpointState::Waiting;
        report_.account = 0;
        report_.reason.clear();
    }
    void dial_keyed() {
        link_.reset(); wss_.reset(); udp_.reset(); drop_partials();
        const auto id = new_link_id();
        const uint64_t now = uint64_t(std::time(nullptr)), life = 240;
        if (over_udp_) {
            udp_target_.link_id = id; udp_target_.expires_at = now + life;
            udp_target_.key = rendezvous_key(key_, id, udp_target_.role, now + life, udp_target_.prefix);
            udp_ = std::make_unique<UdpDialer>(udp_target_);
        } else {
            const auto ticket = [&](Channel c) { return sign_ticket(make_ticket(c, Role::Dialer, id, wss_target_.prefix, 0, now, life), key_); };
            wss_ = std::make_unique<WssDialer>(wss_target_, ticket(Channel::Control), ticket(Channel::Bulk));
        }
        report_.state = EndpointState::Waiting;
    }
    void adopt(std::unique_ptr<Link> l) {
        drop_partials();
        if (keyed_ || !offered_.empty()) { if (!out_.empty()) { out_.front().stream = 0; out_.front().written = 0; out_.front().ready = false; } pause_ = 1; report_.reason.clear(); }
        else { out_.clear(); report_.held_out = 0; }
        paused_ = false;
        asked_ = peer_knows_ = peer_unpacks_ = peer_packs_ = false;
        kept_out_.clear(); kept_in_.clear(); skip_ = 0;
        link_ = std::move(l);
        report_.connection = link_->id();
        report_.role = link_->role();
        const bool web = !udp_, asked = !offered_.empty();
        if (web && (asked ? sealed_ : options_.seal != 0)) {
            const Key k = asked ? seal_key_ : seal_key(key_, link_->id());
            link_->wrap([&](std::unique_ptr<Stream> s, Channel c) -> std::unique_ptr<Stream> { return std::make_unique<SealedStream>(std::move(s), k, link_->role(), c); });
        }
        link_->repair(options_.repair); report_.state = EndpointState::Linked; report_.account = link_->account();
    }
    void drop_partials() {
        for (auto& p : partial_) if (p.second.handle) { nodus_tensor_destroy(p.second.handle); report_.held_in -= p.second.total; }
        partial_.clear();
    }
    void pump_out() {
        while (!out_.empty()) {
            Out& o = out_.front();
            if (!o.stream) {
                if (link_->paused_by_peer() != paused_) { paused_ = !paused_; report_.pauses_received += paused_; }
                if (paused_) return;
                if (!o.ready) prepare(o);
                o.stream = link_->begin_bulk(o.descriptor.data(), o.descriptor.size(), o.wire().size());
                if (!o.stream) return;
            }
            const auto& wire = o.wire();
            if (o.written < wire.size()) o.written += link_->write_bulk(o.stream, wire.data() + o.written, wire.size() - o.written);
            if (o.written < wire.size() || !link_->end_bulk(o.stream)) return;
            report_.raw_out += o.bytes.size(); report_.wire_out += wire.size();
            ++report_.bulk_tensors_sent; report_.held_out -= o.bytes.size(); out_.pop_front();
        }
    }
    void pump_in() {
        BulkEvent e;
        // A tensor begun is always finished; past that, the buffer's size is the limit.
        while ((report_.held_in < report_.buffer_in || completed_.empty() || !partial_.empty()) && link_->receive_bulk(e)) {
            if (e.kind == BulkKind::Begin) {
                Partial p;
                int32_t dtype = 0; uint32_t rank = 0; uint64_t shape[NODUS_TENSOR_MAX_RANK] = {};
                NodusTensorDesc d{};
                const bool read = decode_descriptor(e.data, dtype, rank, shape);
                p.flags = read ? uint32_t(get_le(e.data.data() + 12, 4)) : 0;
                uint64_t whole = read ? nodus_tensor_dtype_size(dtype) : 0;   // what a packed one unpacks to, before any is made
                for (uint32_t i = 0; i < rank && whole <= maximum_ && read; ++i) whole = shape[i] > maximum_ ? maximum_ + 1 : whole * shape[i];
                p.total = p.flags & kPacked ? whole : e.total;
                p.stride = pack_stride(dtype, rank);
                peer_packs_ = peer_packs_ || (p.flags & kPacked);
                if (e.total > maximum_ || p.total > maximum_ || !read
                    || (play_ && (dtype != NODUS_DTYPE_U8 || rank != 1 || shape[0] != p.total ||
                                  p.total < sizeof(canvas_hook::Result) || p.total > (64ull << 20)))
                    || !(p.handle = nodus_tensor_create(dtype, rank, shape))
                    || nodus_tensor_describe(p.handle, &d) != NODUS_OK || uint64_t(d.total_bytes) != p.total) {
                    if (p.handle) nodus_tensor_destroy(p.handle);
                    p.handle = 0; p.dropped = true; ++report_.bulk_dropped;
                    if (p.flags & kKeep) kept_in_.clear();
                } else {
                    report_.held_in += p.total;
                    peer_knows_ = peer_knows_ || (p.flags & kKnowsPauses);
                    peer_unpacks_ = peer_unpacks_ || (p.flags & kKnowsPacked);
                }
                partial_[e.stream] = std::move(p);
            } else if (e.kind == BulkKind::Chunk) {
                auto it = partial_.find(e.stream);
                if (it == partial_.end() || it->second.dropped) continue;
                report_.wire_in += e.data.size();
                if (it->second.flags & kPacked) { it->second.packed.insert(it->second.packed.end(), e.data.begin(), e.data.end()); continue; }
                if (nodus_tensor_write(it->second.handle, e.offset, e.data.data(), e.data.size()) != int64_t(e.data.size())) {
                    nodus_tensor_destroy(it->second.handle); it->second.handle = 0; it->second.dropped = true; ++report_.bulk_dropped;
                    report_.held_in -= it->second.total;
                }
            } else {
                auto it = partial_.find(e.stream);
                if (it == partial_.end()) continue;
                if (e.kind == BulkKind::End && !it->second.dropped && (it->second.flags & (kPacked | kKeep)) && !unpack(it->second)) {
                    nodus_tensor_destroy(it->second.handle); it->second.handle = 0; it->second.dropped = true; ++report_.bulk_dropped;
                    report_.held_in -= it->second.total;
                }
                if (play_ && e.kind == BulkKind::End && !it->second.dropped) {
                    // Only this peer's graph and samples. A guest may neither relay
                    // another graph nor ask our canvas to execute a request.
                    const auto kind = graph_peer::kind_of(it->second.handle);
                    if (kind != graph_peer::Kind::answer && kind != graph_peer::Kind::samples) {
                        it->second.dropped = true;
                        ++report_.bulk_dropped;
                    }
                }
                if (e.kind == BulkKind::End && !it->second.dropped) { report_.raw_in += it->second.total; completed_.emplace_back(it->second.handle, it->second.total); ++report_.bulk_tensors_received; }
                else if (it->second.handle) { nodus_tensor_destroy(it->second.handle); report_.held_in -= it->second.total; }
                partial_.erase(it);
            }
        }
        // One message when the buffer is three quarters full, one when it is down to half: the last quarter takes what was
        // already on its way.
        const bool ask = asked_ ? report_.held_in > report_.buffer_in / 2 : report_.held_in >= report_.buffer_in / 4 * 3;
        if (peer_knows_ && ask != asked_ && link_->ask_pause(ask)) { asked_ = ask; report_.pauses_sent += ask; }
    }

    std::mutex mutex_;
    uint64_t maximum_;
    DialTarget target_;
    WssTarget wss_target_;
    UdpTarget udp_target_;
    Key key_{};
    bool keyed_ = false, over_udp_ = false, waiting_ = false;
    std::string prefix_;                                     // a hosted link's
    bool play_ = false;
    LinkId play_id_{};
    uint64_t play_account_ = 0, play_until_ = 0;
    std::string hub_, offered_;                              // the hub this cable is offered on, or asked for on by this name
    LinkIntroduction offer_;
    bool offers_ = false, asking_ = false;
    int pause_ = 1;                                          // seconds before the next dial of a keyed link
    std::chrono::steady_clock::time_point again_{};
    std::unique_ptr<LinkListener> listener_;
    std::unique_ptr<LinkDialer> dialer_;
    std::unique_ptr<WssDialer> wss_;
    std::unique_ptr<UdpDialer> udp_;
    std::unique_ptr<Link> link_;
    std::deque<Out> out_;
    std::unordered_map<uint64_t, Partial> partial_;
    std::deque<std::pair<uint64_t, uint64_t>> completed_;   // handle, bytes
    bool asked_ = false, peer_knows_ = false, paused_ = false;
    LinkOptions options_;
    bool peer_unpacks_ = false, peer_packs_ = false, sealed_ = false;
    Key seal_key_{};                                        // of the connection a hub introduced
    std::vector<uint8_t> kept_out_, kept_in_;               // the last tensor kept, each way
    int skip_ = 0;
    EndpointReport report_;
};

}  // namespace nodus::link
