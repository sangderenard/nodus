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
    d.tool_id = "chip.energy_controller.server.strategy_card.strategy";
    d.tool_name = "energy_controller.server.strategy_card strategy";
    d.source_path = "C:/dev/Powershell/nodus/module_library/source/tools/energy_strategy.py";
    d.module_name = "energy_strategy";
    d.callable_name = "strategy";
    d.inputs.push_back({"period_s", nodus::python_row::PrimitiveType::Float64, "", "", true});
    d.inputs.push_back({"service_rate", nodus::python_row::PrimitiveType::Float64, "", "", true});
    d.inputs.push_back({"fuel_price", nodus::python_row::PrimitiveType::Float64, "", "", true});
    d.inputs.push_back({"l_per_kwh", nodus::python_row::PrimitiveType::Float64, "", "", true});
    d.inputs.push_back({"plant_kw", nodus::python_row::PrimitiveType::Float64, "", "", true});
    d.inputs.push_back({"offer_rate", nodus::python_row::PrimitiveType::Float64, "", "", true});
    d.inputs.push_back({"offer_kw", nodus::python_row::PrimitiveType::Float64, "", "", true});
    d.inputs.push_back({"load_w", nodus::python_row::PrimitiveType::Float64, "", "", true});
    d.inputs.push_back({"fuel_l", nodus::python_row::PrimitiveType::Float64, "", "", true});
    d.inputs.push_back({"refill_l", nodus::python_row::PrimitiveType::Float64, "", "", true});
    d.inputs.push_back({"resupply_answered", nodus::python_row::PrimitiveType::UInt8, "", "", true});
    d.inputs.push_back({"market_price", nodus::python_row::PrimitiveType::Float64, "", "", true});
    d.inputs.push_back({"delivered_l", nodus::python_row::PrimitiveType::Float64, "", "", true});
    d.inputs.push_back({"mode", nodus::python_row::PrimitiveType::Float64, "", "", true});
    d.inputs.push_back({"assumed_l", nodus::python_row::PrimitiveType::Float64, "", "", true});
    d.inputs.push_back({"assumed_cost", nodus::python_row::PrimitiveType::Float64, "", "", true});
    d.inputs.push_back({"burned_l", nodus::python_row::PrimitiveType::Float64, "", "", true});
    d.inputs.push_back({"error_sum", nodus::python_row::PrimitiveType::Float64, "", "", true});
    d.inputs.push_back({"answered_seen", nodus::python_row::PrimitiveType::UInt8, "", "", true});
    d.outputs.push_back({"mode_out", nodus::python_row::PrimitiveType::Float64});
    d.outputs.push_back({"plant_w", nodus::python_row::PrimitiveType::Float64});
    d.outputs.push_back({"grid_w", nodus::python_row::PrimitiveType::Float64});
    d.outputs.push_back({"grid_rate", nodus::python_row::PrimitiveType::Float64});
    d.outputs.push_back({"plant_rate", nodus::python_row::PrimitiveType::Float64});
    d.outputs.push_back({"fuel_left_l", nodus::python_row::PrimitiveType::Float64});
    d.outputs.push_back({"resupply_needed", nodus::python_row::PrimitiveType::UInt8});
    d.outputs.push_back({"last_error", nodus::python_row::PrimitiveType::Float64});
    d.outputs.push_back({"error_total", nodus::python_row::PrimitiveType::Float64});
    d.outputs.push_back({"mode", nodus::python_row::PrimitiveType::Float64});
    d.outputs.push_back({"assumed_l", nodus::python_row::PrimitiveType::Float64});
    d.outputs.push_back({"assumed_cost", nodus::python_row::PrimitiveType::Float64});
    d.outputs.push_back({"burned_l", nodus::python_row::PrimitiveType::Float64});
    d.outputs.push_back({"error_sum", nodus::python_row::PrimitiveType::Float64});
    d.outputs.push_back({"answered_seen", nodus::python_row::PrimitiveType::UInt8});
    return d;
}

class PythonRowTool_chip_energy_controller_server_strategy_card_strategy final : public ITool {
public:
    PythonRowTool_chip_energy_controller_server_strategy_card_strategy() : interpreter_(make_descriptor()) {}
    const char* id_cstr() const noexcept override { return "chip.energy_controller.server.strategy_card.strategy"; }
    const char* name_cstr() const noexcept override { return "energy_controller.server.strategy_card strategy"; }
    void initialize(const ToolInitContext&) override { std::string e; if (!interpreter_.initialize(&e)) throw std::runtime_error(e); }
    void shutdown() override { interpreter_.shutdown(); }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    ToolTensorRole tensor_role() const override { return ToolTensorRole::Borrower; }
    int32_t port_count() const override { return 2; }
    ToolPortSpec port_spec(int32_t i) const override {
        if (i == 0) return ToolPortSpec{ToolPortKind::Argument, 19};
        if (i == 1) return ToolPortSpec{ToolPortKind::Return, 15};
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
        c.succeeded = false; std::fprintf(stderr, "python row chip.energy_controller.server.strategy_card.strategy: %s\n", e.c_str());
    }
    nodus::python_row::Interpreter interpreter_;
};
} // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new PythonRowTool_chip_energy_controller_server_strategy_card_strategy(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return "C:/dev/Powershell/nodus/module_library/source/tools/energy_strategy.py"; }
