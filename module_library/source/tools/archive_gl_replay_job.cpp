#include "house/archive_job_binding.h"
#include "tool_registry.h"

namespace studio::machines {
namespace {
class ArchiveJobAdapter final : public ITool {
public:
    ~ArchiveJobAdapter() override{shutdown();}
    const char* id_cstr() const noexcept override{return "archive_gl_replay_job";}
    const char* name_cstr() const noexcept override{return "Assigned archive volunteer job";}
    void initialize(const ToolInitContext&) override{}
    void shutdown() override{if(job_){job_->shutdown();job_.reset();}}
    void tick(double,HostAPI&) override{}
    void render(RenderContext&) override{}
    bool serialize(OutputArchive& out) const override{return settings_.serialize(out);}
    bool deserialize(InputArchive& in) override{return !job_ && settings_.deserialize(in);}
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=false;
        if(!job_) {
            auto job=tool_registry_global().create(settings_.bound_id);
            if(!job || job->row_port_count()!=0)return;
            job->initialize({});
            job_=std::move(job);
        }
        job_->execute_stack(context);
    }
private:
    ArchiveJobBinding settings_;
    ToolRegistry::Factory::result_type job_;
};
}
}
HOUSE_ROW_PLUGIN(new studio::machines::ArchiveJobAdapter)
