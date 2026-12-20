#include <array>
#include <cstdio>
// The video matrix switch: a row in Nodus's catalogue (../video_switch.cpp). It reads only its pins.
#include "video_switch.h"
#include "pixel_frame.h"
#include "row_settings.h"

#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <cstring>

namespace studio::machines {
namespace {
constexpr const char* inputs[]{"player_video","studio_video","map_video","slime_video"};
constexpr const char* outputs[]{"window_video","projector_video","tv_video"};
constexpr const char* selectors[]{"shell_selector","projector_selector","tv_selector"};

class VideoSwitch final : public ITool {
public:
    VideoSwitch() { status_.selection = c_.selection; }
    ~VideoSwitch() override { for (auto& h : held_) if (h) nodus_tensor_destroy(h); }
    const char* id_cstr() const noexcept override { return "video_switch"; }
    const char* name_cstr() const noexcept override { return "Video matrix switch"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: its feeds, outputs, relay and selection (magic 'HVSW', version 1).
    bool serialize(OutputArchive& out) const override {
        VideoSwitchConfig c = c_;
        c.selection = status_.selection;
        return c.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        VideoSwitchConfig c;
        if (!c.deserialize(in)) return false;
        c_ = c;
        status_.selection = c.selection;
        return true;
    }
    int32_t row_port_count() const override { return c_.sources+2*c_.sinks+6; }
    ToolRowPort row_port(int32_t pin) const override {
        const auto at = .1f+.8f*float(pin)/float(row_port_count()-1);
        const int out_end = c_.sources+c_.sinks, sel_end = out_end+c_.sinks;
        if (pin < c_.sources) return {ToolPortKind::Argument,0.f,at,inputs[pin],8};
        if (pin < out_end) return {ToolPortKind::Return,1.f,at,outputs[pin-c_.sources],8};
        if (pin < sel_end) return {ToolPortKind::Argument,0.f,at,selectors[pin-out_end],sizeof(std::int64_t)};
        if (pin == sel_end) return {ToolPortKind::Argument,0.f,at,"tv_dvi_seated",1};
        if (pin == sel_end+1) return {ToolPortKind::Argument,0.f,at,"cables",sizeof(VideoCableOrder)};
        if (pin == sel_end+2) return {ToolPortKind::Return,1.f,at,"status",sizeof(VideoSwitchStatus)};
        if (pin == sel_end+3) return {ToolPortKind::Argument,0.f,at,"still_order",sizeof(std::int64_t)};
        if (pin == sel_end+4) return {ToolPortKind::Return,1.f,at,"still",8};
        return {ToolPortKind::Return,1.f,at,"resident_camera",8};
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
        // A cable order drops the frame held on that feed: a pixel frame carries no sequence to cut off at, so a reseated
        // cable (cutoff) empties the feed the same way a clear does, and the next frame to arrive is the new one.
        for (VideoCableOrder order; ports.consume(ports.host,sel_end+1,&order,sizeof(order),&size);) {
            if (size != sizeof(order) || order.feed < 0 || order.feed >= sources) continue;
            drop(order.feed);
            changed = true;
        }
        // Frames in: the switch owns each handle it consumes; the newest replaces (and frees) the one held.
        for (int feed = 0; feed < sources; ++feed) {
            for (std::uint64_t frame{}; ports.consume(ports.host,feed,&frame,sizeof(frame),&size);) {
                if (size != sizeof(frame) || !pixel_frame_valid(frame)) {
                    if (size == sizeof(frame) && frame) nodus_tensor_destroy(frame);
                    context.succeeded = false;
                    return;
                }
                if (held_[feed]) nodus_tensor_destroy(held_[feed]);
                if (!arrivals_[feed]) std::fprintf(stderr,"[video switch] feed %d: first frame in\n",feed);
                held_[feed] = frame;
                serial_[feed] = ++arrivals_[feed];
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
            const auto serial = source < sources ? serial_[source] : 0;
            if (serial == status_.delivered[sink] && source == routes_[sink]) continue;
            if (!serial) {   // off, or nothing held yet: nothing to send
                routes_[sink] = source;
                status_.delivered[sink] = 0;
                continue;
            }
            // Each output gets its own copy: a handle is consumed once.
            if (ports.can_publish(ports.host,sources+sink,1)) {
                auto copy = pixel_frame_copy(held_[source]);
                if (!copy) { context.succeeded = false; continue; }
                if (!ports.publish(ports.host,sources+sink,&copy,sizeof(copy))) { nodus_tensor_destroy(copy); continue; }
                if (!status_.delivered[sink] && !said_[sink]) {
                    said_[sink] = true;
                    std::fprintf(stderr,"[video switch] output %d: first frame out (from feed %d)\n",sink,source);
                }
                routes_[sink] = source;
                status_.delivered[sink] = serial;
                changed = true;
            }
        }
        // Still orders: each answered on the still pin, in order, with a copy of that feed's newest frame, or 0 when the
        // feed holds none (or is no feed). An order waits while the still pin cannot take its answer.
        for (std::int64_t feed{}; ports.can_publish(ports.host,sel_end+4,1) &&
                                  ports.consume(ports.host,sel_end+3,&feed,sizeof(feed),&size);) {
            if (size != sizeof(feed)) continue;
            std::uint64_t still = feed >= 0 && feed < sources && held_[feed] ? pixel_frame_copy(held_[feed]) : 0;
            if (!ports.publish(ports.host,sel_end+4,&still,sizeof(still)) && still) nodus_tensor_destroy(still);
        }
        // The Resident's camera (feed 0), each new frame, to HAL's video input.
        if (serial_[0] && serial_[0] != camera_sent_ && ports.can_publish(ports.host,sel_end+5,1)) {
            if (auto copy = pixel_frame_copy(held_[0])) {
                if (ports.publish(ports.host,sel_end+5,&copy,sizeof(copy))) camera_sent_ = serial_[0];
                else nodus_tensor_destroy(copy);
            }
        }
        for (int feed = 0; feed < sources; ++feed) status_.inputs[feed] = serial_[feed];
        if (changed && ports.can_publish(ports.host,sel_end+2,1))
            published_ = ports.publish(ports.host,sel_end+2,&status_,sizeof(status_)) != 0;
    }
private:
    void drop(int feed) {
        if (held_[feed]) nodus_tensor_destroy(held_[feed]);
        held_[feed] = 0;
        serial_[feed] = 0;
    }
    VideoSwitchConfig c_;
    std::array<std::uint64_t,4> held_{};      // each feed's newest frame (a tensor handle this row owns)
    std::array<std::uint64_t,4> serial_{};    // its arrival number, 0 when none held
    std::array<std::uint64_t,4> arrivals_{};
    std::array<int,3> routes_{-1,-1,-1};
    VideoSwitchStatus status_;
    std::uint64_t camera_sent_{};
    bool tv_{}, published_{};
    std::array<bool,8> said_{};   // each output's first frame said once on stderr
};
} // namespace

ITool* make_video_switch() { return new VideoSwitch(); }
} // namespace studio::machines
