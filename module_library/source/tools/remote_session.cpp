#include "house/vcr_capture.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include <filesystem>
#include <fstream>
#include <optional>

namespace studio::machines {
// The remote decision machine sequences requests over FIFOs. It never calls
// the graph scheduler, moves a player or reads pixels itself.
class RemoteSession final : public ITool {
    enum class State { idle, planning, starting, walking, stopping };
    State state_{State::idle};
    navigation::JourneyRequest request_{};
    navigation::JourneyResult result_{};
    bool frame_credit_{}, frame_failed_{};
    bool panorama_pending_{};
    std::optional<VcrReceipt> finished_;
    std::optional<VcrReceipt> progress_;
    VcrSettings archive_;
    std::uint64_t plan_{};
public:
    const char* id_cstr() const noexcept override { return "remote_session"; }
    const char* name_cstr() const noexcept override { return "Remote Decision"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override { if (plan_) nodus_tensor_destroy(plan_); plan_=0; }
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return archive_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        VcrSettings settings;
        if (!settings.deserialize(in)) return false;
        archive_=std::move(settings);
        return true;
    }
    int32_t row_port_count() const override { return 14; }
    ToolRowPort row_port(int32_t p) const override {
        switch (p) {
            case 0:return {ToolPortKind::Argument,0.f,.2f,"decision request",sizeof(navigation::JourneyRequest)};
            case 1:return {ToolPortKind::Argument,0.f,.4f,"record receipt",sizeof(VcrReceipt)};
            case 2:return {ToolPortKind::Argument,0.f,.6f,"journey result",sizeof(navigation::JourneyResult)};
            case 3:return {ToolPortKind::Return,1.f,.2f,"record control",sizeof(VcrOrder)};
            case 4:return {ToolPortKind::Return,1.f,.4f,"journey request",sizeof(navigation::JourneyRequest)};
            case 5:return {ToolPortKind::Return,1.f,.6f,"decision result",sizeof(RemoteDecisionResult)};
            case 6:return {ToolPortKind::Argument,0.f,.8f,"clock",sizeof(double)};
            case 7:return {ToolPortKind::Return,1.f,.8f,"journey tick",sizeof(navigation::JourneyTick)};
            case 8:return {ToolPortKind::Return,1.f,.9f,"panorama request",sizeof(PanoramaRequest)};
            case 9:return {ToolPortKind::Argument,0.f,.9f,"panorama receipt",sizeof(PanoramaReceipt)};
            case 10:return {ToolPortKind::Return,1.f,.95f,"recording progress",sizeof(VcrReceipt)};
            case 11:return {ToolPortKind::Argument,0.f,.98f,"backbone request",sizeof(navigation::JourneyRequest)};
            case 12:return {ToolPortKind::Argument,0.f,.97f,"journey plan in",sizeof(std::uint64_t)};
            default:return {ToolPortKind::Return,1.f,.97f,"journey plan out",sizeof(std::uint64_t)};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if (!context.row_ports) return;
        const auto& p=*context.row_ports;
        auto take=[&](int pin,auto& value) {
            std::size_t bytes{};
            if (!p.consume(p.host,pin,&value,sizeof(value),&bytes)) return false;
            if (bytes!=sizeof(value)) throw std::runtime_error("Invalid remote decision packet");
            return true;
        };
        auto send=[&](int pin,const auto& value) {
            if (!p.publish(p.host,pin,&value,sizeof(value)))
                throw std::runtime_error("Remote decision output lost its reservation");
        };
        if (progress_ && p.connected && p.connected(p.host,10) && p.can_publish(p.host,10,1) &&
            p.publish(p.host,10,&*progress_,sizeof(*progress_))) progress_.reset();
        if (state_==State::walking) {
            VcrReceipt frame{};
            if (take(1,frame) && frame.ticket==request_.ticket && frame.operation==VcrOperation::frame) {
                frame_credit_=frame.status!=0;
                frame_failed_|=!frame.status;
                progress_=frame;
            }
        }
        double clock{};
        if (take(6,clock) && state_==State::walking &&
            (frame_credit_ || frame_failed_) && p.can_publish(p.host,7,1)) {
            send(7,navigation::JourneyTick{request_.ticket,navigation::recorded_frame_seconds,frame_failed_?1u:0u,0});
            frame_credit_=false;
        }
        switch (state_) {
            case State::idle:
                // An interactive request takes precedence at each take boundary.
                // The background FIFO remains intact while a player is waiting.
                if (p.can_publish(p.host,4,1) && (take(0,request_) || take(11,request_))) {
                    finished_.reset();
                    progress_.reset();
                    panorama_pending_=false;
                    send(4,request_);
                    state_=State::planning;
                }
                break;
            case State::planning: {
                // The actual pather plan precedes the recording. A route search
                // may take many graph ticks, none of which are movie frames.
                if (!p.can_publish(p.host,3,1) || !take(12,plan_)) return;
                navigation::JourneyHeader header{};
                if (!plan_ || nodus_tensor_read(plan_,0,&header,sizeof(header))!=sizeof(header) || header.ticket!=request_.ticket) {
                    if (plan_) nodus_tensor_destroy(plan_);
                    plan_=0;
                    throw std::runtime_error("Invalid remote journey plan");
                }
                send(3,VcrOrder{request_.ticket,0,VcrOperation::begin});
                state_=State::starting;
                break;
            }
            case State::starting: {
                VcrReceipt receipt{};
                if (!p.can_publish(p.host,3,1) || !p.can_publish(p.host,13,1) || !take(1,receipt)) return;
                if (receipt.ticket!=request_.ticket || receipt.operation!=VcrOperation::begin) return;
                if (receipt.status) {
                    send(13,plan_);
                    plan_=0;
                    frame_credit_=false;
                    frame_failed_=false;
                    state_=State::walking;
                } else {
                    if (plan_) nodus_tensor_destroy(plan_);
                    plan_=0;
                    result_={request_.ticket,request_.room,request_.portal,0,navigation::JourneyAction::blocked};
                    send(3,VcrOrder{request_.ticket,0,VcrOperation::finish});
                    state_=State::stopping;
                }
                break;
            }
            case State::walking:
                if (p.can_publish(p.host,3,1) && p.can_publish(p.host,8,1) && take(2,result_) && result_.ticket==request_.ticket) {
                    if (result_.status && result_.arrival_room>=0) {
                        send(8,PanoramaRequest{result_.ticket,result_.eye,result_.arrival_room});
                        panorama_pending_=true;
                    }
                    send(3,VcrOrder{request_.ticket,0,VcrOperation::finish});
                    state_=State::stopping;
                }
                break;
            case State::stopping: {
                PanoramaReceipt panorama{};
                if (panorama_pending_ && take(9,panorama) && panorama.ticket==request_.ticket)
                    panorama_pending_=false;
                VcrReceipt receipt{};
                if (!finished_ && take(1,receipt) && receipt.ticket==request_.ticket && receipt.operation==VcrOperation::finish)
                    finished_=receipt;
                if (finished_ && !panorama_pending_ && p.can_publish(p.host,5,1)) {
                    const RemoteJourneyResult journey{result_.ticket,result_.room,result_.portal,result_.status,result_.action};
                    const RemoteDecisionResult completed{journey,*finished_};
                    archive(completed);
                    send(5,completed);
                    finished_.reset();
                    state_=State::idle;
                }
                break;
            }
        }
    }
private:
    // Persist a completed recording's route receipt beside the original
    // VCR data. The ticket may be replayed idempotently across host restarts.
    // A different ticket needs an authoritative scene/actor state match;
    // room and portal alone are never a valid traversal-cache key.
    void archive(const RemoteDecisionResult& completed) const {
        if (archive_.directory.empty() || !completed.recording.status) return;
        const auto& journey=completed.journey;
        const auto& recording=completed.recording;
        const auto take=std::filesystem::u8path(archive_.directory)/("take-"+std::to_string(journey.ticket));
        const auto partial=take/"decision.json.part";
        std::ofstream file(partial,std::ios::binary);
        file<<"{\"ticket\":"<<journey.ticket<<",\"request_room\":"<<request_.room
            <<",\"source_node\":"<<request_.source_node
            <<",\"request_portal\":"<<request_.portal<<",\"room\":"<<journey.room
            <<",\"portal\":"<<journey.portal<<",\"reached\":"<<(journey.status?"true":"false")
            <<",\"action\":"<<static_cast<int>(journey.action)
            <<",\"arrival_room\":"<<result_.arrival_room
            <<",\"recording\":true,\"frames\":"<<recording.frames
            <<",\"width\":"<<recording.width<<",\"height\":"<<recording.height
            <<",\"codec\":\""<<(std::filesystem::is_regular_file(take/"frames.mkv")?"ffv1":"rgba")<<"\"}\n";
        file.close();
        std::error_code error;
        if (file) std::filesystem::rename(partial,take/"decision.json",error);
        if (!file || error) std::fprintf(stderr,"[remote decision] cannot write traversal receipt %llu\n",
                                         static_cast<unsigned long long>(journey.ticket));
    }
};
ITool* make_remote_session() { return new RemoteSession(); }
}
HOUSE_ROW_PLUGIN(studio::machines::make_remote_session())
