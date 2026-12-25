#include "house/vcr_capture.h"
#include "house/pixel_frame.h"
#include "house/video_profile.h"
#include <optional>

namespace studio::machines {
// Inline DVI receiver. It never skips a frame when armed, and forwards one
// copy to the recorder before passing the original to the live matrix.
class VcrTap final : public ITool {
    VcrTapSettings settings_{};
    std::uint64_t frame_{}, copy_{}, ticket_{};
    std::optional<VcrOrder> control_;
    bool recorded_{}, finish_wait_frame_{};
    std::uint32_t record_sequence_{};
    std::optional<RecordedGeometryExposure> camera_;
public:
    const char* id_cstr() const noexcept override { return "vcr_tap"; }
    const char* name_cstr() const noexcept override { return "VCR DVI Tap"; }
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out); }
    bool deserialize(InputArchive& in) override { return settings_.deserialize(in); }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {
        if (frame_) nodus_tensor_destroy(frame_);
        if (copy_) nodus_tensor_destroy(copy_);
        frame_=copy_=ticket_=0;
        control_.reset();
        finish_wait_frame_=false;
    }
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 5; }
    ToolRowPort row_port(int32_t pin) const override {
        switch (pin) {
            case 0:return {ToolPortKind::Argument,0.f,.25f,"dvi in",8};
            case 1:return {ToolPortKind::Argument,0.f,.75f,"record control",sizeof(VcrOrder)};
            case 2:return {ToolPortKind::Return,1.f,.25f,"dvi out",8};
            case 3:return {ToolPortKind::Return,1.f,.75f,"record stream",
                std::uint32_t(settings_.paired_camera==3?sizeof(VcrGeometryOrder):settings_.paired_camera==2?sizeof(VcrExposureOrder):sizeof(VcrOrder))};
            default:return {ToolPortKind::Argument,0.f,.85f,"recorded camera pose",
                std::uint32_t(settings_.paired_camera==3?sizeof(RecordedGeometryExposure):settings_.paired_camera==2?sizeof(RecordedExposure):sizeof(RecordedCameraPose))};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if (!context.row_ports) return;
        const auto& p=*context.row_ports;
        std::size_t bytes{};
        bool trace_pair=false;
        const auto publish_order=[&](const VcrOrder& order) {
            if(settings_.paired_camera<2)return p.publish(p.host,3,&order,sizeof(order))!=0;
            const auto frame=order.operation==VcrOperation::frame && camera_;
            const VcrGeometryOrder exposure{order,frame?camera_->environment:RecordedSky{},frame?camera_->geometry:RecordedGeometryReference{}};
            return p.publish(p.host,3,&exposure,settings_.paired_camera==3?sizeof(exposure):sizeof(VcrExposureOrder))!=0;
        };
        const auto anchored_begin=[&] {
            return control_ && control_->operation==VcrOperation::begin && control_->camera.panoramic;
        };
        const bool passthrough=!p.connected || p.connected(p.host,2);
        if (!control_) {
                VcrOrder next{};
                if (p.consume(p.host,1,&next,sizeof(next),&bytes)) {
                    if (bytes!=sizeof(next) || next.pixels ||
                        (next.operation!=VcrOperation::begin && next.operation!=VcrOperation::finish))
                        throw std::runtime_error("Invalid VCR DVI control");
                    control_=next;
                    trace_pair=true;
                    if(nodus::video_profile::enabled())
                        std::fprintf(stderr,"[vcr DVI] control ticket=%llu operation=%u anchored=%u passthrough=%u format=%u eye=(%.17g %.17g %.17g)\n",
                            static_cast<unsigned long long>(next.ticket),static_cast<unsigned>(next.operation),next.camera.panoramic,
                            unsigned(passthrough),unsigned(settings_.paired_camera),next.camera.eye[0],next.camera.eye[1],next.camera.eye[2]);
                    finish_wait_frame_=passthrough && next.operation==VcrOperation::finish && next.ticket==ticket_ && ticket_;
                }
        }
        if (control_ && !finish_wait_frame_ && !anchored_begin()) {
                if (!p.can_publish(p.host,3,1) || !publish_order(*control_)) return;
                if (control_->operation==VcrOperation::begin && !ticket_) {
                    ticket_=control_->ticket;
                    record_sequence_=0;
                }
                if (control_->operation==VcrOperation::finish && ticket_==control_->ticket) ticket_=0;
                control_.reset();
        }
        if (!frame_) {
            if (!passthrough && !ticket_ && !control_) return;
            if ((passthrough && !p.can_publish(p.host,2,1)) || (ticket_ && !p.can_publish(p.host,3,1))) return;
            if (!p.consume(p.host,0,&frame_,sizeof(frame_),&bytes)) return;
            if (bytes!=sizeof(frame_) || !pixel_frame_valid(frame_)) {
                if (frame_) nodus_tensor_destroy(frame_);
                frame_=0;
                throw std::runtime_error("Invalid VCR DVI frame");
            }
            recorded_=!ticket_;
            nodus::video_profile::mark("vcr_dvi_frame",frame_,ticket_);
        }
        if (settings_.paired_camera && !camera_) {
            RecordedGeometryExposure exposure{};
            const auto expected=settings_.paired_camera==3?sizeof(exposure):settings_.paired_camera==2?sizeof(RecordedExposure):sizeof(exposure.camera);
            if (!p.consume(p.host,4,&exposure,expected,&bytes)) return;
            if (bytes!=expected || !exposure.camera.frame_order) throw std::runtime_error("Invalid VCR camera pose");
            camera_=exposure;
            trace_pair=true;
            if(nodus::video_profile::enabled())
                std::fprintf(stderr,"[vcr DVI] camera frame=%llu bytes=%zu panoramic=%u eye=(%.17g %.17g %.17g) geometry=%llu/%llu\n",
                    static_cast<unsigned long long>(exposure.camera.frame_order),bytes,exposure.camera.panoramic,
                    exposure.camera.eye[0],exposure.camera.eye[1],exposure.camera.eye[2],
                    static_cast<unsigned long long>(exposure.geometry.source_stream),static_cast<unsigned long long>(exposure.geometry.sequence));
        }
        if (anchored_begin()) {
            if (!settings_.paired_camera) throw std::runtime_error("A camera-anchored VCR begin requires paired DVI");
            // The begin boundary belongs to the first paired frame from the
            // requested departure eye. Earlier frames continue down the live
            // DVI intact, before the VCR is armed. No armed frame is skipped.
            if(trace_pair && nodus::video_profile::enabled())
                std::fprintf(stderr,"[vcr DVI] anchor ticket=%llu frame=%llu match=%u stream_space=%u expected=(%.17g %.17g %.17g) actual=(%.17g %.17g %.17g)\n",
                    static_cast<unsigned long long>(control_->ticket),static_cast<unsigned long long>(camera_->camera.frame_order),
                    unsigned(camera_->camera.panoramic && camera_->camera.eye==control_->camera.eye),unsigned(p.can_publish(p.host,3,1)),
                    control_->camera.eye[0],control_->camera.eye[1],control_->camera.eye[2],
                    camera_->camera.eye[0],camera_->camera.eye[1],camera_->camera.eye[2]);
            if (camera_->camera.panoramic && camera_->camera.eye==control_->camera.eye) {
                if (!p.can_publish(p.host,3,1) || !publish_order(*control_)) return;
                ticket_=control_->ticket;
                record_sequence_=0;
                recorded_=false;
                control_.reset();
            }
        }
        if (!recorded_) {
            if (!p.can_publish(p.host,3,1)) return;
            if (!copy_) copy_=pixel_frame_copy(frame_);
            if (!copy_) throw std::runtime_error("Cannot copy VCR DVI frame");
            const VcrOrder order{ticket_,copy_,VcrOperation::frame,record_sequence_+1,camera_?camera_->camera:RecordedCameraPose{}};
            if (!publish_order(order)) return;
            ++record_sequence_;
            nodus::video_profile::mark("vcr_input",frame_,copy_);
            copy_=0;
            recorded_=true;
        }
        if (!passthrough || (p.can_publish(p.host,2,1) && p.publish(p.host,2,&frame_,sizeof(frame_)))) {
            if (!passthrough) nodus_tensor_destroy(frame_);
            frame_=0;
            camera_.reset();
            finish_wait_frame_=false;
            // Finish follows the final frame on the same FIFO.
            if (control_ && control_->operation==VcrOperation::finish && p.can_publish(p.host,3,1) &&
                publish_order(*control_)) {
                if (ticket_==control_->ticket) ticket_=0;
                control_.reset();
            }
        }
    }
};
ITool* make_vcr_tap() { return new VcrTap(); }
}
HOUSE_ROW_PLUGIN(studio::machines::make_vcr_tap())
