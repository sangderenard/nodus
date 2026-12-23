#pragma once
// The Nodus link's shared endpoint: the host listener or dialer and the bulk/control pumps that the two rows
// <id>.control and <id>.bulk share (include/nodus_link_rows.h). Used by module_library/source/tools/nodus_link.cpp
// (the row) and src/nodus_link_rows.cpp (the registration). Research case 98d49cb8520e44d092c5d134c37c3c32, stage 2.
#include "nodus_link_rows.h"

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
// sender knows Pause and Resume (an older one leaves it 0 and is never sent them; its socket simply goes unread).
constexpr uint32_t kDescriptorMagic = 0x31444C4E;
constexpr uint32_t kKnowsPauses = 1;

inline std::vector<uint8_t> encode_descriptor(const NodusTensorDesc& d) {
    std::vector<uint8_t> b(16 + 8 * size_t(d.rank));
    put_le(b.data(), kDescriptorMagic, 4); put_le(b.data() + 4, d.dtype, 4); put_le(b.data() + 8, d.rank, 4); put_le(b.data() + 12, kKnowsPauses, 4);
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

}  // namespace

class LinkEndpoint {
public:
    explicit LinkEndpoint(LinkHostConfig c) : maximum_(c.maximum_bulk_bytes) {
        key_ = c.key; prefix_ = c.prefix;
        ListenerConfig lc; lc.port = c.port; lc.prefix = c.prefix; lc.key = c.key;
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
        link_.reset();
        drop_partials();
        out_.clear();
        report_.held_out = 0;
        report_.state = EndpointState::Waiting;
        report_.account = 0;
        report_.reason.clear();
        return true;
    }
    ~LinkEndpoint() {
        for (auto& p : partial_) nodus_tensor_destroy(p.second.handle);
        for (const auto& c : completed_) nodus_tensor_destroy(c.first);
    }
    uint16_t listen_port() const { return report_.listen_port; }
    std::mutex& mutex() { return mutex_; }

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
            listener_->poll(uint64_t(std::time(nullptr)));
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
        if (link_->closed()) { report_.state = EndpointState::Closed; drop_partials(); }
    }
    bool linked() const { return link_ && !link_->closed(); }

    bool send_control(const ControlPacket& p) { return linked() && link_->send_control(p); }
    // The link's own buffer (owner, 2026-12-23: "the link can have its own buffer of considerable size to accommodate
    // handling these sustains ... with the larger buffer have time to negotiate pauses"): the most bytes of tensors it holds
    // each way. Only what is held is allocated. One tensor larger than the buffer still passes, alone.
    void set_buffer(uint64_t out, uint64_t in) { report_.buffer_out = out; report_.buffer_in = in; }
    int32_t arrivals() const { return int32_t(completed_.size()); }   // whole tensors no row has taken yet
    bool receive_control(ControlPacket& p) { return link_ && link_->receive_control(p); }

    bool queue_bulk(const NodusTensorDesc& d, std::vector<uint8_t> bytes) {
        if (!linked() || (!out_.empty() && report_.held_out + bytes.size() > report_.buffer_out)) return false;
        report_.held_out += bytes.size();
        Out o; o.descriptor = encode_descriptor(d); o.bytes = std::move(bytes); out_.push_back(std::move(o)); return true;
    }
    uint64_t take_bulk() {
        if (completed_.empty()) return 0;
        const auto [h, bytes] = completed_.front(); completed_.pop_front();
        report_.held_in -= bytes; return h;
    }
    // Hubs (nodus_link_rows.h). The caller holds mutex().
    bool offer(std::string hub, uint8_t kind, std::string host, uint16_t port) {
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
    LinkIntroduction introduction() {
        LinkIntroduction to = offer_;
        const uint64_t now = uint64_t(std::time(nullptr)), life = 120;
        to.expires_at = now + life;
        to.link_id = new_link_id();
        if (to.kind == 2) {
            to.key = rendezvous_key(key_, to.link_id, Role::Dialer, to.expires_at, to.prefix);
            again_ = {}; pause_ = 1;                          // this side says hello to the broker now, not after its pause
        } else {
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

private:
    struct Out { std::vector<uint8_t> descriptor, bytes; uint64_t stream = 0; size_t written = 0; };
    struct Partial { uint64_t handle = 0, total = 0; bool dropped = false; };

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
        if (keyed_ || !offered_.empty()) { if (!out_.empty()) { out_.front().stream = 0; out_.front().written = 0; } pause_ = 1; report_.reason.clear(); }
        else { out_.clear(); report_.held_out = 0; }
        paused_ = false;
        asked_ = peer_knows_ = false;
        link_ = std::move(l); report_.state = EndpointState::Linked; report_.account = link_->account();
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
                o.stream = link_->begin_bulk(o.descriptor.data(), o.descriptor.size(), o.bytes.size());
                if (!o.stream) return;
            }
            if (o.written < o.bytes.size()) o.written += link_->write_bulk(o.stream, o.bytes.data() + o.written, o.bytes.size() - o.written);
            if (o.written < o.bytes.size() || !link_->end_bulk(o.stream)) return;
            ++report_.bulk_tensors_sent; report_.held_out -= o.bytes.size(); out_.pop_front();
        }
    }
    void pump_in() {
        BulkEvent e;
        // A tensor begun is always finished; past that, the buffer's size is the limit.
        while ((report_.held_in < report_.buffer_in || completed_.empty() || !partial_.empty()) && link_->receive_bulk(e)) {
            if (e.kind == BulkKind::Begin) {
                Partial p; p.total = e.total;
                int32_t dtype = 0; uint32_t rank = 0; uint64_t shape[NODUS_TENSOR_MAX_RANK] = {};
                NodusTensorDesc d{};
                if (e.total > maximum_ || !decode_descriptor(e.data, dtype, rank, shape)
                    || !(p.handle = nodus_tensor_create(dtype, rank, shape))
                    || nodus_tensor_describe(p.handle, &d) != NODUS_OK || d.total_bytes != e.total) {
                    if (p.handle) nodus_tensor_destroy(p.handle);
                    p.handle = 0; p.dropped = true; ++report_.bulk_dropped;
                } else {
                    report_.held_in += p.total;
                    peer_knows_ = peer_knows_ || (get_le(e.data.data() + 12, 4) & kKnowsPauses);
                }
                partial_[e.stream] = p;
            } else if (e.kind == BulkKind::Chunk) {
                auto it = partial_.find(e.stream);
                if (it == partial_.end() || it->second.dropped) continue;
                if (nodus_tensor_write(it->second.handle, e.offset, e.data.data(), e.data.size()) != int64_t(e.data.size())) {
                    nodus_tensor_destroy(it->second.handle); it->second.handle = 0; it->second.dropped = true; ++report_.bulk_dropped;
                    report_.held_in -= it->second.total;
                }
            } else {
                auto it = partial_.find(e.stream);
                if (it == partial_.end()) continue;
                if (e.kind == BulkKind::End && !it->second.dropped) { completed_.emplace_back(it->second.handle, it->second.total); ++report_.bulk_tensors_received; }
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
    EndpointReport report_;
};

}  // namespace nodus::link
