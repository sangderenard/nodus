#include "python_row_tool.h"

#include "common/tensors/abstraction/abstract_tensor_handle.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "tool_api.h"

#include <Python.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <mutex>
#include <sstream>
#include <span>
#include <utility>

namespace nodus::python_row {
namespace {

std::mutex g_interpreter_init_mutex;

void set_error(std::string* error, std::string message) {
    if (error) *error = std::move(message);
}

std::string python_error_text() {
    if (!PyErr_Occurred()) return "unknown Python error";
    PyObject* type = nullptr;
    PyObject* value = nullptr;
    PyObject* traceback = nullptr;
    PyErr_Fetch(&type, &value, &traceback);
    PyErr_NormalizeException(&type, &value, &traceback);
    std::string out = "Python exception";
    PyObject* text = value ? PyObject_Str(value) : nullptr;
    if (text) {
        const char* utf8 = PyUnicode_AsUTF8(text);
        if (utf8) out = utf8;
    }
    Py_XDECREF(text);
    Py_XDECREF(type);
    Py_XDECREF(value);
    Py_XDECREF(traceback);
    PyErr_Clear();
    return out;
}

bool ensure_interpreter(std::string* error) {
    std::lock_guard<std::mutex> lock(g_interpreter_init_mutex);
    if (Py_IsInitialized()) return true;
    Py_Initialize();
    if (!Py_IsInitialized()) {
        set_error(error, "CPython initialization failed");
        return false;
    }
    // This library owns no process-wide finalization. Release the initial GIL
    // so Nodus worker threads can enter through PyGILState_Ensure().
    PyEval_SaveThread();
    return true;
}

bool valid_identifier(const std::string& text) {
    if (text.empty()) return false;
    const auto first = static_cast<unsigned char>(text.front());
    if (!(std::isalpha(first) || first == '_')) return false;
    return std::all_of(text.begin() + 1, text.end(), [](char c) {
        const auto uc = static_cast<unsigned char>(c);
        return std::isalnum(uc) || c == '_';
    });
}

bool supported_type(PrimitiveType type) {
    return type >= PrimitiveType::Float32 && type <= PrimitiveType::Bytes;
}

bool is_bytes(PrimitiveType type) { return type == PrimitiveType::Bytes; }

bool parse_primitive_type(const std::string& name, PrimitiveType& type) {
    for (uint32_t raw = static_cast<uint32_t>(PrimitiveType::Float32);
         raw <= static_cast<uint32_t>(PrimitiveType::Bytes); ++raw) {
        const auto candidate = static_cast<PrimitiveType>(raw);
        if (name == primitive_type_name(candidate)) {
            type = candidate;
            return true;
        }
    }
    return false;
}

const char* primitive_enum_name(PrimitiveType type) {
    switch (type) {
        case PrimitiveType::Float32: return "Float32";
        case PrimitiveType::Float64: return "Float64";
        case PrimitiveType::Int8: return "Int8";
        case PrimitiveType::Int16: return "Int16";
        case PrimitiveType::Int32: return "Int32";
        case PrimitiveType::Int64: return "Int64";
        case PrimitiveType::UInt8: return "UInt8";
        case PrimitiveType::UInt16: return "UInt16";
        case PrimitiveType::UInt32: return "UInt32";
        case PrimitiveType::UInt64: return "UInt64";
        case PrimitiveType::Bytes: return "Bytes";
    }
    return "Invalid";
}

std::string cpp_escape(const std::string& input) {
    std::ostringstream out;
    for (unsigned char c : input) {
        switch (c) {
            case '\\': out << "\\\\"; break;
            case '"': out << "\\\""; break;
            case '\n': out << "\\n"; break;
            case '\r': out << "\\r"; break;
            case '\t': out << "\\t"; break;
            default:
                if (c < 0x20 || c >= 0x7f) {
                    char buf[5]{};
                    std::snprintf(buf, sizeof(buf), "\\x%02X", static_cast<unsigned>(c));
                    out << buf;
                } else {
                    out << static_cast<char>(c);
                }
        }
    }
    return out.str();
}

std::string cpp_identifier(const std::string& input) {
    std::string out;
    out.reserve(input.size() + 1);
    if (input.empty() || std::isdigit(static_cast<unsigned char>(input.front()))) out.push_back('_');
    for (char c : input) {
        const auto uc = static_cast<unsigned char>(c);
        out.push_back((std::isalnum(uc) || c == '_') ? c : '_');
    }
    return out;
}

ValueTypeId registered_type(PrimitiveType type) {
    return ValueTypeRegistry::global().builtin(builtin_type(type));
}

template <typename T>
bool pop_exact(RawStackFrame& stack, ValueTypeId type, T& value) {
    return raw_stack_pop_typed(stack, &value, type) != 0;
}

template <typename T>
bool push_exact(RawStackFrame& stack, ValueTypeId type, const T& value) {
    return raw_stack_push_typed(stack, &value, type) != 0;
}

struct NativeValue {
    PrimitiveType type = PrimitiveType::Float64;
    std::array<unsigned char, sizeof(uint64_t)> bytes{};
};

template <typename T>
T native_load(const NativeValue& value) {
    T out{};
    std::memcpy(&out, value.bytes.data(), sizeof(out));
    return out;
}

template <typename T>
bool pop_native(RawStackFrame& stack, ValueTypeId tid, NativeValue& out) {
    T value{};
    if (!pop_exact(stack, tid, value)) return false;
    std::memcpy(out.bytes.data(), &value, sizeof(value));
    return true;
}

bool pop_value(RawStackFrame& stack, PrimitiveType type, NativeValue& out) {
    out.type = type;
    const ValueTypeId tid = registered_type(type);
    switch (type) {
        case PrimitiveType::Float32: return pop_native<float>(stack, tid, out);
        case PrimitiveType::Float64: return pop_native<double>(stack, tid, out);
        case PrimitiveType::Int8: return pop_native<int8_t>(stack, tid, out);
        case PrimitiveType::Int16: return pop_native<int16_t>(stack, tid, out);
        case PrimitiveType::Int32: return pop_native<int32_t>(stack, tid, out);
        case PrimitiveType::Int64: return pop_native<int64_t>(stack, tid, out);
        case PrimitiveType::UInt8: return pop_native<uint8_t>(stack, tid, out);
        case PrimitiveType::UInt16: return pop_native<uint16_t>(stack, tid, out);
        case PrimitiveType::UInt32: return pop_native<uint32_t>(stack, tid, out);
        case PrimitiveType::UInt64: return pop_native<uint64_t>(stack, tid, out);
        case PrimitiveType::Bytes: break;
    }
    return false;
}

bool push_value(RawStackFrame& stack, const NativeValue& value) {
    const ValueTypeId tid = registered_type(value.type);
    switch (value.type) {
        case PrimitiveType::Float32: { const auto v = native_load<float>(value); return push_exact(stack, tid, v); }
        case PrimitiveType::Float64: { const auto v = native_load<double>(value); return push_exact(stack, tid, v); }
        case PrimitiveType::Int8: { const auto v = native_load<int8_t>(value); return push_exact(stack, tid, v); }
        case PrimitiveType::Int16: { const auto v = native_load<int16_t>(value); return push_exact(stack, tid, v); }
        case PrimitiveType::Int32: { const auto v = native_load<int32_t>(value); return push_exact(stack, tid, v); }
        case PrimitiveType::Int64: { const auto v = native_load<int64_t>(value); return push_exact(stack, tid, v); }
        case PrimitiveType::UInt8: { const auto v = native_load<uint8_t>(value); return push_exact(stack, tid, v); }
        case PrimitiveType::UInt16: { const auto v = native_load<uint16_t>(value); return push_exact(stack, tid, v); }
        case PrimitiveType::UInt32: { const auto v = native_load<uint32_t>(value); return push_exact(stack, tid, v); }
        case PrimitiveType::UInt64: { const auto v = native_load<uint64_t>(value); return push_exact(stack, tid, v); }
        case PrimitiveType::Bytes: break;
    }
    return false;
}

PyObject* to_python(const NativeValue& value) {
    switch (value.type) {
        case PrimitiveType::Float32:
            return PyFloat_FromDouble(native_load<float>(value));
        case PrimitiveType::Float64:
            return PyFloat_FromDouble(native_load<double>(value));
        case PrimitiveType::Int8:
            return PyLong_FromLong(native_load<int8_t>(value));
        case PrimitiveType::Int16:
            return PyLong_FromLong(native_load<int16_t>(value));
        case PrimitiveType::Int32:
            return PyLong_FromLong(native_load<int32_t>(value));
        case PrimitiveType::Int64:
            return PyLong_FromLongLong(native_load<int64_t>(value));
        case PrimitiveType::UInt8:
            return PyLong_FromUnsignedLong(native_load<uint8_t>(value));
        case PrimitiveType::UInt16:
            return PyLong_FromUnsignedLong(native_load<uint16_t>(value));
        case PrimitiveType::UInt32:
            return PyLong_FromUnsignedLong(native_load<uint32_t>(value));
        case PrimitiveType::UInt64:
            return PyLong_FromUnsignedLongLong(native_load<uint64_t>(value));
        case PrimitiveType::Bytes:
            break;
    }
    return nullptr;
}

template <typename T, typename Wide>
bool checked_integer(Wide value, NativeValue& out, std::string* error) {
    if (PyErr_Occurred() || value < static_cast<Wide>(std::numeric_limits<T>::min()) ||
        value > static_cast<Wide>(std::numeric_limits<T>::max())) {
        PyErr_Clear();
        set_error(error, "Python integer result is outside the declared port type range");
        return false;
    }
    const T narrowed = static_cast<T>(value);
    std::memcpy(out.bytes.data(), &narrowed, sizeof(narrowed));
    return true;
}

bool from_python(PyObject* object, PrimitiveType type, NativeValue& out, std::string* error) {
    out.type = type;
    if (type == PrimitiveType::Float32 || type == PrimitiveType::Float64) {
        if (!PyFloat_Check(object) && !PyLong_Check(object)) {
            set_error(error, "Python result is not numeric for a declared floating-point port");
            return false;
        }
        const double value = PyFloat_AsDouble(object);
        if (PyErr_Occurred()) {
            set_error(error, python_error_text());
            return false;
        }
        if (type == PrimitiveType::Float32) {
            const float narrowed = static_cast<float>(value);
            std::memcpy(out.bytes.data(), &narrowed, sizeof(narrowed));
        } else {
            std::memcpy(out.bytes.data(), &value, sizeof(value));
        }
        return true;
    }
    if (!PyLong_Check(object)) {
        set_error(error, "Python result is not an int for a declared integer port");
        return false;
    }
    switch (type) {
        case PrimitiveType::Int8:
            return checked_integer<int8_t>(PyLong_AsLongLong(object), out, error);
        case PrimitiveType::Int16:
            return checked_integer<int16_t>(PyLong_AsLongLong(object), out, error);
        case PrimitiveType::Int32:
            return checked_integer<int32_t>(PyLong_AsLongLong(object), out, error);
        case PrimitiveType::Int64: {
            const long long value = PyLong_AsLongLong(object);
            if (PyErr_Occurred()) { set_error(error, python_error_text()); return false; }
            const int64_t narrowed = static_cast<int64_t>(value);
            std::memcpy(out.bytes.data(), &narrowed, sizeof(narrowed));
            return true;
        }
        case PrimitiveType::UInt8:
            return checked_integer<uint8_t>(PyLong_AsUnsignedLongLong(object), out, error);
        case PrimitiveType::UInt16:
            return checked_integer<uint16_t>(PyLong_AsUnsignedLongLong(object), out, error);
        case PrimitiveType::UInt32:
            return checked_integer<uint32_t>(PyLong_AsUnsignedLongLong(object), out, error);
        case PrimitiveType::UInt64: {
            const unsigned long long value = PyLong_AsUnsignedLongLong(object);
            if (PyErr_Occurred()) { set_error(error, python_error_text()); return false; }
            const uint64_t narrowed = static_cast<uint64_t>(value);
            std::memcpy(out.bytes.data(), &narrowed, sizeof(narrowed));
            return true;
        }
        case PrimitiveType::Float32:
        case PrimitiveType::Float64:
        case PrimitiveType::Bytes:
            break;
    }
    set_error(error, "unsupported Python row primitive type");
    return false;
}

bool restore_inputs(RawStackFrame& stack, const std::vector<NativeValue>& inputs) {
    for (const NativeValue& value : inputs) {
        if (!push_value(stack, value)) return false;
    }
    return true;
}

int32_t tensor_dtype(PrimitiveType type) {
    switch (type) {
        case PrimitiveType::Float32: return NODUS_DTYPE_F32;
        case PrimitiveType::Float64: return NODUS_DTYPE_F64;
        case PrimitiveType::Int8: return NODUS_DTYPE_I8;
        case PrimitiveType::Int16: return NODUS_DTYPE_I16;
        case PrimitiveType::Int32: return NODUS_DTYPE_I32;
        case PrimitiveType::Int64: return NODUS_DTYPE_I64;
        case PrimitiveType::UInt8: return NODUS_DTYPE_U8;
        case PrimitiveType::UInt16: return NODUS_DTYPE_U16;
        case PrimitiveType::UInt32: return NODUS_DTYPE_U32;
        case PrimitiveType::UInt64: return NODUS_DTYPE_U64;
        case PrimitiveType::Bytes: return NODUS_DTYPE_U8;
    }
    return NODUS_DTYPE_UNKNOWN;
}

size_t primitive_bytes(PrimitiveType type) {
    switch (type) {
        case PrimitiveType::Float32: return sizeof(float);
        case PrimitiveType::Float64: return sizeof(double);
        case PrimitiveType::Int8: return sizeof(int8_t);
        case PrimitiveType::Int16: return sizeof(int16_t);
        case PrimitiveType::Int32: return sizeof(int32_t);
        case PrimitiveType::Int64: return sizeof(int64_t);
        case PrimitiveType::UInt8: return sizeof(uint8_t);
        case PrimitiveType::UInt16: return sizeof(uint16_t);
        case PrimitiveType::UInt32: return sizeof(uint32_t);
        case PrimitiveType::UInt64: return sizeof(uint64_t);
        case PrimitiveType::Bytes: return 0;   // variable: never on the primitive bridge
    }
    return 0;
}

} // namespace

ValueTypeBuiltin builtin_type(PrimitiveType type) {
    switch (type) {
        case PrimitiveType::Float32: return VT_FLOAT32;
        case PrimitiveType::Float64: return VT_FLOAT64;
        case PrimitiveType::Int8: return VT_INT8;
        case PrimitiveType::Int16: return VT_INT16;
        case PrimitiveType::Int32: return VT_INT32;
        case PrimitiveType::Int64: return VT_INT64;
        case PrimitiveType::UInt8: return VT_UINT8;
        case PrimitiveType::UInt16: return VT_UINT16;
        case PrimitiveType::UInt32: return VT_UINT32;
        case PrimitiveType::UInt64: return VT_UINT64;
        case PrimitiveType::Bytes: return VT_ABSTRACT_TENSOR;   // carried as one tensor handle
    }
    return VT_BUILTIN_COUNT;
}

const char* primitive_type_name(PrimitiveType type) {
    switch (type) {
        case PrimitiveType::Float32: return "float32";
        case PrimitiveType::Float64: return "float64";
        case PrimitiveType::Int8: return "int8";
        case PrimitiveType::Int16: return "int16";
        case PrimitiveType::Int32: return "int32";
        case PrimitiveType::Int64: return "int64";
        case PrimitiveType::UInt8: return "uint8";
        case PrimitiveType::UInt16: return "uint16";
        case PrimitiveType::UInt32: return "uint32";
        case PrimitiveType::UInt64: return "uint64";
        case PrimitiveType::Bytes: return "bytes";
    }
    return "invalid";
}

bool validate_descriptor(const Descriptor& descriptor, std::string* error) {
    if (descriptor.abi_version < kPythonRowAbiVersionMin || descriptor.abi_version > kPythonRowAbiVersion) {
        set_error(error, "unsupported Python row ABI version");
        return false;
    }
    if (descriptor.mode != ExecutionMode::Interpreted) {
        set_error(error, "the interpreter lane accepts mode=Interpreted only; no compiled-SSA fallback is performed");
        return false;
    }
    if (descriptor.tool_id.empty() || descriptor.tool_name.empty()) {
        set_error(error, "tool_id and tool_name must not be empty");
        return false;
    }
    if (descriptor.source_path.empty()) {
        set_error(error, "source_path must name the retained Python source");
        return false;
    }
    if (!valid_identifier(descriptor.module_name) || !valid_identifier(descriptor.callable_name)) {
        set_error(error, "module_name and callable_name must be Python identifiers");
        return false;
    }
    auto validate_ports = [&](const std::vector<Port>& ports, const char* direction) {
        for (size_t i = 0; i < ports.size(); ++i) {
            if (ports[i].name.empty()) {
                set_error(error, std::string(direction) + " port " + std::to_string(i) + " has no name");
                return false;
            }
            if (!supported_type(ports[i].type)) {
                set_error(error, std::string(direction) + " port " + ports[i].name + " uses a pointer, tensor, dynamic, or unknown type");
                return false;
            }
            if (is_bytes(ports[i].type) && descriptor.abi_version < 2) {
                set_error(error, std::string(direction) + " port " + ports[i].name + " is bytes, which needs ABI version 2");
                return false;
            }
            for (size_t j = 0; j < i; ++j) {
                if (ports[j].name == ports[i].name) {
                    set_error(error, std::string(direction) + " port name is duplicated: " + ports[i].name);
                    return false;
                }
            }
        }
        return true;
    };
    return validate_ports(descriptor.inputs, "input") && validate_ports(descriptor.outputs, "output");
}

bool write_descriptor(const Descriptor& descriptor, const std::string& output_path, std::string* error) {
    if (!validate_descriptor(descriptor, error)) return false;
    std::ofstream out(output_path, std::ios::binary | std::ios::trunc);
    if (!out.good()) {
        set_error(error, "could not open Python row ABI descriptor path: " + output_path);
        return false;
    }
    out << "NODUSPYROW " << descriptor.abi_version << "\n";
    out << "MODE INTERPRETED\n";
    out << "TOOL_ID " << std::quoted(descriptor.tool_id) << "\n";
    out << "TOOL_NAME " << std::quoted(descriptor.tool_name) << "\n";
    out << "SOURCE " << std::quoted(descriptor.source_path) << "\n";
    out << "MODULE " << std::quoted(descriptor.module_name) << "\n";
    out << "CALLABLE " << std::quoted(descriptor.callable_name) << "\n";
    for (const Port& port : descriptor.inputs) {
        out << "INPUT " << std::quoted(port.name) << " " << primitive_type_name(port.type) << "\n";
        if (!port.label.empty() || !port.form_control.empty() || !port.form_required) {
            out << "INPUT_UI " << std::quoted(port.name) << " "
                << std::quoted(port.label) << " " << std::quoted(port.form_control)
                << " " << (port.form_required ? "REQUIRED" : "OPTIONAL") << "\n";
        }
    }
    for (const Port& port : descriptor.outputs) {
        out << "OUTPUT " << std::quoted(port.name) << " " << primitive_type_name(port.type) << "\n";
    }
    if (!out.good()) {
        set_error(error, "could not write Python row ABI descriptor path: " + output_path);
        return false;
    }
    return true;
}

bool read_descriptor(const std::string& input_path, Descriptor* descriptor, std::string* error) {
    if (!descriptor) {
        set_error(error, "descriptor output pointer is null");
        return false;
    }
    std::ifstream in(input_path, std::ios::binary);
    if (!in.good()) {
        set_error(error, "could not open Python row ABI descriptor path: " + input_path);
        return false;
    }
    Descriptor parsed;
    std::string line;
    if (!std::getline(in, line)) {
        set_error(error, "empty Python row ABI descriptor");
        return false;
    }
    {
        std::istringstream header(line);
        std::string magic;
        header >> magic >> parsed.abi_version;
        if (magic != "NODUSPYROW" || !header) {
            set_error(error, "invalid Python row ABI descriptor header");
            return false;
        }
    }
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        std::istringstream row(line);
        std::string tag;
        row >> tag;
        if (tag == "MODE") {
            std::string mode;
            row >> mode;
            if (mode != "INTERPRETED") {
                set_error(error, "Python row ABI descriptor requests a non-interpreted mode");
                return false;
            }
            parsed.mode = ExecutionMode::Interpreted;
        } else if (tag == "TOOL_ID") {
            row >> std::quoted(parsed.tool_id);
        } else if (tag == "TOOL_NAME") {
            row >> std::quoted(parsed.tool_name);
        } else if (tag == "SOURCE") {
            row >> std::quoted(parsed.source_path);
        } else if (tag == "MODULE") {
            row >> std::quoted(parsed.module_name);
        } else if (tag == "CALLABLE") {
            row >> std::quoted(parsed.callable_name);
        } else if (tag == "INPUT" || tag == "OUTPUT") {
            Port port;
            std::string type_name;
            row >> std::quoted(port.name) >> type_name;
            if (!row || !parse_primitive_type(type_name, port.type)) {
                set_error(error, "invalid primitive type in Python row ABI descriptor");
                return false;
            }
            (tag == "INPUT" ? parsed.inputs : parsed.outputs).push_back(std::move(port));
        } else if (tag == "INPUT_UI") {
            std::string port_name;
            std::string required;
            row >> std::quoted(port_name);
            auto it = std::find_if(parsed.inputs.begin(), parsed.inputs.end(),
                                   [&](const Port& port) { return port.name == port_name; });
            if (it == parsed.inputs.end()) {
                set_error(error, "INPUT_UI names an input that has not been declared: " + port_name);
                return false;
            }
            row >> std::quoted(it->label) >> std::quoted(it->form_control) >> required;
            if (required == "REQUIRED") {
                it->form_required = true;
            } else if (required == "OPTIONAL") {
                it->form_required = false;
            } else {
                set_error(error, "INPUT_UI requirement must be REQUIRED or OPTIONAL");
                return false;
            }
        } else {
            set_error(error, "unknown Python row ABI descriptor record: " + tag);
            return false;
        }
        if (!row) {
            set_error(error, "malformed Python row ABI descriptor record: " + tag);
            return false;
        }
    }
    if (!validate_descriptor(parsed, error)) return false;
    *descriptor = std::move(parsed);
    return true;
}

bool generate_plugin_source(const Descriptor& descriptor, std::string* source, std::string* error) {
    if (!source) {
        set_error(error, "source output pointer is null");
        return false;
    }
    if (!validate_descriptor(descriptor, error)) return false;
    const std::string class_name = "PythonRowTool_" + cpp_identifier(descriptor.tool_id);
    std::ostringstream out;
    out << "// Generated Nodus interpreted Python row; ABI v" << descriptor.abi_version << "\n";
    out << "#include \"python_row_tool.h\"\n";
    out << "#include \"tool_api.h\"\n";
    out << "#include <cstdio>\n#include <stdexcept>\n#include <string>\n\n";
    out << "namespace {\n";
    out << "nodus::python_row::Descriptor make_descriptor() {\n";
    out << "    nodus::python_row::Descriptor d;\n";
    out << "    d.abi_version = " << descriptor.abi_version << "u;\n";
    out << "    d.mode = nodus::python_row::ExecutionMode::Interpreted;\n";
    out << "    d.tool_id = \"" << cpp_escape(descriptor.tool_id) << "\";\n";
    out << "    d.tool_name = \"" << cpp_escape(descriptor.tool_name) << "\";\n";
    out << "    d.source_path = \"" << cpp_escape(descriptor.source_path) << "\";\n";
    out << "    d.module_name = \"" << cpp_escape(descriptor.module_name) << "\";\n";
    out << "    d.callable_name = \"" << cpp_escape(descriptor.callable_name) << "\";\n";
    for (const Port& port : descriptor.inputs) {
        out << "    d.inputs.push_back({\"" << cpp_escape(port.name)
            << "\", nodus::python_row::PrimitiveType::";
        out << primitive_enum_name(port.type) << ", \"" << cpp_escape(port.label)
            << "\", \"" << cpp_escape(port.form_control) << "\", "
            << (port.form_required ? "true" : "false") << "});\n";
    }
    for (const Port& port : descriptor.outputs) {
        out << "    d.outputs.push_back({\"" << cpp_escape(port.name)
            << "\", nodus::python_row::PrimitiveType::";
        out << primitive_enum_name(port.type) << "});\n";
    }
    out << "    return d;\n}\n\n";
    out << "class " << class_name << " final : public ITool {\npublic:\n";
    out << "    " << class_name << "() : interpreter_(make_descriptor()) {}\n";
    out << "    const char* id_cstr() const noexcept override { return \"" << cpp_escape(descriptor.tool_id) << "\"; }\n";
    out << "    const char* name_cstr() const noexcept override { return \"" << cpp_escape(descriptor.tool_name) << "\"; }\n";
    out << "    void initialize(const ToolInitContext&) override { std::string e; if (!interpreter_.initialize(&e)) throw std::runtime_error(e); }\n";
    out << "    void shutdown() override { interpreter_.shutdown(); }\n";
    out << "    void tick(double, HostAPI&) override {}\n";
    out << "    void render(RenderContext&) override {}\n";
    // An interpreted row reads its inputs and never keeps or destroys them (ToolTensorRole::Borrower): in a table with
    // a Returns row, an input it has used goes back to the mint. Without this, every tensor a chain of Python rows
    // (seal, then sign) had read was left alive.
    out << "    ToolTensorRole tensor_role() const override { return ToolTensorRole::Borrower; }\n";
    out << "    int32_t port_count() const override { return 2; }\n";
    out << "    ToolPortSpec port_spec(int32_t i) const override {\n";
    out << "        if (i == 0) return ToolPortSpec{ToolPortKind::Argument, " << static_cast<int32_t>(descriptor.inputs.size()) << "};\n";
    out << "        if (i == 1) return ToolPortSpec{ToolPortKind::Return, " << static_cast<int32_t>(descriptor.outputs.size()) << "};\n";
    out << "        return ToolPortSpec{};\n    }\n";
    out << "    void execute_stack(ToolStackContext& c) override {\n";
    out << "        std::string e;\n"
           "        if (c.object && (!c.stack.raw || !c.stack.raw->byte_count)) {\n"
           "            const auto result = interpreter_.execute_table(*c.object, &e);\n"
           "            using Result = nodus::python_row::Interpreter::TableResult;\n"
           "            if (result == Result::Executed) return;\n"
           "            if (result == Result::Refused) { fail(c, e); return; }\n"
           "        }\n"
           "        if (c.stack.raw && !interpreter_.execute_tensor_stack(*c.stack.raw, &e)) fail(c, e);\n"
           "    }\n";
    out << "private:\n"
           "    static void fail(ToolStackContext& c, const std::string& e) {\n"
           "        c.succeeded = false; std::fprintf(stderr, \"python row "
        << cpp_escape(descriptor.tool_id) << ": %s\\n\", e.c_str());\n    }\n";
    out << "    nodus::python_row::Interpreter interpreter_;\n};\n} // namespace\n\n";
    out << "extern \"C\" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new " << class_name << "(); }\n";
    out << "extern \"C\" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }\n";
    out << "extern \"C\" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return \""
        << cpp_escape(descriptor.source_path) << "\"; }\n";
    *source = out.str();
    return true;
}

bool write_plugin_source(const Descriptor& descriptor, const std::string& output_path, std::string* error) {
    std::string source;
    if (!generate_plugin_source(descriptor, &source, error)) return false;
    std::ofstream stream(output_path, std::ios::binary | std::ios::trunc);
    if (!stream.good()) {
        set_error(error, "could not open generated plugin source path: " + output_path);
        return false;
    }
    stream.write(source.data(), static_cast<std::streamsize>(source.size()));
    if (!stream.good()) {
        set_error(error, "could not write generated plugin source path: " + output_path);
        return false;
    }
    return true;
}

namespace {

struct BoundTableCall {
    TableCall binding;
    const ToolTableObject* table = nullptr;
    unsigned long thread = 0;
};

using TableCallRef = std::shared_ptr<BoundTableCall>;
constexpr char table_call_capsule[] = "nodus.python_row.table_call";

struct CallField {
    std::span<uint8_t> bytes;
    bool scalar = false;
};

CallField call_field(const ToolTableObject& table, const TableCall::Field& port) {
    uint64_t count = 0;
    const char* storage = nullptr;
    auto* data = static_cast<uint8_t*>(table.field(table.host, port.name.c_str(), &count, &storage));
    const bool bytes = is_bytes(port.type);
    const auto width = bytes ? 1 : primitive_bytes(port.type);
    const char* expected = bytes ? "uint8" : primitive_type_name(port.type);
    if (!data || !storage || std::strcmp(storage, expected) || count < port.count ||
        port.count > static_cast<uint64_t>(PY_SSIZE_T_MAX) / width) {
        throw std::runtime_error("missing or incompatible board field " + port.name);
    }
    return {{data, static_cast<size_t>(port.count * width)}, !bytes && port.count == 1};
}

PyObject* invoke_table_call(PyObject* capsule, PyObject* args) {
    auto* ref = static_cast<TableCallRef*>(PyCapsule_GetPointer(capsule, table_call_capsule));
    if (!ref) return nullptr;
    const auto& call = **ref;
    if (!call.table || call.thread != PyThread_get_thread_ident()) {
        PyErr_SetString(PyExc_RuntimeError, "board call is outside its Python table turn");
        return nullptr;
    }
    if (PyTuple_GET_SIZE(args) != static_cast<Py_ssize_t>(call.binding.inputs.size())) {
        PyErr_SetString(PyExc_TypeError, "board call argument count disagrees with its input pins");
        return nullptr;
    }
    try {
        std::vector<CallField> inputs, outputs;
        for (const auto& port : call.binding.inputs) inputs.push_back(call_field(*call.table, port));
        for (const auto& port : call.binding.outputs) outputs.push_back(call_field(*call.table, port));
        for (size_t i = 0; i < inputs.size(); ++i) {
            const auto& field = inputs[i];
            auto* arg = PyTuple_GET_ITEM(args, static_cast<Py_ssize_t>(i));
            if (field.scalar) {
                std::string error;
                NativeValue value;
                if (!from_python(arg, call.binding.inputs[i].type, value, &error))
                    throw std::runtime_error(call.binding.inputs[i].name + ": " + error);
                std::memcpy(field.bytes.data(), value.bytes.data(), field.bytes.size());
                continue;
            }
            Py_buffer view{};
            if (PyObject_GetBuffer(arg, &view, PyBUF_CONTIG_RO) != 0) return nullptr;
            const bool fits = static_cast<size_t>(view.len) == field.bytes.size();
            if (fits) std::memcpy(field.bytes.data(), view.buf, field.bytes.size());
            PyBuffer_Release(&view);
            if (!fits) throw std::runtime_error("board argument size disagrees with field " + call.binding.inputs[i].name);
        }
        call.binding.invoke(*call.table);
        auto* result = PyTuple_New(static_cast<Py_ssize_t>(outputs.size()));
        if (!result) return nullptr;
        for (size_t i = 0; i < outputs.size(); ++i) {
            const auto& field = outputs[i];
            PyObject* value = nullptr;
            if (field.scalar) {
                NativeValue number;
                number.type = call.binding.outputs[i].type;
                std::memcpy(number.bytes.data(), field.bytes.data(), field.bytes.size());
                value = to_python(number);
            } else {
                value = PyBytes_FromStringAndSize(reinterpret_cast<const char*>(field.bytes.data()),
                                                 static_cast<Py_ssize_t>(field.bytes.size()));
            }
            if (!value) { Py_DECREF(result); return nullptr; }
            PyTuple_SET_ITEM(result, static_cast<Py_ssize_t>(i), value);
        }
        return result;
    } catch (const std::exception& error) {
        PyErr_SetString(PyExc_RuntimeError, error.what());
    } catch (...) {
        PyErr_SetString(PyExc_RuntimeError, "native board call failed");
    }
    return nullptr;
}

bool install_table_call(PyObject* module, const TableCallRef& ref) {
    static PyMethodDef method = {"table_call", invoke_table_call, METH_VARARGS, nullptr};
    auto holder = std::make_unique<TableCallRef>(ref);
    auto* capsule = PyCapsule_New(holder.get(), table_call_capsule, [](PyObject* object) {
        delete static_cast<TableCallRef*>(PyCapsule_GetPointer(object, table_call_capsule));
    });
    if (!capsule) return false;
    holder.release();
    auto* callable = PyCFunction_New(&method, capsule);
    Py_DECREF(capsule);
    if (!callable) return false;
    const bool ok = PyObject_SetAttrString(module, ref->binding.name.c_str(), callable) == 0;
    Py_DECREF(callable);
    return ok;
}

} // namespace

struct Interpreter::Impl {
    explicit Impl(Descriptor d) : descriptor(std::move(d)) {}
    Descriptor descriptor;
    std::vector<TableCallRef> calls;
    PyObject* module = nullptr;
    PyObject* callable = nullptr;
    bool initialized = false;
};

Interpreter::Interpreter(Descriptor descriptor) : impl_(new Impl(std::move(descriptor))) {}
Interpreter::~Interpreter() { shutdown(); }
Interpreter::Interpreter(Interpreter&&) noexcept = default;
Interpreter& Interpreter::operator=(Interpreter&&) noexcept = default;

bool Interpreter::bind_table_call(TableCall call, std::string* error) {
    const auto valid_port = [](const TableCall::Field& port) {
        return !port.name.empty() && port.count && supported_type(port.type);
    };
    if (impl_->initialized || !valid_identifier(call.name) || call.name == impl_->descriptor.callable_name ||
        !call.invoke || !std::all_of(call.inputs.begin(), call.inputs.end(), valid_port) ||
        !std::all_of(call.outputs.begin(), call.outputs.end(), valid_port) ||
        std::any_of(impl_->calls.begin(), impl_->calls.end(), [&](const auto& item) {
            return item->binding.name == call.name;
        })) {
        set_error(error, "invalid or duplicate Python table call " + call.name);
        return false;
    }
    impl_->calls.push_back(std::make_shared<BoundTableCall>(BoundTableCall{std::move(call)}));
    return true;
}

bool Interpreter::initialize(std::string* error) {
    if (impl_->initialized) return true;
    if (!validate_descriptor(impl_->descriptor, error) || !ensure_interpreter(error)) return false;
    PyGILState_STATE gil = PyGILState_Ensure();
    PyObject* util = PyImport_ImportModule("importlib.util");
    PyObject* spec_factory = util ? PyObject_GetAttrString(util, "spec_from_file_location") : nullptr;
    PyObject* spec = spec_factory ? PyObject_CallFunction(spec_factory, "ss",
        impl_->descriptor.module_name.c_str(), impl_->descriptor.source_path.c_str()) : nullptr;
    PyObject* module_factory = util ? PyObject_GetAttrString(util, "module_from_spec") : nullptr;
    PyObject* module = (module_factory && spec) ? PyObject_CallOneArg(module_factory, spec) : nullptr;
    PyObject* loader = spec ? PyObject_GetAttrString(spec, "loader") : nullptr;
    const bool bindings_ok = module && std::all_of(impl_->calls.begin(), impl_->calls.end(), [&](const auto& ref) {
        return install_table_call(module, ref);
    });
    PyObject* executed = (loader && bindings_ok) ? PyObject_CallMethod(loader, "exec_module", "O", module) : nullptr;
    PyObject* callable = (executed && module)
        ? PyObject_GetAttrString(module, impl_->descriptor.callable_name.c_str()) : nullptr;
    bool ok = callable && PyCallable_Check(callable);
    if (!ok) set_error(error, python_error_text());
    Py_XDECREF(executed);
    Py_XDECREF(loader);
    Py_XDECREF(module_factory);
    Py_XDECREF(spec);
    Py_XDECREF(spec_factory);
    Py_XDECREF(util);
    if (ok) {
        impl_->module = module;
        impl_->callable = callable;
        impl_->initialized = true;
    } else {
        Py_XDECREF(callable);
        Py_XDECREF(module);
    }
    PyGILState_Release(gil);
    return ok;
}

void Interpreter::shutdown() noexcept {
    if (!impl_ || (!impl_->module && !impl_->callable)) return;
    if (!Py_IsInitialized()) {
        impl_->module = nullptr;
        impl_->callable = nullptr;
        impl_->initialized = false;
        return;
    }
    PyGILState_STATE gil = PyGILState_Ensure();
    Py_CLEAR(impl_->callable);
    Py_CLEAR(impl_->module);
    impl_->initialized = false;
    PyGILState_Release(gil);
}

bool Interpreter::execute(RawStackFrame& stack, std::string* error) {
    if (!initialize(error)) return false;
    for (const Port& port : impl_->descriptor.inputs) {
        if (is_bytes(port.type)) { set_error(error, "bytes ports run only through execute_tensor_stack"); return false; }
    }
    for (const Port& port : impl_->descriptor.outputs) {
        if (is_bytes(port.type)) { set_error(error, "bytes ports run only through execute_tensor_stack"); return false; }
    }
    const size_t input_count = impl_->descriptor.inputs.size();
    std::vector<NativeValue> inputs(input_count);
    // Stack top is the last declared argument. Validate all types before the
    // first pop so a type/arity refusal leaves the caller's frame untouched.
    size_t cursor = stack.byte_count;
    size_t output_bytes = 0;
    for (const Port& output : impl_->descriptor.outputs) {
        const ValueType* value_type = ValueTypeRegistry::global().get(registered_type(output.type));
        if (!value_type || value_type->size > stack.byte_capacity - output_bytes) {
            set_error(error, "invalid or oversized declared Python row output ABI");
            return false;
        }
        output_bytes += value_type->size;
    }
    for (size_t reverse = 0; reverse < input_count; ++reverse) {
        const Port& port = impl_->descriptor.inputs[input_count - 1 - reverse];
        const ValueTypeId tid = registered_type(port.type);
        const ValueType* value_type = ValueTypeRegistry::global().get(tid);
        if (!value_type || cursor < value_type->size || !stack.types_per_byte ||
            stack.types_per_byte[cursor - 1] != tid) {
            set_error(error, "stack arity/type mismatch at input port " + port.name);
            return false;
        }
        const size_t start = cursor - value_type->size;
        for (size_t byte = start; byte < cursor; ++byte) {
            if (stack.types_per_byte[byte] != tid) {
                set_error(error, "non-contiguous stack type at input port " + port.name);
                return false;
            }
        }
        cursor = start;
    }
    if (output_bytes > stack.byte_capacity - cursor) {
        set_error(error, "Python row outputs cannot fit after consuming declared inputs");
        return false;
    }
    size_t popped = 0;
    for (size_t reverse = 0; reverse < input_count; ++reverse) {
        const size_t index = input_count - 1 - reverse;
        if (!pop_value(stack, impl_->descriptor.inputs[index].type, inputs[index])) {
            for (size_t restore = input_count - popped; restore < input_count; ++restore) {
                push_value(stack, inputs[restore]);
            }
            set_error(error, "failed to pop validated Python row input");
            return false;
        }
        ++popped;
    }

    PyGILState_STATE gil = PyGILState_Ensure();
    PyObject* args = PyTuple_New(static_cast<Py_ssize_t>(input_count));
    bool ok = args != nullptr;
    for (size_t i = 0; ok && i < input_count; ++i) {
        PyObject* value = to_python(inputs[i]);
        if (!value) { ok = false; break; }
        PyTuple_SET_ITEM(args, static_cast<Py_ssize_t>(i), value); // steals value
    }
    PyObject* result = ok ? PyObject_CallObject(impl_->callable, args) : nullptr;
    Py_XDECREF(args);
    if (!result) {
        set_error(error, python_error_text());
        PyGILState_Release(gil);
        restore_inputs(stack, inputs);
        return false;
    }

    const size_t output_count = impl_->descriptor.outputs.size();
    std::vector<NativeValue> outputs(output_count);
    if (output_count == 0) {
        ok = (result == Py_None);
        if (!ok) set_error(error, "zero-output Python row must return None");
    } else if (output_count == 1) {
        ok = from_python(result, impl_->descriptor.outputs[0].type, outputs[0], error);
    } else if (!PyTuple_Check(result) || PyTuple_GET_SIZE(result) != static_cast<Py_ssize_t>(output_count)) {
        ok = false;
        set_error(error, "Python row result tuple arity does not match declared outputs");
    } else {
        for (size_t i = 0; ok && i < output_count; ++i) {
            ok = from_python(PyTuple_GET_ITEM(result, static_cast<Py_ssize_t>(i)),
                             impl_->descriptor.outputs[i].type, outputs[i], error);
        }
    }
    Py_DECREF(result);
    PyGILState_Release(gil);
    if (!ok) {
        restore_inputs(stack, inputs);
        return false;
    }
    for (const NativeValue& output : outputs) {
        if (!push_value(stack, output)) {
            // Capacity was preflighted above, so this indicates an invariant
            // failure rather than ordinary user input.
            set_error(error, "Python row output does not fit the RawStackFrame");
            return false;
        }
    }
    return true;
}

bool Interpreter::execute_tensor_stack(RawStackFrame& stack, std::string* error) {
    if (!initialize(error)) return false;
    const size_t input_count = impl_->descriptor.inputs.size();
    std::vector<nodus::tensors::AbstractTensorHandle> inputs(input_count);
    size_t popped = 0;
    for (size_t reverse = 0; reverse < input_count; ++reverse) {
        const size_t index = input_count - 1 - reverse;
        if (!raw_stack_pop_abstract_tensor(stack, inputs[index])) break;
        ++popped;
    }
    auto restore_inputs = [&]() {
        for (const auto& handle : inputs) {
            if (handle.id) raw_stack_push_abstract_tensor(stack, handle);
        }
    };
    // None of its inputs on the stack: the row was not asked this turn (a row before it puts its arguments there only
    // when it has an order), and it does nothing. Some but not all of them is a stack the row cannot read.
    if (popped == 0 && input_count > 0) return true;
    if (popped != input_count) {
        restore_inputs();
        set_error(error, "tensor stack arity/type mismatch for interpreted Python row");
        return false;
    }
    bool any_bytes = false;
    for (const Port& port : impl_->descriptor.inputs) any_bytes = any_bytes || is_bytes(port.type);
    for (const Port& port : impl_->descriptor.outputs) any_bytes = any_bytes || is_bytes(port.type);
    if (any_bytes) {
        if (!execute_bytes(inputs, stack, error)) { restore_inputs(); return false; }
        return true;
    }

    size_t input_bytes = 0;
    size_t output_bytes = 0;
    for (const Port& port : impl_->descriptor.inputs) {
        input_bytes += primitive_bytes(port.type);
    }
    for (const Port& port : impl_->descriptor.outputs) {
        output_bytes += primitive_bytes(port.type);
    }
    const size_t bridge_capacity = std::max<size_t>(
        64, std::max(input_bytes, output_bytes));
    RawStackFrame primitive{};
    if (!raw_stack_init_frame(primitive, bridge_capacity)) {
        restore_inputs();
        set_error(error, "could not allocate interpreted Python primitive bridge stack");
        return false;
    }
    auto release_primitive = [&]() {
        raw_stack_free_mask(primitive);
        if (primitive.backend) {
            gp_mem_backend_release(primitive.backend);
            primitive.backend = nullptr;
        }
    };
    for (size_t i = 0; i < input_count; ++i) {
        const PrimitiveType type = impl_->descriptor.inputs[i].type;
        const size_t bytes = primitive_bytes(type);
        NodusTensorDesc tensor{};
        NativeValue value;
        value.type = type;
        if (!bytes || nodus_tensor_describe(inputs[i].id, &tensor) != NODUS_OK ||
            tensor.dtype != tensor_dtype(type) || tensor.element_count != 1 ||
            nodus_tensor_read(inputs[i].id, 0, value.bytes.data(), bytes) !=
                static_cast<int64_t>(bytes) ||
            !push_value(primitive, value)) {
            release_primitive();
            restore_inputs();
            set_error(error, "interpreted Python row requires one scalar tensor of the declared dtype per input");
            return false;
        }
    }
    if (!execute(primitive, error)) {
        release_primitive();
        restore_inputs();
        return false;
    }

    const size_t output_count = impl_->descriptor.outputs.size();
    std::vector<NativeValue> values(output_count);
    for (size_t reverse = 0; reverse < output_count; ++reverse) {
        const size_t index = output_count - 1 - reverse;
        if (!pop_value(primitive, impl_->descriptor.outputs[index].type,
                       values[index])) {
            release_primitive();
            restore_inputs();
            set_error(error, "interpreted Python row output bridge mismatch");
            return false;
        }
    }
    release_primitive();

    std::vector<nodus::tensors::AbstractTensorHandle> outputs(output_count);
    for (size_t i = 0; i < output_count; ++i) {
        const PrimitiveType type = impl_->descriptor.outputs[i].type;
        const size_t bytes = primitive_bytes(type);
        outputs[i].id = nodus_tensor_create(tensor_dtype(type), 0, nullptr);
        if (!outputs[i].id ||
            nodus_tensor_write(outputs[i].id, 0, values[i].bytes.data(), bytes) !=
                static_cast<int64_t>(bytes)) {
            for (auto& output : outputs) if (output.id) nodus_tensor_destroy(output.id);
            restore_inputs();
            set_error(error, "could not materialize interpreted Python row tensor output");
            return false;
        }
    }
    size_t pushed = 0;
    for (const auto& output : outputs) {
        if (!raw_stack_push_abstract_tensor(stack, output)) {
            for (size_t i = 0; i < pushed; ++i) {
                nodus::tensors::AbstractTensorHandle undo{};
                if (raw_stack_pop_abstract_tensor(stack, undo)) nodus_tensor_destroy(undo.id);
            }
            for (size_t i = pushed; i < outputs.size(); ++i) {
                nodus_tensor_destroy(outputs[i].id);
            }
            restore_inputs();
            set_error(error, "interpreted Python row tensor outputs do not fit the row stack");
            return false;
        }
        ++pushed;
    }
    return true;
}

// The ABI v2 bridge also serves table fields. It reads every argument before
// entering Python and converts every result before the caller publishes any.
static bool call_values(PyObject* callable, const Descriptor& d,
                        const std::vector<std::span<const uint8_t>>& inputs,
                        std::vector<std::vector<uint8_t>>& outputs, std::string* error) {
    const size_t output_count = d.outputs.size();
    outputs.resize(output_count);
    PyGILState_STATE gil = PyGILState_Ensure();
    PyObject* args = PyTuple_New(static_cast<Py_ssize_t>(inputs.size()));
    bool ok = args != nullptr;
    for (size_t i = 0; ok && i < inputs.size(); ++i) {
        const auto type = d.inputs[i].type;
        auto payload = inputs[i];
        PyObject* v = nullptr;
        if (is_bytes(type)) {
            v = PyBytes_FromStringAndSize(reinterpret_cast<const char*>(payload.data()),
                                         static_cast<Py_ssize_t>(payload.size()));
        } else {
            NativeValue value{};
            value.type = type;
            std::memcpy(value.bytes.data(), payload.data(), payload.size());
            v = to_python(value);
        }
        if (!v) { ok = false; break; }
        PyTuple_SET_ITEM(args, static_cast<Py_ssize_t>(i), v);   // steals v
    }
    PyObject* result = ok ? PyObject_CallObject(callable, args) : nullptr;
    Py_XDECREF(args);
    if (!result) {
        set_error(error, python_error_text());
        PyGILState_Release(gil);
        return false;
    }
    auto take = [&](PyObject* object, size_t i) -> bool {
        const auto type = d.outputs[i].type;
        if (!is_bytes(type)) {
            NativeValue value{};
            if (!from_python(object,type,value,error)) return false;
            outputs[i].assign(value.bytes.data(),value.bytes.data()+primitive_bytes(type));
            return true;
        }
        Py_buffer view{};
        if (PyObject_GetBuffer(object, &view, PyBUF_SIMPLE) != 0) {
            PyErr_Clear();
            set_error(error, "bytes output " + d.outputs[i].name + " is not bytes-like");
            return false;
        }
        const auto* p = static_cast<const uint8_t*>(view.buf);
        if (view.len) outputs[i].assign(p,p+view.len);
        PyBuffer_Release(&view);
        return true;
    };
    if (output_count == 0) {
        ok = result == Py_None;
        if (!ok) set_error(error, "zero-output Python row must return None");
    } else if (output_count == 1) {
        ok = take(result, 0);
    } else if (!PyTuple_Check(result) || PyTuple_GET_SIZE(result) != static_cast<Py_ssize_t>(output_count)) {
        ok = false;
        set_error(error, "Python row result tuple arity does not match declared outputs");
    } else {
        for (size_t i = 0; ok && i < output_count; ++i) ok = take(PyTuple_GET_ITEM(result, static_cast<Py_ssize_t>(i)), i);
    }
    Py_DECREF(result);
    PyGILState_Release(gil);
    return ok;
}

Interpreter::TableResult Interpreter::execute_table(const ToolTableObject& object, std::string* error) {
    if (!object.field) return TableResult::Unbound;
    const auto& d = impl_->descriptor;
    size_t found = 0;
    auto field = [&](const Port& port) -> std::span<uint8_t> {
        uint64_t count = 0;
        const char* storage = nullptr;
        auto* data = static_cast<uint8_t*>(object.field(object.host,port.name.c_str(),&count,&storage));
        if (!data) return {};
        ++found;
        if (is_bytes(port.type)) {
            // A bytes port takes the field's whole memory, whatever numbers another row reads there.
            PrimitiveType kind{};
            const size_t width = !storage ? 0 : !std::strcmp(storage,"uint8") ? 1
                : parse_primitive_type(storage,kind) && !is_bytes(kind) ? primitive_bytes(kind) : 0;
            if (!width || count > static_cast<uint64_t>(std::numeric_limits<Py_ssize_t>::max())/width) return {};
            return {data,static_cast<size_t>(count)*width};
        }
        if (!storage || std::strcmp(storage,primitive_type_name(port.type)) || count != 1) return {};
        return {data,primitive_bytes(port.type)};
    };
    std::vector<std::span<const uint8_t>> inputs;
    std::vector<std::span<uint8_t>> outputs;
    for (const auto& port : d.inputs) inputs.push_back(field(port));
    for (const auto& port : d.outputs) outputs.push_back(field(port));
    if (!found) return TableResult::Unbound;
    for (size_t i = 0; i < inputs.size(); ++i) {
        if (!inputs[i].empty()) continue;
        set_error(error,"missing or incompatible table input " + d.inputs[i].name);
        return TableResult::Refused;
    }
    for (size_t i = 0; i < outputs.size(); ++i) {
        if (!outputs[i].empty()) continue;
        set_error(error,"missing or incompatible table output " + d.outputs[i].name);
        return TableResult::Refused;
    }
    std::vector<std::vector<uint8_t>> values;
    if (!initialize(error)) return TableResult::Refused;
    bool ok = false;
    if (impl_->calls.empty()) {
        ok = call_values(impl_->callable,d,inputs,values,error);
    } else {
        PyGILState_STATE gil = PyGILState_Ensure();
        if (impl_->calls.front()->table) {
            set_error(error, "Python row already has an active table turn");
        } else {
            for (const auto& ref : impl_->calls) {
                ref->table = &object;
                ref->thread = PyThread_get_thread_ident();
            }
            ok = call_values(impl_->callable,d,inputs,values,error);
            for (const auto& ref : impl_->calls) ref->table = nullptr;
        }
        PyGILState_Release(gil);
    }
    if (!ok) return TableResult::Refused;
    for (size_t i = 0; i < outputs.size(); ++i) {
        if (values[i].size() == outputs[i].size()) continue;
        set_error(error,"Python row result does not fit table field " + d.outputs[i].name);
        return TableResult::Refused;
    }
    for (size_t i = 0; i < outputs.size(); ++i)
        std::memcpy(outputs[i].data(),values[i].data(),values[i].size());
    return TableResult::Executed;
}

// ABI v2 reads the borrowed tensors and returns whole new tensors. Refusal
// leaves the stack for the caller to restore.
bool Interpreter::execute_bytes(const std::vector<nodus::tensors::AbstractTensorHandle>& inputs, RawStackFrame& stack,
                                std::string* error) {
    const auto& d = impl_->descriptor;
    std::vector<std::vector<uint8_t>> input_bytes(inputs.size());
    std::vector<std::span<const uint8_t>> views;
    for (size_t i = 0; i < inputs.size(); ++i) {
        NodusTensorDesc t{};
        if (!inputs[i].id || nodus_tensor_describe(inputs[i].id, &t) != NODUS_OK) {
            set_error(error,"interpreted Python row input " + d.inputs[i].name + " is not a tensor");
            return false;
        }
        const auto type = d.inputs[i].type;
        const bool bytes = is_bytes(type);
        if (t.dtype != tensor_dtype(type) ||
            (bytes ? t.total_bytes > std::numeric_limits<Py_ssize_t>::max() : t.element_count != 1)) {
            set_error(error,"tensor input " + d.inputs[i].name + " does not match its declared type");
            return false;
        }
        auto& payload = input_bytes[i];
        payload.resize(bytes ? static_cast<size_t>(t.total_bytes) : primitive_bytes(type));
        if (!payload.empty() && nodus_tensor_read(inputs[i].id,0,payload.data(),payload.size()) !=
                                static_cast<int64_t>(payload.size())) {
            set_error(error,"could not read tensor input " + d.inputs[i].name);
            return false;
        }
        views.emplace_back(payload);
    }
    std::vector<std::vector<uint8_t>> output_bytes;
    if (!call_values(impl_->callable,d,views,output_bytes,error)) return false;
    std::vector<nodus::tensors::AbstractTensorHandle> outputs;
    for (size_t i = 0; i < output_bytes.size(); ++i) {
        const auto& payload = output_bytes[i];
        if (payload.empty()) continue;                    // an empty bytes result pushes nothing
        const auto type = d.outputs[i].type;
        const uint64_t shape[1] = {static_cast<uint64_t>(payload.size())};
        uint64_t id = is_bytes(type) ? nodus_tensor_create(NODUS_DTYPE_U8,1,shape)
                                     : nodus_tensor_create(tensor_dtype(type),0,nullptr);
        if (id && nodus_tensor_write(id,0,payload.data(),payload.size()) != static_cast<int64_t>(payload.size())) {
            nodus_tensor_destroy(id);
            id = 0;
        }
        if (!id) {
            for (auto& o : outputs) nodus_tensor_destroy(o.id);
            set_error(error, "could not materialize Python row output " + d.outputs[i].name);
            return false;
        }
        outputs.push_back(nodus::tensors::AbstractTensorHandle{id});
    }
    for (size_t i = 0; i < outputs.size(); ++i) {
        if (!raw_stack_push_abstract_tensor(stack, outputs[i])) {
            for (size_t k = 0; k < i; ++k) { nodus::tensors::AbstractTensorHandle undo{}; raw_stack_pop_abstract_tensor(stack, undo); }
            for (auto& o : outputs) nodus_tensor_destroy(o.id);
            set_error(error, "Python row outputs do not fit the row stack");
            return false;
        }
    }
    return true;
}

const Descriptor& Interpreter::descriptor() const noexcept { return impl_->descriptor; }

} // namespace nodus::python_row
