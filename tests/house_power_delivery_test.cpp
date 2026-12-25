// The published machine supplies are actual branch/rack voltages and follow their interruptions independently.
#include "module_library/source/tools/house/house_power_core.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house_row_test_ports.h"
#include <cassert>
#include <map>
#include <memory>

using namespace studio::machines;
using house_test::Ports;

int main() {
    HousePowerModel model;
    for (const char* law : {"start","transfer","feeder","supply","meter","room","rack_strip"})
        model.kernels.emplace(law,HousePowerModel::Kernel{{"mains_v"},{"mains_v"}});
    model.panels.emplace("clinical-panel",HousePowerModel::Panel{"Clinical lab",80.});
    auto& branch=model.branches.emplace_back();
    branch.id="clinical_lab-receptacles";
    branch.panel="clinical-panel";
    branch.room="clinical_lab";
    branch.rating=20.;
    branch.protection=HousePowerModel::Protection::outlet;
    auto& rack=model.racks.emplace_back();
    rack.id="fabricator rack";
    rack.branch=branch.id;
    rack.outlets.push_back({4,"server",.0027});
    const HousePowerSettings settings{model,{{"sheet-cutter",branch.id,{}},{"server",branch.id,"server"}}};
    MemoryOutputArchive saved;
    assert(settings.serialize(saved));
    auto publish=std::unique_ptr<ITool>(make_house_power(PowerStage::publish));
    MemoryInputArchive load(saved.bytes);
    assert(publish->deserialize(load) && publish->row_port_count()==6);
    assert(std::string(publish->row_port(4).name)=="mains/sheet-cutter");
    assert(std::string(publish->row_port(5).name)=="mains/server");
    MemoryOutputArchive again;
    assert(publish->serialize(again));
    MemoryInputArchive restore(again.bytes);
    assert(publish->deserialize(restore));
    std::map<std::string,std::vector<double>> fields;
    for (const auto& [name,count] : house_power_layout::fields(model)) fields[name].resize(count);
    ToolTableObject table{
        &fields,[](void*)->const char*{return "power test";},
        [](void* host,const char* name,std::uint64_t* count,const char** kind)->void*{
            auto& f=*static_cast<std::map<std::string,std::vector<double>>*>(host);
            const auto at=f.find(name);
            if (at==f.end()) return nullptr;
            *count=at->second.size(); *kind="float64";
            return at->second.data();
        }};
    fields["power_started"][0]=1.;
    fields["power_probe_index"][0]=-1.;
    fields["branch_volts"][0]=118.25;
    fields["rack_outlet_connected"][0]=1.;
    fields["rack_outlet_volts"][0]=116.75;
    Ports p;
    p.available[4]=true;
    p.run(*publish,&table);
    assert(p.take<double>(4)==118.25 && p.outputs[5].empty());
    p.available[5]=true;
    p.run(*publish,&table);
    assert(p.take<double>(5)==116.75 && p.outputs[4].empty());
    fields["branch_ground_open"][0]=1.;
    p.run(*publish,&table);
    assert(p.take<double>(4)==0. && p.outputs[5].empty());
    fields["rack_outlet_connected"][0]=0.;
    p.run(*publish,&table);
    assert(p.take<double>(5)==0.);
    // Legacy settings contain no board supply ports and remain readable by the same row.
    MemoryOutputArchive legacy;
    assert(HousePowerSettings{model}.serialize(legacy));
    MemoryInputArchive old(legacy.bytes);
    assert(publish->deserialize(old) && publish->row_port_count()==4);
}
