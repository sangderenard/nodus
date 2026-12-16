// nodus.air.transmit: one end of a paired radio (include/nodus_headless_abi.h, nodus_headless_air_*). Its setting is the
// channel the pair shares and the channel's places. Every token waiting on its input edge goes into the air
// while the channel has room; what does not fit stays on the edge.
#include "tool_api.h"
#include "nodus_headless_abi.h"

#include <cstdint>
#include <string>

namespace {

class AirTransmitRow final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "nodus.air.transmit"; }
    const char* name_cstr() const noexcept override { return "Air transmit"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t) const override { return {ToolPortKind::Argument, 0.0f, 0.5f, "in", 0}; }

    // 'NAIR', places, then the channel's name.
    bool serialize(OutputArchive& out) const override {
        const uint32_t magic = 0x5249414Eu, size = static_cast<uint32_t>(channel_.size());
        return out.write(&magic, 4) && out.write(&slots_, 4) && out.write(&size, 4) &&
               (!size || out.write(channel_.data(), size));
    }
    bool deserialize(InputArchive& in) override {
        uint32_t magic = 0, size = 0;
        int32_t slots = 0;
        if (!in.read(&magic, 4) || magic != 0x5249414Eu || !in.read(&slots, 4) || slots < 1 || !in.read(&size, 4) ||
            !size || size > 255) return false;
        std::string channel(size, '\0');
        if (!in.read(channel.data(), size)) return false;
        channel_ = std::move(channel);
        slots_ = slots;
        return true;
    }

    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        const auto* ports = context.row_ports;
        if (channel_.empty() || !ports) return;
        uint8_t token[256];
        size_t n = 0;
        if (!ports->consume) return;
        while (nodus_headless_air_room(channel_.c_str(), slots_) > 0 &&
               ports->consume(ports->host, 0, token, sizeof(token), &n) && n)
            nodus_headless_air_send(channel_.c_str(), slots_, token, n);
    }

private:
    std::string channel_;
    int32_t slots_ = 4;
};

}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new AirTransmitRow(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* tool) { delete tool; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
