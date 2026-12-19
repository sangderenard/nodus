// pixel_hold: holds the newest pixel frame and passes it on (house/pixel_hold.h). Machine code.
#include "pixel_hold.h"

#include "pixel_frame.h"
#include "row_settings.h"
#include "tool_api.h"

namespace studio::machines {
namespace {
class PixelHold final : public ITool {
public:
    ~PixelHold() override { if (pending_) nodus_tensor_destroy(pending_); }
    const char* id_cstr() const noexcept override { return "pixel_hold"; }
    const char* name_cstr() const noexcept override { return "Screen input"; }
    bool serialize(OutputArchive& out) const override { house::Writer w{out}; return house::open_settings(w,house::magic("HPXH"),1); }
    bool deserialize(InputArchive& in) override { house::Reader r{in}; return house::open_settings(r,house::magic("HPXH"),1); }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t pin) const override {
        return pin ? ToolRowPort{ToolPortKind::Return,1.f,.5f,"frame out",8} : ToolRowPort{ToolPortKind::Argument,0.f,.5f,"frame in",8};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& port = *context.row_ports;
        std::size_t bytes{};
        for (std::uint64_t frame{}; port.consume(port.host,0,&frame,sizeof(frame),&bytes);) {
            if (bytes != sizeof(frame) || !pixel_frame_valid(frame)) {
                if (bytes == sizeof(frame) && frame) nodus_tensor_destroy(frame);
                continue;
            }
            if (pending_) nodus_tensor_destroy(pending_);
            pending_ = frame;   // the newest frame is the one the screen shows
        }
        if (pending_ && port.can_publish(port.host,1,1) && port.publish(port.host,1,&pending_,sizeof(pending_))) pending_ = 0;
    }
private:
    std::uint64_t pending_{};
};
} // namespace
ITool* make_pixel_hold() { return new PixelHold; }
} // namespace studio::machines
