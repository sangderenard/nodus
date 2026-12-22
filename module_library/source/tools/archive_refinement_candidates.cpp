#include "house/archive_refinement_candidates.h"
#include "house/archive_render_input.h"
#include <charconv>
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
            if(near_) {
                const auto result=process(p,3,*near_);
                if(result!=Candidate::waiting)near_.reset();
                if(result==Candidate::accepted)return;
            }
        }
        if(writable(p,4)) {
            if(!arrival_) {
                if(const auto receipt=take<PanoramaReceipt>(p,1);receipt && receipt->status && receipt->ticket)
                    arrival_=ArchiveNodeReference{receipt->ticket,playback_panorama_frame};
                else if(settings_.scan_completed)
                    if(const auto ticket=scan_ticket(arrival_scan_);ticket)
                        arrival_=ArchiveNodeReference{*ticket,playback_panorama_frame};
            }
            if(arrival_) {
                const auto result=process(p,4,*arrival_);
                if(result!=Candidate::waiting)arrival_.reset();
                if(result==Candidate::accepted)return;
            }
        }
        if(writable(p,5)) {
            if(!take_) {
                if(const auto receipt=take<VcrReceipt>(p,2);receipt && receipt->operation==VcrOperation::finish &&
                   receipt->status && receipt->ticket && receipt->frames) {
                    take_=*receipt;ordinal_=0;
                } else if(settings_.scan_completed)
                    if(const auto ticket=scan_ticket(slice_scan_);ticket) {
                        take_=completed_take(*ticket);ordinal_=0;
                    }
            }
            if(take_ && process(p,5,{take_->ticket,ordinal_})!=Candidate::waiting) {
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
    enum class Candidate {waiting,skipped,accepted};
    Candidate process(const ToolRowPortAccess& p,int pin,ArchiveNodeReference node) {
        const ArchiveRefinementRequest request{{node,settings_.quality,settings_.exposure_variant},settings_.width,settings_.height};
        if(!valid_archive_refinement(request) || retained_variant(archive_,request))return Candidate::skipped;
        const auto source=archived_node(archive_,node);
        // Old color-only takes remain navigable. Native file scans revisit
        // incomplete sources on later passes, without blocking other takes.
        if(!source || !source->environment || !source->geometry)return Candidate::skipped;
        if(!source->geometry_index)return settings_.scan_completed?Candidate::skipped:Candidate::waiting;
        if(!archive_refinement_source(archive_,request) ||
           (settings_.scan_completed && !archived_refinement_exposure(archive_,request)))return Candidate::skipped;
        return p.publish(p.host,pin,&request,sizeof(request))?Candidate::accepted:Candidate::waiting;
    }
    std::optional<std::uint64_t> scan_ticket(std::filesystem::directory_iterator& cursor) {
        std::error_code error;
        if(cursor==std::filesystem::directory_iterator{})cursor=std::filesystem::directory_iterator(archive_,error);
        if(error || cursor==std::filesystem::directory_iterator{})return {};
        const auto entry=*cursor;
        cursor.increment(error);
        if(error || !entry.is_directory(error) || error)return {};
        const auto name=entry.path().filename().string();
        if(!name.starts_with("take-"))return {};
        std::uint64_t ticket{};
        const auto parsed=std::from_chars(name.data()+5,name.data()+name.size(),ticket);
        return parsed.ec==std::errc{} && parsed.ptr==name.data()+name.size() && ticket?std::optional{ticket}:std::nullopt;
    }
    std::optional<VcrReceipt> completed_take(std::uint64_t ticket) const {
        const auto take=archive_/("take-"+std::to_string(ticket));
        std::ifstream camera(take/"camera.frames",std::ios::binary|std::ios::ate);
        const auto bytes=camera.tellg();
        if(bytes<=std::streamoff(sizeof(RecordedCameraHeader)))return {};
        const auto payload=std::uint64_t(bytes-std::streamoff(sizeof(RecordedCameraHeader)));
        if(payload%sizeof(RecordedCameraFrame))return {};
        camera.seekg(0);
        RecordedCameraHeader header{};
        if(!camera.read(reinterpret_cast<char*>(&header),sizeof(header)) ||
           header.magic!=house::magic("VCPF") || header.version!=1 || header.ticket!=ticket)return {};
        std::error_code error;
        if(!std::filesystem::is_regular_file(take/"frames.mkv",error) || error)return {};
        return VcrReceipt{ticket,payload/sizeof(RecordedCameraFrame),0,0,VcrOperation::finish,1};
    }
    ArchiveRefinementCandidateSettings settings_;
    std::filesystem::path archive_;
    std::filesystem::directory_iterator arrival_scan_,slice_scan_;
    std::optional<ArchiveNodeReference> near_,arrival_;
    std::optional<VcrReceipt> take_;
    std::uint64_t ordinal_{};
};
}
ITool* make_archive_refinement_candidates(){return new ArchiveRefinementCandidates;}
}
HOUSE_ROW_PLUGIN(studio::machines::make_archive_refinement_candidates())