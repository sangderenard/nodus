#include "house/archive_job_binding.h"
#include "house/browser_phong_preview_settings.h"
#include "house/playback_signals.h"
#include "tool_registry.h"

namespace studio::machines {
namespace {
class BrowserPreviewSourceAdapter final : public ITool {
public:
    ~BrowserPreviewSourceAdapter() override{shutdown();}
    const char* id_cstr() const noexcept override{return "browser_phong_preview_source";}
    const char* name_cstr() const noexcept override{return "Browser Studio preview source";}
    void initialize(const ToolInitContext&) override{}
    void shutdown() override{if(row_){row_->shutdown();row_.reset();}}
    void tick(double,HostAPI&) override{}
    void render(RenderContext&) override{}
    bool serialize(OutputArchive& out) const override{return settings_.serialize(out);}
    bool deserialize(InputArchive& in) override{return !row_&&settings_.deserialize(in);}
    int32_t row_port_count() const override{return 5;}
    ToolRowPort row_port(int32_t pin) const override {
        if(pin==0)return {ToolPortKind::Argument,0.f,.2f,"qualified browser",sizeof(BrowserPreviewJoin)};
        if(pin==1)return {ToolPortKind::Return,1.f,.2f,"preview library order",8};
        if(pin==2)return {ToolPortKind::Argument,0.f,.8f,"preview settled",32};
        if(pin==3)return {ToolPortKind::Return,1.f,.8f,"browser preview frame",8};
        if(pin==4)return {ToolPortKind::Argument,0.f,.95f,"accepted browser view",sizeof(PlaybackPresented)};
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
HOUSE_ROW_PLUGIN(new studio::machines::BrowserPreviewSourceAdapter)
