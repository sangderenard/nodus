#include "house/hal_model_service.h"
#include "house/hal_panel.h"
#include "exec_row.h"

#include <algorithm>
#include <cctype>
#include <deque>
#include <filesystem>
#include <stdexcept>
#include <string>

namespace studio::machines {
namespace fs=std::filesystem;
class HalModelService final : public ITool {
    HalModelSettings settings_;
    HalSupply supply_{};
    nodus::exec::Child child_;
    HalModelStatus status_{};
    std::deque<HalModelStatus> pending_{status_};
    std::string output_;
    bool started_{};

    void report(std::uint64_t ticket,HalModelState state,int code=0) {
        pending_.push_back({ticket,state,code});
    }
    void state(HalModelState next,int code=0) {
        status_.state=next;
        status_.exit_code=code;
        pending_.push_back(status_);
    }
    void unload() {
        if (started_ && status_.state!=HalModelState::unloading) {
            child_.kill();
            state(HalModelState::unloading);
        }
    }
    void load(const HalModelOrder& order) {
        const auto end=std::find(order.model.begin(),order.model.end(),'\0');
        if (end==order.model.end() || end==order.model.begin() || !supply_.powered || started_) {
            report(order.ticket,HalModelState::failed,-1);
            return;
        }
        const auto requested=fs::u8path(std::string(order.model.begin(),end));
        if (requested.has_root_name() || requested.has_root_directory()) {
            report(order.ticket,HalModelState::failed,-2);
            return;
        }
        std::error_code error;
        const auto root=fs::canonical(fs::u8path(settings_.model_directory),error);
        if (error) {report(order.ticket,HalModelState::failed,-2);return;}
        const auto path=fs::canonical(root/requested,error);
        const auto relative=path.lexically_relative(root);
        auto extension=path.extension().string();
        std::transform(extension.begin(),extension.end(),extension.begin(),
                       [](unsigned char c){return char(std::tolower(c));});
        if (error || relative.empty() || relative.is_absolute() || *relative.begin()==".." ||
            extension!=".gguf" || !fs::is_regular_file(path,error)) {
            report(order.ticket,HalModelState::failed,-2);
            return;
        }
        const auto alias=path.stem().string();
        nodus::exec::RowSettings row;
        row.program=settings_.python;
        row.arguments={settings_.runner,"serve","--account",settings_.account,
            "--llama-server",settings_.llama,"--model-file",path.string(),"--alias",alias,
            "--port",std::to_string(settings_.port),"--device",settings_.device,"--context",std::to_string(settings_.context),
            "--state-dir",settings_.state_directory,"--hermes-root",settings_.hermes_home,"--ready-on-stdout"};
        row.working_dir=settings_.state_directory;
        nodus::exec::Program program;
        std::string error_text;
        status_.ticket=order.ticket;
        // Reuse the declared row process boundary, including its requirement
        // for host-declared core/work roots. An explicit load is the only
        // operation that creates the service directory or starts a child.
        if (!nodus::exec::row_program(row,program,error_text)) {
            state(HalModelState::failed,-3);
            return;
        }
        fs::create_directories(fs::u8path(settings_.state_directory),error);
        if (error) {state(HalModelState::failed,-3);return;}
        output_.clear();
        started_=child_.start(program,error_text,false,16384);
        if (!started_) {state(HalModelState::failed,-3);return;}
        child_.finish_input();
        state(HalModelState::loading);
    }
    void publish(const ToolRowPortAccess& p) {
        while (!pending_.empty() && p.can_publish(p.host,2,1) &&
               p.publish(p.host,2,&pending_.front(),sizeof(HalModelStatus)))
            pending_.pop_front();
    }
    void poll() {
        if (!started_) return;
        child_.take(output_,4096);
        // The runner explicitly emits a complete readiness line; unrelated
        // stdout and partial lines cannot turn loading into ready.
        for (std::size_t end;(end=output_.find('\n'))!=std::string::npos;) {
            auto line=output_.substr(0,end);
            output_.erase(0,end+1);
            if (!line.empty() && line.back()=='\r') line.pop_back();
            if (status_.state==HalModelState::loading && line=="HAL_MODEL_READY")
                state(HalModelState::ready);
        }
        if (output_.size()>8192) {
            // Preserve the fact that a long line is not the readiness line.
            output_="..."+output_.substr(output_.size()-4096);
        }
        if (child_.finished() && child_.output_drained()) {
            const auto code=child_.exit_code();
            started_=false;
            state(status_.state==HalModelState::unloading?HalModelState::stopped:HalModelState::failed,code);
        }
    }
public:
    const char* id_cstr() const noexcept override {return "hal_model_service";}
    const char* name_cstr() const noexcept override {return "HAL model service";}
    bool serialize(OutputArchive& out) const override {return settings_.serialize(out);}
    bool deserialize(InputArchive& in) override {
        HalModelSettings settings;
        if (!settings.deserialize(in)) return false;
        child_.stop();
        started_=false;
        settings_=std::move(settings);
        supply_={};
        status_={};
        pending_={status_};
        output_.clear();
        return true;
    }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {child_.stop();started_=false;}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override {return 3;}
    ToolRowPort row_port(int32_t pin) const override {
        if (pin==0) return {ToolPortKind::Argument,0.f,.3f,"HAL supply",sizeof(HalSupply)};
        if (pin==1) return {ToolPortKind::Argument,0.f,.7f,"model order",sizeof(HalModelOrder)};
        return {ToolPortKind::Return,1.f,.5f,"model status",sizeof(HalModelStatus)};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded=true;
        if (!ctx.row_ports) return;
        const auto& p=*ctx.row_ports;
        std::size_t bytes{};
        for (HalSupply next{};p.consume(p.host,0,&next,sizeof(next),&bytes);) {
            if (bytes!=sizeof(next)) continue;
            supply_=next;
            if (!supply_.powered) unload();
        }
        publish(p);
        poll();
        publish(p);
        HalModelOrder order{};
        if (!pending_.empty() || !p.consume(p.host,1,&order,sizeof(order),&bytes) || bytes!=sizeof(order)) return;
        if (!order.ticket) report(order.ticket,HalModelState::failed,-1);
        else if (order.operation==HalModelOperation::load) {
            try { load(order); }
            catch (const fs::filesystem_error&) { report(order.ticket,HalModelState::failed,-2); }
            catch (const std::range_error&) { report(order.ticket,HalModelState::failed,-2); }
        }
        else if (order.operation==HalModelOperation::unload) {
            status_.ticket=order.ticket;
            if (started_ && status_.state==HalModelState::unloading)
                state(HalModelState::unloading);
            else if (started_) unload();
            else state(HalModelState::stopped);
        } else report(order.ticket,HalModelState::failed,-1);
        publish(p);
    }
};
ITool* make_hal_model_service() {return new HalModelService();}
}
HOUSE_ROW_PLUGIN(studio::machines::make_hal_model_service())
