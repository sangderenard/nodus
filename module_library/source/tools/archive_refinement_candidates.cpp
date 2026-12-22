#include "house/archive_refinement_candidates.h"
#include <optional>

namespace studio::machines {
namespace {
class ArchiveRefinementCandidates final : public ITool {
public:
    const char* id_cstr() const noexcept override{return "archive_refinement_candidates";}
    const char* name_cstr() const noexcept override{return "Archive refinement candidates";}
    void initialize(const ToolInitContext&) override{}
    void shutdown() override{}
    void tick(double,HostAPI&) override{}
    void render(RenderContext&) override{}
    bool serialize(OutputArchive& out) const override{return settings_.serialize(out);}
    bool deserialize(InputArchive& in) override {
        ArchiveRefinementCandidateSettings settings;
        if(!settings.deserialize(in))return false;
        settings_=std::move(settings);
        archive_=std::filesystem::u8path(settings_.archive);
        return true;
    }
    int32_t row_port_count() const override{return 6;}
    ToolRowPort row_port(int32_t pin) const override {
        switch(pin) {
        case 0:return {ToolPortKind::Argument,0.f,.3f,"accepted node observation",sizeof(ArchiveNodeReference)};
        case 1:return {ToolPortKind::Argument,0.f,.6f,"completed arrival",sizeof(PanoramaReceipt)};
        case 2:return {ToolPortKind::Argument,0.f,.9f,"completed take",sizeof(VcrReceipt)};
        case 3:return {ToolPortKind::Return,1.f,.3f,"user-near refinement",sizeof(ArchiveRefinementRequest)};
        case 4:return {ToolPortKind::Return,1.f,.6f,"backbone refinement",sizeof(ArchiveRefinementRequest)};
        case 5:return {ToolPortKind::Return,1.f,.9f,"slice refinement",sizeof(ArchiveRefinementRequest)};
        default:return {};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if(!context.row_ports)return;
        const auto& p=*context.row_ports;
        if(writable(p,3)) {
            if(!near_)near_=take<ArchiveNodeReference>(p,0);
            if(near_ && process(p,3,*near_)) {near_.reset();return;}
        }
        if(writable(p,4)) {
            if(!arrival_) {
                if(const auto receipt=take<PanoramaReceipt>(p,1);receipt && receipt->status && receipt->ticket)
                    arrival_=ArchiveNodeReference{receipt->ticket,playback_panorama_frame};
            }
            if(arrival_ && process(p,4,*arrival_)) {arrival_.reset();return;}
        }
        if(writable(p,5)) {
            if(!take_) {
                if(const auto receipt=take<VcrReceipt>(p,2);receipt && receipt->operation==VcrOperation::finish &&
                   receipt->status && receipt->ticket && receipt->frames) {
                    take_=*receipt;
                    ordinal_=0;
                }
            }
            if(take_ && process(p,5,{take_->ticket,ordinal_})) {
                if(++ordinal_>=take_->frames)take_.reset();
            }
        }
    }
private:
    static bool writable(const ToolRowPortAccess& p,int pin) {
        return p.connected && p.connected(p.host,pin) && p.can_publish(p.host,pin,1);
    }
    template<class T> static std::optional<T> take(const ToolRowPortAccess& p,int pin) {
        T value{};
        std::size_t bytes{};
        if(!p.consume(p.host,pin,&value,sizeof(value),&bytes))return {};
        if(bytes!=sizeof(value))throw std::runtime_error("Invalid native archive candidate input");
        return value;
    }
    bool process(const ToolRowPortAccess& p,int pin,ArchiveNodeReference node) {
        const ArchiveRefinementRequest request{{node,settings_.quality,settings_.exposure_variant},settings_.width,settings_.height};
        if(!valid_archive_refinement(request) || retained_variant(archive_,request))return true;
        const auto source=archived_node(archive_,node);
        // Old or failed takes remain playable, but cannot supply an exact
        // refinement. A referenced packet that has not reached its archive yet
        // remains pending while the ordinary lossless source FIFO delivers it.
        if(!source || !source->environment || !source->geometry)return true;
        if(!source->geometry_index)return false;
        if(!archive_refinement_source(archive_,request))return true;
        return p.publish(p.host,pin,&request,sizeof(request))!=0;
    }
    ArchiveRefinementCandidateSettings settings_;
    std::filesystem::path archive_;
    std::optional<ArchiveNodeReference> near_,arrival_;
    std::optional<VcrReceipt> take_;
    std::uint64_t ordinal_{};
};
}
ITool* make_archive_refinement_candidates(){return new ArchiveRefinementCandidates;}
}
HOUSE_ROW_PLUGIN(studio::machines::make_archive_refinement_candidates())