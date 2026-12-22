#include "house/archive_job_binding.h"
#include "house/browser_phong_preview_settings.h"
#include "tool_registry.h"

namespace studio::machines {
namespace {
class BrowserPreviewHostAdapter final : public ITool {
public:
    ~BrowserPreviewHostAdapter() override{shutdown();}
    const char* id_cstr() const noexcept override{return "browser_phong_preview_host";}
    const char* name_cstr() const noexcept override{return "Browser Studio preview host";}
    void initialize(const ToolInitContext&) override{}
    void shutdown() override{if(row_){row_->shutdown();row_.reset();}}
    void tick(double,HostAPI&) override{}
    void render(RenderContext&) override{}
    bool serialize(OutputArchive& out) const override{return settings_.serialize(out);}
    bool deserialize(InputArchive& in) override{return !row_&&settings_.deserialize(in);}
    int32_t port_count() const override{return 2;}
    ToolPortSpec port_spec(int32_t pin) const override {
        if(pin==0)return {ToolPortKind::Argument,1};if(pin==1)return {ToolPortKind::Return,1};return {};
    }
    int32_t row_port_count() const override{return settings_.browser_live?4:3;}
    ToolRowPort row_port(int32_t pin) const override {
        if(pin==0)return {ToolPortKind::Argument,0.f,.2f,"browser join",settings_.browser_live?sizeof(BrowserLiveJoin):sizeof(BrowserPreviewJoin)};
        if(pin==1)return {ToolPortKind::Return,1.f,.2f,"browser grant",sizeof(BrowserPreviewGrant)};
        if(pin==2)return {ToolPortKind::Return,1.f,.8f,"qualified browser",settings_.browser_live?sizeof(BrowserLiveJoin):sizeof(BrowserPreviewJoin)};
        if(pin==3&&settings_.browser_live)return {ToolPortKind::Return,1.f,.9f,"live actor leave",sizeof(BrowserPreviewJoin)};
        return {};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if(!row_) {
            auto row=tool_registry_global().create(settings_.bound_id);
            if(!row || row->row_port_count()!=row_port_count())return;
            row->initialize({});row_=std::move(row);
        }
        row_->execute_stack(context);
    }
private:
    ArchiveJobBinding settings_;
    ToolRegistry::Factory::result_type row_;
};
}
}
HOUSE_ROW_PLUGIN(new studio::machines::BrowserPreviewHostAdapter)
