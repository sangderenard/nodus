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
    d.tool_id = "nodus.studio.slime.stage";
    d.tool_name = "Slime RK4 stage";
    d.source_path = "C:/dev/Powershell/nodus/module_library/source/tools/_nodus_slime_stage.py";
    d.module_name = "_nodus_slime_stage";
    d.callable_name = "stage";
    d.inputs.push_back({"state", nodus::python_row::PrimitiveType::Bytes, "", "", true});
    d.inputs.push_back({"rk_x", nodus::python_row::PrimitiveType::Bytes, "", "", true});
    d.inputs.push_back({"rk_d", nodus::python_row::PrimitiveType::Bytes, "", "", true});
    d.inputs.push_back({"rk_acc", nodus::python_row::PrimitiveType::Bytes, "", "", true});
    d.inputs.push_back({"lanes", nodus::python_row::PrimitiveType::Int64, "", "", true});
    d.inputs.push_back({"rk_stage", nodus::python_row::PrimitiveType::Int64, "", "", true});
    d.inputs.push_back({"step_s", nodus::python_row::PrimitiveType::Float64, "", "", true});
    d.outputs.push_back({"state", nodus::python_row::PrimitiveType::Bytes});
    d.outputs.push_back({"rk_x", nodus::python_row::PrimitiveType::Bytes});
    d.outputs.push_back({"rk_acc", nodus::python_row::PrimitiveType::Bytes});
    d.outputs.push_back({"rk_stage", nodus::python_row::PrimitiveType::Int64});
    d.outputs.push_back({"rk_done", nodus::python_row::PrimitiveType::Int64});
    d.outputs.push_back({"rk_law", nodus::python_row::PrimitiveType::Int64});
    d.outputs.push_back({"law_run", nodus::python_row::PrimitiveType::Int64});
    d.outputs.push_back({"batch_law_run", nodus::python_row::PrimitiveType::Int64});
    d.outputs.push_back({"peak_speed", nodus::python_row::PrimitiveType::Float64});
    return d;
}

class PythonRowTool_nodus_studio_slime_stage final : public ITool {
public:
    PythonRowTool_nodus_studio_slime_stage() : interpreter_(make_descriptor()) {}
    const char* id_cstr() const noexcept override { return "nodus.studio.slime.stage"; }
    const char* name_cstr() const noexcept override { return "Slime RK4 stage"; }
    void initialize(const ToolInitContext&) override { std::string e; if (!interpreter_.initialize(&e)) throw std::runtime_error(e); }
    void shutdown() override { interpreter_.shutdown(); }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    ToolTensorRole tensor_role() const override { return ToolTensorRole::Borrower; }
    int32_t port_count() const override { return 2; }
    ToolPortSpec port_spec(int32_t i) const override {
        if (i == 0) return ToolPortSpec{ToolPortKind::Argument, 7};
        if (i == 1) return ToolPortSpec{ToolPortKind::Return, 9};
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
        c.succeeded = false; std::fprintf(stderr, "python row nodus.studio.slime.stage: %s\n", e.c_str());
    }
    nodus::python_row::Interpreter interpreter_;
};
} // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new PythonRowTool_nodus_studio_slime_stage(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return "C:/dev/Powershell/nodus/module_library/source/tools/_nodus_slime_stage.py"; }
