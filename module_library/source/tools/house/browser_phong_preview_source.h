#pragma once
#include "browser_phong_preview.h"
#include "browser_phong_preview_settings.h"
#include <fstream>
#include <sstream>
#include <cmath>

namespace studio::machines {
// The authored first instance is the existing Studio shader qualification
// scene. This probe is a real packed mesh range from the installed package.
// It is independent of the live/full HDR camera and provides the initial
// measured remote worker receipt before further rendering is assigned.
struct BrowserPreviewBootstrap {
    BrowserPhongPreviewOrder draw{};
    std::array<std::vector<std::uint8_t>,7> resources{};
};
inline std::optional<BrowserPreviewBootstrap> browser_preview_bootstrap(const std::filesystem::path& package,
    std::uint64_t base,std::uint64_t result_address,std::uint64_t width=160,std::uint64_t height=160) {
    std::ifstream scene(package/"render-scene.sdl.txt");std::string line;
    while(std::getline(scene,line) && !line.starts_with("instance ")){}
    std::istringstream fields(line);std::string tag;std::uint64_t first{},vertices{};
    std::int32_t material{},pose{},opaque{},segment=-1,emitter=0;
    std::array<float,3> center{},translation{};std::array<float,9> basis{};
    if(!(fields>>tag>>first>>vertices>>material>>pose>>opaque) || tag!="instance" || !vertices || pose<0 ||
       vertices>std::uint64_t(32ull<<20)/24 || first>std::uint64_t(INT64_MAX)/24 || std::uint64_t(pose)>65535)return {};
    for(auto& v:center)if(!(fields>>v))return {};
    for(auto& v:translation)if(!(fields>>v))return {};
    for(auto& v:basis)if(!(fields>>v))return {};
    fields>>segment>>emitter;
    struct Instance {std::array<float,16> transform{};std::int32_t material{},pose{},segment{},emitter{};float gain{1};};
    static_assert(sizeof(Instance)==84);
    Instance instance;instance.material=material;instance.pose=pose;instance.segment=segment;instance.emitter=emitter;
    for(int column=0;column<3;++column)std::copy_n(basis.begin()+column*3,3,instance.transform.begin()+column*4);
    std::copy(translation.begin(),translation.end(),instance.transform.begin()+12);instance.transform[15]=1;
    std::vector<float> mesh(vertices*6);
    std::ifstream geometry(package/"geometry.f32",std::ios::binary);geometry.seekg(std::streamoff(first*24));
    if(!geometry.read(reinterpret_cast<char*>(mesh.data()),std::streamsize(mesh.size()*sizeof(float))))return {};
    const std::array<float,16> identity{1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    std::vector<std::array<float,16>> poses(std::size_t(pose)+1,identity);
    std::array<float,3> low{INFINITY,INFINITY,INFINITY},high{-INFINITY,-INFINITY,-INFINITY};
    for(std::size_t v=0;v<mesh.size();v+=6)for(std::size_t i=0;i<3;++i) {
        const auto& m=instance.transform;const float point=m[i]*mesh[v]+m[i+4]*mesh[v+1]+m[i+8]*mesh[v+2]+m[i+12];
        low[i]=std::min(low[i],point);high[i]=std::max(high[i],point);
    }
    const auto scale=1.6f/std::max({high[0]-low[0],high[1]-low[1],high[2]-low[2]});
    if(!std::isfinite(scale))return {};
    const std::array<float,16> mvp{scale,0,0,0,0,scale,0,0,0,0,scale,0,
        -(low[0]+high[0])*.5f*scale,-(low[1]+high[1])*.5f*scale,-(low[2]+high[2])*.5f*scale,1};
    BrowserPreviewBootstrap source;
    auto& draw=source.draw;draw.base=base;draw.first=first;draw.vertices=vertices;draw.instances=1;draw.poses=poses.size();
    draw.width=width;draw.height=height;draw.writes=127;draw.model_view=identity;draw.model_view_projection=mvp;
    draw.result={result_address,0,width*height*4};
    const auto copy=[&](std::size_t slot,const void* data,std::size_t bytes) {
        const auto* start=static_cast<const std::uint8_t*>(data);
        source.resources[slot].assign(start,start+bytes);draw.resources[slot]={base+slot,0,bytes};
    };
    copy(0,mesh.data(),mesh.size()*sizeof(float));copy(1,&instance,sizeof(instance));copy(2,poses.data(),poses.size()*sizeof(poses[0]));
    constexpr const char* tables[]{"pbr.f32","phong.f32","enamel.f32","texstack.f32"};
    std::uint64_t bytes=draw.result.capacity+sizeof(draw)+source.resources[0].size()+source.resources[1].size()+source.resources[2].size();
    for(std::size_t i=0;i<4;++i) {
        std::ifstream file(package/tables[i],std::ios::binary);
        std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(file)),{});
        if(data.empty() || data.size()>(32ull<<20) || bytes>32ull*1024*1024-data.size())return {};
        bytes+=data.size();copy(i+3,data.data(),data.size());
    }
    return source;
}

class BrowserPreviewSource final : public ITool {
public:
    using Library=nodus::gpu::TensorStateLibraryTool;
    BrowserPreviewSource(Library& library,BrowserPreviewHostSettings config):library_(library),config_(std::move(config)){}
    ~BrowserPreviewSource() override{if(token_)nodus_tensor_destroy(token_);if(frame_)nodus_tensor_destroy(frame_);}
    const char* id_cstr() const noexcept override{return "studio.browser.preview.source";}
    const char* name_cstr() const noexcept override{return "Studio preview qualification source";}
    void initialize(const ToolInitContext&) override{}
    void shutdown() override{}
    void tick(double,HostAPI&) override{}
    void render(RenderContext&) override{}
    int32_t row_port_count() const override{return 4;}
    ToolRowPort row_port(int32_t pin) const override {
        if(pin==0)return {ToolPortKind::Argument,0.f,.2f,"qualified browser",sizeof(BrowserPreviewJoin)};
        if(pin==1)return {ToolPortKind::Return,1.f,.2f,"preview library order",8};
        if(pin==2)return {ToolPortKind::Argument,0.f,.8f,"preview settled",sizeof(Library::Settled)};
        if(pin==3)return {ToolPortKind::Return,1.f,.8f,"browser preview frame",8};
        return {};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;if(!context.row_ports)return;const auto& ports=*context.row_ports;
        if(frame_) {
            if(ports.can_publish(ports.host,3,1)&&ports.publish(ports.host,3,&frame_,sizeof(frame_))) {
                frame_=0;if(second_){active_=false;return;}second_=true;draw_.writes=0;stage_=Stage::order;
            }
            return;
        }
        if(waiting_) {
            Library::Settled settled{};std::size_t bytes{};
            while(ports.consume(ports.host,2,&settled,sizeof(settled),&bytes)) {
                if(bytes!=sizeof(settled)||settled[0]!=config_.card || settled[1]!=waiting_address_ || settled[2]!=waiting_generation_)continue;
                waiting_=false;
                if(settled[3]) {std::fprintf(stderr,"[browser preview] library rejected qualification work %llu\n",static_cast<unsigned long long>(settled[3]));active_=false;return;}
                if(stage_==Stage::card){card_ready_=true;stage_=Stage::inputs;}
                else if(stage_==Stage::inputs){++written_;if(written_==7){source_.reset();stage_=Stage::result;}}
                else if(stage_==Stage::result){result_ready_=true;stage_=Stage::order;}
                else if(stage_==Stage::order)stage_=Stage::work;
                else {take_frame();return;}
                break;
            }
            if(waiting_)return;
        }
        if(!active_) {
            BrowserPreviewJoin join{};std::size_t bytes{};
            if(!ports.consume(ports.host,0,&join,sizeof(join),&bytes) || bytes!=sizeof(join) || !join.request || !join.account)return;
            if(written_<7) {
                source_=browser_preview_bootstrap(std::filesystem::u8path(config_.package),base_,result_address_);
                if(!source_) {std::fprintf(stderr,"[browser preview] authored qualification range unavailable\n");return;}
                draw_=source_->draw;
            }
            draw_.writes=127;second_=false;active_=true;
            stage_=!card_ready_?Stage::card:written_<7?Stage::inputs:!result_ready_?Stage::result:Stage::order;
        }
        if(!ports.can_publish(ports.host,1,1))return;
        if(!token_) {
            if(stage_==Stage::card)make_request(Library::Operation::Card,0,nullptr,0,32ull<<20);
            else if(stage_==Stage::inputs){const auto& bytes=source_->resources[written_];make_request(Library::Operation::Write,base_+written_,bytes.data(),bytes.size());}
            else if(stage_==Stage::result)make_request(Library::Operation::Allocate,result_address_,nullptr,0,draw_.result.capacity);
            else if(stage_==Stage::order)make_request(Library::Operation::Write,order_address_,&draw_,sizeof(draw_));
            else {
                waiting_address_=order_address_;waiting_generation_=++generation_;
                const std::array<std::uint64_t,7> request{config_.card,order_address_,1,generation_,0,0,config_.program};
                const std::uint64_t shape[]{request.size()};token_=nodus_tensor_create(NODUS_DTYPE_U64,1,shape);
                if(token_&&nodus_tensor_write(token_,0,request.data(),sizeof(request))!=sizeof(request)){nodus_tensor_destroy(token_);token_=0;}
            }
        }
        if(token_&&ports.publish(ports.host,1,&token_,sizeof(token_))){token_=0;waiting_=true;}
    }
private:
    enum class Stage{card,inputs,result,order,work};
    void make_request(Library::Operation operation,std::uint64_t address,const void* value,std::size_t bytes,std::uint64_t quota=0) {
        const std::array<std::uint64_t,Library::kRequestWords> header{std::uint64_t(operation),config_.card,1,address,quota};
        const std::uint64_t shape[]{sizeof(header)+bytes};token_=nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
        if(token_ && (nodus_tensor_write(token_,0,header.data(),sizeof(header))!=sizeof(header) ||
           (bytes&&nodus_tensor_write(token_,sizeof(header),value,bytes)!=std::int64_t(bytes)))){nodus_tensor_destroy(token_);token_=0;}
        waiting_address_=address;waiting_generation_=0;
    }
    void take_frame() {
        const auto loan=library_.borrow_cpu_region(config_.card,result_address_,0,std::size_t(draw_.result.capacity),false,true,true);
        const std::uint64_t shape[]{draw_.height,draw_.width,4};
        if(loan)frame_=nodus_tensor_create(NODUS_DTYPE_U8,3,shape);
        if(!frame_ || nodus_tensor_write(frame_,0,loan.data(),loan.bytes())!=std::int64_t(loan.bytes())) {
            if(frame_)nodus_tensor_destroy(frame_);frame_=0;active_=false;
        }
    }
    static constexpr std::uint64_t base_=6000,order_address_=6010,result_address_=6011;
    Library& library_;BrowserPreviewHostSettings config_;
    BrowserPhongPreviewOrder draw_{};std::optional<BrowserPreviewBootstrap> source_;
    std::uint64_t token_{},frame_{},waiting_address_{},waiting_generation_{},generation_{1ull<<55};
    std::size_t written_{};Stage stage_{Stage::card};
    bool card_ready_{},result_ready_{},active_{},waiting_{},second_{};
};
}
