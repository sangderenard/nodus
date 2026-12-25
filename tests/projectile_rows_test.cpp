// The native projectile trigger and CPU-law-row field adapters.
// The law's numerical parity is tested separately against the real DLL.
#include "module_library/source/tools/house/projectile_batch.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house_row_test_ports.h"
#include <cassert>
#include <map>
#include <memory>
#include <string>

using namespace studio::machines;
using house_test::Ports;

namespace {
template<class T> void load(ITool& row,const T& settings) {
    MemoryOutputArchive out;
    assert(settings.serialize(out));
    MemoryInputArchive in(out.bytes);
    assert(row.deserialize(in));
}

void trigger() {
    ShotCartridge cartridge{};
    std::strcpy(cartridge.calibre.data(),"9mm");
    cartridge.mass_kg=.008;
    cartridge.diameter_m=.00902;
    cartridge.length_m=.0155;
    cartridge.muzzle_m_s=360.;
    cartridge.hardness_pa=.60e9;
    auto row=std::unique_ptr<ITool>(make_projectile_trigger());
    load(*row,ProjectileTriggerSettings{{cartridge},1});
    ShotRequest request{};
    request.ticket=42;
    request.eye={1.,2.,3.};
    request.direction={1.,0.,0.};
    request.calibre=cartridge.calibre;
    Ports p;
    p.send(0,request);
    p.run(*row);
    assert(p.inputs[0].size()==1 && p.outputs[1].empty());
    p.available[1]=true;
    p.run(*row);
    const auto launch=p.take<ShotLaunch>(1);
    assert(launch.status==ShotLaunch::Status::accepted && launch.state.ticket==42 && launch.state.shot==1);
    assert(launch.state.origin==request.eye && launch.state.position==request.eye);
    const ShotVector expected_velocity{360.,0.,0.};
    assert(launch.state.velocity==expected_velocity && launch.state.integrity==1.);
    request.calibre={};
    std::strcpy(request.calibre.data(),"unknown");
    p.send(0,request);
    request.calibre=cartridge.calibre;
    request.direction={0.,0.,0.};
    p.send(0,request);
    request.direction={0.,0.,1.};
    p.send(0,request);
    p.run(*row);
    assert(p.take<ShotLaunch>(1).status==ShotLaunch::Status::unknown_calibre);
    assert(p.take<ShotLaunch>(1).status==ShotLaunch::Status::bad_request);
    assert(p.take<ShotLaunch>(1).state.shot==2);
    p.send(2,ActorShotRequest{request,7,11});
    p.run(*row);
    assert(p.inputs[2].size()==1 && p.outputs[3].empty());
    p.available[3]=true;
    p.run(*row);
    const auto attributed=p.take<ActorShotLaunch>(3);
    assert(attributed.actor==7 && attributed.item==11 && attributed.launch.state.shot==3 &&
           attributed.launch.state.ticket==42 && attributed.launch.status==ShotLaunch::Status::accepted);
}

constexpr std::size_t width=4;
template<class Law> struct Board {
    std::int64_t batch_count{},batch_sent{},batch_computed{};
    double batch_ready{},batch_many{};
    std::array<std::uint8_t,width*sizeof(typename Law::Order)> records{};
    std::map<std::string,std::array<double,width>> columns;
    ToolTableObject object{
        this,[](void*)->const char* { return "Projectile law board"; },
        [](void* host,const char* name,std::uint64_t* count,const char** kind)->void* {
            auto& b=*static_cast<Board*>(host);
            if (std::strcmp(name,"batch_count")==0 || std::strcmp(name,"batch_sent")==0 ||
                std::strcmp(name,"batch_computed")==0) {
                *count=1; *kind="int64";
                return std::strcmp(name,"batch_count")==0 ? &b.batch_count :
                       std::strcmp(name,"batch_sent")==0 ? &b.batch_sent : &b.batch_computed;
            }
            if (std::strcmp(name,"batch_ready")==0) {
                *count=1; *kind="float64"; return &b.batch_ready;
            }
            if (std::strcmp(name,"batch_many")==0) {
                *count=1; *kind="float64"; return &b.batch_many;
            }
            if (std::strcmp(name,"batch_records")==0) {
                *count=b.records.size(); *kind="uint8"; return b.records.data();
            }
            *count=width; *kind="float64"; return b.columns[name].data();
        }
    };
};
void trajectory() {
    using Law=projectile_batch::Trajectory;
    projectile_batch::Adapter<Law,true> input;
    projectile_batch::Adapter<Law,false> output;
    MemoryOutputArchive settings;
    house::Writer w{settings};
    assert(house::open_settings(w,house::magic("HPBA"),1) && w(std::uint64_t(width)).ok);
    MemoryInputArchive in_a(settings.bytes),in_b(settings.bytes);
    assert(input.deserialize(in_a) && output.deserialize(in_b));
    Board<Law> board;
    Ports p;
    FlightAdvance order{};
    order.state.ticket=42;
    order.state.shot=1;
    order.state.position={1.,2.,3.};
    order.state.velocity={4.,5.,6.};
    order.state.mass_kg=.008;
    order.state.diameter_m=.00902;
    order.dt_s=.0002;
    p.send(0,order);
    order.state.shot=2;
    order.state.mass_kg=.01;
    p.send(0,order);
    p.run(input,&board.object);
    assert(board.batch_ready==1. && board.batch_count==2 && board.batch_many==1.);
    const std::array<double,width> masses{.008,.01,.008,.008};
    assert(board.columns["mass_kg"]==masses);
    assert(board.columns["dt"][0]==.0002 && board.columns["dt"][3]==.0002);
    // No completed law: no old output may be sent.
    p.available[0]=true;
    p.run(output,&board.object);
    assert(p.outputs[0].empty());
    // Read only the two real lane results once the table's real law is complete.
    board.columns["position_next_x_m"]={2.,3.,99.,99.};
    board.columns["position_next_y_m"]={3.,4.,99.,99.};
    board.columns["position_next_z_m"]={4.,5.,99.,99.};
    board.columns["velocity_next_x_m_s"]={5.,6.,99.,99.};
    board.columns["velocity_next_y_m_s"]={6.,7.,99.,99.};
    board.columns["velocity_next_z_m_s"]={7.,8.,99.,99.};
    board.columns["speed_m_s"]={10.,11.,99.,99.};
    board.columns["kinetic_energy_j"]={12.,13.,99.,99.};
    board.batch_computed=1;
    p.available[0]=false;
    p.run(output,&board.object);
    assert(p.outputs[0].empty() && board.batch_count==2);
    order.state.shot=3;
    p.send(0,order);
    p.run(input,&board.object);
    assert(board.batch_ready==0. && p.inputs[0].size()==1);
    p.available[0]=true;
    p.run(output,&board.object);
    const auto first=p.take<FlightSegment>(0);
    const auto second=p.take<FlightSegment>(0);
    assert(first.end.shot==1 && second.end.shot==2 && first.end.ticket==42);
    assert(first.start==order.state.position && first.end.position[0]==2. && second.end.position[0]==3.);
    assert(first.end.flight_s==order.dt_s && first.kinetic_energy_j==12.);
    assert(p.outputs[0].empty() && board.batch_count==0 && board.batch_computed==0);
    p.run(input,&board.object);
    assert(board.batch_count==1 && board.batch_ready==1. && board.batch_many==0. && p.inputs[0].empty());
}

} // namespace

int main() {
    trigger();
    trajectory();
}
