#pragma once
// Native session-owned job; no row ports, so the existing volunteer work row
// keeps context creation, accepted patches, and cleanup on one runner lane.
#include "archive_gl_replay_owner.h"
#include "kernel_library_session.h"
#if defined(_WIN32)
#include "opengl_wgl_context_owner.h"

namespace studio::machines {
struct ArchiveGlReplayJobConfig {
    std::string id;
    std::uint64_t card{},target{},program{};
    gp_mem_backend_opengl_limits limits{};
    nodus::gpu::ProtectedContextPolicy policy{nodus::gpu::ProtectedContextPolicy::RequireNvAffinity};
};

class ArchiveGlReplayJob final : public ITool {
public:
    ArchiveGlReplayJob(nodus::gpu::TensorStateLibraryTool& library,ArchiveGlReplayJobConfig config)
        :library_(library),config_(std::move(config)){}
    ~ArchiveGlReplayJob() override{shutdown();}
    const char* id_cstr() const noexcept override{return config_.id.c_str();}
    const char* name_cstr() const noexcept override{return "Assigned archive GL replay";}
    void initialize(const ToolInitContext&) override{}
    void shutdown() override {
        if(!context_)return;
        if(!context_->make_current()) {
            // Context-backed resources may only be released on their native
            // manager lane. Preserve their owner on a genuine cleanup failure.
            std::fputs("Assigned archive GL replay context cleanup failed\n",stderr);
            (void)owner_.release();
            (void)context_.release();
            return;
        }
        owner_.reset();
        context_->close();
        context_.reset();
        ready_.reset();
    }
    void tick(double,HostAPI&) override{}
    void render(RenderContext&) override{}
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=false;
        if(!context.stack.raw)return;
        nodus::tensors::AbstractTensorHandle token{};
        if(!raw_stack_pop_abstract_tensor(*context.stack.raw,token))return;
        std::array<std::uint64_t,7> ticket{};
        NodusTensorDesc desc{};
        if(nodus_tensor_describe(token.id,&desc)!=NODUS_OK || desc.dtype!=NODUS_DTYPE_U64 || desc.rank!=1 ||
           (desc.shape[0]!=4 && desc.shape[0]!=7) || nodus_tensor_read(token.id,0,ticket.data(),desc.shape[0]*sizeof(std::uint64_t))!=
                std::int64_t(desc.shape[0]*sizeof(std::uint64_t)))return;
        const auto start=std::chrono::steady_clock::now();
        std::uint64_t status{};
        try {
            if(ticket[0]!=config_.card || !ticket[1] || !ticket[2] || !ticket[3])
                throw std::runtime_error("Invalid archive GL work ticket");
            const auto identity=library_.device_identity(config_.target);
            if(!identity)throw std::runtime_error("Archive GL work target has no actual library adapter");
            if(desc.shape[0]==7) {
                nodus::gpu::OpenGLDeviceIdentity assigned{};
                std::memcpy(assigned.adapter.data(),&ticket[5],assigned.adapter.size());
                assigned.node_mask=std::uint32_t(ticket[6]);
                if(ticket[4]!=config_.target || ticket[6]>UINT32_MAX ||
                   assigned.adapter!=identity->adapter || assigned.node_mask!=identity->node_mask)
                    throw std::runtime_error("Archive GL work belongs to a different assigned target");
            }
            open(*identity);
            ArchiveReplayEventHeader header{};
            {
                const auto loan=library_.borrow_cpu_region(config_.card,ticket[1],0,sizeof(header),false,true,true);
                if(!loan)throw std::runtime_error("Archive GL work lacks the accepted host event");
                std::memcpy(&header,loan.data(),sizeof(header));
            }
            const auto bytes=sizeof(header)+std::uint64_t(header.bytes);
            if(!valid_archive_replay_event(header,bytes))throw std::runtime_error("Invalid archive GL library event");
            std::array<std::uint8_t,sizeof(ArchiveReplayEventHeader)+sizeof(ArchiveReplayTerminal)> event{};
            {
                const auto loan=library_.borrow_cpu_region(config_.card,ticket[1],0,std::size_t(bytes),false,true,true);
                if(!loan)throw std::runtime_error("Archive GL work event range is unavailable");
                std::memcpy(event.data(),loan.data(),std::size_t(bytes));
            }
            if(header.kind==ArchiveReplayEventKind::region)ready_.reset();
            if(auto completed=owner_->accept({event.data(),std::size_t(bytes)})) {
                if(completed->terminal.receipt.status!=ArchiveReplayStatus::complete || !completed->geometry)
                    throw std::runtime_error("Archive GL replay did not produce an exact resident source");
                ready_=std::move(completed);
            }
        } catch(const std::exception& error) {
            ready_.reset();
            status=nodus::gpu::TensorStateLibraryTool::kTerminalWorkFailure;
            std::fprintf(stderr,"[archive GL replay] %s\n",error.what());
        }
        if(context_)context_->release_current();
        const auto elapsed=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-start).count());
        const std::array<std::uint64_t,9> result{status,config_.target-1,ticket[2],elapsed,ticket[3],ticket[1],0,elapsed,status?0ull:1ull};
        const std::uint64_t shape[]{result.size()};
        const auto output=nodus_tensor_create(NODUS_DTYPE_U64,1,shape);
        if(!output)return;
        if(nodus_tensor_write(output,0,result.data(),sizeof(result))!=sizeof(result) ||
           !raw_stack_push_abstract_tensor(*context.stack.raw,{output})) {
            nodus_tensor_destroy(output);return;
        }
        context.succeeded=true;
    }
    // Native renderer continuation on this same manager lane only. Geometry
    // views never enter REST, shell, or a graph tensor.
    const std::optional<ArchiveGlReplayResult>& prepared_source() const{return ready_;}
private:
    void open(const nodus::gpu::OpenGLDeviceIdentity& identity) {
        if(!context_) {
            auto owner=std::make_unique<nodus::gpu::wgl::WglContextOwner>();
            std::string error;
            if(!owner->open(identity.adapter,config_.policy,error) || !owner->register_verified_context(identity,error))
                throw std::runtime_error(error);
            owner_=std::make_unique<ArchiveGlReplayOwner>(library_,config_.card,config_.target,owner->callbacks(),config_.limits);
            context_=std::move(owner);
        } else if(!context_->make_current())throw std::runtime_error("Assigned archive GL context could not become current");
    }
    nodus::gpu::TensorStateLibraryTool& library_;
    ArchiveGlReplayJobConfig config_;
    std::unique_ptr<nodus::gpu::wgl::WglContextOwner> context_;
    std::unique_ptr<ArchiveGlReplayOwner> owner_;
    std::optional<ArchiveGlReplayResult> ready_;
};

inline bool register_archive_gl_replay_job(nodus::gpu::KernelLibrarySession& session,ArchiveGlReplayJobConfig config) {
    if(!session || !config.card || !config.target || !config.program || !config.limits.max_buffer_bytes ||
       !config.limits.max_total_bytes || !config.limits.max_buffers ||
       !session.library().device_identity(config.target))return false;
    return session.register_bound_gpu_job(config.id,"Assigned archive GL replay",config.program,config.target,
        [config](nodus::gpu::TensorStateLibraryTool& library) {
            return ToolRegistry::Factory::result_type(new ArchiveGlReplayJob(library,config),
                [](ITool* row){delete row;});
        });
}
}
#endif