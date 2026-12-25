#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house/avatar_circulation.h"
#include "house_row_test_ports.h"
#include <cassert>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif
using namespace studio::machines;

struct Columns {
    std::map<std::string,std::array<double,64>> values;
    double ready{};std::int64_t computed{};
    ToolTableObject object{this,nullptr,[](void* host,const char* key,std::uint64_t* size,const char** storage)->void* {
        auto& self=*static_cast<Columns*>(host);
        if(std::string_view(key)=="circulation_ready"){*size=1;*storage="float64";return &self.ready;}
        if(std::string_view(key)=="circulation_computed"){*size=1;*storage="int64";return &self.computed;}
        *size=64;*storage="float64";return self.values[key].data();
    }};
};
int main(int argc,char** argv) {
    if(argc!=2)return 2;
#ifdef _WIN32
    const auto dll=LoadLibraryA(argv[1]);assert(dll);
    const auto law=reinterpret_cast<void(*)(void**,void*)>(GetProcAddress(dll,"avatar_circulation__avatar_circulation"));
#else
    const auto dll=dlopen(argv[1],RTLD_NOW);assert(dll);
    const auto law=reinterpret_cast<void(*)(void**,void*)>(dlsym(dll,"avatar_circulation__avatar_circulation"));
#endif
    assert(law);
    AvatarCirculationSettings s;s.actors=2;s.junctions={{0.,0.,0.},{1.,0.,0.}};
    s.lines={{0,0,1,AvatarVesselLine::pump,.1},{0,1,0,AvatarVesselLine::exchange,.1}};
    s.actors=3; // one unbound slot is reserved for future map occupants
    s.parts={{100,0,1,0,0},{101,1,2,0,0},{102,0,1,0,0}};
    auto row=std::unique_ptr<ITool>(make_avatar_circulation());
    MemoryOutputArchive saved;assert(s.serialize(saved));MemoryInputArchive input(saved.bytes);assert(row->deserialize(input));
    Columns columns;house_test::Ports ports;ports.available[1]=ports.available[2]=true;
    std::vector<std::string> names;for(const auto* n:AvatarCirculationLaw::inputs)names.emplace_back(n);
    std::sort(names.begin(),names.end());for(const auto* n:AvatarCirculationLaw::outputs)names.emplace_back(n);
    const auto run=[&](double dt) {
        ToolStackContext ctx{};ctx.object=&columns.object;ctx.row_ports=&ports.access;ctx.dt=dt;
        row->execute_stack(ctx);assert(ctx.succeeded);
        if(columns.ready){std::vector<void*> arguments;for(const auto& n:names)arguments.push_back(columns.values[n].data());law(arguments.data(),nullptr);columns.computed=1;}
    };
    run(0.);assert(!columns.ready);
    for(std::uint64_t actor=0;actor<2;++actor) {
        const AvatarCirculationHealth baseline{actor,1.,1.,0,0};
        assert(ports.take<AvatarCirculationHealth>(1)==baseline);
        assert(ports.take<AvatarCirculationHealth>(2)==baseline);
    }
    assert(ports.outputs[1].empty()&&ports.outputs[2].empty());
    AvatarVesselWound wound{};wound.ticket=1;wound.shot=1;wound.ordinal=1;wound.actor=0;wound.instance=100;wound.aperture_m=.1;
    ports.send(0,wound);ports.send(0,wound); // the same native receipt cannot open a second wound
    run(0.);assert(!columns.ready);
    run(.02);assert(columns.ready);run(0.);
    // Save after transport is committed but before the health-law reply is read.
    MemoryOutputArchive midstep;assert(row->serialize(midstep));row.reset(make_avatar_circulation());
    MemoryInputArchive midstep_input(midstep.bytes);assert(row->deserialize(midstep_input));
    run(0.);run(0.);
    auto first=ports.take<AvatarCirculationHealth>(1);assert(first.actor==0&&first.volume_fraction<1.&&first.volume_fraction>0.&&first.pressure>0.&&!first.unconscious);
    // Reconnected observers also receive the unaffected body's health.
    bool first_observed=false,other_observed=false;
    while(!ports.outputs[2].empty()) {
        const auto observed=ports.take<AvatarCirculationHealth>(2);
        if(observed.actor==0) {assert(observed==first);first_observed=true;}
        else {const AvatarCirculationHealth baseline{1,1.,1.,0,0};assert(observed==baseline);other_observed=true;}
    }
    assert(first_observed&&other_observed);
    // Paused game time leaves the committed volume intact.
    for(int i=0;i<10;++i)run(0.);
    assert(ports.outputs[1].empty());
    // The actual open wound persists across row save/load and drains only its actor.
    MemoryOutputArchive later;assert(row->serialize(later));row.reset(make_avatar_circulation());MemoryInputArchive restore(later.bytes);assert(row->deserialize(restore));
    AvatarCirculationHealth last=first;
    for(int i=0;i<20000&&!last.unconscious;++i){run(.02);while(!ports.outputs[1].empty()){auto received=ports.take<AvatarCirculationHealth>(1);assert(received.actor==0&&received.volume_fraction<=last.volume_fraction+1e-12);last=received;}ports.outputs[2].clear();}
    assert(last.volume_fraction<first.volume_fraction&&last.unconscious&&last.pressure<AvatarCirculationSettings::unconscious_pressure);
}
