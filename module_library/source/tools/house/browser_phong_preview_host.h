#pragma once
// The browser's optional preview worker is placed on the normal native
// volunteer cycle. It accepts the existing Link ticket and qualification
// instruction, then delegates exactly one assigned library loan at a time.
#include "browser_phong_preview.h"
#include "browser_phong_preview_settings.h"
#include "walk_signals.h"

namespace studio::machines {
class BrowserPreviewHost final : public ITool {
public:
    using Library=nodus::gpu::TensorStateLibraryTool;
    BrowserPreviewHost(Library& library,BrowserPreviewHostSettings settings):library_(library),settings_(std::move(settings)){}
    ~BrowserPreviewHost() override{shutdown();}
    const char* id_cstr() const noexcept override{return "studio.browser.preview.host";}
    const char* name_cstr() const noexcept override{return "Studio browser preview volunteer";}
    void initialize(const ToolInitContext&) override{}
    void shutdown() override {
        if(worker_)worker_->shutdown();
        worker_.reset();owner_.reset();bulk_.reset();router_.reset();control_.reset();link_.reset();listener_.reset();
    }
    void tick(double,HostAPI&) override{}
    void render(RenderContext&) override{}
    int32_t port_count() const override{return 2;}
    ToolPortSpec port_spec(int32_t pin) const override {
        if(pin==0)return {ToolPortKind::Argument,1};
        if(pin==1)return {ToolPortKind::Return,1};
        return {};
    }
    int32_t row_port_count() const override{return settings_.live_controls?4:3;}
    ToolRowPort row_port(int32_t pin) const override {
        if(pin==0)return {ToolPortKind::Argument,0.f,.2f,"browser join",settings_.live_controls?sizeof(BrowserLiveJoin):sizeof(BrowserPreviewJoin)};
        if(pin==1)return {ToolPortKind::Return,1.f,.2f,"browser grant",sizeof(BrowserPreviewGrant)};
        if(pin==3&&settings_.live_controls)return {ToolPortKind::Return,1.f,.9f,"live actor leave",sizeof(BrowserPreviewJoin)};
        if(pin==2)return {ToolPortKind::Return,1.f,.8f,"qualified browser",settings_.live_controls?sizeof(BrowserLiveJoin):sizeof(BrowserPreviewJoin)};
        return {};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if(!listener_ && !open()){if(context.row_ports)grant(*context.row_ports);return;}
        if(context.row_ports)grant(*context.row_ports);
        listener_->poll(std::uint64_t(std::time(nullptr)));
        while(auto incoming=listener_->take()) {
            if(!issued_ || incoming->id()!=issued_->id || incoming->account()!=issued_->join.join.account ||
               (link_ && (!link_->closed() || (worker_ && !worker_->idle()))))incoming->close(1008);
            else {connection_join_=issued_->join;issued_.reset();adopt(std::move(incoming));}
        }
        if(link_) {
            link_->poll();
            if(!worker_ && !link_->closed()) {
                nodus::link::ControlPacket packet;
                while(control_->take(nodus::link::ControlKind::Instruction,packet)) {
                    if(packet.length!=24 || nodus::link::get_le(packet.payload.data(),8)!=1 ||
                       nodus::link::get_le(packet.payload.data()+8,8)!=settings_.program ||
                       nodus::link::get_le(packet.payload.data()+16,8)!=0)continue;
                    owner_=std::make_unique<BrowserPhongPreviewOwner>(library_,settings_.card,settings_.program,connection_join_.join.request);
                    worker_=std::make_unique<nodus::link::LibraryVolunteerLane>(library_,*router_,*bulk_,link_->account(),settings_.target,settings_.program,
                        [this](const auto& slot){return owner_->prepare(slot);},[this](const auto& slot,const auto& result){return owner_->admit(slot,result);});
                    worker_->set_authorize([this](const auto& slot){return owner_->authorized(slot);});
                    if(!worker_->enroll()){worker_.reset();owner_.reset();link_->close(1008);}
                    else qualified_=connection_join_;
                    break;
                }
            }
            if(worker_)worker_->execute_stack(context);
            if(link_->closed() && connection_join_.mode!=BrowserLiveJoin::preview) {
                leave_=connection_join_.join;qualified_.reset();connection_join_.mode=BrowserLiveJoin::preview;
            }
            if(leave_&&context.row_ports&&context.row_ports->can_publish(context.row_ports->host,3,1)&&
               context.row_ports->publish(context.row_ports->host,3,&*leave_,sizeof(*leave_)))leave_.reset();
            if(qualified_ && context.row_ports && context.row_ports->can_publish(context.row_ports->host,2,1) &&
               context.row_ports->publish(context.row_ports->host,2,&*qualified_,settings_.live_controls?sizeof(BrowserLiveJoin):sizeof(BrowserPreviewJoin)))qualified_.reset();
        }
    }
private:
    bool open() {
        if(open_attempted_)return false;
        open_attempted_=true;
        if(!settings_.valid())return false;
        if(settings_.key_file.empty())nodus::link::random_bytes(key_.data(),key_.size());
        else {
            std::ifstream file(std::filesystem::u8path(settings_.key_file),std::ios::binary);
            if(!file.read(reinterpret_cast<char*>(key_.data()),key_.size()) || file.peek()!=std::char_traits<char>::eof()) {
                std::fprintf(stderr,"[browser preview] native Link key unavailable\n");return false;
            }
        }
        try {
            nodus::link::ListenerConfig config;config.port=settings_.port;config.prefix=settings_.prefix;config.key=key_;
            listener_=std::make_unique<nodus::link::LinkListener>(std::move(config));
        } catch(const std::exception& error) {std::fprintf(stderr,"[browser preview] Link listener: %s\n",error.what());return false;}
        return bool(listener_);
    }
    void grant(const ToolRowPortAccess& ports) {
        if(grant_) {
            if(ports.can_publish(ports.host,1,1) && ports.publish(ports.host,1,&*grant_,sizeof(*grant_)))grant_.reset();
            return;
        }
        if(!ports.can_publish(ports.host,1,1))return;
        BrowserLiveJoin request{};auto& join=request.join;std::size_t bytes{};
        const auto width=settings_.live_controls?sizeof(request):sizeof(join);
        if(!ports.consume(ports.host,0,&request,width,&bytes) || bytes!=width || request.mode>BrowserLiveJoin::live_from_presented || !join.request || !join.account)return;
        BrowserPreviewGrant answer{};answer.request=join.request;answer.account=join.account;answer.port=listener_?listener_->port():settings_.port;
        const auto now=std::uint64_t(std::time(nullptr));
        if(issued_ && now>issued_->expires)issued_.reset();
        if(listener_ && !issued_ && !leave_ && connection_join_.mode==BrowserLiveJoin::preview && (!link_ || (link_->closed() && (!worker_ || worker_->idle())))) {
            const auto id=nodus::link::new_link_id();
            using namespace nodus::link;
            answer.control=sign_ticket(make_ticket(Channel::Control,Role::Dialer,id,settings_.prefix,join.account,now,120),key_);
            answer.bulk=sign_ticket(make_ticket(Channel::Bulk,Role::Dialer,id,settings_.prefix,join.account,now,120),key_);
            answer.status=1;
            issued_=Issued{request,id,now+120};
        }
        if(!ports.publish(ports.host,1,&answer,sizeof(answer)))grant_=answer;
    }
    void adopt(std::unique_ptr<nodus::link::Link> peer) {
        if(worker_)worker_->shutdown();worker_.reset();owner_.reset();bulk_.reset();router_.reset();control_.reset();
        link_=std::move(peer);
        control_=std::make_unique<nodus::link::ControlMux>(*link_);
        router_=std::make_unique<nodus::link::ContractRouter>(*control_);
        bulk_=std::make_unique<nodus::link::BulkMux>(*link_);
    }
    Library& library_;
    BrowserPreviewHostSettings settings_;
    std::unique_ptr<nodus::link::LinkListener> listener_;
    std::unique_ptr<nodus::link::Link> link_;
    std::unique_ptr<nodus::link::ControlMux> control_;
    std::unique_ptr<nodus::link::ContractRouter> router_;
    std::unique_ptr<nodus::link::BulkMux> bulk_;
    std::unique_ptr<BrowserPhongPreviewOwner> owner_;
    std::unique_ptr<nodus::link::LibraryVolunteerLane> worker_;
    nodus::link::Key key_{};
    struct Issued {BrowserLiveJoin join;nodus::link::LinkId id;std::uint64_t expires;};
    std::optional<Issued> issued_;
    BrowserLiveJoin connection_join_{};
    std::optional<BrowserPreviewGrant> grant_;
    std::optional<BrowserLiveJoin> qualified_;
    std::optional<BrowserPreviewJoin> leave_;
    bool open_attempted_{};
};
} // namespace studio::machines
