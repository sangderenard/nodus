#include "house/video_profile.h"
#include <array>
#include <cstdio>
// The video matrix switch: a row in Nodus's catalogue (../video_switch.cpp). It reads only its pins.
#include "video_switch.h"
#include "phong_board.h"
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
        tv_=c_.tv_wireless;
        return true;
    }
    int32_t row_port_count() const override { return c_.sources+2*c_.sinks+9; }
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
        if (pin == sel_end+5) return {ToolPortKind::Return,1.f,at,"resident_camera",8};
        if (pin == sel_end+7) return {ToolPortKind::Return,1.f,at,"camera ready",sizeof(CameraFrames)};
        if (pin == sel_end+8) return {ToolPortKind::Return,1.f,at,"map frame",8};
        return {ToolPortKind::Return,1.f,at,"phong_routing",8};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        const int sources = c_.sources, out_end = sources+c_.sinks, sel_end = out_end+c_.sinks;
        std::size_t size{};
        bool changed = !published_;
        for (std::uint8_t seated{}; ports.consume(ports.host,sel_end,&seated,sizeof(seated),&size);) {
            if (c_.tv_wireless) continue;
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
                if (feed==0) nodus::video_profile::mark("mixer_in",frame);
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
            if (context.object && context.object->field) {
                static constexpr const char* fields[]{"shell_source","projector_source","tv_source"};
                std::uint64_t count{};
                const char* kind{};
                auto* value=context.object->field(context.object->host,fields[sink],&count,&kind);
                if (value && count==1 && kind && !std::strcmp(kind,"int64")) *static_cast<std::int64_t*>(value)=state;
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
                if (sink==0) nodus::video_profile::mark("copy",held_[source]);
                auto copy = pixel_frame_copy(held_[source]);
                if (!copy) { context.succeeded = false; continue; }
                if (!ports.publish(ports.host,sources+sink,&copy,sizeof(copy))) { nodus_tensor_destroy(copy); continue; }
                if (sink==0) nodus::video_profile::mark("mixer_out",held_[source],copy);
                if (!status_.delivered[sink] && !said_[sink]) {
                    said_[sink] = true;
                    std::fprintf(stderr,"[video switch] output %d: first frame out (from feed %d)\n",sink,source);
                }
                routes_[sink] = source;
                status_.delivered[sink] = serial;
                changed = true;
            }
        }
        // Release each camera after forwarding its window frame. A non-window
        // camera is available immediately to its own consumers (TV, HAL, stills).
        if (!c_.dt_relay && ports.connected && ports.connected(ports.host,sel_end+7)) {
            CameraFrames ready{arrivals_[0],arrivals_[1]};
            for (int i=0;i<2;++i)
                if (status_.selection[0]==i && serial_[i] &&
                    (routes_[0]!=i || status_.delivered[0]!=serial_[i])) ready[i]=released_[i];
            if (ready!=released_ && ports.publish(ports.host,sel_end+7,&ready,sizeof(ready))) released_=ready;
        }
        // Report demand on the board's existing state wire. HAL is an independent sink.
        // A frame counter changing does not change demand.
        const int route_pin = sel_end+6;
        const bool routing = !c_.dt_relay && ports.connected && ports.connected(ports.host,route_pin);
        PhongRouting next{};
        next.present = 1;
        next.sources = sources;
        next.map_dvi = sources > 2;
        for (int sink = 0; sink < c_.sinks; ++sink) {
            if (sink == video_tv_sink && !tv_) continue;
            const auto feed = status_.selection[sink];
            if (feed >= 0 && feed < sources && (!ports.connected || ports.connected(ports.host,sources+sink)))
                next.needs[feed] = 1;
        }
        if (ports.connected && ports.connected(ports.host,sel_end+5)) next.needs[0] = 1;
        // A still on a sleeping camera asks for one new frame. Preserve order across backpressure.
        while (ports.can_publish(ports.host,sel_end+4,1)) {
            if (!waiting_) {
                if (!ports.consume(ports.host,sel_end+3,&still_feed_,sizeof(still_feed_),&size)) break;
                if (size != sizeof(still_feed_)) continue;
                waiting_ = true;
                wake_ = routing && still_feed_ >= 0 && still_feed_ < 2 && still_feed_ < sources &&
                        !sent_.needs[still_feed_];
                if (wake_) after_ = arrivals_[still_feed_];
            }
            const auto feed = still_feed_;
            if (wake_ && serial_[feed] <= after_) { next.needs[feed] = 1; break; }
            const auto still = feed >= 0 && feed < sources && held_[feed] ? pixel_frame_copy(held_[feed]) : 0;
            if (!ports.publish(ports.host,sel_end+4,&still,sizeof(still))) {
                if (still) nodus_tensor_destroy(still);
                break;
            }
            waiting_ = false;
        }
        if (waiting_ && wake_) next.needs[still_feed_] = 1;
        if (routing && next != sent_ && ports.can_publish(ports.host,route_pin,1)) {
            const std::uint64_t shape[]{sizeof(next)};
            const auto h = nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
            if (h && nodus_tensor_write(h,0,&next,sizeof(next)) == sizeof(next) &&
                ports.publish(ports.host,route_pin,&h,sizeof(h))) sent_ = next;
            else if (h) nodus_tensor_destroy(h);
        }
        // The Resident's camera (feed 0), each new frame, to HAL's video input.
        if (serial_[0] && serial_[0] != camera_sent_ && ports.can_publish(ports.host,sel_end+5,1)) {
            if (auto copy = pixel_frame_copy(held_[0])) {
                if (ports.publish(ports.host,sel_end+5,&copy,sizeof(copy))) camera_sent_ = serial_[0];
                else nodus_tensor_destroy(copy);
            }
        }
        // Expose a map frame the matrix already received. The subscriber
        // does not select a feed or request another GPU render.
        if(sources>2 && serial_[2] && serial_[2]!=map_sent_ && ports.connected &&
           ports.connected(ports.host,sel_end+8) && ports.can_publish(ports.host,sel_end+8,1)) {
            if(auto copy=pixel_frame_copy(held_[2])) {
                if(ports.publish(ports.host,sel_end+8,&copy,sizeof(copy)))map_sent_=serial_[2];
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
    CameraFrames released_{};
    PhongRouting sent_{};
    std::int64_t still_feed_{};
    std::uint64_t after_{};
    bool waiting_{}, wake_{};
    std::uint64_t camera_sent_{};
    std::uint64_t map_sent_{};
    bool tv_{}, published_{};
    std::array<bool,8> said_{};   // each output's first frame said once on stderr
};
} // namespace

ITool* make_video_switch() { return new VideoSwitch(); }
} // namespace studio::machines
