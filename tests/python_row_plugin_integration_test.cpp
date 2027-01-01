#include "plugin_manager.h"
#include "python_row_tool.h"
#include "table_object.h"
#include "tool_registry.h"

#include "common/tensors/abstraction/abstract_tensor_handle.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;
using nodus::python_row::Descriptor;
using nodus::python_row::Port;
using nodus::python_row::PrimitiveType;

namespace {

bool write_text(const fs::path& path, const std::string& text) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream.good()) return false;
    stream.write(text.data(), static_cast<std::streamsize>(text.size()));
    return stream.good();
}

template <typename T>
uint64_t scalar_tensor(int32_t dtype, const T& value) {
    const uint64_t handle = nodus_tensor_create(dtype, 0, nullptr);
    if (!handle || nodus_tensor_write(handle, 0, &value, sizeof(value)) !=
                       static_cast<int64_t>(sizeof(value))) {
        if (handle) nodus_tensor_destroy(handle);
        return 0;
    }
    return handle;
}

} // namespace

int main() {
#ifndef _WIN32
    std::cout << "python_row_plugin_integration_test: SKIP (plugin loading is Windows-only)\n";
    return 0;
#else
    const fs::path repo = fs::path(NODUS_REPO_ROOT);
    const fs::path root = fs::temp_directory_path() /
                          "nodus_python_row_plugin_integration_test";
    const fs::path source_dir = root / "module_library" / "source" / "tools";
    const fs::path binary_dir = root / "module_library" / "bin";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(source_dir, ec);
    fs::create_directories(binary_dir, ec);
    if (ec) {
        std::cerr << "could not create isolated module-library fixture\n";
        return 1;
    }

    // This is the authored program retained for later UI editing.  The C++
    // plugin below is only the ordinary Nodus ITool membrane that calls it.
    const fs::path python_source = source_dir / "interpreted_arithmetic.py";
    if (!write_text(
            python_source,
            "def calculate(left, right):\n"
            "    if left < 0:\n"
            "        raise RuntimeError('deliberate interpreted row refusal')\n"
            "    return left * 2.0 + right, int(left - right)\n\n"
            "def advance(cursor, base):\n"
            "    return cursor + 1, base[::-1]\n")) {
        std::cerr << "could not retain authored Python source\n";
        return 1;
    }

    Descriptor descriptor;
    descriptor.tool_id = "python.interpreted_arithmetic";
    descriptor.tool_name = "Interpreted Python arithmetic";
    descriptor.source_path = fs::absolute(python_source).generic_string();
    descriptor.module_name = "interpreted_arithmetic_python_row";
    descriptor.callable_name = "calculate";
    descriptor.inputs = {
        Port{"left", PrimitiveType::Float64},
        Port{"right", PrimitiveType::Int32},
    };
    descriptor.outputs = {
        Port{"combined", PrimitiveType::Float64},
        Port{"difference", PrimitiveType::Int64},
    };

    std::string error;
    const fs::path abi = source_dir / "interpreted_arithmetic.pyabi";
    const fs::path wrapper = source_dir /
                             "interpreted_arithmetic_python_row.cpp";
    if (!nodus::python_row::write_descriptor(
            descriptor, abi.generic_string(), &error) ||
        !nodus::python_row::write_plugin_source(
            descriptor, wrapper.generic_string(), &error)) {
        std::cerr << "could not generate interpreted row membrane: " << error << "\n";
        return 1;
    }

    char loaded_id[1024] = {};
    if (!gp_plugin_build_module_and_load(
            wrapper.string().c_str(), repo.string().c_str(),
            binary_dir.string().c_str(), nullptr,
            loaded_id, static_cast<int>(sizeof(loaded_id)))) {
        std::cerr << "generated interpreted row did not build and load\n";
        return 1;
    }

    const fs::path retained_binary = binary_dir /
                                     "interpreted_arithmetic_python_row.dll";
    if (!fs::is_regular_file(python_source) || !fs::is_regular_file(abi) ||
        !fs::is_regular_file(wrapper) || !fs::is_regular_file(retained_binary)) {
        std::cerr << "module library did not retain Python, ABI, wrapper, and binary\n";
        return 1;
    }

    auto tool = tool_registry_global().create(loaded_id);
    if (!tool || tool->port_spec(0).count != 2 ||
        tool->port_spec(1).count != 2) {
        std::cerr << "loaded interpreted row was not registered with its ABI\n";
        return 1;
    }

    tool->initialize(ToolInitContext{});
    ToolStackContext missing{};
    tool->execute_stack(missing);
    const bool missing_refused = !missing.succeeded;

    RawStackFrame raw{};
    if (!raw_stack_init_frame(raw, 256)) {
        std::cerr << "could not initialize row stack\n";
        return 1;
    }
    const double left = 9.5;
    const int32_t right = 4;
    const uint64_t left_tensor = scalar_tensor(NODUS_DTYPE_F64, left);
    const uint64_t right_tensor = scalar_tensor(NODUS_DTYPE_I32, right);
    nodus::tensors::AbstractTensorHandle left_handle{left_tensor};
    nodus::tensors::AbstractTensorHandle right_handle{right_tensor};
    if (!left_tensor || !right_tensor ||
        !raw_stack_push_abstract_tensor(raw, left_handle) ||
        !raw_stack_push_abstract_tensor(raw, right_handle)) {
        std::cerr << "could not push interpreted row inputs\n";
        return 1;
    }
    ToolStackContext stack{};
    stack.stack.raw = &raw;
    tool->execute_stack(stack);

    nodus::tensors::AbstractTensorHandle difference_handle{};
    nodus::tensors::AbstractTensorHandle combined_handle{};
    int64_t difference = 0;
    double combined = 0.0;
    const bool executed = stack.succeeded &&
                          raw_stack_pop_abstract_tensor(raw, difference_handle) &&
                          raw_stack_pop_abstract_tensor(raw, combined_handle) &&
                          nodus_tensor_read(difference_handle.id, 0, &difference,
                                            sizeof(difference)) ==
                              static_cast<int64_t>(sizeof(difference)) &&
                          nodus_tensor_read(combined_handle.id, 0, &combined,
                                            sizeof(combined)) ==
                              static_cast<int64_t>(sizeof(combined)) &&
                          raw.byte_count == 0 &&
                          difference == 5 &&
                          std::abs(combined - 23.0) < 1.0e-12;

    const double negative = -9.5;
    if (nodus_tensor_write(left_tensor, 0, &negative, sizeof(negative)) !=
            static_cast<int64_t>(sizeof(negative)) ||
        !raw_stack_push_abstract_tensor(raw, left_handle) ||
        !raw_stack_push_abstract_tensor(raw, right_handle)) {
        std::cerr << "could not prepare refusal inputs\n";
        return 1;
    }
    tool->execute_stack(stack);
    nodus::tensors::AbstractTensorHandle restored_right{}, restored_left{};
    const bool refused = !stack.succeeded &&
                         raw_stack_pop_abstract_tensor(raw, restored_right) &&
                         raw_stack_pop_abstract_tensor(raw, restored_left) &&
                         restored_right.id == right_tensor &&
                         restored_left.id == left_tensor && raw.byte_count == 0;
    if (difference_handle.id) nodus_tensor_destroy(difference_handle.id);
    if (combined_handle.id) nodus_tensor_destroy(combined_handle.id);
    if (left_tensor) nodus_tensor_destroy(left_tensor);
    if (right_tensor) nodus_tensor_destroy(right_tensor);

    nodus::TableClass table_class;
    if (!nodus::parse_table_class("nodus.table-class.v1\nclass Arithmetic\n"
                                  "field left float64 1\nfield right int32 1\n"
                                  "field combined float64 1\nfield difference int64 1\n",
                                  &table_class,&error)) {
        std::cerr << error << "\n";
        return 1;
    }
    nodus::TableObject table(std::move(table_class));
    *static_cast<double*>(table.field("left")) = left;
    *static_cast<int32_t*>(table.field("right")) = right;
    ToolTableObject object{};
    object.host = &table;
    object.field = [](void* host, const char* name, uint64_t* count, const char** storage) {
        const nodus::TableClassField* field = nullptr;
        auto* data = static_cast<nodus::TableObject*>(host)->field(name,&field);
        if (field) {
            *count = field->count;
            *storage = field->storage.c_str();
        }
        return data;
    };
    ToolStackContext object_tick{};
    object_tick.object = &object;
    tool->execute_stack(object_tick);
    if (!object_tick.succeeded || *static_cast<double*>(table.field("combined")) != 23. ||
        *static_cast<int64_t*>(table.field("difference")) != 5) {
        std::cerr << "registered interpreted row did not write its table fields\n";
        return 1;
    }

    descriptor.callable_name = "advance";
    descriptor.inputs = {Port{"cursor",PrimitiveType::Int32}, Port{"base",PrimitiveType::Bytes}};
    descriptor.outputs = {Port{"cursor",PrimitiveType::Int32}, Port{"pos",PrimitiveType::Bytes}};
    nodus::python_row::Interpreter motion(descriptor);
    for (const auto width : {4,3}) {
        if (!nodus::parse_table_class("nodus.table-class.v1\nclass Motion\n"
                                      "field cursor int32 1\nfield base uint8 4\nfield pos uint8 " +
                                      std::to_string(width) + "\n",
                                      &table_class,&error)) return 1;
        nodus::TableObject state(std::move(table_class));
        ToolTableObject fields = object;
        fields.host = &state;
        auto& cursor = *static_cast<int32_t*>(state.field("cursor"));
        auto* base = static_cast<uint8_t*>(state.field("base"));
        auto* pos = static_cast<uint8_t*>(state.field("pos"));
        for (uint8_t i = 0; i < 4; ++i) base[i] = i+1;
        cursor = 4;
        const auto result = motion.execute_table(fields,&error);
        using Result = nodus::python_row::Interpreter::TableResult;
        if (width == 4 ? (result != Result::Executed || cursor != 5 || pos[0] != 4 || pos[3] != 1)
                       : (result != Result::Refused || cursor != 4 || pos[0] != 0)) {
            std::cerr << "interpreted row did not carry its scalar and byte state: " << error << "\n";
            return 1;
        }
    }

    raw_stack_free_mask(raw);
    if (raw.backend) {
        gp_mem_backend_release(raw.backend);
        raw.backend = nullptr;
    }
    tool->shutdown();
    tool.reset();

    if (!gp_plugin_unload(loaded_id)) {
        std::cerr << "registered interpreted row could not be unloaded\n";
        return 1;
    }

    if (!std::getenv("NODUS_PYTHON_ROW_KEEP_TEMP")) fs::remove_all(root, ec);
    if (!missing_refused) {
        std::cerr << "missing interpreted row stack reported success\n";
        return 1;
    }
    if (!executed || !refused) {
        std::cerr << "registered interpreted row returned wrong values or refusal status\n";
        return 1;
    }
    std::cout << "python_row_plugin_integration_test: OK\n";
    return 0;
#endif
}
