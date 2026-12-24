// bytes_as_tensor: a cable of byte tokens carried as tensors, or back again.
//
// A link carries tensors only. Owner, 2026-12-23: "if there isn't already a packager you can just call a byte string a
// tensor". So where a cable of bytes has to cross a link (a kit's root for such a cable, kit_records.h), this row stands
// between the cable and the link: each token becomes a U8 tensor of exactly its bytes, and on the other side each such
// tensor becomes the token again. Nothing is added to it and nothing is read from it.
//
// Row ports: 0 in, 1 out. Settings: the token's size in bytes, and which way (`back`: tensors in, bytes out).
// One token is taken at a time and kept until the cable ahead takes it, so a full cable loses nothing. A tensor of
// another size is not a token of this cable: it is dropped and counted.
#include "row_program.h"

#include <cstdio>

namespace nodus::work {

class BytesAsTensorTool final : public ITool {
    static constexpr uint32_t kMagic = 0x31544142u;      // "BAT1"
public:
    const char* id_cstr() const noexcept override { return "nodus.bytes.as_tensor"; }
    const char* name_cstr() const noexcept override { return "Bytes as tensors"; }
    ToolCaps caps() const override { return ToolCaps::None; }
    void initialize(const ToolInitContext& ctx) override {
        if (ctx.serialized_path && ctx.serialized_path[0]) { FileInputArchive in(ctx.serialized_path); if (in.ok()) deserialize(in); }
    }
    void shutdown() override { full_ = false; }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override {
        const uint32_t s[3] = {kMagic, uint32_t(token_.size()), back_ ? 1u : 0u};
        return out.write(s, sizeof(s));
    }
    bool deserialize(InputArchive& in) override {
        uint32_t s[3] = {};
        if (!in.read(s, sizeof(s)) || s[0] != kMagic || !s[1] || s[1] > (1u << 20)) return false;
        token_.assign(s[1], 0); back_ = s[2] != 0; full_ = false;
        return true;
    }
    int32_t port_count() const override { return 0; }
    ToolPortSpec port_spec(int32_t) const override { return {}; }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t i) const override {
        const uint32_t bytes = uint32_t(token_.empty() ? 8 : token_.size());
        if (i == 0) return {ToolPortKind::Argument, 0.f, .5f, back_ ? "tensors" : "bytes", back_ ? 8u : bytes};
        if (i == 1) return {ToolPortKind::Return, 1.f, .5f, back_ ? "bytes" : "tensors", back_ ? bytes : 8u};
        return {};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        const auto* ports = ctx.row_ports;
        if (!ports || !ports->consume || !ports->publish || token_.empty()) return;
        for (int taken = 0; taken < 65536; ++taken) {
            if (!full_) {
                size_t got = 0;
                if (back_) {
                    uint64_t h = 0;
                    if (!ports->consume(ports->host, 0, &h, sizeof(h), &got) || got != sizeof(h)) return;
                    if (!h) continue;
                    NodusTensorDesc d{};
                    const bool mine = nodus_tensor_describe(h, &d) == NODUS_OK && d.total_bytes == token_.size() &&
                                      nodus_tensor_read(h, 0, token_.data(), token_.size()) == int64_t(token_.size());
                    nodus_tensor_destroy(h);
                    if (!mine) { if (!dropped_++) std::fprintf(stderr, "[bytes as tensors] a tensor that is no token of this cable (%zu bytes each) was dropped\n", token_.size()); continue; }
                } else if (!ports->consume(ports->host, 0, token_.data(), token_.size(), &got) || got != token_.size()) return;
                full_ = true;
            }
            if (back_) { if (!ports->publish(ports->host, 1, token_.data(), token_.size())) return; }
            else {
                const uint64_t shape[1] = {token_.size()};
                const uint64_t h = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
                if (!h) return;
                nodus_tensor_write(h, 0, token_.data(), token_.size());
                if (!ports->publish(ports->host, 1, &h, sizeof(h))) { nodus_tensor_destroy(h); return; }
            }
            full_ = false;
        }
    }

private:
    std::vector<uint8_t> token_;      // one token: the one held while the cable ahead is full
    bool back_ = false, full_ = false;
    uint64_t dropped_ = 0;
};

}  // namespace nodus::work

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new nodus::work::BytesAsTensorTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
