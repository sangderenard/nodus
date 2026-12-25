#include "luminaire_io.h"
#include "heavens_ephemeris.h"
#include "heavens_atmosphere.h"
#include "heavens_clouds.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "tool_api.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace studio::machines {
namespace {
double& field(const ToolTableObject& table,const std::string& name) {
    std::uint64_t n{};
    const char* kind{};
    auto* p=table.field(table.host,name.c_str(),&n,&kind);
    if (!p || n!=1 || !kind || std::string_view(kind)!="float64")
        throw std::runtime_error("Missing luminaire field "+name);
    return *static_cast<double*>(p);
}

class LuminaireIO final : public ITool {
public:
    explicit LuminaireIO(bool input):input_(input) {}
    const char* id_cstr() const noexcept override {return input_?"luminaire_in":"luminaire_out";}
    const char* name_cstr() const noexcept override {return input_?"Luminaire inputs":"Emitter reading";}
    bool serialize(OutputArchive& out) const override {return settings_.serialize(out);}
    bool deserialize(InputArchive& in) override {return settings_.deserialize(in);}
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override {return input_?5:1;}
    ToolRowPort row_port(int32_t i) const override {
        if (!input_) return {ToolPortKind::Return,1.f,.5f,"emitter reading",8};
        switch(i) {
        case 0: return {ToolPortKind::Argument,0.f,.1f,"supply volts",sizeof(double)};
        case 1: return {ToolPortKind::Argument,0.f,.3f,"sky state",sizeof(SkyState)};
        case 2: return {ToolPortKind::Argument,0.f,.5f,"sky texture",sizeof(SkyTexture)};
        case 3: return {ToolPortKind::Argument,0.f,.7f,"cloud texture",sizeof(CloudTexture)};
        default: return {ToolPortKind::Argument,0.f,.9f,"local illuminance",sizeof(double)};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if (!context.object || !context.row_ports) return;
        const auto& table=*context.object;
        const auto& port=*context.row_ports;
        if (input_) {
            if (!initialized_) {
                for (const auto& [name,value]:settings_.parameters)
                    field(table,name=="dt"?"lamp_dt":name)=value;
                initialized_=true;
            }
            read(port,0,volts_);
            read(port,1,sky_);
            read(port,2,texture_);
            read(port,3,clouds_);
            read(port,4,measured_lux_);
            elapsed_+=std::max(0.,field(table,"dt"));
            field(table,"luminaire_due")=0.;
            if (elapsed_<1. || sky_.revision==0. || texture_.revision==0.) return;
            field(table,"lamp_dt")=elapsed_;
            elapsed_=0.;
            field(table,"supply_v")=volts_;
            // The sensor is upward-facing and cosine-weighted. The atmosphere
            // and clouds supply the already integrated hemispheric irradiance.
            // Daylight and moonlight use separate photometric reference scales.
            const bool day=sky_.sun[1]>0.;
            const double scale=day?100000.:.25;
            const double diffuse=.2126*texture_.irradiance_up[0]+.7152*texture_.irradiance_up[1]+.0722*texture_.irradiance_up[2];
            const double direct=(.2126*sky_.light_color[0]+.7152*sky_.light_color[1]+.0722*sky_.light_color[2])*
                (std::max(0.,day?sky_.sun[1]:sky_.moon[1])*(1.-sky_.cloud_cover)+(day?clouds_.sun_scattered:0.));
            const double sky_lux=scale*std::max(0.,diffuse*clouds_.sky_through+direct);
            field(table,"local_illuminance_lux")=measured_lux_>=0.?measured_lux_:sky_lux;
            field(table,"luminaire_due")=1.;
        } else {
            const double gain=field(table,"light_relative");
            if (gain==sent_ || !std::isfinite(gain) || gain<0. || !port.can_publish(port.host,0,1)) return;
            std::ostringstream line;
            line<<std::quoted(settings_.group)<<' '<<std::quoted(settings_.profile)<<' '<<std::setprecision(17)<<gain<<'\n';
            const auto text=line.str();
            const std::uint64_t shape[]{text.size()};
            const auto tensor=nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
            if (tensor && nodus_tensor_write(tensor,0,text.data(),text.size())==std::int64_t(text.size()) &&
                port.publish(port.host,0,&tensor,sizeof(tensor))) sent_=gain;
            else if (tensor) nodus_tensor_destroy(tensor);
        }
    }
private:
    template<class T> static void read(const ToolRowPortAccess& port,int pin,T& held) {
        T value{};
        std::size_t bytes{};
        while (port.consume(port.host,pin,&value,sizeof(value),&bytes))
            if (bytes==sizeof(value)) held=value;
    }
    LuminaireSettings settings_;
    bool input_{},initialized_{};
    double elapsed_{},volts_{},measured_lux_{-1.},sent_{-1.};
    SkyState sky_{};
    SkyTexture texture_{};
    CloudTexture clouds_{};
};
}
ITool* make_luminaire_in(){return new LuminaireIO(true);}
ITool* make_luminaire_out(){return new LuminaireIO(false);}
}
