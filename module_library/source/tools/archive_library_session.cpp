// The graph-owned form of the existing native KernelLibrarySession. This
// is the library board itself, with its normal request/settlement ports.
// Its two registered archive rows share that actual library for their
// lifetime, using the existing native volunteer runner and result FIFO.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#ifdef _MSC_VER
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "ws2_32.lib")
#endif
#endif
#include "house/archive_library_session.h"
#include "house/archive_gl_replay_job.h"
#include "house/browser_phong_preview_host.h"
#include "house/browser_phong_preview_source.h"

// Compose the actual library implementation and its bound native renderer
// into this catalogue row. No second state library is created.
#pragma push_macro("NODUS_PLUGIN_FACTORY_NAME")
#pragma push_macro("NODUS_PLUGIN_DESTROY_NAME")
#pragma push_macro("NODUS_PLUGIN_SOURCE_NAME")
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME archive_session_library_create
#define NODUS_PLUGIN_DESTROY_NAME archive_session_library_destroy
#define NODUS_PLUGIN_SOURCE_NAME archive_session_library_source
#include "tensor_state_library.cpp"
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME archive_session_dispatch_create
#define NODUS_PLUGIN_DESTROY_NAME archive_session_dispatch_destroy
#define NODUS_PLUGIN_SOURCE_NAME archive_session_dispatch_source
#include "archive_gl_replay_dispatch.cpp"
#pragma pop_macro("NODUS_PLUGIN_SOURCE_NAME")
#pragma pop_macro("NODUS_PLUGIN_DESTROY_NAME")
#pragma pop_macro("NODUS_PLUGIN_FACTORY_NAME")

#define STUDIO_ARCHIVE_PHONG_BOUND
#include "house/phong_raster.cpp"
#undef STUDIO_ARCHIVE_PHONG_BOUND

namespace studio::machines {
namespace {
class ArchiveLibrarySession final : public ITool {
public:
    const char* id_cstr() const noexcept override{return "archive_library_session";}
    const char* name_cstr() const noexcept override{return "Tensor state library with archive volunteers";}
    void initialize(const ToolInitContext&) override{}
    void shutdown() override{session_.reset();}
    void tick(double dt,HostAPI& host) override{if(session_)session_->library_row().tick(dt,host);}
    void render(RenderContext& render) override{if(session_)session_->library_row().render(render);}
    int32_t port_count() const override{return session_?session_->library_row().port_count():3;}
    ToolPortSpec port_spec(int32_t index) const override{return session_?session_->library_row().port_spec(index):ToolPortSpec{};}
    int32_t row_port_count() const override{return session_?session_->library_row().row_port_count():0;}
    ToolRowPort row_port(int32_t pin) const override{return session_?session_->library_row().row_port(pin):ToolRowPort{};}
    ToolTensorRole tensor_role() const override{return session_?session_->library_row().tensor_role():ITool::tensor_role();}
    void execute_stack(ToolStackContext& context) override {
        if(session_)session_->library_row().execute_stack(context);
        else context.succeeded=false;
    }
    bool serialize(OutputArchive& out) const override{return settings_.serialize(out);}
    bool deserialize(InputArchive& in) override {
        ArchiveLibrarySessionSettings settings;
        if(!settings.deserialize(in))return false;
        // Restoration can present the same row state more than once. The
        // same placed configuration is already the actual owner; keep it.
        if(session_) {
            MemoryOutputArchive a,b;
            return settings.serialize(a) && settings_.serialize(b) && a.bytes==b.bytes;
        }
        auto& registry=tool_registry_global();
        auto library=ToolRegistry::Factory::result_type(
            new nodus::gpu::TensorStateLibraryTool,[](ITool* row){delete row;});
        auto session=std::make_unique<nodus::gpu::KernelLibrarySession>(registry,std::move(library),settings.library_settings);
        if(!*session)return false;
        ArchiveGlReplayJobConfig job{};
        job.id=settings.job;job.card=settings.workspace.card;job.target=settings.target;job.program=settings.program;
        job.limits=settings.limits;job.policy=settings.policy;job.variant_result=settings.workspace.variant_result();
        const auto archive=std::filesystem::u8path(settings.workspace.archive);
        job.renderer=[archive](const gp_gl_compute_context& context,const nodus::gpu::OpenGLDeviceIdentity& identity) {
            return make_archive_phong_renderer(archive,context,identity);
        };
        // Register its job beside the normal catalogue work row: the library
        // still selects the program/target from the saved placement.
        if(!session->register_bound_row(job.id,"Assigned archive GL replay",
               [job](nodus::gpu::TensorStateLibraryTool& actual) {
                   return ToolRegistry::Factory::result_type(new ArchiveGlReplayJob(actual,job),[](ITool* row){delete row;});
               }) ||
           !register_bound_archive_dispatch(*session,settings.dispatch,settings.workspace.card,job.variant_result))
            return false;
        if(settings.browser && (!session->register_bound_row(settings.job+".browser","Browser Studio preview volunteer",
            [config=*settings.browser](nodus::gpu::TensorStateLibraryTool& actual) {
                return ToolRegistry::Factory::result_type(new BrowserPreviewHost(actual,config),[](ITool* row){delete row;});
            }) || !session->register_bound_row(settings.job+".browser.source","Browser Studio preview source",
            [config=*settings.browser](nodus::gpu::TensorStateLibraryTool& actual) {
                return ToolRegistry::Factory::result_type(new BrowserPreviewSource(actual,config),[](ITool* row){delete row;});
            })))return false;
        settings_=std::move(settings);
        session_=std::move(session);
        return true;
    }
private:
    ArchiveLibrarySessionSettings settings_;
    std::unique_ptr<nodus::gpu::KernelLibrarySession> session_;
};
}
}
HOUSE_ROW_PLUGIN(new studio::machines::ArchiveLibrarySession)
