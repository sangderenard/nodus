#include "house/vcr_capture.h"
#include "house/walk_world.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include <filesystem>
#include <fstream>
#include <optional>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iterator>

namespace studio::machines {
// The remote decision machine sequences requests over FIFOs. It never calls
// the graph scheduler, moves a player or reads pixels itself.
class RemoteSession final : public ITool {
    enum class State { idle, relocating, planning, starting, walking, replanning, stopping, stationary, place };
    State state_{State::idle};
    navigation::JourneyRequest request_{};
    navigation::JourneyResult result_{};
    bool frame_credit_{}, frame_failed_{};
    bool panorama_pending_{};
    std::optional<VcrReceipt> finished_;
    std::optional<VcrReceipt> progress_;
    VcrSettings archive_;
    std::uint64_t plan_{};
    bool background_{};
    std::optional<navigation::JourneyRequest> waiting_player_;
    std::optional<RecordedModeAnchor> waiting_anchor_,stationary_;
    std::optional<navigation::ObjectJourneyRequest> object_request_,waiting_object_;
    std::string object_name_;
    unsigned replans_{};
    bool replan_submitted_{};
    std::optional<std::array<double,3>> blocked_eye_;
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
    int32_t row_port_count() const override { return 22; }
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
            case 13:return {ToolPortKind::Return,1.f,.97f,"journey plan out",sizeof(std::uint64_t)};
            case 14:return {ToolPortKind::Return,1.f,.98f,"bake walk order",sizeof(WalkOrder)};
            case 15:return {ToolPortKind::Argument,0.f,.98f,"bake walk receipt",sizeof(WalkReceipt)};
            case 16:return {ToolPortKind::Argument,0.f,.99f,"object decision request",sizeof(navigation::ObjectJourneyRequest)};
            case 17:return {ToolPortKind::Return,1.f,.99f,"object journey request",sizeof(navigation::ObjectJourneyRequest)};
            case 18:return {ToolPortKind::Argument,0.f,.99f,"recorded mode anchor",sizeof(RecordedModeAnchor)};
            case 19:return {ToolPortKind::Argument,0.f,.995f,"place request",sizeof(PanoramaRequest)};
            case 20:return {ToolPortKind::Return,1.f,.995f,"place receipt",sizeof(PanoramaReceipt)};
            case 21:return {ToolPortKind::Argument,0.f,.995f,"panorama deferred",sizeof(PanoramaReceipt)};
            default:return {};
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
        const auto waiting_user=[&]{return bool(waiting_player_)||bool(waiting_object_)||bool(waiting_anchor_);};
        const auto request_ready=[&]{
            return p.can_publish(p.host,object_request_?17:4,1)!=0;
        };
        const auto submit=[&] {
            if(object_request_)send(17,*object_request_);else send(4,request_);
        };
        if(background_ && state_!=State::idle && !waiting_user()) {
            navigation::JourneyRequest next{};
            RecordedModeAnchor anchor{};
            if(take(18,anchor))waiting_anchor_=anchor;
            else if(take(0,next))waiting_player_=next;
            else {
                navigation::ObjectJourneyRequest clicked{};
                if(take(16,clicked))waiting_object_=clicked;
            }
        }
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
            send(7,navigation::JourneyTick{request_.ticket,navigation::recorded_frame_seconds,
                frame_failed_||(background_&&waiting_user())?1u:0u,0});
            frame_credit_=false;
        }
        switch (state_) {
            case State::idle:
                if(RecordedModeAnchor anchor{};p.can_publish(p.host,8,1)&&p.can_publish(p.host,5,1)&&(waiting_anchor_?(anchor=*waiting_anchor_,waiting_anchor_.reset(),true):take(18,anchor))) {
                    const auto& request=anchor.request;
                    if(request.standalone!=1||!request.ticket||request.room<0||!std::ranges::all_of(request.eye,[](double v){return std::isfinite(v);})||!std::ranges::all_of(anchor.direction,[](double v){return std::isfinite(v);})||std::abs(studio::dot(anchor.direction,anchor.direction)-1.)>1e-6)break;
                    request_={request.ticket,request.room,-1,0};result_={request.ticket,request.room,-1,1,navigation::JourneyAction::stationary_node};
                    result_.arrival_room=request.room;result_.eye=request.eye;object_request_.reset();object_name_.clear();background_=false;
                    stationary_=anchor;send(8,request);state_=State::stationary;break;
                }
                // An interactive request takes precedence at each take boundary.
                // The background FIFO remains intact while a player is waiting.
                if (p.can_publish(p.host,4,1) && p.can_publish(p.host,5,1) &&
                    (!p.connected || !p.connected(p.host,17) || p.can_publish(p.host,17,1)) &&
                    (!p.connected || !p.connected(p.host,14) || p.can_publish(p.host,14,1))) {
                    object_request_.reset();
                    object_name_.clear();
                    replans_=0;replan_submitted_=false;blocked_eye_.reset();
                    if(waiting_player_) {
                        request_=*waiting_player_;waiting_player_.reset();background_=false;
                    } else if(waiting_object_) {
                        object_request_=*waiting_object_;waiting_object_.reset();background_=false;
                    } else if(take(0,request_))background_=false;
                    else if(navigation::ObjectJourneyRequest clicked{};take(16,clicked)) {
                        object_request_=clicked;background_=false;
                    }
                    else if(take(11,request_))background_=true;
                    else {
                        // A picture of one place comes after every journey, and holds the next for that one picture.
                        PanoramaRequest place{};
                        if(p.can_publish(p.host,8,1)&&p.can_publish(p.host,20,1)&&take(19,place)) {
                            if(is_panorama_place(place)&&place.ticket&&std::ranges::all_of(place.eye,[](double v){return std::isfinite(v);})) {
                                request_={place.ticket,place.room,-1,0};background_=false;
                                send(8,place);state_=State::place;
                            } else send(20,PanoramaReceipt{place.ticket,0});
                        }
                        break;
                    }
                    if(object_request_) {
                        request_={object_request_->ticket,object_request_->room,-1,object_request_->source_node};
                        if((!object_request_->source_node&&object_request_->object<0) || !request_ready()) {
                            send(5,blocked_result());
                            break;
                        }
                    }
                    finished_.reset();
                    progress_.reset();
                    panorama_pending_=false;
                    if (p.connected && p.connected(p.host,14)) {
                        const auto move=departure_order();
                        if (!move) {
                            send(5,blocked_result());
                            break;
                        }
                        send(14,*move);
                        state_=State::relocating;
                    } else {
                        submit();
                        state_=State::planning;
                    }
                }
                break;
            case State::relocating: {
                WalkReceipt receipt{};
                if (!request_ready() || !p.can_publish(p.host,5,1) || !take(15,receipt)) return;
                if (receipt.ticket!=static_cast<std::int64_t>(request_.ticket)) return;
                if (receipt.result!=0) {send(5,blocked_result());state_=State::idle;break;}
                if(background_&&waiting_user()){send(5,blocked_result(navigation::JourneyAction::cancelled));state_=State::idle;break;}
                submit();
                state_=State::planning;
                break;
            }
            case State::planning: {
                // The actual pather plan precedes the recording. A route search
                // may take many graph ticks, none of which are movie frames.
                if (!p.can_publish(p.host,3,1) || !p.can_publish(p.host,5,1) || !take(12,plan_)) return;
                navigation::JourneyHeader header{};
                if (!plan_ || nodus_tensor_read(plan_,0,&header,sizeof(header))!=sizeof(header) || header.ticket!=request_.ticket) {
                    if (plan_) nodus_tensor_destroy(plan_);
                    plan_=0;
                    throw std::runtime_error("Invalid remote journey plan");
                }
                if (background_&&waiting_user()) {
                    nodus_tensor_destroy(plan_);plan_=0;
                    send(5,blocked_result(navigation::JourneyAction::cancelled));
                    state_=State::idle;
                    break;
                }
                if (header.action==navigation::JourneyAction::blocked || !header.count) {
                    nodus_tensor_destroy(plan_);plan_=0;
                    send(5,blocked_result());
                    state_=State::idle;
                    break;
                }
                if(object_request_)object_name_.assign(std::begin(header.object),std::find(std::begin(header.object),std::end(header.object),'\0'));
                VcrOrder begin{request_.ticket,0,VcrOperation::begin};
                begin.camera.eye=header.departure_eye;
                begin.camera.panoramic=1;
                send(3,begin);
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
                    if(frame_failed_)result_.action=navigation::JourneyAction::blocked;
                    const bool moved=!blocked_eye_||std::hypot(result_.eye[0]-(*blocked_eye_)[0],result_.eye[2]-(*blocked_eye_)[2])>.05;
                    const bool can_replan=!result_.status&&!frame_failed_&&moved&&replans_<2&&
                        !(background_&&waiting_user())&&result_.arrival_room==request_.room&&
                        (result_.action==navigation::JourneyAction::approach_portal||result_.action==navigation::JourneyAction::approach_object);
                    if(can_replan) {
                        blocked_eye_=result_.eye;++replans_;replan_submitted_=false;
                        state_=State::replanning;break;
                    }
                    if (result_.status && result_.arrival_room>=0) {
                        send(8,PanoramaRequest{result_.ticket,result_.eye,result_.arrival_room,1024,512});
                        panorama_pending_=true;
                    }
                    send(3,VcrOrder{request_.ticket,0,VcrOperation::finish});
                    state_=State::stopping;
                }
                break;
            case State::replanning: {
                // Reuse the same actual journey, without relocation or a
                // second VCR begin. The stopped walker is the new origin.
                if(!replan_submitted_) {
                    if(!request_ready())return;
                    submit();replan_submitted_=true;
                }
                if(!p.can_publish(p.host,13,1)||!p.can_publish(p.host,3,1)||!take(12,plan_))return;
                navigation::JourneyHeader header{};
                const bool valid=plan_&&nodus_tensor_read(plan_,0,&header,sizeof(header))==sizeof(header)&&header.ticket==request_.ticket;
                if(!valid) {
                    if(plan_)nodus_tensor_destroy(plan_);plan_=0;
                    throw std::runtime_error("Invalid remote replacement journey plan");
                }
                if(!header.count||header.action==navigation::JourneyAction::blocked||(background_&&waiting_user())) {
                    nodus_tensor_destroy(plan_);plan_=0;
                    send(3,VcrOrder{request_.ticket,0,VcrOperation::finish});
                    state_=State::stopping;break;
                }
                send(13,plan_);plan_=0;
                // The terminal receipt consumed the previous frame's clock
                // credit without producing another image. Resume that same
                // lossless recording on its next actual walking turn.
                frame_credit_=true;state_=State::walking;
                break;
            }
            case State::stationary: {
                PanoramaReceipt receipt{};if(!p.can_publish(p.host,5,1)||!take(9,receipt)||receipt.ticket!=request_.ticket)break;
                const RemoteDecisionResult completed{{result_.ticket,result_.room,result_.portal,receipt.status,result_.action},
                    {request_.ticket,0,stationary_->request.width,stationary_->request.height,VcrOperation::finish,receipt.status}};
                archive(completed);send(5,completed);stationary_.reset();state_=State::idle;break;
            }
            case State::place: {
                PanoramaReceipt receipt{};
                if(!p.can_publish(p.host,20,1)||(!take(9,receipt)&&!take(21,receipt))||receipt.ticket!=request_.ticket)break;
                send(20,receipt);state_=State::idle;break;
            }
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
    RemoteDecisionResult blocked_result(navigation::JourneyAction action=navigation::JourneyAction::blocked) const {
        return {{request_.ticket,request_.room,request_.portal,0,action},
                {request_.ticket,0,0,0,VcrOperation::finish,0}};
    }
    std::optional<WalkOrder> departure_order() const {
        WalkOrder order{static_cast<std::int64_t>(request_.ticket),{WalkOperation::reset}};
        if (!request_.source_node) return order;
        const auto path=std::filesystem::u8path(archive_.directory)/("take-"+std::to_string(request_.source_node))/"panorama.pose";
        std::ifstream file(path,std::ios::binary);
        RecordedPanoramaPose pose{};
        if (!file.read(reinterpret_cast<char*>(&pose),sizeof(pose)) || file.peek()!=std::char_traits<char>::eof() ||
            pose.magic!=house::magic("VCPP") || pose.version!=1 || pose.request.ticket!=request_.source_node ||
            pose.request.room!=request_.room || !std::ranges::all_of(pose.request.eye,[](double coordinate){return std::isfinite(coordinate);})) return {};
        const auto& eye=pose.request.eye;
        order.command={WalkOperation::place,{eye[0],eye[1],eye[2],1.}};
        return order;
    }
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
            <<",\"codec\":\""<<(journey.action==navigation::JourneyAction::stationary_node?"webp":std::filesystem::is_regular_file(take/"frames.mkv")?"ffv1":"rgba")<<"\"";
        if(stationary_)file<<std::setprecision(17)<<",\"arrival_direction\":["<<stationary_->direction[0]<<','<<stationary_->direction[1]<<','<<stationary_->direction[2]<<']';
        if(object_request_&&object_request_->object>=0)
            file<<",\"object\":"<<std::quoted(object_name_)<<",\"object_index\":"<<object_request_->object;
        else if(object_request_)file<<",\"object\":"<<std::quoted(object_name_)<<",\"object_side\":"
            <<static_cast<std::uint32_t>(object_request_->side)<<",\"object_ray\":["
            <<object_request_->direction[0]<<','<<object_request_->direction[1]<<','<<object_request_->direction[2]<<']';
        file<<"}\n";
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
