#include "house/projectile_classification.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>

namespace studio::machines {
namespace {
class ProjectileClassification final : public ITool {
public:
    enum Pin {impact_in,classification_out,first_input,first_output=first_input+19,pins=first_output+11};
    ~ProjectileClassification() override {clear();}
    const char* id_cstr() const noexcept override{return "projectile_classification";}
    const char* name_cstr() const noexcept override{return "Terminal classification columns";}
    bool serialize(OutputArchive& out) const override {house::Writer w{out};return house::open_settings(w,house::magic("HPCL"),1);}
    bool deserialize(InputArchive& in) override {house::Reader r{in};if(!house::open_settings(r,house::magic("HPCL"),1))return false;clear();return true;}
    void initialize(const ToolInitContext&) override{}
    void shutdown() override{clear();}
    void tick(double,HostAPI&) override{}
    void render(RenderContext&) override{}
    int32_t row_port_count() const override{return pins;}
    ToolRowPort row_port(int32_t pin) const override {
        if(pin==impact_in)return {ToolPortKind::Argument,0.f,.02f,"impact candidates",sizeof(ImpactResponse)};
        if(pin==classification_out)return {ToolPortKind::Return,1.f,.02f,"classified impact",sizeof(ClassifiedProjectileImpact)};
        if(pin>=first_input&&pin<first_output)
            return {ToolPortKind::Return,1.f,float(pin-first_input+1)/20.f,ProjectileClassificationColumns::inputs[pin-first_input],8};
        if(pin>=first_output&&pin<pins)
            return {ToolPortKind::Argument,0.f,float(pin-first_output+1)/12.f,ProjectileClassificationColumns::outputs[pin-first_output],8};
        return {};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if(!context.row_ports)return;
        const auto& ports=*context.row_ports;
        if(!result_) {
            ImpactResponse response{};std::size_t bytes{};
            if(!ports.consume(ports.host,impact_in,&response,sizeof(response),&bytes))return;
            if(bytes!=sizeof(response)){context.succeeded=false;return;}
            result_.emplace();result_->impact=response;
            const auto& r=response.request;const auto& v=response.values;
            input_={r.incidence_angle_deg,v.critical_angle_deg,v.normal_energy_j,v.work_required_j,
                v.energy_before_j,r.target_ductility,v.effective_thickness_m,v.penetration_partial_depth_m,
                v.ricochet_energy_spent_j,v.ricochet_speed_after_m_s,v.ricochet_yaw_after_rad,
                v.ricochet_integrity_after,v.solid_energy_spent_j,v.fluid_energy_spent_j,
                v.penetration_speed_after_m_s,v.penetration_yaw_after_rad,v.penetration_tumble_after_rad_s,
                v.penetration_integrity_after,r.state.tumble_rad_s};
            if(!std::ranges::all_of(input_,[](double value){return std::isfinite(value);})){
                clear();context.succeeded=false;return;
            }
        }
        while(sent_<input_.size()) {
            const int pin=first_input+int(sent_);
            if(!ports.can_publish(ports.host,pin,1))return;
            if(!handle_) {
                handle_=nodus_tensor_create(NODUS_DTYPE_F64,0,nullptr);
                if(!handle_||nodus_tensor_write(handle_,0,&input_[sent_],sizeof(double))!=sizeof(double)) {
                    if(handle_)nodus_tensor_destroy(handle_);
                    handle_=0;
                    context.succeeded=false;return;
                }
            }
            if(!ports.publish(ports.host,pin,&handle_,sizeof(handle_)))return;
            handle_=0;++sent_;
        }
        while(received_<ProjectileClassificationColumns::outputs.size()) {
            std::uint64_t token{};std::size_t bytes{};
            if(!ports.consume(ports.host,first_output+int(received_),&token,sizeof(token),&bytes))return;
            NodusTensorDesc desc{};
            const bool flag=received_==1||received_==2||received_==10;
            const auto dtype=received_==0?NODUS_DTYPE_I64:flag?NODUS_DTYPE_BOOL:NODUS_DTYPE_F64;
            std::uint64_t value{};const auto size=flag?1u:8u;
            const bool valid=bytes==sizeof(token)&&token&&nodus_tensor_describe(token,&desc)==NODUS_OK&&
                desc.dtype==dtype&&desc.rank==0&&desc.total_bytes==size&&nodus_tensor_read(token,0,&value,size)==size;
            if(token)nodus_tensor_destroy(token);
            if(!valid||!accept(value)){clear();context.succeeded=false;return;}
            ++received_;
        }
        if(ports.can_publish(ports.host,classification_out,1)&&
            ports.publish(ports.host,classification_out,&*result_,sizeof(*result_)))clear();
    }
private:
    bool accept(std::uint64_t bits) {
        if(received_==0) {
            if(bits>4)return false;
            result_->mode=std::int64_t(bits);return true;
        }
        if(received_==1||received_==2||received_==10) {
            if(bits>1)return false;
            bool& flag=received_==1?result_->perforated:received_==2?result_->ricocheted:result_->disrupted;
            flag=bits!=0;return true;
        }
        double value{};std::memcpy(&value,&bits,sizeof(value));
        if(!std::isfinite(value))return false;
        double* fields[]{&result_->depth_m,&result_->energy_spent_j,&result_->fluid_energy_j,&result_->speed_m_s,
            &result_->yaw_rad,&result_->tumble_rad_s,&result_->integrity};
        *fields[received_-3]=value;return true;
    }
    void clear() {
        if(handle_)nodus_tensor_destroy(handle_);
        handle_=0;result_.reset();sent_=received_=0;
    }
    std::optional<ClassifiedProjectileImpact> result_;
    std::array<double,19> input_{};
    std::size_t sent_{},received_{};
    std::uint64_t handle_{};
};
}
ITool* make_projectile_classification(){return new ProjectileClassification();}
}
HOUSE_ROW_PLUGIN(studio::machines::make_projectile_classification())
