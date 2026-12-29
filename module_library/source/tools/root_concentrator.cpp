// One root-to-root link, with a local FIFO pair for each admitted canvas.
// The stack packer's process-local handles never cross this boundary.
#include "root_concentrator.h"
#include "nodus_link_rows.h"
#include "tool_api.h"

namespace {

namespace root_lobes = nodus::concentrator;

class RootConcentratorTool final : public ITool {
public:
    explicit RootConcentratorTool(const char* id = "root_concentrator") : id_(id) {}
    ~RootConcentratorTool() override { shutdown(); }
    const char* id_cstr() const noexcept override { return id_; }
    const char* name_cstr() const noexcept override { return "Root concentrator"; }
    void initialize(const ToolInitContext& ctx) override {
        if (ctx.serialized_path && *ctx.serialized_path) {
            FileInputArchive file(ctx.serialized_path);
            if (file.ok()) deserialize(file);
        }
    }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    void shutdown() override {
        if (in_.handle) nodus_tensor_destroy(in_.handle);
        if (out_.handle) nodus_tensor_destroy(out_.handle);
        in_ = out_ = {};
    }

    int32_t row_port_count() const override { return int32_t(names_.size()); }
    ToolRowPort row_port(int32_t i) const override {
        if (i < 0 || i >= row_port_count()) return {};
        const bool output = i % 2 != 0;
        return {output ? ToolPortKind::Return : ToolPortKind::Argument, output ? 1.f : 0.f,
                float(i / 2 + 1) / float(lobes_.size() + 2), names_[i].c_str(), 8};
    }
    bool serialize(OutputArchive& out) const override {
        const auto state = root_lobes::settings(lobes_);
        return !state.empty() && out.write(state.data(), state.size());
    }
    bool deserialize(InputArchive& in) override {
        // A held packet belongs to its original peer and lobe. Never retarget it.
        if (in_.handle || out_.handle) return false;
        std::vector<uint8_t> header(8);
        if (!in.read(header.data(), header.size())) return false;
        nodus::link::Reader head(header);
        if (head.u(4) != root_lobes::kSettings) return false;
        const auto n = head.u(4);
        if (!n || n > root_lobes::kMaxLobes) return false;
        std::vector<uint8_t> body(size_t(n) * 20);
        if (!in.read(body.data(), body.size())) return false;
        nodus::link::Reader r(body);
        std::vector<root_lobes::Lobe> lobes;
        std::vector<std::string> names{"bulk in", "bulk out"};
        std::map<uint64_t, int32_t> inbound;
        for (int32_t i = 0; i < int32_t(n); ++i) {
            const uint64_t local = r.u(), remote = r.u(), flags = r.u(4);
            if (!r.ok || !flags || flags > 3) return false;
            lobes.push_back({local, remote, bool(flags & 1), bool(flags & 2)});
            names.push_back("from " + std::to_string(local));
            names.push_back("to " + std::to_string(local));
            if (flags & 2) inbound.emplace(local, i);
        }
        if (root_lobes::settings(lobes).empty()) return false;
        lobes_ = std::move(lobes);
        inbound_ = std::move(inbound);
        names_ = std::move(names);
        next_ = 0;
        return true;
    }

    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        const auto* p = ctx.row_ports;
        if (!p || !p->consume || !p->publish || !p->can_publish || lobes_.empty()) return;
        // At most one packet in each direction per turn. A full member blocks
        // the next bulk read, never the reverse direction or the control link.
        if (!in_.handle) {
            Owned packet{take(*p, root_lobes::kBulkIn)};
            if (packet.handle) in_ = unpack(packet.handle);
        }
        flush(*p, in_);
        if (!out_.handle && can_send(*p, root_lobes::kBulkOut)) {
            for (size_t k = 0; k < lobes_.size(); ++k) {
                const int32_t i = next_;
                next_ = (next_ + 1) % int32_t(lobes_.size());
                if (!lobes_[i].send) continue;
                Owned payload{take(*p, root_lobes::from_member(i))};
                if (!payload.handle) continue;
                out_ = {root_lobes::kBulkOut, pack(lobes_[i], payload.handle)};
                break;
            }
        }
        flush(*p, out_);
    }
private:
    struct Pending { int32_t port = -1; uint64_t handle = 0; };
    struct Owned {
        uint64_t handle;
        ~Owned() { if (handle) nodus_tensor_destroy(handle); }
    };
    static uint64_t take(const ToolRowPortAccess& p, int32_t port) {
        // Never treat a pointer or a plain eight-byte field as an owned tensor.
        if (p.carries && p.carries(p.host, port, 0) != 1) return 0;
        uint64_t h = 0;
        size_t size = 0;
        return p.consume(p.host, port, &h, sizeof(h), &size) && size == sizeof(h) ? h : 0;
    }
    static bool can_send(const ToolRowPortAccess& p, int32_t port) {
        return (!p.carries || p.carries(p.host, port, 1) == 1) && p.can_publish(p.host, port, 1);
    }
    static void flush(const ToolRowPortAccess& p, Pending& item) {
        if (item.handle && can_send(p, item.port) &&
            p.publish(p.host, item.port, &item.handle, sizeof(item.handle))) item = {};
    }
    static uint64_t limit() {
        static const auto bytes = nodus::link::LinkHostConfig{}.maximum_bulk_bytes;
        return bytes;
    }
    static uint64_t make(int32_t dtype, const std::vector<uint64_t>& shape, const std::vector<uint8_t>& bytes) {
        const auto h = nodus_tensor_create(dtype, uint32_t(shape.size()), shape.data());
        if (h && nodus_tensor_write(h, 0, bytes.data(), bytes.size()) == int64_t(bytes.size())) return h;
        if (h) nodus_tensor_destroy(h);
        return 0;
    }
    static bool valid(int32_t dtype, const std::vector<uint64_t>& shape, uint64_t bytes) {
        if (dtype <= NODUS_DTYPE_UNKNOWN || dtype >= NODUS_DTYPE_PTR ||
            shape.empty() || shape.size() > NODUS_TENSOR_MAX_RANK) return false;
        uint64_t extent = nodus_tensor_dtype_size(dtype);
        if (!extent) return false;
        for (const auto n : shape) {
            if (!n || n > limit() / extent) return false;
            extent *= n;
        }
        return extent == bytes;
    }
    // RLP1 | source u64 | destination u64 | the existing work tensor record.
    static uint64_t pack(const root_lobes::Lobe& lobe, uint64_t h) {
        NodusTensorDesc d{};
        if (nodus_tensor_describe(h, &d) != NODUS_OK || d.layout != 0 || d.rank > NODUS_TENSOR_MAX_RANK ||
            d.total_bytes > limit() - (36 + 8 * d.rank)) return 0;
        nodus::link::TensorBytes payload;
        payload.dtype = d.dtype;
        payload.shape.assign(d.shape, d.shape + d.rank);
        if (!valid(d.dtype, payload.shape, d.total_bytes)) return 0;
        payload.bytes.resize(size_t(d.total_bytes));
        if (nodus_tensor_read(h, 0, payload.bytes.data(), d.total_bytes) != int64_t(d.total_bytes)) return 0;
        nodus::link::Writer w;
        w.u(root_lobes::kPacket, 4);
        w.u(lobe.local);
        w.u(lobe.remote);
        nodus::link::write_tensor(w, payload);
        return make(NODUS_DTYPE_U8, {w.b.size()}, w.b);
    }
    Pending unpack(uint64_t h) const {
        NodusTensorDesc d{};
        if (nodus_tensor_describe(h, &d) != NODUS_OK || d.dtype != NODUS_DTYPE_U8 || d.layout != 0 ||
            d.rank != 1 || d.total_bytes < 20 || d.total_bytes > limit()) return {};
        // Reject foreign routes before copying or allocating for their payload.
        std::vector<uint8_t> bytes(20);
        if (nodus_tensor_read(h, 0, bytes.data(), bytes.size()) != int64_t(bytes.size())) return {};
        nodus::link::Reader r(bytes);
        if (r.u(4) != root_lobes::kPacket) return {};
        const uint64_t source = r.u(), destination = r.u();
        const auto it = inbound_.find(destination);
        if (it == inbound_.end() || lobes_[it->second].remote != source) return {};
        bytes.resize(size_t(d.total_bytes));
        if (nodus_tensor_read(h, r.at, bytes.data() + r.at, bytes.size() - r.at) != int64_t(bytes.size() - r.at)) return {};
        const auto payload = nodus::link::read_tensor(r);
        if (!r.ok || r.at != bytes.size() || !valid(payload.dtype, payload.shape, payload.bytes.size())) return {};
        return {root_lobes::to_member(it->second), make(payload.dtype, payload.shape, payload.bytes)};
    }

    const char* id_;
    std::vector<root_lobes::Lobe> lobes_;
    std::vector<std::string> names_{"bulk in", "bulk out"};
    std::map<uint64_t, int32_t> inbound_;
    int32_t next_ = 0;
    Pending in_, out_;
};

}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new RootConcentratorTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
