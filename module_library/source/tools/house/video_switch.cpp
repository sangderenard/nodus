// The video matrix switch: a row in Nodus's catalogue (../video_switch.cpp). It reads only its pins.
#include "video_switch.h"
#include "row_settings.h"

#include "tool_api.h"

#include <cstring>

namespace studio::machines {
namespace {
constexpr const char* inputs[]{"player_video","studio_video","map_video","slime_video"};
constexpr const char* outputs[]{"window_video","projector_video","tv_video"};
constexpr const char* selectors[]{"shell_selector","projector_selector","tv_selector"};

class VideoSwitch final : public ITool {
public:
    VideoSwitch() { status_.selection = c_.selection; }
    const char* id_cstr() const noexcept override { return "video_switch"; }
    const char* name_cstr() const noexcept override { return "Video matrix switch"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: its feeds, outputs, relay and selection (magic 'HVSW', version 1).
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HVSW"), 1) && w(c_.sources)(c_.sinks)(c_.dt_relay)(status_.selection).ok;
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        VideoSwitchConfig c;
        std::array<std::int64_t,3> selection{};
        if (!house::open_settings(r, house::magic("HVSW"), 1) || !r(c.sources)(c.sinks)(c.dt_relay)(selection).ok ||
            c.sources < 1 || c.sources > 4 || c.sinks < 1 || c.sinks > 3)
            return false;
        c.selection = selection;
        c_ = c;
        status_.selection = selection;
        return true;
    }
    int32_t row_port_count() const override { return c_.sources+2*c_.sinks+3; }
    ToolRowPort row_port(int32_t pin) const override {
        const auto at = .1f+.8f*float(pin)/float(row_port_count()-1);
        const int out_end = c_.sources+c_.sinks, sel_end = out_end+c_.sinks;
        if (pin < c_.sources) return {ToolPortKind::Argument,0.f,at,inputs[pin],sizeof(VideoSignal)};
        if (pin < out_end) return {ToolPortKind::Return,1.f,at,outputs[pin-c_.sources],sizeof(VideoSignal)};
        if (pin < sel_end) return {ToolPortKind::Argument,0.f,at,selectors[pin-out_end],sizeof(std::int64_t)};
        if (pin == sel_end) return {ToolPortKind::Argument,0.f,at,"tv_dvi_seated",1};
        if (pin == sel_end+1) return {ToolPortKind::Argument,0.f,at,"cables",sizeof(VideoCableOrder)};
        return {ToolPortKind::Return,1.f,at,"status",sizeof(VideoSwitchStatus)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        const int sources = c_.sources, out_end = sources+c_.sinks, sel_end = out_end+c_.sinks;
        std::size_t size{};
        bool changed = !published_;
        for (std::uint8_t seated{}; ports.consume(ports.host,sel_end,&seated,sizeof(seated),&size);) {
            if (seated && !tv_) routes_[video_tv_sink] = -1;
            tv_ = seated != 0;
        }
        for (VideoCableOrder order; ports.consume(ports.host,sel_end+1,&order,sizeof(order),&size);) {
            if (size != sizeof(order) || order.feed < 0 || order.feed >= sources) continue;
            if (order.kind == VideoCableOrder::clear) held_[order.feed] = {};
            else cutoff_[order.feed] = order.sequence;
            changed = true;
        }
        for (int feed = 0; feed < sources; ++feed) {
            VideoSignal frame{};
            while (ports.consume(ports.host,feed,&frame,sizeof(frame),&size)) {
                if (size != sizeof(frame) || frame.feed != unsigned(feed)) {
                    context.succeeded = false;
                    return;
                }
                if (frame.sequence && frame.sequence <= cutoff_[feed]) continue;
                held_[feed] = frame;
                changed = true;
            }
        }
        for (int sink = 0; sink < c_.sinks; ++sink) {
            std::int64_t steps{};
            auto& state = status_.selection[sink];
            while (ports.consume(ports.host,out_end+sink,&steps,sizeof(steps),&size)) {
                if (size != sizeof(steps)) { context.succeeded = false; return; }
                const auto positions = sources+(c_.dt_relay || sink != 0);
                state = (state+steps%positions+positions)%positions;
                changed = true;
            }
            if (sink == video_tv_sink && !tv_) continue;
            const auto source = int(state);
            auto frame = source < sources ? held_[source] : VideoSignal{};
            if (c_.dt_relay) frame.feed = video_slime_feed;
            if (frame.sequence == status_.delivered[sink] && source == routes_[sink]) continue;
            if (ports.can_publish(ports.host,sources+sink,1) && ports.publish(ports.host,sources+sink,&frame,sizeof(frame))) {
                routes_[sink] = source;
                status_.delivered[sink] = frame.sequence;
                changed = true;
            }
        }
        for (int feed = 0; feed < sources; ++feed) status_.inputs[feed] = held_[feed].sequence;
        if (changed && ports.can_publish(ports.host,sel_end+2,1))
            published_ = ports.publish(ports.host,sel_end+2,&status_,sizeof(status_)) != 0;
    }
private:
    VideoSwitchConfig c_;
    std::array<VideoSignal,4> held_{};
    std::array<std::uint64_t,4> cutoff_{};
    std::array<int,3> routes_{-1,-1,-1};
    VideoSwitchStatus status_;
    bool tv_{}, published_{};
};
} // namespace

ITool* make_video_switch() { return new VideoSwitch(); }
} // namespace studio::machines
