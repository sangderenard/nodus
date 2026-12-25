#pragma once
// Nodus link over direct UDP: rendezvous at a broker, hole punching, then the ordinary Link over two reliable, ordered,
// AES-256-GCM message streams that share one UDP socket. Research case a02ca4a5d8eb4dbb85e91a76daa0f53d (ticket
// d3da321de3234a3783e4201fec36909e). Owner, 2026-11-19: "a page that brokers and then hands off to udp"; "aes-gcm is worth
// building into nodus ... if it's intended to be a computational backend across the internet".
//
// Both Nodus instances only make outgoing requests. Each gets a rendezvous (link id, role, expiry, key K) from
// POST /api/link/rendezvous/<prefix> (turing examples/meowdoku/link_broker.py), says HELLO to the broker's UDP port from
// its own socket, and receives an INTRO sealed with K: the peer's public address and a session key. Then both send
// PUNCH datagrams to each other until one arrives, and the Link runs peer to peer; the broker never carries link data.
//
// Broker datagrams (identical to link_broker.py):
//   HELLO  "NLR1" u32 | 1 u8 | role u8 | prefix length u16 | link id [16] | expires_at u64 | local ipv4 [4] | local port u16 |
//          prefix | HMAC-SHA256(K, all before)
//   INTRO  "NLR1" u32 | 2 u8 | 0 u8 | 0 u16 | link id [16] | nonce [12] | AES-GCM(K, aad = first 24 bytes):
//          peer public ipv4 [4, network order] | peer public port u16 | peer role u8 | 0 u8 | pair id [16] | session key [32] |
//          peer local ipv4 [4] | peer local port u16
//   Two candidates per peer, as ICE has host and server-reflexive ones: punching goes to both, and the first address that
//   answers with the session key is the peer's. A pair behind one NAT meets on the local one, two networks on the public.
// Peer datagrams, all sealed with the session key S (AES-256-GCM, aad = the 16-byte header):
//   header "NLU1" u32 | kind u8 | channel u8 | 0 u16 | seq u64;   nonce = sender role | kind | channel | 0 | seq (12 bytes)
//   PUNCH 3, KEEPALIVE 6: pair id [16].   CLOSE 7: code u16.
//   DATA 4 (channel 1 control, 2 bulk): message length u32 | offset u32 | bytes; seq counts the channel's segments.
//   ACK 5: next expected seq u64 | bitmap u64 (bit i: seq next+1+i already held).
//   HELD 8: next expected seq u64 | up to 32 words of the same bitmap, sent beside ACK when more than 64 segments past the
//   gap are held (a peer that does not know it goes by the ACK).
//   REPAIR 9, when asked for: seq = the first of n segments; n u8 | xor of their lengths u16 | xor of their bytes, the short
//   ones filled with zeros. Whoever has all but one of them makes the missing one without waiting for it to be sent again.
// Reliability is selective-ack; every message arrives once, in order. How much is in flight follows the path: the window
// grows while nearly everything arrives and shrinks when more is lost than a noisy path loses by chance, one window for both channels, sent evenly over a round
// trip. A segment is sent again as soon as later ones have arrived without it, or after a time taken from the round trip.
//
// Platform: the classes in the platform region (UdpSocket, Aead, secure_zero) are the only system calls: Windows uses
// Winsock and CNG, POSIX uses BSD sockets and OpenSSL libcrypto (-lcrypto).
#include "nodus_link.h"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <future>
#include <map>

// ============ platform region: Windows (Winsock UDP, CNG AES-256-GCM) / POSIX (BSD sockets, OpenSSL AES-256-GCM) ============
// UdpSocket, Aead and secure_zero are the only system calls of this file.
#if defined(_WIN32)
namespace nodus::link {
class UdpSocket {
public:
    UdpSocket() {
        WSADATA w{}; if (WSAStartup(MAKEWORD(2, 2), &w) != 0) return;
        started_ = true;
        s_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s_ == INVALID_SOCKET) return;
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_ANY); a.sin_port = 0;
        u_long nb = 1;
        if (bind(s_, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || ioctlsocket(s_, FIONBIO, &nb) != 0) { closesocket(s_); s_ = INVALID_SOCKET; return; }
        // A full window in flight is kUdpWindow datagrams per channel; the default buffers (about 64 KB) drop most of it.
        int buffer = 16 << 20;
        setsockopt(s_, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buffer), sizeof(buffer));
        setsockopt(s_, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&buffer), sizeof(buffer));
    }
    ~UdpSocket() { if (s_ != INVALID_SOCKET) closesocket(s_); if (started_) WSACleanup(); }
    UdpSocket(const UdpSocket&) = delete; UdpSocket& operator=(const UdpSocket&) = delete;
    bool ok() const { return s_ != INVALID_SOCKET; }
    // ip in network order, port in host order
    bool send(uint32_t ip, uint16_t port, const uint8_t* p, size_t n) {
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = ip; a.sin_port = htons(port);
        return sendto(s_, reinterpret_cast<const char*>(p), int(n), 0, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == int(n);
    }
    // bytes received (0 when nothing is waiting)
    int receive(uint8_t* p, size_t cap, uint32_t& ip, uint16_t& port) {
        sockaddr_in a{}; int al = sizeof(a);
        int n = recvfrom(s_, reinterpret_cast<char*>(p), int(cap), 0, reinterpret_cast<sockaddr*>(&a), &al);
        if (n <= 0) return 0;
        ip = a.sin_addr.s_addr; port = ntohs(a.sin_port); return n;
    }
    uint16_t local_port() const {
        sockaddr_in a{}; int al = sizeof(a);
        return getsockname(s_, reinterpret_cast<sockaddr*>(&a), &al) == 0 ? ntohs(a.sin_port) : 0;
    }
    // This machine's address on the interface that reaches `ip` (network order); 0 when unknown. Sends nothing.
    static uint32_t local_ip_toward(uint32_t ip, uint16_t port) {
        SOCKET t = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (t == INVALID_SOCKET) return 0;
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = ip; a.sin_port = htons(port);
        uint32_t out = 0;
        if (connect(t, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0) {
            sockaddr_in l{}; int ll = sizeof(l);
            if (getsockname(t, reinterpret_cast<sockaddr*>(&l), &ll) == 0) out = l.sin_addr.s_addr;
        }
        closesocket(t); return out;
    }
    // A name to an IPv4 address (network order); blocking, so callers run it off the polling thread.
    static bool resolve(const std::string& host, uint32_t& ip) {
        WSADATA w{}; if (WSAStartup(MAKEWORD(2, 2), &w) != 0) return false;
        addrinfo hints{}; hints.ai_family = AF_INET; hints.ai_socktype = SOCK_DGRAM;
        addrinfo* r = nullptr; bool ok = getaddrinfo(host.c_str(), nullptr, &hints, &r) == 0 && r;
        if (ok) ip = reinterpret_cast<sockaddr_in*>(r->ai_addr)->sin_addr.s_addr;
        if (r) freeaddrinfo(r);
        WSACleanup(); return ok;
    }
private:
    SOCKET s_ = INVALID_SOCKET; bool started_ = false;
};

class Aead {   // AES-256-GCM, 12-byte nonce, 16-byte tag
public:
    explicit Aead(const uint8_t* key32) {
        static BCRYPT_ALG_HANDLE alg = [] {
            BCRYPT_ALG_HANDLE h = detail::provider(BCRYPT_AES_ALGORITHM, false);
            if (!BCRYPT_SUCCESS(BCryptSetProperty(h, BCRYPT_CHAINING_MODE, reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
                                                  ULONG(sizeof(BCRYPT_CHAIN_MODE_GCM)), 0)))
                throw std::runtime_error("CNG AES-GCM refused");
            return h;
        }();
        if (!BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(alg, &key_, nullptr, 0, const_cast<PUCHAR>(key32), 32, 0))) key_ = nullptr;
    }
    ~Aead() { if (key_) BCryptDestroyKey(key_); }
    Aead(const Aead&) = delete; Aead& operator=(const Aead&) = delete;
    bool ok() const { return key_ != nullptr; }
    // out holds n + 16 bytes (ciphertext then tag)
    bool seal(const uint8_t* nonce, const uint8_t* aad, size_t aad_n, const uint8_t* in, size_t n, uint8_t* out) const {
        BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info; BCRYPT_INIT_AUTH_MODE_INFO(info);
        info.pbNonce = const_cast<PUCHAR>(nonce); info.cbNonce = 12; info.pbAuthData = const_cast<PUCHAR>(aad); info.cbAuthData = ULONG(aad_n);
        info.pbTag = out + n; info.cbTag = 16; ULONG done = 0;
        return BCRYPT_SUCCESS(BCryptEncrypt(key_, const_cast<PUCHAR>(in), ULONG(n), &info, nullptr, 0, out, ULONG(n), &done, 0)) && done == n;
    }
    // in holds n bytes (ciphertext then tag); out holds n - 16; false when it does not authenticate
    bool open(const uint8_t* nonce, const uint8_t* aad, size_t aad_n, const uint8_t* in, size_t n, uint8_t* out) const {
        if (n < 16) return false;
        BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info; BCRYPT_INIT_AUTH_MODE_INFO(info);
        info.pbNonce = const_cast<PUCHAR>(nonce); info.cbNonce = 12; info.pbAuthData = const_cast<PUCHAR>(aad); info.cbAuthData = ULONG(aad_n);
        info.pbTag = const_cast<PUCHAR>(in + n - 16); info.cbTag = 16; ULONG done = 0;
        return BCRYPT_SUCCESS(BCryptDecrypt(key_, const_cast<PUCHAR>(in), ULONG(n - 16), &info, nullptr, 0, out, ULONG(n - 16), &done, 0));
    }
private:
    BCRYPT_KEY_HANDLE key_ = nullptr;
};
inline void secure_zero(void* p, size_t n) { SecureZeroMemory(p, n); }
}  // namespace nodus::link
#else
#include <openssl/evp.h>
#include <openssl/crypto.h>
namespace nodus::link {
class UdpSocket {
public:
    UdpSocket() {
        s_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s_ < 0) return;
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_ANY); a.sin_port = 0;
        if (bind(s_, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || !contracts::platform::set_nonblocking(s_)) { ::close(s_); s_ = -1; return; }
        // A full window in flight is kUdpWindow datagrams per channel; the default buffers (about 200 KB) drop most of it.
        int buffer = 16 << 20;
        setsockopt(s_, SOL_SOCKET, SO_RCVBUF, &buffer, sizeof(buffer));
        setsockopt(s_, SOL_SOCKET, SO_SNDBUF, &buffer, sizeof(buffer));
    }
    ~UdpSocket() { if (s_ >= 0) ::close(s_); }
    UdpSocket(const UdpSocket&) = delete; UdpSocket& operator=(const UdpSocket&) = delete;
    bool ok() const { return s_ >= 0; }
    // ip in network order, port in host order
    bool send(uint32_t ip, uint16_t port, const uint8_t* p, size_t n) {
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = ip; a.sin_port = htons(port);
        return sendto(s_, p, n, platform::kSendFlags, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == ssize_t(n);
    }
    // bytes received (0 when nothing is waiting)
    int receive(uint8_t* p, size_t cap, uint32_t& ip, uint16_t& port) {
        sockaddr_in a{}; socklen_t al = sizeof(a);
        ssize_t n = recvfrom(s_, p, cap, 0, reinterpret_cast<sockaddr*>(&a), &al);
        if (n <= 0) return 0;
        ip = a.sin_addr.s_addr; port = ntohs(a.sin_port); return int(n);
    }
    uint16_t local_port() const {
        sockaddr_in a{}; socklen_t al = sizeof(a);
        return getsockname(s_, reinterpret_cast<sockaddr*>(&a), &al) == 0 ? ntohs(a.sin_port) : 0;
    }
    // This machine's address on the interface that reaches `ip` (network order); 0 when unknown. Sends nothing.
    static uint32_t local_ip_toward(uint32_t ip, uint16_t port) {
        int t = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (t < 0) return 0;
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = ip; a.sin_port = htons(port);
        uint32_t out = 0;
        if (connect(t, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0) {
            sockaddr_in l{}; socklen_t ll = sizeof(l);
            if (getsockname(t, reinterpret_cast<sockaddr*>(&l), &ll) == 0) out = l.sin_addr.s_addr;
        }
        ::close(t); return out;
    }
    // A name to an IPv4 address (network order); blocking, so callers run it off the polling thread.
    static bool resolve(const std::string& host, uint32_t& ip) {
        addrinfo hints{}; hints.ai_family = AF_INET; hints.ai_socktype = SOCK_DGRAM;
        addrinfo* r = nullptr; bool ok = getaddrinfo(host.c_str(), nullptr, &hints, &r) == 0 && r;
        if (ok) ip = reinterpret_cast<sockaddr_in*>(r->ai_addr)->sin_addr.s_addr;
        if (r) freeaddrinfo(r);
        return ok;
    }
private:
    int s_ = -1;
};

class Aead {   // AES-256-GCM, 12-byte nonce, 16-byte tag (OpenSSL EVP)
public:
    explicit Aead(const uint8_t* key32) { std::memcpy(key_, key32, 32); ok_ = EVP_aes_256_gcm() != nullptr; }
    ~Aead() { OPENSSL_cleanse(key_, sizeof(key_)); }
    Aead(const Aead&) = delete; Aead& operator=(const Aead&) = delete;
    bool ok() const { return ok_; }
    // out holds n + 16 bytes (ciphertext then tag)
    bool seal(const uint8_t* nonce, const uint8_t* aad, size_t aad_n, const uint8_t* in, size_t n, uint8_t* out) const {
        Ctx c; if (!c.ctx) return false;
        int len = 0;
        if (EVP_EncryptInit_ex(c.ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1
            || EVP_CIPHER_CTX_ctrl(c.ctx, EVP_CTRL_GCM_SET_IVLEN, 12, nullptr) != 1
            || EVP_EncryptInit_ex(c.ctx, nullptr, nullptr, key_, nonce) != 1) return false;
        if (aad_n && EVP_EncryptUpdate(c.ctx, nullptr, &len, aad, int(aad_n)) != 1) return false;
        int done = 0;
        if (n) { if (EVP_EncryptUpdate(c.ctx, out, &len, in, int(n)) != 1) return false; done = len; }
        if (EVP_EncryptFinal_ex(c.ctx, out + done, &len) != 1) return false;
        done += len;
        return size_t(done) == n && EVP_CIPHER_CTX_ctrl(c.ctx, EVP_CTRL_GCM_GET_TAG, 16, out + n) == 1;
    }
    // in holds n bytes (ciphertext then tag); out holds n - 16; false when it does not authenticate
    bool open(const uint8_t* nonce, const uint8_t* aad, size_t aad_n, const uint8_t* in, size_t n, uint8_t* out) const {
        if (n < 16) return false;
        Ctx c; if (!c.ctx) return false;
        int len = 0; const size_t body = n - 16;
        if (EVP_DecryptInit_ex(c.ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1
            || EVP_CIPHER_CTX_ctrl(c.ctx, EVP_CTRL_GCM_SET_IVLEN, 12, nullptr) != 1
            || EVP_DecryptInit_ex(c.ctx, nullptr, nullptr, key_, nonce) != 1) return false;
        if (aad_n && EVP_DecryptUpdate(c.ctx, nullptr, &len, aad, int(aad_n)) != 1) return false;
        int done = 0;
        if (body) { if (EVP_DecryptUpdate(c.ctx, out, &len, in, int(body)) != 1) return false; done = len; }
        uint8_t tag[16]; std::memcpy(tag, in + body, 16);
        if (EVP_CIPHER_CTX_ctrl(c.ctx, EVP_CTRL_GCM_SET_TAG, 16, tag) != 1) return false;
        return EVP_DecryptFinal_ex(c.ctx, out + done, &len) > 0;
    }
private:
    struct Ctx { EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new(); ~Ctx() { EVP_CIPHER_CTX_free(ctx); } };
    uint8_t key_[32]; bool ok_ = false;
};
inline void secure_zero(void* p, size_t n) { OPENSSL_cleanse(p, n); }
}  // namespace nodus::link
#endif
// ============================================ end of the platform region ============================================

namespace nodus::link {

constexpr uint32_t kRendezvousMagic = 0x31524C4E;   // "NLR1"
constexpr uint32_t kUdpMagic = 0x31554C4E;          // "NLU1"
enum class UdpKind : uint8_t { Hello = 1, Intro = 2, Punch = 3, Data = 4, Ack = 5, Keepalive = 6, Close = 7, Held = 8, Repair = 9 };
constexpr size_t kUdpHeaderBytes = 16, kUdpTagBytes = 16, kUdpDataHead = 8;
constexpr size_t kUdpSegmentBytes = 1200;           // message bytes per DATA datagram: 1240 on the wire, under a 1472 MTU
constexpr size_t kUdpWindow = 2048;                 // most segments in flight per channel
constexpr size_t kUdpFirstWindow = 32, kUdpLeastWindow = 8;
constexpr int kUdpReordered = 3;                    // segments sent later that arrive first before one counts as lost
constexpr double kUdpNoise = 0.02;                  // this part lost within a round trip is noise, not a full path
constexpr double kUdpGrowth = 0.06;                 // how much of itself the window gains in a round trip, once past the fast start
constexpr size_t kUdpHeldWords = 32;
constexpr size_t kUdpRepairHead = 3, kUdpRecent = 256;
constexpr int kUdpMostRepair = 64, kUdpUsualRepair = 8;   // segments one repair covers
constexpr int kUdpResendMs = 250, kUdpHelloMs = 500, kUdpPunchMs = 100, kUdpKeepaliveMs = 5000, kUdpDeadMs = 30000;

struct UdpTarget {
    std::string broker_host;        // the name the rendezvous answered with
    uint16_t broker_port = 0;
    std::string prefix;
    Role role = Role::Dialer;       // this side: host or dialer (the rendezvous's direction)
    LinkId link_id{};               // this side's rendezvous link id
    uint64_t expires_at = 0;
    Key key{};                      // this side's rendezvous key K
    uint64_t account = 0;
    int timeout_ms = 15000;         // from the introduction to an open path (the punch). Before the introduction this
                                    // side says hello for as long as its rendezvous lives (expires_at): the other side
                                    // may come at any time in it, and a side that gave up early would not be there.
};

// The rendezvous key of one hello, from the broker's key (link_broker.py rendezvous_key): for a side that holds it.
inline Key rendezvous_key(const Key& broker, const LinkId& id, Role role, uint64_t expires_at, const std::string& prefix) {
    std::vector<uint8_t> b(29);
    put_le(b.data(), kRendezvousMagic, 4); std::memcpy(b.data() + 4, id.data(), 16);
    b[20] = uint8_t(role); put_le(b.data() + 21, expires_at, 8);
    b.insert(b.end(), prefix.begin(), prefix.end());
    return hmac_sha256(broker, b.data(), b.size());
}

// One UDP socket, the rendezvous and both channels. Shared by the two channel streams; driven by whoever polls.
class UdpCore {
public:
    using Clock = std::chrono::steady_clock;
    UdpCore(const UdpTarget& t, size_t max_message, size_t out_limit)
        : t_(t), max_message_(max_message), out_limit_(out_limit), start_(Clock::now()) {
        if (!sock_.ok()) { fail("no UDP socket"); return; }
        std::string host = t.broker_host;
        resolving_ = std::async(std::launch::async, [host] { uint32_t ip = 0; return UdpSocket::resolve(host, ip) ? ip : 0u; });
        rendezvous_ = std::make_unique<Aead>(t.key.data());
    }
    bool open() const { return state_ == State::Open; }
    bool closed() const { return state_ == State::Closed; }
    bool failed() const { return closed() && !was_open_; }
    const char* reason() const { return why_; }
    const LinkId& pair_id() const { return pair_; }

    void pump() {
        if (closed()) return;
        const auto now = Clock::now();
        if (state_ == State::Resolving) {
            if (resolving_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) { if (late(now)) fail("broker name did not resolve"); return; }
            broker_ip_ = resolving_.get();
            if (!broker_ip_) { fail("broker name did not resolve"); return; }
            local_ip_ = UdpSocket::local_ip_toward(broker_ip_, t_.broker_port); local_port_ = sock_.local_port();
            state_ = State::Hello;
        }
        receive_all(now);
        if (closed()) return;
        if (state_ == State::Hello) {
            if (unmet(now)) { fail("no introduction from the broker"); return; }
            if (now - last_hello_ >= std::chrono::milliseconds(kUdpHelloMs)) { send_hello(); last_hello_ = now; }
        } else if (state_ == State::Punching) {
            if (late(now)) { fail("hole punching timed out"); return; }
            if (now - last_punch_ >= std::chrono::milliseconds(kUdpPunchMs)) {
                send_small(UdpKind::Punch, 0, pair_.data(), pair_.size());                         // the public candidate
                if (local_peer_ip_ && (local_peer_ip_ != peer_ip_ || local_peer_port_ != peer_port_)) {
                    const uint32_t ip = peer_ip_; const uint16_t port = peer_port_;
                    peer_ip_ = local_peer_ip_; peer_port_ = local_peer_port_;                       // the local candidate
                    send_small(UdpKind::Punch, 0, pair_.data(), pair_.size());
                    peer_ip_ = ip; peer_port_ = port;
                }
                last_punch_ = now;
            }
        } else if (state_ == State::Open) {
            if (now - heard_ > std::chrono::milliseconds(kUdpDeadMs)) { fail("the peer went silent"); return; }
            refill(now);
            for (int c = 0; c < 2; ++c) { send_acks(c); send_segments(c, now); }
            if (now - sent_ > std::chrono::milliseconds(kUdpKeepaliveMs)) send_small(UdpKind::Keepalive, 0, pair_.data(), pair_.size());
        }
    }
    // channel 0 control, 1 bulk
    bool queue(int c, const uint8_t* a, size_t an, const uint8_t* b, size_t bn) {
        const size_t n = an + bn;
        if (closed() || n == 0 || n > max_message_ || ch_[c].queued_bytes + n > out_limit_) return false;
        std::vector<uint8_t> m; m.reserve(n);
        if (an) m.insert(m.end(), a, a + an);
        if (bn) m.insert(m.end(), b, b + bn);
        Chan& ch = ch_[c];
        for (size_t off = 0; off < n; off += kUdpSegmentBytes) {
            const size_t len = std::min(kUdpSegmentBytes, n - off);
            Segment s; s.bytes.resize(kUdpDataHead + len);
            put_le(s.bytes.data(), n, 4); put_le(s.bytes.data() + 4, off, 4);
            std::memcpy(s.bytes.data() + kUdpDataHead, m.data() + off, len);
            ch.waiting.push_back(std::move(s));
        }
        ch.queued_bytes += n; return true;
    }
    bool next(int c, std::vector<uint8_t>& out) {
        Chan& ch = ch_[c];
        if (ch.complete.empty()) return false;
        out = std::move(ch.complete.front()); ch.complete.pop_front(); return true;
    }
    void repair(int n) { every_ = std::clamp(n, -1, kUdpMostRepair); }
    std::array<uint64_t, 4> traffic() const { return {datagrams_, again_, repaired_, uint64_t(trip_ * 1000)}; }
    void close(uint16_t code) {
        if (closed()) return;
        if (state_ == State::Open) { uint8_t b[2]; put_le(b, code, 2); send_small(UdpKind::Close, 0, b, 2); }
        state_ = State::Closed; if (!why_) why_ = "closed";
    }

private:
    enum class State { Resolving, Hello, Punching, Open, Closed };
    struct Segment { std::vector<uint8_t> bytes; uint64_t seq = 0, turn = 0; Clock::time_point sent{}; bool again = false; };
    struct Chan {
        std::deque<Segment> waiting;                    // not yet given a seq
        std::map<uint64_t, Segment> unacked;            // in flight
        uint64_t next_seq = 0; size_t queued_bytes = 0;
        uint64_t newest = 0;                            // the latest send that arrived; the other channel's answers come apart
        std::map<uint64_t, std::vector<uint8_t>> held; // arrived ahead of `expected`
        uint64_t expected = 0; bool ack_due = false;
        std::vector<uint8_t> assembling; size_t assembled = 0;
        std::deque<std::vector<uint8_t>> complete;
        // Repairs: what the segments sent since the last one add up to, and the last segments that arrived, to mend with.
        uint64_t sum_first = 0; int summed = 0; uint16_t sum_length = 0; std::vector<uint8_t> sum;
        std::map<uint64_t, std::vector<uint8_t>> recent;
        struct Mend { int count = 0; uint16_t length = 0; std::vector<uint8_t> bytes; };
        std::map<uint64_t, Mend> mends;                // repairs that still miss more than one segment
    };

    bool late(Clock::time_point now) const { return now - start_ > std::chrono::milliseconds(t_.timeout_ms); }
    // Waiting at the broker ends with the rendezvous: past expires_at the broker refuses this side's hello anyway.
    bool unmet(Clock::time_point now) const { return t_.expires_at ? uint64_t(std::time(nullptr)) >= t_.expires_at : late(now); }
    void fail(const char* why) { if (!why_ || state_ != State::Closed) why_ = why; state_ = State::Closed; }
    uint8_t peer_role() const { return t_.role == Role::Host ? uint8_t(Role::Dialer) : uint8_t(Role::Host); }

    void send_hello() {
        std::vector<uint8_t> h(38 + t_.prefix.size());
        put_le(h.data(), kRendezvousMagic, 4); h[4] = uint8_t(UdpKind::Hello); h[5] = uint8_t(t_.role);
        put_le(h.data() + 6, t_.prefix.size(), 2); std::memcpy(h.data() + 8, t_.link_id.data(), 16);
        put_le(h.data() + 24, t_.expires_at, 8); std::memcpy(h.data() + 32, &local_ip_, 4); put_le(h.data() + 36, local_port_, 2);
        std::memcpy(h.data() + 38, t_.prefix.data(), t_.prefix.size());
        auto mac = hmac_sha256(t_.key, h.data(), h.size());
        h.insert(h.end(), mac.begin(), mac.end());
        sock_.send(broker_ip_, t_.broker_port, h.data(), h.size());
    }
    bool take_intro(const uint8_t* p, size_t n) {
        if (n != 24 + 12 + 62 + 16 || get_le(p, 4) != kRendezvousMagic || p[4] != uint8_t(UdpKind::Intro)
            || std::memcmp(p + 8, t_.link_id.data(), 16) != 0) return false;
        uint8_t plain[62];
        if (!rendezvous_->open(p + 24, p, 24, p + 36, 62 + 16, plain)) return false;
        std::memcpy(&local_peer_ip_, plain + 56, 4); local_peer_port_ = uint16_t(get_le(plain + 60, 2));
        std::memcpy(&peer_ip_, plain, 4); peer_port_ = uint16_t(get_le(plain + 4, 2));
        if (plain[6] != peer_role()) return false;
        std::memcpy(pair_.data(), plain + 8, 16);
        session_ = std::make_unique<Aead>(plain + 24);
        secure_zero(plain, sizeof(plain));
        if (!session_->ok()) { fail("session key refused"); return false; }
        state_ = State::Punching; start_ = Clock::now(); return true;
    }
    static void nonce(uint8_t* out, uint8_t role, UdpKind kind, uint8_t channel, uint64_t seq) {
        out[0] = role; out[1] = uint8_t(kind); out[2] = channel; out[3] = 0; put_le(out + 4, seq, 8);
    }
    void send_sealed(UdpKind kind, uint8_t channel, uint64_t seq, const uint8_t* p, size_t n) {
        uint8_t d[kUdpHeaderBytes + kUdpRepairHead + kUdpDataHead + kUdpSegmentBytes + kUdpTagBytes];
        put_le(d, kUdpMagic, 4); d[4] = uint8_t(kind); d[5] = channel; put_le(d + 6, 0, 2); put_le(d + 8, seq, 8);
        uint8_t iv[12]; nonce(iv, uint8_t(t_.role), kind, channel, seq);
        if (!session_->seal(iv, d, kUdpHeaderBytes, p, n, d + kUdpHeaderBytes)) return;
        sock_.send(peer_ip_, peer_port_, d, kUdpHeaderBytes + n + kUdpTagBytes);
        sent_ = Clock::now(); ++datagrams_;
    }
    void send_small(UdpKind kind, uint8_t channel, const uint8_t* p, size_t n) { send_sealed(kind, channel, small_seq_[uint8_t(kind) & 7]++, p, n); }

    void receive_all(Clock::time_point now) {
        uint8_t d[2048], plain[2048];
        for (int i = 0; i < 8192; ++i) {
            uint32_t ip = 0; uint16_t port = 0;
            const int n = sock_.receive(d, sizeof(d), ip, port);
            if (n <= 0) return;
            if (state_ == State::Hello) {
                if (ip == broker_ip_ && port == t_.broker_port) take_intro(d, size_t(n));
                continue;
            }
            if (size_t(n) < kUdpHeaderBytes + kUdpTagBytes || get_le(d, 4) != kUdpMagic || !session_) continue;
            const UdpKind kind = UdpKind(d[4]); const uint8_t channel = d[5]; const uint64_t seq = get_le(d + 8, 8);
            uint8_t iv[12]; nonce(iv, peer_role(), kind, channel, seq);
            const size_t m = size_t(n) - kUdpHeaderBytes - kUdpTagBytes;
            if (!session_->open(iv, d, kUdpHeaderBytes, d + kUdpHeaderBytes, m + kUdpTagBytes, plain)) continue;
            peer_ip_ = ip; peer_port_ = port; heard_ = now;           // the address that authenticates is the peer's
            if (state_ == State::Punching) { state_ = State::Open; was_open_ = true; send_small(UdpKind::Punch, 0, pair_.data(), pair_.size()); }
            if (kind == UdpKind::Data && (channel == 1 || channel == 2)) take_data(ch_[channel - 1], seq, plain, m);
            else if (kind == UdpKind::Repair && (channel == 1 || channel == 2) && m > kUdpRepairHead + kUdpDataHead) take_repair(ch_[channel - 1], seq, plain, m);
            else if (kind == UdpKind::Ack && (channel == 1 || channel == 2) && m == 16) take_ack(ch_[channel - 1], plain, 1, now);
            else if (kind == UdpKind::Held && (channel == 1 || channel == 2) && m > 8 && m % 8 == 0 && m <= 8 + 8 * kUdpHeldWords)
                take_ack(ch_[channel - 1], plain, m / 8 - 1, now);
            else if (kind == UdpKind::Close) { state_ = State::Closed; why_ = "the peer closed"; return; }
        }
    }
    void take_data(Chan& ch, uint64_t seq, const uint8_t* p, size_t n) {
        ch.ack_due = true;
        if (seq < ch.expected || seq >= ch.expected + 2 * kUdpWindow || n < kUdpDataHead) return;
        if (!ch.held.emplace(seq, std::vector<uint8_t>(p, p + n)).second) return;
        if (mending_) {
            ch.recent.emplace(seq, std::vector<uint8_t>(p, p + n));
            while (ch.recent.size() > kUdpRecent) ch.recent.erase(ch.recent.begin());
        }
        deliver(ch);
        if (!ch.mends.empty()) mend(ch);
    }
    void take_repair(Chan& ch, uint64_t first, const uint8_t* p, size_t n) {
        if (!mending_) { mending_ = true; return; }            // from here on, what arrives is kept for a while
        typename Chan::Mend m;
        m.count = p[0]; m.length = uint16_t(get_le(p + 1, 2)); m.bytes.assign(p + kUdpRepairHead, p + n);
        if (m.count < 1 || m.count > kUdpMostRepair || first + uint64_t(m.count) <= ch.expected || first > ch.expected + 2 * kUdpWindow) return;
        ch.mends.emplace(first, std::move(m));
        while (ch.mends.size() > 64) ch.mends.erase(ch.mends.begin());
        mend(ch);
    }
    void mend(Chan& ch) {
        for (auto it = ch.mends.begin(); it != ch.mends.end();) {
            auto& m = it->second;
            const uint64_t first = it->first, end = first + uint64_t(m.count);
            if (end <= ch.expected) { it = ch.mends.erase(it); continue; }
            uint64_t gone = 0; int missing = 0;
            for (uint64_t s = first; s < end && missing < 2; ++s) if (!ch.recent.count(s)) { gone = s; ++missing; }
            if (missing > 1) { ++it; continue; }
            if (missing == 1 && gone >= ch.expected && !ch.held.count(gone)) {
                for (uint64_t s = first; s < end; ++s) {
                    if (s == gone) continue;
                    const auto& b = ch.recent[s];
                    m.length = uint16_t(m.length ^ b.size());
                    if (b.size() > m.bytes.size()) m.bytes.resize(b.size());
                    for (size_t i = 0; i < b.size(); ++i) m.bytes[i] ^= b[i];
                }
                if (m.length >= kUdpDataHead && m.length <= m.bytes.size()) {
                    m.bytes.resize(m.length);
                    ch.recent.emplace(gone, m.bytes);
                    ch.held.emplace(gone, std::move(m.bytes));
                    ch.ack_due = true; ++repaired_;
                    ch.mends.erase(it);
                    deliver(ch);
                    it = ch.mends.begin();                    // the one made may complete another
                    continue;
                }
            }
            it = ch.mends.erase(it);
        }
    }
    void deliver(Chan& ch) {
        for (auto it = ch.held.find(ch.expected); it != ch.held.end(); it = ch.held.find(ch.expected)) {
            const std::vector<uint8_t>& s = it->second;
            const size_t total = size_t(get_le(s.data(), 4)), off = size_t(get_le(s.data() + 4, 4)), len = s.size() - kUdpDataHead;
            if (total == 0 || total > max_message_ || off + len > total || (off == 0) != (ch.assembled == 0) || off != ch.assembled) {
                fail("protocol violation on a UDP channel"); return;
            }
            if (off == 0) ch.assembling.assign(total, 0);
            std::memcpy(ch.assembling.data() + off, s.data() + kUdpDataHead, len);
            ch.assembled += len;
            if (ch.assembled == total) { ch.complete.push_back(std::move(ch.assembling)); ch.assembling.clear(); ch.assembled = 0; }
            ch.held.erase(it); ++ch.expected;
        }
    }
    // One segment reached the peer: what it says of the round trip and the window.
    std::map<uint64_t, Segment>::iterator arrived(Chan& ch, std::map<uint64_t, Segment>::iterator it, Clock::time_point now) {
        const Segment& s = it->second;
        ch.queued_bytes -= std::min(ch.queued_bytes, s.bytes.size() - kUdpDataHead);
        // A segment sent twice does not say which copy was answered, and one answered long after its followers was made
        // from a repair: neither says how long the path takes.
        const bool tells = !s.again && s.turn + kUdpReordered > ch.newest;
        ch.newest = std::max(ch.newest, s.turn);
        if (tells) {
            const double ms = std::chrono::duration<double, std::milli>(now - s.sent).count();
            if (trip_ <= 0) { trip_ = ms; wander_ = ms / 2; }
            else { wander_ += (std::abs(trip_ - ms) - wander_) / 4; trip_ += (ms - trip_) / 8; }
        }
        if (tells) {
            const double ms = std::chrono::duration<double, std::milli>(now - s.sent).count();
            least_ = least_ > 0 ? std::min(least_, ms) : ms;
            if (window_ < threshold_ && trip_ > least_ * 1.25 + 4) threshold_ = window_;   // a queue is forming: the path is full
        }
        timeouts_ = 0; answered_ = now;
        if (filled_ && trip_ < least_ * 2 + 10) window_ = std::min(double(kUdpWindow), window_ + (window_ < threshold_ ? 1. : std::max(kUdpGrowth, 1. / window_)));
        if (s.turn > round_) { round_ = turn_; gone_ = 0; }
        return ch.unacked.erase(it);
    }
    void take_ack(Chan& ch, const uint8_t* p, size_t words, Clock::time_point now) {
        const uint64_t next = get_le(p, 8);
        filled_ = double(ch_[0].unacked.size() + ch_[1].unacked.size()) * 2 >= window_;   // an idle path says nothing of its room
        while (!ch.unacked.empty() && ch.unacked.begin()->first < next) arrived(ch, ch.unacked.begin(), now);
        for (auto it = ch.unacked.upper_bound(next); it != ch.unacked.end();) {
            const uint64_t bit = it->first - next - 1;
            if (bit >= words * 64) break;
            it = get_le(p + 8 + 8 * size_t(bit / 64), 8) >> (bit % 64) & 1 ? arrived(ch, it, now) : std::next(it);
        }
    }
    void send_acks(int c) {
        Chan& ch = ch_[c];
        if (!ch.ack_due) return;
        uint8_t b[8 + 8 * kUdpHeldWords] = {};
        uint64_t bits[kUdpHeldWords] = {};
        size_t words = 1;
        for (auto it = ch.held.upper_bound(ch.expected); it != ch.held.end(); ++it) {
            const uint64_t bit = it->first - ch.expected - 1;
            if (bit >= kUdpHeldWords * 64) break;
            bits[bit / 64] |= uint64_t(1) << (bit % 64); words = size_t(bit / 64) + 1;
        }
        put_le(b, ch.expected, 8);
        for (size_t i = 0; i < words; ++i) put_le(b + 8 + 8 * i, bits[i], 8);
        send_small(UdpKind::Ack, uint8_t(c + 1), b, 16);
        if (words > 1) send_small(UdpKind::Held, uint8_t(c + 1), b, 8 + 8 * words);
        ch.ack_due = false;
    }
    // What may leave now: a window's worth over one round trip, never saved up for long.
    void refill(Clock::time_point now) {
        const double ms = paced_.time_since_epoch().count() ? std::chrono::duration<double, std::milli>(now - paced_).count() : 0;
        paced_ = now;
        const double each_ms = (window_ < threshold_ ? 2. : 1.25) * window_ / std::max(1., trip_ > 0 ? trip_ : 100.);
        allowed_ = std::min(allowed_ + each_ms * ms, std::max(double(kUdpFirstWindow), each_ms * 20));
    }
    void lost(uint64_t turn, bool by_time) {   // one shrink for all that was in flight together
        ++gone_;
        if (turn <= shrunk_at_ || (!by_time && double(gone_) <= std::max(3., kUdpNoise * window_))) return;
        shrunk_at_ = turn_;
        threshold_ = std::max(double(kUdpLeastWindow), window_ * (by_time ? 0.5 : 0.7));
        window_ = by_time ? double(kUdpLeastWindow) : threshold_;
        if (by_time) timeouts_ = std::min(timeouts_ + 1, 5);
    }
    void send(int c, Segment& s, Clock::time_point now) {
        s.sent = now; s.turn = ++turn_; allowed_ -= 1;
        send_sealed(UdpKind::Data, uint8_t(c + 1), s.seq, s.bytes.data(), s.bytes.size());
    }
    void add_up(int c, const Segment& s) {
        Chan& ch = ch_[c];
        if (!ch.summed) { ch.sum_first = s.seq; ch.sum.clear(); ch.sum_length = 0; }
        if (ch.sum.size() < s.bytes.size()) ch.sum.resize(s.bytes.size());
        for (size_t i = 0; i < s.bytes.size(); ++i) ch.sum[i] ^= s.bytes[i];
        ch.sum_length = uint16_t(ch.sum_length ^ s.bytes.size());
        ++ch.summed;
    }
    void send_repair(int c) {
        Chan& ch = ch_[c];
        if (!ch.summed) return;
        std::vector<uint8_t> b(kUdpRepairHead);
        b[0] = uint8_t(ch.summed); put_le(b.data() + 1, ch.sum_length, 2);
        b.insert(b.end(), ch.sum.begin(), ch.sum.end());
        send_sealed(UdpKind::Repair, uint8_t(c + 1), ch.sum_first, b.data(), b.size());
        ch.summed = 0; allowed_ -= 1;
    }
    void send_segments(int c, Clock::time_point now) {
        Chan& ch = ch_[c];
        const double wait = trip_ > 0 ? std::clamp(trip_ + 4 * wander_ + 20, 40., 2000.) : double(kUdpResendMs);
        const auto patience = std::chrono::duration<double, std::milli>(wait * double(1 << timeouts_));
        const auto room = [&] { return c == 0 || allowed_ >= 1; };   // the control channel is small and never waits for bulk
        const int every = every_ >= 0 ? every_ : mending_ ? kUdpUsualRepair : 0;
        const uint64_t behind = kUdpReordered + uint64_t(every > 0 ? every + 1 : 0);   // a repair gets its chance first
        for (auto& kv : ch.unacked) {
            Segment& s = kv.second;
            const bool passed = s.turn + behind <= ch.newest, late = now - s.sent > patience;
            if (!passed && !late) continue;
            if (!room()) break;
            lost(s.turn, !passed && now - answered_ > patience);   // silence, not one late segment, empties the window
            s.again = true; ++again_;
            send(c, s, now);
        }
        if (every <= 0) ch.summed = 0;
        while (!ch.waiting.empty() && ch.unacked.size() < kUdpWindow && room() &&
               (c == 0 || double(ch_[0].unacked.size() + ch.unacked.size()) < window_)) {
            Segment s = std::move(ch.waiting.front()); ch.waiting.pop_front();
            s.seq = ch.next_seq++;
            send(c, s, now);
            if (every > 0) add_up(c, s);
            ch.unacked.emplace(s.seq, std::move(s));
            if (ch.summed >= every && every > 0) send_repair(c);
        }
        if (ch.waiting.empty() && every > 0) send_repair(c);   // the last few of a burst are covered too
    }

    UdpTarget t_;
    size_t max_message_, out_limit_;
    UdpSocket sock_;
    std::future<uint32_t> resolving_;
    std::unique_ptr<Aead> rendezvous_, session_;
    State state_ = State::Resolving;
    bool was_open_ = false;
    const char* why_ = nullptr;
    uint32_t broker_ip_ = 0, peer_ip_ = 0, local_ip_ = 0, local_peer_ip_ = 0;
    uint16_t peer_port_ = 0, local_port_ = 0, local_peer_port_ = 0;
    LinkId pair_{};
    Clock::time_point start_, last_hello_{}, last_punch_{}, heard_{}, sent_{};
    uint64_t small_seq_[8] = {};
    // The path, for both channels: round trip and its spread in ms (0: not known yet), the window and where slow growth
    // starts, sends in order (turn_) and the last one covered by a shrink.
    double trip_ = 0, least_ = 0, wander_ = 0, window_ = double(kUdpFirstWindow), threshold_ = double(kUdpWindow), allowed_ = double(kUdpFirstWindow);
    uint64_t turn_ = 0, shrunk_at_ = 0, round_ = 0;     // round_: the last send of the round trip being counted
    size_t gone_ = 0;                                  // lost in it
    int timeouts_ = 0;
    bool filled_ = false;
    int every_ = -1;                                    // segments to one repair; -1: repairs if the peer sends them
    bool mending_ = false;                              // the peer sends repairs
    uint64_t datagrams_ = 0, again_ = 0, repaired_ = 0;
    Clock::time_point paced_{}, answered_{};
    Chan ch_[2];
};

// One of the two message streams a Link needs, over the shared core.
class UdpChannelStream final : public Stream {
public:
    UdpChannelStream(std::shared_ptr<UdpCore> core, int channel) : core_(std::move(core)), c_(channel) {}
    bool closed() const override { return core_->closed(); }
    bool queue(const uint8_t* a, size_t an, const uint8_t* b = nullptr, size_t bn = 0) override { return core_->queue(c_, a, an, b, bn); }
    void flush(size_t) override { core_->pump(); }
    bool next(std::vector<uint8_t>& out, size_t) override { core_->pump(); return core_->next(c_, out); }
    void close(uint16_t code) override { core_->close(code); }
    void repair(int n) override { core_->repair(n); }
    std::array<uint64_t, 4> traffic() const override { return core_->traffic(); }
private:
    std::shared_ptr<UdpCore> core_; int c_;
};

// The rendezvous, then a Link: the same shape as WssDialer.
class UdpDialer {
public:
    explicit UdpDialer(const UdpTarget& t) : role_(t.role), account_(t.account) {
        // One core for both channels; its limits fit the larger (bulk) channel and its out queue.
        core_ = std::make_shared<UdpCore>(t, kBulkHeaderBytes + kBulkChunkBytes, kBulkWindowBytes + kBulkHeaderBytes + 16);
    }
    void poll() { if (!taken_) core_->pump(); }
    bool ready() const { return core_->open() && !taken_; }
    bool failed() const { return core_->failed(); }
    const char* reason() const { return core_->reason(); }
    std::unique_ptr<Link> take() {
        if (!ready()) return nullptr;
        taken_ = true;
        return std::make_unique<Link>(std::make_unique<UdpChannelStream>(core_, 0), std::make_unique<UdpChannelStream>(core_, 1),
                                      role_, account_, core_->pair_id());
    }
private:
    std::shared_ptr<UdpCore> core_;
    Role role_; uint64_t account_;
    bool taken_ = false;
};

}  // namespace nodus::link
