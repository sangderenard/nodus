#pragma once
// The row's source: module_library/source/tools/kernel_pipeline.cpp.
#include "tensor_state_library_tool.h"
#include "tool_registry.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace nodus::gpu {

// Each component receives U64[4] {card, state base, X invocation count,
// generation}, or U64[5] with a Y invocation count for tiled shaders. The
// pipeline input is U64[N,7] or U64[N,8]: {component index, API, program ID,
// card, state base, X invocation count, generation[, Y invocation count]}.
// API and program ID must agree
// with the registered component. It carries no shader source or duplicate
// transport implementation. Its receipt is U64[N+1,9]: a summary row,
// followed by each existing component receipt in execution order.
// A worker-bound row also accepts the normal work ticket U64[4]. Its state
// address names the same U64[N,7/8] schedule in the Tensor State Library.
// On that path it returns one U64[9] completion to the volunteer cycle.
struct KernelPipelineComponent {
    std::string tool_id;
    TensorStateLibraryTool::ExecutionApi api;
    std::uint64_t program_id=0;
};

class KernelPipelineTool final : public ITool {
public:
    KernelPipelineTool(std::string id,std::vector<KernelPipelineComponent> components,
                       ToolRegistry& registry,TensorStateLibraryTool* library=nullptr,
                       std::size_t device=0);
    KernelPipelineTool();                     // no registry: the row refuses until a host gives it one; settings from configure()/saved state
    void configure(std::string id,std::vector<KernelPipelineComponent> components);
    bool serialize(OutputArchive& out) const override;
    bool deserialize(InputArchive& in) override;
    const char* id_cstr() const noexcept override {return id_.c_str();}
    const char* name_cstr() const noexcept override {return "Kernel pipeline";}
    ToolCaps caps() const override {return ToolCaps::None;}
    int32_t port_count() const override {return 2;}
    ToolPortSpec port_spec(int32_t index) const override {
        if(index==0)return {ToolPortKind::Argument,1};
        if(index==1)return {ToolPortKind::Return,1};
        return {};
    }
    void initialize(const ToolInitContext&) override;
    void shutdown() override;
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    void execute_stack(ToolStackContext&) override;
private:
    using ToolPtr=std::unique_ptr<ITool,std::function<void(ITool*)>>;
    std::string id_;
    std::vector<KernelPipelineComponent> components_;
    ToolRegistry* registry_=nullptr;
    TensorStateLibraryTool* library_=nullptr;
    std::size_t device_=0;
    std::vector<ToolPtr> tools_;
    void build_tools();
};

bool register_kernel_pipeline(ToolRegistry& registry,std::string id,
                              std::vector<KernelPipelineComponent> components,
                              TensorStateLibraryTool* library=nullptr,std::size_t device=0);

} // namespace nodus::gpu
