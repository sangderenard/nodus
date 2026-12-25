// port_split (port_split.h). Pin 0 in, pins 1.. out.
#include "port_split.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <cstring>
#include <deque>
#include <stdexcept>
#include <vector>

namespace {

std::uint64_t copy_of(std::uint64_t id) {
    NodusTensorDesc desc{};
    if (!id || nodus_tensor_describe(id, &desc) != NODUS_OK) return 0;
    std::vector<std::uint8_t> bytes(desc.total_bytes);
    if (!bytes.empty() && nodus_tensor_read(id, 0, bytes.data(), bytes.size()) != std::int64_t(bytes.size())) return 0;
    const std::uint64_t copy = nodus_tensor_create(desc.dtype, desc.rank, desc.shape);
    if (copy && !bytes.empty() && nodus_tensor_write(copy, 0, bytes.data(), bytes.size()) != std::int64_t(bytes.size())) {
        nodus_tensor_destroy(copy);
        return 0;
    }
    return copy;
}

class PortSplit final : public ITool {
public:
    ~PortSplit() override { drop(); }
    const char* id_cstr() const noexcept override { return "port_split"; }
    const char* name_cstr() const noexcept override { return "Port split"; }
    ToolCaps caps() const override { return static_cast<ToolCaps>(0); }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        PortSplitSettings s;
        if (!s.deserialize(in)) return false;
        drop();
        settings_ = s;
        held_.resize(s.outputs);
        return true;
    }
    int32_t row_port_count() const override { return 1 + static_cast<int32_t>(settings_.outputs); }
    ToolRowPort row_port(int32_t pin) const override {
        if (!pin) return {ToolPortKind::Argument, 0.f, .5f, "in", settings_.bytes};
        if (pin <= static_cast<int32_t>(settings_.outputs))
            return {ToolPortKind::Return, 1.f, float(pin) / float(settings_.outputs + 1), "out", settings_.bytes};
        return {};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        held_.resize(settings_.outputs);
        std::vector<std::uint8_t> packet(settings_.bytes);
        std::size_t used{};
        while (ports.consume(ports.host, 0, packet.data(), packet.size(), &used)) {
            packet.resize(used);
            for (std::uint32_t k = 0; k < settings_.outputs; ++k) {
                if (ports.connected && !ports.connected(ports.host, 1 + int(k))) continue;
                auto mine = packet;
                if (settings_.tensors) {
                    std::uint64_t id{};
                    std::memcpy(&id, packet.data(), 8);
                    if (!(id = copy_of(id))) throw std::runtime_error("Cannot copy a tensor for an output");
                    std::memcpy(mine.data(), &id, 8);
                }
                if (settings_.newest) empty(held_[k]);
                held_[k].push_back(std::move(mine));
            }
            destroy(packet);
            packet.resize(settings_.bytes);
        }
        for (std::uint32_t k = 0; k < settings_.outputs; ++k)
            for (auto& q = held_[k]; !q.empty() && ports.can_publish(ports.host, 1 + int(k), 1) &&
                                     ports.publish(ports.host, 1 + int(k), q.front().data(), q.front().size());)
                q.pop_front();
    }

private:
    using Packets = std::deque<std::vector<std::uint8_t>>;
    void destroy(const std::vector<std::uint8_t>& packet) const {
        if (!settings_.tensors || packet.size() != 8) return;
        std::uint64_t id{};
        std::memcpy(&id, packet.data(), 8);
        if (id) nodus_tensor_destroy(id);
    }
    void empty(Packets& q) const {
        for (const auto& packet : q) destroy(packet);
        q.clear();
    }
    void drop() { for (auto& q : held_) empty(q); }

    PortSplitSettings settings_;
    std::vector<Packets> held_;
};

}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new PortSplit(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
