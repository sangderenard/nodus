#pragma once
// A sealed stream: every message of the stream under it is AES-256-GCM, from one end of the link to the other, whatever
// carries it (a plain web socket, or a TLS one that ends at a front server). UDP links are always sealed (nodus_link_udp.h).
// Both ends hold the connection's own seal key. Messages arrive in order, so each side counts them for its nonces; one
// that does not open closes the stream.
#include "nodus_link_udp.h"

namespace nodus::link {

inline Key seal_key(const Key& link, const LinkId& id) {
    std::vector<uint8_t> b{'n', 'o', 'd', 'u', 's', ' ', 's', 'e', 'a', 'l'};
    b.insert(b.end(), id.begin(), id.end());
    return hmac_sha256(link, b.data(), b.size());
}

class SealedStream final : public Stream {
public:
    SealedStream(std::unique_ptr<Stream> inner, const Key& key, Role role, Channel channel)
        : inner_(std::move(inner)), aead_(key.data()), role_(uint8_t(role)), channel_(uint8_t(channel)) {
        if (!aead_.ok()) inner_->close(1011);
    }
    bool closed() const override { return inner_->closed(); }
    bool queue(const uint8_t* a, size_t an, const uint8_t* b = nullptr, size_t bn = 0) override {
        plain_.assign(a, a + an);
        if (bn) plain_.insert(plain_.end(), b, b + bn);
        sealed_.resize(plain_.size() + kUdpTagBytes);
        uint8_t iv[12]; nonce(iv, role_, sent_);
        if (!aead_.seal(iv, iv, sizeof(iv), plain_.data(), plain_.size(), sealed_.data())) return false;
        if (!inner_->queue(sealed_.data(), sealed_.size())) return false;   // refused: the same count serves the next try,
        ++sent_;                                                            // since nothing left under it
        return true;
    }
    void flush(size_t budget) override { inner_->flush(budget); }
    bool next(std::vector<uint8_t>& out, size_t budget) override {
        if (!inner_->next(sealed_in_, budget)) return false;
        uint8_t iv[12]; nonce(iv, role_ == uint8_t(Role::Host) ? uint8_t(Role::Dialer) : uint8_t(Role::Host), received_);
        if (sealed_in_.size() <= kUdpTagBytes) { inner_->close(1008); return false; }
        out.resize(sealed_in_.size() - kUdpTagBytes);
        if (!aead_.open(iv, iv, sizeof(iv), sealed_in_.data(), sealed_in_.size(), out.data())) { inner_->close(1008); return false; }
        ++received_;
        return true;
    }
    void close(uint16_t code) override { inner_->close(code); }
private:
    void nonce(uint8_t* out, uint8_t role, uint64_t n) const { out[0] = role; out[1] = channel_; out[2] = out[3] = 0; put_le(out + 4, n, 8); }
    std::unique_ptr<Stream> inner_;
    Aead aead_;
    uint8_t role_, channel_;
    uint64_t sent_ = 0, received_ = 0;
    std::vector<uint8_t> plain_, sealed_, sealed_in_;
};

}  // namespace nodus::link
