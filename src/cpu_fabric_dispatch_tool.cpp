// The CPU law row in the tool registry. The row itself is the plugin source
// module_library/source/tools/cpu_fabric_dispatch.cpp, compiled into this image the way a composed plugin source is:
// NODUS_PLUGIN_COMPOSITE with its exports renamed (as src/tcp_byte_stream_tool.cpp does for its row).
#define NODUS_PLUGIN_COMPOSITE 1
#define NODUS_PLUGIN_FACTORY_NAME nodus_cpu_fabric_dispatch_create
#define NODUS_PLUGIN_DESTROY_NAME nodus_cpu_fabric_dispatch_destroy
#define NODUS_PLUGIN_SOURCE_NAME nodus_cpu_fabric_dispatch_source
#include "../module_library/source/tools/cpu_fabric_dispatch.cpp"

namespace nodus::gpu {
bool register_cpu_law_row(ToolRegistry& registry,TensorStateLibraryTool& library,const CpuLawSettings& settings){
    if(settings.id.empty()||settings.dll.empty()||settings.entry.empty()||!settings.batch||!settings.steps||
       settings.steps>4096||!settings.program_id||!settings.layout.valid())return false;
    ToolRegistry::Entry item;
    item.id=settings.id;
    item.name=settings.layout.kind==CpuLawLayout::Kind::Spring?"CPU fabric dispatch":"CPU law";
    item.caps=ToolCaps::None;
    item.source_path=nodus_cpu_fabric_dispatch_source();
    item.factory=[&library,settings]{
        return std::unique_ptr<ITool,std::function<void(ITool*)>>(
            new CpuFabricDispatchTool(library,settings),
            [](ITool* value){nodus_cpu_fabric_dispatch_destroy(value);});
    };
    return registry.register_tool(std::move(item));
}
bool register_cpu_law_row(ToolRegistry& registry,const CpuLawSettings& settings){
    if(!settings.object_mode()||settings.dll.empty()||settings.entry.empty()||!settings.batch||!settings.steps||
       settings.steps>4096||!settings.layout.valid())return false;
    ToolRegistry::Entry item;
    item.id=settings.id;
    item.name="CPU law";
    item.caps=ToolCaps::None;
    item.category="nodus.cpu_law";
    item.source_path=nodus_cpu_fabric_dispatch_source();
    item.factory=[settings]{
        auto* row=new CpuFabricDispatchTool();
        row->configure(settings);
        return std::unique_ptr<ITool,std::function<void(ITool*)>>(
            row,[](ITool* value){nodus_cpu_fabric_dispatch_destroy(value);});
    };
    return registry.register_tool(std::move(item));
}
// The CPU law category: a blank law row, which a saved row's state (dll, entry, layout, columns) configures.
bool register_cpu_law_category(ToolRegistry& registry){
    if(registry.find("nodus.cpu_law"))return true;
    ToolRegistry::Entry item;
    item.id="nodus.cpu_law";
    item.name="CPU law";
    item.caps=ToolCaps::None;
    item.source_path=nodus_cpu_fabric_dispatch_source();
    item.factory=[]{
        return std::unique_ptr<ITool,std::function<void(ITool*)>>(
            new CpuFabricDispatchTool(),[](ITool* value){nodus_cpu_fabric_dispatch_destroy(value);});
    };
    return registry.register_tool(std::move(item));
}
bool register_cpu_fabric_dispatcher(ToolRegistry& registry,
    TensorStateLibraryTool& library,const std::string& dll,
    const std::string& entry,std::uint64_t batch,
    std::uint32_t steps_per_loadout,std::uint64_t program_id){
    CpuLawSettings settings;
    settings.dll=dll;settings.entry=entry;settings.batch=batch;
    settings.steps=steps_per_loadout;settings.program_id=program_id;
    return register_cpu_law_row(registry,library,settings);
}
} // namespace nodus::gpu
