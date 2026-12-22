#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house/projectile_classification.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "house_row_test_ports.h"
#include <memory>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

using namespace studio::machines;

int main(int argc,char** argv) {
    assert(argc==2);
#ifdef _WIN32
    auto library=LoadLibraryA(argv[1]);assert(library);
    auto kernel=reinterpret_cast<void(*)(void**,std::int32_t*)>(GetProcAddress(library,"impact_classification_columns"));
#else
    auto library=dlopen(argv[1],RTLD_NOW);assert(library);
    auto kernel=reinterpret_cast<void(*)(void**,std::int32_t*)>(dlsym(library,"impact_classification_columns"));
#endif
    assert(kernel);
    auto row=std::unique_ptr<ITool>(make_projectile_classification());
    using house_test::Ports;
    Ports ports;
    for(int i=2;i<21;++i)ports.available[i]=true;
    ImpactResponse response{};
    response.request.state.shot=4;response.request.state.ticket=5;
    response.request.target_ductility=.2;
    response.request.state.tumble_rad_s=3.;
    auto& v=response.values;
    v.critical_angle_deg=60.;v.work_required_j=10.;v.effective_thickness_m=.01;
    v.energy_before_j=20.;v.normal_energy_j=15.;v.penetration_partial_depth_m=.005;
    v.penetration_speed_after_m_s=100.;v.penetration_yaw_after_rad=.1;v.penetration_tumble_after_rad_s=4.;
    v.penetration_integrity_after=.9;v.solid_energy_spent_j=10.;v.fluid_energy_spent_j=2.;
    v.ricochet_energy_spent_j=1.;v.ricochet_speed_after_m_s=110.;v.ricochet_yaw_after_rad=.2;v.ricochet_integrity_after=.8;
    for(int mode=0;mode<2;++mode) {
        response.request.incidence_angle_deg=mode?70.:20.;
        v.normal_energy_j=mode?5.:15.;
        ports.available[20]=false;
        ports.send(0,response);ports.run(*row);assert(ports.outputs[20].empty());
        ports.available[20]=true;ports.run(*row);
        std::array<double,19> inputs{};
        std::array<void*,30> buffers{};
        for(int i=0;i<19;++i) {
            const auto token=ports.take<std::uint64_t>(2+i);
            assert(nodus_tensor_read(token,0,&inputs[i],8)==8);nodus_tensor_destroy(token);
            buffers[i]=&inputs[i];
        }
        std::int64_t code{};bool perforated{},ricochet{},disrupted{};
        std::array<double,7> values{};
        buffers[19]=&code;buffers[20]=&perforated;buffers[21]=&ricochet;
        for(int i=0;i<7;++i)buffers[22+i]=&values[i];
        buffers[29]=&disrupted;
        kernel(buffers.data(),nullptr);
        for(int i=0;i<11;++i) {
            const bool flag=i==1||i==2||i==10;const auto width=flag?1u:8u;
            const auto type=i==0?NODUS_DTYPE_I64:flag?NODUS_DTYPE_BOOL:NODUS_DTYPE_F64;
            const auto token=nodus_tensor_create(type,0,nullptr);
            assert(token&&nodus_tensor_write(token,0,buffers[19+i],width)==width);
            ports.send(21+i,token);
        }
        ports.available[1]=false;ports.run(*row);assert(ports.outputs[1].empty());
        ports.available[1]=true;ports.run(*row);
        const auto result=ports.take<ClassifiedProjectileImpact>(1);
        assert(result.impact.request.state.shot==4&&result.impact.request.state.ticket==5);
        assert(result.impact.request.incidence_angle_deg==response.request.incidence_angle_deg);
        assert(result.mode==(mode?4:3)&&result.perforated==!mode&&result.ricocheted==bool(mode));
        assert(result.depth_m==(mode?0.:.01)&&result.energy_spent_j==(mode?1.:12.));
        assert(result.speed_m_s==(mode?110.:100.)&&result.tumble_rad_s==(mode?3.:4.));
    }
}
