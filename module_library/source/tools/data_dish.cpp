#include "house/data_dish.h"
#include "house/geometry_snapshot.h"
#include "house/house_map.h"
#include "house/playback_signals.h"
#include "house/vcr_capture.h"
#include "row_batch.h"
#include "tool_api.h"
#include <chrono>
#include <optional>

namespace studio::machines {
class DataDish final : public ITool {
public:
    enum Pin : int {map_in,map_out,decision_in,decision_out,result_in,result_out,
                    progress_in,progress_out,bake_camera_in,bake_camera_out,geometry_in,geometry_out,
                    playback_in,playback_out,trigger_in,trigger_out,source_geometry_out,browser_geometry_out,
                    live_request_in,live_snapshot_out,shot_request_in,shot_snapshot_out,keep_geometry_in,pins};
    ~DataDish() override {if(geometry_)nodus_tensor_destroy(geometry_);}
    const char* id_cstr() const noexcept override{return "data_dish";}
    const char* name_cstr() const noexcept override{return "Data dish";}
    void initialize(const ToolInitContext&) override{}
    void shutdown() override{}
    bool serialize(OutputArchive& out) const override {return archive_settings_.serialize(out);}
    bool deserialize(InputArchive& in) override {
        GeometryArchiveSettings next;
        if(!next.deserialize(in))return false;
        archive_settings_=std::move(next);
        archive_.configure(archive_settings_);
        keeper_.configure(archive_settings_);
        history_.clear();
        source_geometry_.reset();
        return true;
    }
    void tick(double,HostAPI&) override{}
    void render(RenderContext&) override{}
    int32_t row_port_count() const override{return pins;}
    ToolRowPort row_port(int32_t pin) const override {
        if(pin==browser_geometry_out)return {ToolPortKind::Return,1.f,.99f,"browser geometry reference",sizeof(RecordedGeometryReference)};
        if(pin==source_geometry_out)return {ToolPortKind::Return,1.f,.98f,"source geometry reference",sizeof(RecordedGeometryReference)};
        if(pin==live_request_in)return {ToolPortKind::Argument,0.f,.96f,"live geometry request",sizeof(RecordedGeometryReference)};
        if(pin==live_snapshot_out)return {ToolPortKind::Return,1.f,.96f,"live geometry",sizeof(std::uint64_t)};
        if(pin==shot_request_in)return {ToolPortKind::Argument,0.f,.97f,"shot geometry request",sizeof(RecordedGeometryReference)};
        if(pin==shot_snapshot_out)return {ToolPortKind::Return,1.f,.97f,"shot geometry",sizeof(std::uint64_t)};
        if(pin==keep_geometry_in)return {ToolPortKind::Argument,0.f,.98f,"keep geometry",sizeof(RecordedGeometryReference)};
        constexpr const char* names[]{"map order in","map order out","decision in","decision out","result in","result out",
            "progress in","progress out","bake camera in","bake camera out","geometry in","geometry out",
            "playback presented in","playback presented out","playback trigger in","playback trigger out"};
        constexpr std::size_t widths[]{sizeof(MapOrder),sizeof(navigation::JourneyRequest),sizeof(RemoteDecisionResult),
            sizeof(VcrReceipt),sizeof(RecordedCameraPose),sizeof(std::uint64_t),sizeof(PlaybackPresented),sizeof(PlaybackTrigger)};
        if(pin<0 || pin>=pins)return {};
        return {pin%2?ToolPortKind::Return:ToolPortKind::Argument,float(pin%2),.1f+.12f*float(pin/2),
                names[pin],static_cast<std::uint32_t>(widths[pin/2])};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if(!context.row_ports)return;
        const auto& p=*context.row_ports;
        const int most=nodus::row_batch(p,1);
        const auto each=[&](int pin,auto& pending){for(int n=0;n<most&&relay(p,pin,pending);++n);};
        each(map_in,map_);
        each(decision_in,decision_);
        each(result_in,result_);
        each(progress_in,progress_);
        each(bake_camera_in,camera_);
        // The browser queues a click behind its exact frame acknowledgement.
        // Drain the bounded presentation lane first so a later transient frame
        // or presentation backpressure cannot overtake that reliable click.
        bool presentation_drained=false;
        for(int i=0;i<64;++i) if(!relay(p,playback_in,playback_)) {
            presentation_drained=!playback_ && p.can_publish(p.host,playback_out,1);
            break;
        }
        if(presentation_drained) relay(p,trigger_in,trigger_);
        // One pass more only while its two references to the packet before have gone too.
        for(int n=0;n<most;++n) {
            const bool sent=geometry(p);
            if(source_geometry_&&p.can_publish(p.host,source_geometry_out,1)&&
               p.publish(p.host,source_geometry_out,&*source_geometry_,sizeof(*source_geometry_)))
                source_geometry_.reset();
            if(browser_geometry_&&p.can_publish(p.host,browser_geometry_out,1)&&
               p.publish(p.host,browser_geometry_out,&*browser_geometry_,sizeof(*browser_geometry_)))browser_geometry_.reset();
            if(!sent||source_geometry_||browser_geometry_)break;
        }
        answer(p,live_request_in,live_request_);
        answer(p,shot_request_in,shot_request_);
        // Views to keep: their geometry is held here for a few seconds only.
        if(!keep_request_)take(p,keep_geometry_in,keep_request_);
        while(keep_request_ && !history_.ahead(*keep_request_)) {
            if(!keeper_.keep(history_.find(*keep_request_)))
                std::fprintf(stderr,"[data dish] geometry %llu was no longer held for its view\n",
                             static_cast<unsigned long long>(keep_request_->sequence));
            keep_request_.reset();
            take(p,keep_geometry_in,keep_request_);
        }
    }
private:
    static void take(const ToolRowPortAccess& p,int pin,std::optional<RecordedGeometryReference>& into) {
        RecordedGeometryReference reference{};std::size_t bytes{};
        if(p.consume(p.host,pin,&reference,sizeof(reference),&bytes) && bytes==sizeof(reference))into=reference;
    }
    // One reader's request: the whole geometry at the sequence it names, on the pin after. A sequence not here yet is
    // waited for; one gone by is answered with the newest, whose own sequence says so.
    void answer(const ToolRowPortAccess& p,int pin,std::optional<RecordedGeometryReference>& request) {
        if(!request)take(p,pin,request);
        if(!request || !history_.latest().sequence || history_.ahead(*request) || !p.can_publish(p.host,pin+1,1))return;
        auto snapshot=history_.find(*request);
        if(!snapshot)snapshot=history_.find(history_.latest());
        auto token=snapshot->tensor(true);
        if(token && p.publish(p.host,pin+1,&token,sizeof(token)))request.reset();
        else if(token)nodus_tensor_destroy(token);
    }
    template<class T> bool relay(const ToolRowPortAccess& p,int pin,std::optional<T>& pending) {
        if(!p.can_publish(p.host,pin+1,1))return false;
        if(!pending){
            T value{};std::size_t bytes{};
            if(!p.consume(p.host,pin,&value,sizeof(value),&bytes))return false;
            if(bytes!=sizeof(value))throw std::runtime_error("Invalid data dish packet");
            pending=value;
        }
        if(!p.publish(p.host,pin+1,&*pending,sizeof(T)))return false;
        pending.reset();
        return true;
    }
    // Whether a packet went out.
    bool geometry(const ToolRowPortAccess& p) {
        using Clock=std::chrono::steady_clock;
        // A dish that only records has nobody on its output: the packet is archived and held, and goes no further.
        const bool heard=!p.connected || p.connected(p.host,geometry_out);
        if(heard && !p.can_publish(p.host,geometry_out,1))return false;
        if(!geometry_){
            const auto due=heard && state_.present() && Clock::now()-keyframe_at_>=std::chrono::seconds(5);
            if(due){
                geometry_=state_.keyframe(sequence_+1);
                if(!geometry_)return false;
                geometry_key_=true;
            } else {
                std::size_t bytes{};
                if(!p.consume(p.host,geometry_in,&geometry_,sizeof(geometry_),&bytes))return false;
                GeometryHeader h;
                std::uint64_t transport_bytes{};
                if(bytes!=sizeof(geometry_) || !state_.absorb(geometry_,h,&transport_bytes)){
                    if(geometry_)nodus_tensor_destroy(geometry_);
                    geometry_=0;
                    throw std::runtime_error("Invalid ordered geometry packet on the data dish");
                }
                if(!archive_.append(geometry_,h)) {
                    nodus_tensor_destroy(geometry_);geometry_=0;
                    throw std::runtime_error("Cannot archive source geometry packet");
                }
                if(!history_.absorb(geometry_)) {
                    nodus_tensor_destroy(geometry_);geometry_=0;
                    throw std::runtime_error("Cannot hold source geometry packet");
                }
                if(!heard) {
                    nodus_tensor_destroy(geometry_);geometry_=0;
                    return true;
                }
                const auto reference=history_.latest();
                if(reference.source_stream){source_geometry_=reference;if(p.connected&&p.connected(p.host,browser_geometry_out))browser_geometry_=reference;}
                if(h.version==2) {
                    const auto transport=geometry_transport_prefix(geometry_,transport_bytes);
                    nodus_tensor_destroy(geometry_);
                    geometry_=transport;
                    if(!geometry_)throw std::runtime_error("Cannot create data dish geometry prefix");
                    h.version=1;
                }
                geometry_key_=(h.flags==geometry_keyframe);
                h.sequence=sequence_+1;
                h.base_sequence=geometry_key_?0:sequence_;
                if(nodus_tensor_write(geometry_,0,&h,sizeof(h))!=sizeof(h))
                    throw std::runtime_error("Cannot write data dish sequence");
            }
        }
        if(p.publish(p.host,geometry_out,&geometry_,sizeof(geometry_))){
            geometry_=0;++sequence_;
            if(geometry_key_)keyframe_at_=Clock::now();
            return true;
        }
        return false;
    }
    std::optional<MapOrder> map_;
    std::optional<navigation::JourneyRequest> decision_;
    std::optional<RemoteDecisionResult> result_;
    std::optional<VcrReceipt> progress_;
    std::optional<RecordedCameraPose> camera_;
    std::optional<PlaybackPresented> playback_;
    std::optional<PlaybackTrigger> trigger_;
    GeometryDataState state_;
    GeometryArchiveSettings archive_settings_;
    GeometryArchive archive_;
    GeometryHistory history_;
    GeometryKeeper keeper_;
    std::optional<RecordedGeometryReference> live_request_,shot_request_,keep_request_;
    std::optional<RecordedGeometryReference> source_geometry_,browser_geometry_;
    std::uint64_t geometry_{},sequence_{};
    bool geometry_key_{};
    std::chrono::steady_clock::time_point keyframe_at_{};
};
ITool* make_data_dish(){return new DataDish();}
}
HOUSE_ROW_PLUGIN(studio::machines::make_data_dish())
