#include "house/archive_workspace.h"
#include "house/archive_render_input.h"
#include "house/archive_refinement_candidates.h"
#include "tensor_state_library_tool.h"

namespace studio::machines {
namespace {
using Library=nodus::gpu::TensorStateLibraryTool;
constexpr std::size_t poses_slot=0,mesh_slot=1,lengths_slot=2,event_slot=3,result_slot=4,inputs_slot=5;
using Extents=std::array<std::uint64_t,inputs_slot+archive_replay_inputs>;

std::optional<Extents> required_extents(const std::filesystem::path& log,const ArchiveRefinementSource& target) {
    Extents required{};
    required[lengths_slot]=archive_replay_inputs*sizeof(std::uint64_t);
    required[event_slot]=sizeof(ArchiveReplayEventHeader)+sizeof(ArchiveReplayTerminal);
    required[result_slot]=sizeof(PanoramaVariantFrame);
    std::ifstream file(log/("geometry-"+std::to_string(target.geometry.source_stream))/"packets.sgd",std::ios::binary);
    for(auto sequence=target.index.keyframe_sequence;;++sequence) {
        const RecordedGeometryReference reference{target.geometry.source_stream,sequence};
        const auto index=geometry_archive_index(log,reference);
        const auto ranges=geometry_archive_render_inputs(log,reference);
        if(!index || !ranges || index->keyframe_sequence!=target.index.keyframe_sequence)return {};
        file.seekg(std::streamoff(index->packet_offset+sizeof(std::uint64_t)));
        GeometryHeader header{};
        if(!file.read(reinterpret_cast<char*>(&header),sizeof(header)) || !header.pose_count ||
           !header.vertex_count || header.vertex_count>UINT64_MAX/(6*sizeof(float)))return {};
        required[poses_slot]=std::max(required[poses_slot],std::uint64_t(header.pose_count)*sizeof(GeometryPose));
        required[mesh_slot]=std::max(required[mesh_slot],header.vertex_count*6*sizeof(float));
        for(const auto& range:*ranges) {
            if(range.channel==render_package_identity_channel)continue;
            const auto slot=archive_replay_slot(range.channel);
            if(!slot)return {};
            required[inputs_slot+*slot]=std::max(required[inputs_slot+*slot],range.bytes);
        }
        if(sequence==target.geometry.sequence)return required;
    }
}

class ArchiveWorkspace final : public ITool {
public:
    ~ArchiveWorkspace() override {if(token_)nodus_tensor_destroy(token_);}
    const char* id_cstr() const noexcept override{return "archive_workspace";}
    const char* name_cstr() const noexcept override{return "Archive library workspace";}
    void initialize(const ToolInitContext&) override{}
    void shutdown() override{}
    void tick(double,HostAPI&) override{}
    void render(RenderContext&) override{}
    bool serialize(OutputArchive& out) const override{return settings_.serialize(out);}
    bool deserialize(InputArchive& in) override{return settings_.deserialize(in);}
    int32_t row_port_count() const override{return 7;}
    ToolRowPort row_port(int32_t pin) const override {
        switch(pin) {
        case 0:return {ToolPortKind::Argument,0.f,.2f,"archive source",sizeof(ArchiveRefinementSource)};
        case 1:return {ToolPortKind::Return,1.f,.2f,"library allocation",sizeof(std::uint64_t)};
        case 2:return {ToolPortKind::Argument,0.f,.4f,"library settled",sizeof(Library::Settled)};
        case 3:return {ToolPortKind::Return,1.f,.4f,"allocated replay order",sizeof(ArchiveReplayOrder)};
        case 4:return {ToolPortKind::Argument,0.f,.8f,"assigned replay source",sizeof(ArchiveReplayTerminal)};
        case 5:return {ToolPortKind::Return,1.f,.8f,"workspace rejection",sizeof(ArchiveReplayReceipt)};
        case 6:return {ToolPortKind::Argument,0.f,.9f,"variant receipt",sizeof(PanoramaVariantReceipt)};
        default:return {};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if(!context.row_ports)return;
        const auto& p=*context.row_ports;
        if(rejected_) {
            if(!p.connected || !p.connected(p.host,5) ||
               (p.can_publish(p.host,5,1) && p.publish(p.host,5,&*rejected_,sizeof(*rejected_))))rejected_.reset();
            return;
        }
        if(awaiting_variant_) {
            PanoramaVariantReceipt receipt{};
            std::size_t bytes{};
            if(!p.consume(p.host,6,&receipt,sizeof(receipt),&bytes))return;
            if(bytes!=sizeof(receipt) || !target_ ||
               std::memcmp(&receipt.variant,&target_->request.variant,sizeof(PanoramaVariantKey)) ||
               receipt.width!=target_->request.width || receipt.height!=target_->request.height)
                throw std::runtime_error("Archive workspace received an unrelated VCR variant receipt");
            if(!receipt.status)std::fprintf(stderr,"[archive refinement] VCR refused take %llu node %llu\n",
                static_cast<unsigned long long>(receipt.variant.node.take_ticket),
                static_cast<unsigned long long>(receipt.variant.node.frame_ordinal));
            awaiting_variant_=false;target_.reset();return;
        }
        if(awaiting_terminal_) {
            ArchiveReplayTerminal terminal{};
            std::size_t bytes{};
            if(!p.consume(p.host,4,&terminal,sizeof(terminal),&bytes))return;
            if(bytes!=sizeof(terminal) || !target_ || terminal.receipt.order.card!=settings_.card ||
               !same_node(terminal.receipt.order.target,*target_))throw std::runtime_error("Archive workspace received unrelated completion");
            const auto& receipt=terminal.receipt;
            if(receipt.status==ArchiveReplayStatus::complete) {
                applied_=receipt.order.target.geometry;
                package_=receipt.order.target.package;
                awaiting_variant_=true;
            } else {
                applied_={};
                package_={};
            }
            awaiting_terminal_=false;if(!awaiting_variant_)target_.reset();return;
        }
        if(awaiting_allocation_) {
            Library::Settled settled{};
            std::size_t bytes{};
            while(p.consume(p.host,2,&settled,sizeof(settled),&bytes)) {
                if(bytes!=sizeof(settled) || settled[0]!=settings_.card || settled[1]!=waiting_address_ || settled[2])continue;
                awaiting_allocation_=false;
                if(settled[3]) {reject(ArchiveReplayStatus::library_rejected,settled[3]);return;}
                if(waiting_operation_==Library::Operation::Card)card_ready_=true;
                else if(waiting_operation_==Library::Operation::Remove)allocated_[slot_]=0;
                else if(waiting_operation_==Library::Operation::Write || waiting_operation_==Library::Operation::Allocate)
                    allocated_[slot_]=required_[slot_];
                break;
            }
            if(awaiting_allocation_)return;
        }
        if(!target_) {
            if(!p.connected || !p.connected(p.host,1) ||
               !p.connected(p.host,3) || !p.can_publish(p.host,3,1))return;
            ArchiveRefinementSource source{};
            std::size_t bytes{};
            if(!p.consume(p.host,0,&source,sizeof(source),&bytes))return;
            target_=source;
            const auto archive=std::filesystem::u8path(settings_.archive);
            const auto exact=archive_refinement_source(archive,source.request);
            if(bytes!=sizeof(source) || !exact || !archived_refinement_exposure(archive,source.request) ||
               !same_node(source,*exact)) {reject(ArchiveReplayStatus::invalid_source);return;}
            target_=*exact;
            if(retained_variant(archive,source.request)){target_.reset();return;}
            const auto extents=required_extents(archive.parent_path()/"geometry-log",*target_);
            if(!extents) {reject(ArchiveReplayStatus::archive_read);return;}
            required_=*extents;
            // Geometry allocation is persistent for its actual package. The
            // owner accepts new input extents but never resizes a resident
            // geometry bank invisibly to its assigned manager.
            if((allocated_[poses_slot] && required_[poses_slot]>allocated_[poses_slot]) ||
               (allocated_[mesh_slot] && required_[mesh_slot]>allocated_[mesh_slot])) {
                reject(ArchiveReplayStatus::invalid_binding);return;
            }
            std::uint64_t total{};
            for(std::size_t i=0;i<required_.size();++i) {
                const auto extent=std::max(required_[i],allocated_[i]);
                if(extent>settings_.ram_quota-total){reject(ArchiveReplayStatus::invalid_binding);return;}
                total+=extent;
            }
            slot_=0;
        }
        if(!p.can_publish(p.host,1,1))return;
        if(!card_ready_) {
            issue(p,Library::Operation::Card,0,0);
            return;
        }
        while(slot_<required_.size() && required_[slot_]<=allocated_[slot_])++slot_;
        if(slot_<required_.size()) {
            const auto operation=allocated_[slot_]?Library::Operation::Remove:
                (slot_==result_slot?Library::Operation::Write:Library::Operation::Allocate);
            issue(p,operation,settings_.base+slot_,operation==Library::Operation::Remove?0:required_[slot_]);
            return;
        }
        if(!p.can_publish(p.host,3,1))return;
        auto order=make_order();
        if(p.publish(p.host,3,&order,sizeof(order)))awaiting_terminal_=true;
    }
private:
    static bool same_node(const ArchiveRefinementSource& a,const ArchiveRefinementSource& b) {
        const auto& x=a.request.variant;const auto& y=b.request.variant;
        return x.node.take_ticket==y.node.take_ticket && x.node.frame_ordinal==y.node.frame_ordinal &&
            x.quality==y.quality && x.exposure_variant==y.exposure_variant &&
            a.request.width==b.request.width && a.request.height==b.request.height &&
            a.geometry.source_stream==b.geometry.source_stream && a.geometry.sequence==b.geometry.sequence;
    }
    ArchiveReplayOrder make_order() const {
        ArchiveReplayOrder order{};
        if(target_)order.target=*target_;
        order.resident_package=order.target.package;
        if(package_==order.target.package)order.applied=applied_;
        order.card=settings_.card;order.process=settings_.process;
        const auto binding=[&](std::size_t slot){return ArchiveReplayBinding{settings_.base+slot,0,allocated_[slot]};};
        order.poses=binding(poses_slot);order.mesh=binding(mesh_slot);order.input_lengths=binding(lengths_slot);
        for(std::size_t i=0;i<archive_replay_inputs;++i)if(allocated_[inputs_slot+i])order.inputs[i]=binding(inputs_slot+i);
        order.required[render_selected_exposure_channel]=1;
        return order;
    }
    void reject(ArchiveReplayStatus status,std::uint64_t library_status=0) {
        if(token_){nodus_tensor_destroy(token_);token_=0;}
        rejected_=ArchiveReplayReceipt{make_order(),status,0,library_status};
        target_.reset();
    }
    void issue(const ToolRowPortAccess& p,Library::Operation operation,std::uint64_t address,std::uint64_t bytes) {
        if(!token_) {
            std::array<std::uint64_t,Library::kRequestWords> words{std::uint64_t(operation),settings_.card,settings_.process,address};
            if(operation==Library::Operation::Card) {
                words[4]=settings_.ram_quota;
                std::copy(settings_.gpu_quota.begin(),settings_.gpu_quota.end(),words.begin()+5);
                if(settings_.program){words[8]=Library::kCardProgramQuota;words[9]=settings_.program;words[10]=settings_.program_gpu_quota;}
            }
            if(operation==Library::Operation::Allocate)words[4]=bytes;
            const std::uint64_t shape[]{sizeof(words)+(operation==Library::Operation::Write?bytes:0)};
            token_=nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
            if(!token_ || nodus_tensor_write(token_,0,words.data(),sizeof(words))!=sizeof(words)) {
                if(token_)nodus_tensor_destroy(token_);token_=0;
                reject(ArchiveReplayStatus::library_rejected,std::uint64_t(Library::Result::Quota));return;
            }
            // A first Write allocates its exact persistent extent. Explicit
            // zeros are needed only for the owned result mailbox; every
            // geometry/input byte the renderer will use is written by replay.
            if(address==settings_.base+result_slot && bytes) {
                const PanoramaVariantFrame empty{};
                if(nodus_tensor_write(token_,sizeof(words),&empty,sizeof(empty))!=sizeof(empty)) {
                    reject(ArchiveReplayStatus::library_rejected);return;
                }
            }
        }
        if(p.publish(p.host,1,&token_,sizeof(token_))) {
            token_=0;awaiting_allocation_=true;waiting_address_=address;waiting_operation_=operation;
        }
    }
    ArchiveWorkspaceSettings settings_;
    Extents allocated_{},required_{};
    std::optional<ArchiveRefinementSource> target_;
    std::optional<ArchiveReplayReceipt> rejected_;
    ArchivedRenderPackageIdentity package_{};
    RecordedGeometryReference applied_{};
    std::size_t slot_{};
    std::uint64_t token_{},waiting_address_{};
    Library::Operation waiting_operation_{};
    bool card_ready_{},awaiting_allocation_{},awaiting_terminal_{},awaiting_variant_{};
};
}
ITool* make_archive_workspace(){return new ArchiveWorkspace;}
}
HOUSE_ROW_PLUGIN(studio::machines::make_archive_workspace())
