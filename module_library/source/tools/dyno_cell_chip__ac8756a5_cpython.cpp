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
    d.tool_id = "chip.clinical_service_bay.dyno_console.dyno-console.card.cell";
    d.tool_name = "clinical_service_bay.dyno_console.dyno-console.card cell";
    d.source_path = "F:/nogodsnomasters/nodus/module_library/source/tools/dyno_cell_chip.py";
    d.module_name = "dyno_cell_chip";
    d.callable_name = "dyno_cell";
    d.inputs.push_back({"period_s", nodus::python_row::PrimitiveType::Float64, "", "", true});
    d.inputs.push_back({"target", nodus::python_row::PrimitiveType::UInt8, "", "", true});
    d.inputs.push_back({"load", nodus::python_row::PrimitiveType::UInt8, "", "", true});
    d.inputs.push_back({"front_load", nodus::python_row::PrimitiveType::UInt8, "", "", true});
    d.inputs.push_back({"throttle", nodus::python_row::PrimitiveType::UInt8, "", "", true});
    d.inputs.push_back({"throttle_target", nodus::python_row::PrimitiveType::UInt8, "", "", true});
    d.inputs.push_back({"gear", nodus::python_row::PrimitiveType::UInt8, "", "", true});
    d.inputs.push_back({"start", nodus::python_row::PrimitiveType::UInt8, "", "", true});
    d.inputs.push_back({"sync", nodus::python_row::PrimitiveType::UInt8, "", "", true});
    d.inputs.push_back({"pull", nodus::python_row::PrimitiveType::UInt8, "", "", true});
    d.inputs.push_back({"release", nodus::python_row::PrimitiveType::UInt8, "", "", true});
    d.inputs.push_back({"stop", nodus::python_row::PrimitiveType::UInt8, "", "", true});
    d.inputs.push_back({"engine", nodus::python_row::PrimitiveType::Bytes, "", "", true});
    d.inputs.push_back({"held", nodus::python_row::PrimitiveType::Bytes, "", "", true});
    d.outputs.push_back({"readings", nodus::python_row::PrimitiveType::Bytes});
    d.outputs.push_back({"engine", nodus::python_row::PrimitiveType::Bytes});
    d.outputs.push_back({"held", nodus::python_row::PrimitiveType::Bytes});
    return d;
}

class PythonRowTool_chip_clinical_service_bay_dyno_console_dyno_console_card_cell final : public ITool {
public:
    PythonRowTool_chip_clinical_service_bay_dyno_console_dyno_console_card_cell() : interpreter_(make_descriptor()) {}
    const char* id_cstr() const noexcept override { return "chip.clinical_service_bay.dyno_console.dyno-console.card.cell"; }
    const char* name_cstr() const noexcept override { return "clinical_service_bay.dyno_console.dyno-console.card cell"; }
    void initialize(const ToolInitContext&) override { std::string e; if (!interpreter_.initialize(&e)) throw std::runtime_error(e); }
    void shutdown() override { interpreter_.shutdown(); }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    ToolTensorRole tensor_role() const override { return ToolTensorRole::Borrower; }
    int32_t port_count() const override { return 2; }
    ToolPortSpec port_spec(int32_t i) const override {
        if (i == 0) return ToolPortSpec{ToolPortKind::Argument, 14};
        if (i == 1) return ToolPortSpec{ToolPortKind::Return, 3};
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
        c.succeeded = false; std::fprintf(stderr, "python row chip.clinical_service_bay.dyno_console.dyno-console.card.cell: %s\n", e.c_str());
    }
    nodus::python_row::Interpreter interpreter_;
};
} // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new PythonRowTool_chip_clinical_service_bay_dyno_console_dyno_console_card_cell(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return "F:/nogodsnomasters/nodus/module_library/source/tools/dyno_cell_chip.py"; }
