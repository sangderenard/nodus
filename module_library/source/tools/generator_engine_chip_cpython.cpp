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
    d.tool_id = "chip.cat_plant.cat-plant.control_panel.engine_card.engine";
    d.tool_name = "cat_plant.cat-plant.control_panel.engine_card engine";
    d.source_path = "C:/dev/Powershell/nodus/module_library/source/tools/generator_engine_chip.py";
    d.module_name = "generator_engine_chip";
    d.callable_name = "three_phase_plant";
    d.inputs.push_back({"period_s", nodus::python_row::PrimitiveType::Float64, "", "", true});
    d.inputs.push_back({"start", nodus::python_row::PrimitiveType::UInt8, "", "", true});
    d.inputs.push_back({"demand_w", nodus::python_row::PrimitiveType::Float64, "", "", true});
    d.inputs.push_back({"demand_var", nodus::python_row::PrimitiveType::Float64, "", "", true});
    d.inputs.push_back({"engine", nodus::python_row::PrimitiveType::Bytes, "", "", true});
    d.inputs.push_back({"requested", nodus::python_row::PrimitiveType::UInt8, "", "", true});
    d.outputs.push_back({"rpm", nodus::python_row::PrimitiveType::Float64});
    d.outputs.push_back({"crank_angle_deg", nodus::python_row::PrimitiveType::Float64});
    d.outputs.push_back({"running", nodus::python_row::PrimitiveType::UInt8});
    d.outputs.push_back({"phase_v", nodus::python_row::PrimitiveType::Float64});
    d.outputs.push_back({"line_v", nodus::python_row::PrimitiveType::Float64});
    d.outputs.push_back({"frequency_hz", nodus::python_row::PrimitiveType::Float64});
    d.outputs.push_back({"output_w", nodus::python_row::PrimitiveType::Float64});
    d.outputs.push_back({"output_var", nodus::python_row::PrimitiveType::Float64});
    d.outputs.push_back({"fuel_frac", nodus::python_row::PrimitiveType::Float64});
    d.outputs.push_back({"engine", nodus::python_row::PrimitiveType::Bytes});
    d.outputs.push_back({"requested", nodus::python_row::PrimitiveType::UInt8});
    return d;
}

class PythonRowTool_chip_cat_plant_cat_plant_control_panel_engine_card_engine final : public ITool {
public:
    PythonRowTool_chip_cat_plant_cat_plant_control_panel_engine_card_engine() : interpreter_(make_descriptor()) {}
    const char* id_cstr() const noexcept override { return "chip.cat_plant.cat-plant.control_panel.engine_card.engine"; }
    const char* name_cstr() const noexcept override { return "cat_plant.cat-plant.control_panel.engine_card engine"; }
    void initialize(const ToolInitContext&) override { std::string e; if (!interpreter_.initialize(&e)) throw std::runtime_error(e); }
    void shutdown() override { interpreter_.shutdown(); }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    ToolTensorRole tensor_role() const override { return ToolTensorRole::Borrower; }
    int32_t port_count() const override { return 2; }
    ToolPortSpec port_spec(int32_t i) const override {
        if (i == 0) return ToolPortSpec{ToolPortKind::Argument, 6};
        if (i == 1) return ToolPortSpec{ToolPortKind::Return, 11};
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
        c.succeeded = false; std::fprintf(stderr, "python row chip.cat_plant.cat-plant.control_panel.engine_card.engine: %s\n", e.c_str());
    }
    nodus::python_row::Interpreter interpreter_;
};
} // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new PythonRowTool_chip_cat_plant_cat_plant_control_panel_engine_card_engine(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return "C:/dev/Powershell/nodus/module_library/source/tools/generator_engine_chip.py"; }
