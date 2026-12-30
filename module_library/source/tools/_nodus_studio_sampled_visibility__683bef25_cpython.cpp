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
    d.tool_id = "nodus.studio.geometry.sampled_visibility";
    d.tool_name = "Geometry Filter visibility chip";
    d.source_path = "F:/nogodsnomasters/srv/state/content/checkouts/17/nodus/claude__blank-union-picture/module_library/source/tools/_nodus_studio_sampled_visibility.py";
    d.module_name = "_nodus_studio_sampled_visibility";
    d.callable_name = "sample";
    d.inputs.push_back({"folder", nodus::python_row::PrimitiveType::Bytes, "", "", true});
    d.inputs.push_back({"mesh", nodus::python_row::PrimitiveType::Bytes, "", "", true});
    d.inputs.push_back({"layout", nodus::python_row::PrimitiveType::Bytes, "", "", true});
    d.inputs.push_back({"poses", nodus::python_row::PrimitiveType::Bytes, "", "", true});
    d.inputs.push_back({"view", nodus::python_row::PrimitiveType::Bytes, "", "", true});
    d.inputs.push_back({"allowed", nodus::python_row::PrimitiveType::Bytes, "", "", true});
    d.outputs.push_back({"mask", nodus::python_row::PrimitiveType::Bytes});
    return d;
}

class PythonRowTool_nodus_studio_geometry_sampled_visibility final : public ITool {
public:
    PythonRowTool_nodus_studio_geometry_sampled_visibility() : interpreter_(make_descriptor()) {}
    const char* id_cstr() const noexcept override { return "nodus.studio.geometry.sampled_visibility"; }
    const char* name_cstr() const noexcept override { return "Geometry Filter visibility chip"; }
    void initialize(const ToolInitContext&) override { std::string e; if (!interpreter_.initialize(&e)) throw std::runtime_error(e); }
    void shutdown() override { interpreter_.shutdown(); }
    ToolCaps caps() const override { return ToolCaps::PythonInterpreter; }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    ToolTensorRole tensor_role() const override { return ToolTensorRole::Borrower; }
    int32_t port_count() const override { return 2; }
    ToolPortSpec port_spec(int32_t i) const override {
        if (i == 0) return ToolPortSpec{ToolPortKind::Argument, 6};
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
        c.succeeded = false; std::fprintf(stderr, "python row nodus.studio.geometry.sampled_visibility: %s\n", e.c_str());
    }
    nodus::python_row::Interpreter interpreter_;
};
} // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new PythonRowTool_nodus_studio_geometry_sampled_visibility(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return "F:/nogodsnomasters/srv/state/content/checkouts/17/nodus/claude__blank-union-picture/module_library/source/tools/_nodus_studio_sampled_visibility.py"; }
