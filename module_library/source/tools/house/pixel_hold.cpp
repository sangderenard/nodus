// pixel_hold: holds the newest pixel frame and passes it on (house/pixel_hold.h). Machine code.
// On a table whose power board says it is off (`powered` 0) the panel is dark: one black frame goes out when the supply
// goes, frames that arrive are held back, and the newest of them is shown when the supply returns.
#include "pixel_hold.h"

#include "pixel_frame.h"
#include "row_settings.h"
#include "tool_api.h"

#include <string_view>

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
            NodusTensorDesc desc{};
            if (nodus_tensor_describe(frame,&desc) == NODUS_OK) { height_ = desc.shape[0]; width_ = desc.shape[1]; }
        }
        if (!powered(context)) {
            if (lit_ && height_ && port.can_publish(port.host,1,1)) {
                const std::uint64_t shape[3]{height_,width_,4};
                std::vector<std::uint8_t> black(std::size_t(height_*width_*4));
                for (std::size_t k = 3; k < black.size(); k += 4) black[k] = 255;
                std::uint64_t dark = nodus_tensor_create(NODUS_DTYPE_U8,3,shape);
                if (dark && nodus_tensor_write(dark,0,black.data(),black.size()) == std::int64_t(black.size()) &&
                    port.publish(port.host,1,&dark,sizeof(dark))) lit_ = false;
                else if (dark) nodus_tensor_destroy(dark);
            }
            return;
        }
        lit_ = true;
        if (pending_ && port.can_publish(port.host,1,1) && port.publish(port.host,1,&pending_,sizeof(pending_))) pending_ = 0;
    }
private:
    // A table with no power board is always lit.
    static bool powered(const ToolStackContext& context) {
        if (!context.object || !context.object->field) return true;
        std::uint64_t count{};
        const char* storage{};
        const auto* value = static_cast<const std::int64_t*>(context.object->field(context.object->host,"powered",&count,&storage));
        return !value || !count || !storage || std::string_view(storage) != "int64" || *value != 0;
    }
    std::uint64_t pending_{}, height_{}, width_{};
    bool lit_{};
};
} // namespace
ITool* make_pixel_hold() { return new PixelHold; }
} // namespace studio::machines
