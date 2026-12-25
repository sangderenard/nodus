#include "house/archive_gl_replay_dispatch.h"
#include "tensor_state_library_tool.h"
#include "tool_registry.h"

namespace studio::machines {
namespace {
using Library=nodus::gpu::TensorStateLibraryTool;
class ArchiveGlReplayDispatch final : public ITool {
public:
    explicit ArchiveGlReplayDispatch(ArchiveVariantTake take={}):take_(std::move(take)){}
    ~ArchiveGlReplayDispatch() override {
        if(request_)nodus_tensor_destroy(request_);
        if(frame_)nodus_tensor_destroy(frame_->exposure.frame.pixels);
    }
    const char* id_cstr() const noexcept override{return "archive_gl_replay_dispatch";}
    const char* name_cstr() const noexcept override{return "Archive GL replay work";}
    void initialize(const ToolInitContext&) override{}
    void shutdown() override{if(bound_){bound_->shutdown();bound_.reset();}}
    void tick(double,HostAPI&) override{}
    void render(RenderContext&) override{}
    bool serialize(OutputArchive& out) const override {
        if(bound_)return bound_->serialize(out);
        auto settings=settings_;
        settings.first_generation=next_generation_;
        return settings.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        if(!settings_.deserialize(in))return false;
        next_generation_=settings_.first_generation;
        return true;
    }
    int32_t row_port_count() const override{return take_||!settings_.bound_id.empty()?5:4;}
    ToolRowPort row_port(int32_t pin) const override {
        switch(pin) {
        case 0:return {ToolPortKind::Argument,0.f,.3f,"accepted replay event",sizeof(std::uint64_t)};
        case 1:return {ToolPortKind::Return,1.f,.3f,"library work and inputs",sizeof(std::uint64_t)};
        case 2:return {ToolPortKind::Argument,0.f,.7f,"library settled",sizeof(Library::Settled)};
        case 3:return {ToolPortKind::Return,1.f,.7f,"assigned replay source",sizeof(ArchiveReplayTerminal)};
        case 4:if(take_||!settings_.bound_id.empty())return {ToolPortKind::Return,1.f,.9f,"archive panorama variant",sizeof(PanoramaVariantFrame)};return {};
        default:return {};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if(!take_ && !settings_.bound_id.empty()) {
            if(!bound_) {
                auto row=tool_registry_global().create(settings_.bound_id);
                if(!row){context.succeeded=false;return;}
                MemoryOutputArchive saved;
                if(!settings_.serialize(saved)){context.succeeded=false;return;}
                MemoryInputArchive in(saved.bytes);
                if(!row->deserialize(in)){context.succeeded=false;return;}
                row->initialize({});
                bound_=std::move(row);
            }
            bound_->execute_stack(context);
            return;
        }
        if(!context.row_ports)return;
        const auto& p=*context.row_ports;
        if(result_) {
            if(frame_) {
                if(!p.can_publish(p.host,4,1) || !p.publish(p.host,4,&*frame_,sizeof(*frame_)))return;
                frame_.reset();
            }
            if(p.can_publish(p.host,3,1) && p.publish(p.host,3,&*result_,sizeof(*result_)))result_.reset();
            return;
        }
        if(stage_==Stage::store_wait || stage_==Stage::work_wait) {
            Library::Settled settled{};
            std::size_t bytes{};
            while(p.consume(p.host,2,&settled,sizeof(settled),&bytes)) {
                if(bytes!=sizeof(settled) || settled[0]!=settings_.card || settled[1]!=settings_.address ||
                   settled[2]!=(stage_==Stage::work_wait?inflight_generation_:0))continue;
                if(settled[3]) {
                    if(!failure_)failure_=settled[3];
                    finish_event();
                } else if(stage_==Stage::store_wait)stage_=Stage::work;
                else {
                    if(take_ && terminal_ && terminal_->receipt.status==ArchiveReplayStatus::complete) {
                        frame_=take_(terminal_->receipt.order.target,inflight_generation_);
                        if(!frame_)failure_=Library::kTerminalWorkFailure;
                    }
                    finish_event();
                }
                break;
            }
            if(stage_==Stage::idle || stage_==Stage::store_wait || stage_==Stage::work_wait)return;
        }
        if(!p.can_publish(p.host,1,1))return;
        if(stage_==Stage::idle) {
            if(!p.connected || !p.connected(p.host,1) || !p.connected(p.host,3) ||
               !p.can_publish(p.host,3,1) || (take_ && (!p.connected(p.host,4) || !p.can_publish(p.host,4,1))))return;
            std::uint64_t token{};
            std::size_t bytes{};
            if(!p.consume(p.host,0,&token,sizeof(token),&bytes))return;
            if(bytes!=sizeof(token))throw std::runtime_error("Invalid archive GL event token");
            struct Owner {std::uint64_t token;~Owner(){if(token)nodus_tensor_destroy(token);}} owner{token};
            const auto header=archive_replay_event_header(token);
            if(!header || (header->kind==ArchiveReplayEventKind::receipt && header->version!=2))
                throw std::runtime_error("Archive GL work requires extent-bearing native events");
            const auto size=sizeof(*header)+header->bytes;
            if(size>event_.size() || size>settings_.capacity ||
               nodus_tensor_read(token,0,event_.data(),size)!=std::int64_t(size))
                throw std::runtime_error("Archive GL event exceeds its library input range");
            event_size_=size;
            terminal_.reset();
            if(header->kind==ArchiveReplayEventKind::receipt) {
                terminal_.emplace();
                std::memcpy(&*terminal_,event_.data()+sizeof(*header),sizeof(*terminal_));
                if(terminal_->receipt.order.card!=settings_.card)
                    throw std::runtime_error("Archive GL event belongs to another library card");
                if(failure_ && terminal_->receipt.status==ArchiveReplayStatus::complete) {
                    terminal_->receipt.status=ArchiveReplayStatus::gl_rejected;
                    terminal_->receipt.library_status=failure_;
                    std::memcpy(event_.data()+sizeof(*header),&*terminal_,sizeof(*terminal_));
                }
            } else {
                ArchiveReplayRegion region{};
                std::memcpy(&region,event_.data()+sizeof(*header),sizeof(region));
                if(region.card!=settings_.card)throw std::runtime_error("Archive GL region belongs to another library card");
                // A failed assigned copy can never become a successful source.
                // The terminal still visits the job to settle its actual stream.
                if(failure_) {finish_event();return;}
            }
            stage_=Stage::store;
        }
        if(stage_==Stage::store) {
            if(!request_)request_=store_packet();
            if(request_ && p.publish(p.host,1,&request_,sizeof(request_))) {request_=0;stage_=Stage::store_wait;}
        } else if(stage_==Stage::work) {
            if(!next_generation_ || next_generation_>settings_.last_generation) {
                failure_=std::uint64_t(Library::Result::Quota);
                finish_event();
                return;
            }
            if(!request_)request_=work_packet();
            if(request_ && p.publish(p.host,1,&request_,sizeof(request_))) {
                request_=0;inflight_generation_=next_generation_++;
                stage_=Stage::work_wait;
            }
        }
    }
private:
    enum class Stage {idle,store,store_wait,work,work_wait};
    std::uint64_t store_packet() const {
        const std::array<std::uint64_t,Library::kRequestWords> words{
            std::uint64_t(Library::Operation::WriteRegion),settings_.card,settings_.process,settings_.address};
        const std::uint64_t shape[]{sizeof(words)+event_size_};
        const auto token=nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
        if(!token)return 0;
        if(nodus_tensor_write(token,0,words.data(),sizeof(words))!=sizeof(words) ||
           nodus_tensor_write(token,sizeof(words),event_.data(),event_size_)!=std::int64_t(event_size_)) {
            nodus_tensor_destroy(token);return 0;
        }
        return token;
    }
    std::uint64_t work_packet() const {
        const std::array<std::uint64_t,7> words{settings_.card,settings_.address,1,next_generation_,0,0,settings_.program};
        const std::uint64_t shape[]{words.size()};
        const auto token=nodus_tensor_create(NODUS_DTYPE_U64,1,shape);
        if(!token)return 0;
        if(nodus_tensor_write(token,0,words.data(),sizeof(words))!=sizeof(words)) {
            nodus_tensor_destroy(token);return 0;
        }
        return token;
    }
    void finish_event() {
        if(terminal_) {
            if(failure_ && terminal_->receipt.status==ArchiveReplayStatus::complete) {
                terminal_->receipt.status=ArchiveReplayStatus::gl_rejected;
                terminal_->receipt.library_status=failure_;
            }
            result_=*terminal_;
            terminal_.reset();
            failure_=0;
        }
        event_size_=0;
        stage_=Stage::idle;
    }
    ArchiveGlReplayDispatchSettings settings_;
    ArchiveVariantTake take_;
    ToolRegistry::Factory::result_type bound_;
    std::optional<PanoramaVariantFrame> frame_;
    Stage stage_{Stage::idle};
    std::uint64_t request_{},next_generation_{},inflight_generation_{},failure_{};
    std::array<std::uint8_t,sizeof(ArchiveReplayEventHeader)+sizeof(ArchiveReplayTerminal)> event_{};
    std::size_t event_size_{};
    std::optional<ArchiveReplayTerminal> terminal_,result_;
};
}
ITool* make_archive_gl_replay_dispatch(){return new ArchiveGlReplayDispatch;}
ITool* make_archive_gl_replay_dispatch(ArchiveVariantTake take){return new ArchiveGlReplayDispatch(std::move(take));}
}
HOUSE_ROW_PLUGIN(studio::machines::make_archive_gl_replay_dispatch())