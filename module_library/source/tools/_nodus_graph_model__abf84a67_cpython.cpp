// Generated Nodus interpreted Python row; ABI v2
#include "python_row_tool.h"
#include "tool_api.h"
#include <cstdio>
#include <stdexcept>
#include <string>

namespace {
nodus::python_row::Descriptor make_descriptor() {
    nodus::python_row::Descriptor d;
    d.abi_version = 2u;
    d.mode = nodus::python_row::ExecutionMode::Interpreted;
    d.tool_id = "nodus.graph.model";
    d.tool_name = "Model of a graph";
    d.source_path = "C:/dev/Powershell/nodus/module_library/source/tools/_nodus_graph_model.py";
    d.module_name = "_nodus_graph_model";
    d.callable_name = "think";
    d.inputs.push_back({"record", nodus::python_row::PrimitiveType::Bytes, "", "", true});
    d.outputs.push_back({"suggestion", nodus::python_row::PrimitiveType::Bytes});
    return d;
}

class PythonRowTool_nodus_graph_model final : public ITool {
public:
    PythonRowTool_nodus_graph_model() : interpreter_(make_descriptor()) {}
    const char* id_cstr() const noexcept override { return "nodus.graph.model"; }
    const char* name_cstr() const noexcept override { return "Model of a graph"; }
    void initialize(const ToolInitContext&) override { std::string e; if (!interpreter_.initialize(&e)) throw std::runtime_error(e); }
    void shutdown() override { interpreter_.shutdown(); }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    ToolTensorRole tensor_role() const override { return ToolTensorRole::Borrower; }
    int32_t port_count() const override { return 2; }
    ToolPortSpec port_spec(int32_t i) const override {
        if (i == 0) return ToolPortSpec{ToolPortKind::Argument, 1};
        if (i == 1) return ToolPortSpec{ToolPortKind::Return, 1};
        return ToolPortSpec{};
    }
    void execute_stack(ToolStackContext& c) override {
        std::string e;
        if (c.object && (!c.stack.raw || !c.stack.raw->byte_count)) {
            const auto result = interpreter_.execute_table(*c.object, &e);
            using Result = nodus::python_row::Interpreter::TableResult;
            if (result == Result::Executed) return;
            if (result == Result::Refused) { fail(c, e); return; }
        }
        if (c.stack.raw && !interpreter_.execute_tensor_stack(*c.stack.raw, &e)) fail(c, e);
    }
private:
    static void fail(ToolStackContext& c, const std::string& e) {
        c.succeeded = false; std::fprintf(stderr, "python row nodus.graph.model: %s\n", e.c_str());
    }
    nodus::python_row::Interpreter interpreter_;
};
} // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new PythonRowTool_nodus_graph_model(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return "C:/dev/Powershell/nodus/module_library/source/tools/_nodus_graph_model.py"; }
