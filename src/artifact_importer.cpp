#include "artifact_importer.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

// ===========================================================================
// PLATFORM REGION (host process): the one place this file calls the OS to load a library. The wrapper sources this
// file generates carry their own generated platform region (see emit_scalar_loader_region /
// emit_buffer_loader_region below).
// ===========================================================================
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace importer_platform {
// Loads `absolute` the way the wrapper will and checks it exports `entry`.
inline bool probe_entry_symbol(const fs::path& absolute, const std::string& entry, std::string* err) {
    HMODULE module = LoadLibraryExA(
        absolute.string().c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!module) {
        *err = "artifact cannot be loaded (Windows error " +
               std::to_string(GetLastError()) + "): " + absolute.generic_string();
        return false;
    }
    const bool found = GetProcAddress(module, entry.c_str()) != nullptr;
    FreeLibrary(module);
    if (!found) {
        *err = "artifact does not export declared buffer entry '" + entry + "'";
        return false;
    }
    return true;
}
}  // namespace importer_platform
#else
#include <dlfcn.h>

namespace importer_platform {
// Loads `absolute` the way the wrapper will and checks it exports `entry`.
inline bool probe_entry_symbol(const fs::path& absolute, const std::string& entry, std::string* err) {
    void* module = dlopen(absolute.string().c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!module) {
        const char* why = dlerror();
        *err = std::string("artifact cannot be loaded (") + (why ? why : "dlopen failed") + "): " +
               absolute.generic_string();
        return false;
    }
    const bool found = dlsym(module, entry.c_str()) != nullptr;
    dlclose(module);
    if (!found) {
        *err = "artifact does not export declared buffer entry '" + entry + "'";
        return false;
    }
    return true;
}
}  // namespace importer_platform
#endif
// ===========================================================================
// END PLATFORM REGION (host process)
// ===========================================================================

namespace {

// ---------------------------------------------------------------------------
// turing-compiled-program-api-v1 subset reader.
//
// The descriptor is emitted by yaml.safe_dump(sort_keys=False) from
// turing/src/compiler/compiled_program_api.py. This reads exactly the shape
// that serializer produces (2-space block indentation, "- " list items,
// "key: value" scalars) for the fields wrapper generation needs; it is not a
// general YAML parser and refuses documents that don't carry the v1 schema
// line, so a format drift fails loudly here instead of mis-parsing.
// ---------------------------------------------------------------------------

struct ApiParameter {
    std::string name;
    std::string role;     // "extent" | "input" | "output"
    std::string dtype;
    std::string c_type;
    std::string passing;  // "value" | "reference"
    std::string source_name;
    std::vector<int64_t> shape;
};

struct ApiEntryPoint {
    std::string name;
    std::string symbol;
    std::string kind;     // "control" | "numerical" | "region"
    std::vector<ApiParameter> parameters;
};

struct ApiRuntimeDependency {
    std::string name;
    std::string path;
};

struct ApiDoc {
    std::string module;
    std::string language;
    std::string entry;
    std::vector<ApiEntryPoint> entry_points;
    // metadata.runtime_dependencies -- packed by the producer at compile
    // time (the toolchain knows its own support DLLs; error register E15).
    std::vector<ApiRuntimeDependency> runtime_dependencies;
    bool private_cpython_runtime = false;
};

struct BufferValue {
    enum class Role { Input, Output, Workspace };
    Role role = Role::Input;
    std::string ssa_id;
    std::string dtype;
    int32_t nodus_dtype = 0;
    std::vector<uint64_t> shape;
    std::vector<bool> dynamic_shape;
    std::vector<std::string> shape_source;
    std::vector<uint32_t> shape_source_axis;
    std::string column;   // the request's column this value is (a COLUMN record), empty when none was given
    int32_t port_dtype = 0;      // a PORT record: the row's port is this dtype and the program's buffer is nodus_dtype
    std::string passed_from;     // a PASS record: this output is that input's value; the program has no buffer for it
    bool bytes = false;          // PORT "bytes": the port is a uint8 tensor or a field's memory; the program has an i64 for each byte
    std::string length;          // LENGTH, OWNED: the cell that says how long a bytes output is
    std::string capacity;        // OWNED: the program made the output's memory, this long, and its buffer holds the address
    bool unused = false;         // UNUSED: an input the program has no buffer for
    int32_t port() const { return port_dtype ? port_dtype : nodus_dtype; }
    bool carried() const { return port_dtype != 0 || !passed_from.empty(); }   // taken to its port after the call
};

struct BufferExtent {
    enum class Kind { Axis, ElementCount, Rank };
    std::string ssa_id;
    Kind kind = Kind::Axis;
    uint32_t axis = 0;
};

struct BufferAbiDoc {
    int version = 1;
    std::string backend;
    std::string extent_dtype;
    std::string tool_id;
    std::string tool_name;
    std::string entry;
    std::vector<BufferValue> values;
    std::vector<std::string> buffer_order;
    std::vector<BufferExtent> extent_order;
    std::string release;         // gives the memory of OWNED outputs back to the program
};

std::string lowercase(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

int32_t buffer_dtype_id(const std::string& spelling) {
    const std::string dtype = lowercase(spelling);
    if (dtype == "f32" || dtype == "float32") return 1;
    if (dtype == "f64" || dtype == "float64") return 2;
    if (dtype == "i8" || dtype == "int8") return 3;
    if (dtype == "i16" || dtype == "int16") return 4;
    if (dtype == "i32" || dtype == "int32") return 5;
    if (dtype == "i64" || dtype == "int64") return 6;
    if (dtype == "u8" || dtype == "uint8") return 7;
    if (dtype == "u16" || dtype == "uint16") return 12;
    if (dtype == "u32" || dtype == "uint32") return 13;
    if (dtype == "u64" || dtype == "uint64") return 14;
    if (dtype == "bool") return 15;
    return 0;
}

// Whether a port of one dtype can be given a program's value of another (a PORT record).
bool port_takes(int32_t port, int32_t value) {
    const auto real = [](int32_t d) { return d == 1 || d == 2; };
    return port != 0 && value != 0 && port != 15 && (real(port) || !real(value));
}

const BufferValue* find_buffer_value(const BufferAbiDoc& doc, const std::string& ssa_id) {
    for (const auto& value : doc.values) {
        if (value.ssa_id == ssa_id) return &value;
    }
    return nullptr;
}

BufferValue* find_buffer_value(BufferAbiDoc& doc, const std::string& ssa_id) {
    for (auto& value : doc.values) {
        if (value.ssa_id == ssa_id) return &value;
    }
    return nullptr;
}

size_t buffer_value_index(const BufferAbiDoc& doc, const std::string& ssa_id) {
    for (size_t i = 0; i < doc.values.size(); ++i) {
        if (doc.values[i].ssa_id == ssa_id) return i;
    }
    return doc.values.size();
}

bool parse_buffer_abi(const fs::path& path, BufferAbiDoc* out, std::string* err) {
    std::ifstream ifs(path);
    if (!ifs.good()) {
        *err = "cannot open " + path.generic_string();
        return false;
    }
    std::string line;
    if (!std::getline(ifs, line) ||
        (line != "NODUS BUFFER ABI V1" && line != "NODUS BUFFER ABI V2")) {
        *err = "not a NODUS BUFFER ABI V1/V2 descriptor";
        return false;
    }
    BufferAbiDoc doc;
    doc.version = line == "NODUS BUFFER ABI V2" ? 2 : 1;
    size_t line_no = 1;
    while (std::getline(ifs, line)) {
        ++line_no;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t first = line.find_first_not_of(" \t");
        if (first == std::string::npos || line[first] == '#') continue;
        std::istringstream ss(line.substr(first));
        std::string tag;
        ss >> tag;
        if (tag == "BACKEND") {
            ss >> std::quoted(doc.backend);
            if (!ss) ss.clear(), ss.str(line.substr(first + tag.size())), ss >> doc.backend;
        } else if (tag == "EXTENT_DTYPE") {
            ss >> std::quoted(doc.extent_dtype);
        } else if (tag == "TOOL") {
            ss >> std::quoted(doc.tool_id) >> std::quoted(doc.tool_name);
        } else if (tag == "ENTRY") {
            ss >> std::quoted(doc.entry);
            if (!ss) ss.clear(), ss.str(line.substr(first + tag.size())), ss >> doc.entry;
        } else if (tag == "VALUE") {
            std::string role;
            BufferValue value;
            int64_t rank = -1;
            ss >> role >> std::quoted(value.ssa_id) >> std::quoted(value.dtype) >> rank;
            if (role == "INPUT") value.role = BufferValue::Role::Input;
            else if (role == "OUTPUT") value.role = BufferValue::Role::Output;
            else if (role == "WORKSPACE") value.role = BufferValue::Role::Workspace;
            else {
                *err = "line " + std::to_string(line_no) + ": VALUE role must be INPUT, OUTPUT, or WORKSPACE";
                return false;
            }
            if (!ss || value.ssa_id.empty() || rank < 0 || rank > 8) {
                *err = "line " + std::to_string(line_no) + ": malformed VALUE or unsupported rank";
                return false;
            }
            value.nodus_dtype = buffer_dtype_id(value.dtype);
            if (value.nodus_dtype == 0) {
                *err = "line " + std::to_string(line_no) + ": unsupported dtype '" + value.dtype + "'";
                return false;
            }
            for (int64_t i = 0; i < rank; ++i) {
                std::string dim;
                if (!(ss >> dim)) {
                    *err = "line " + std::to_string(line_no) + ": missing VALUE extent";
                    return false;
                }
                if (dim == "?") {
                    if (doc.version < 2) {
                        *err = "line " + std::to_string(line_no) + ": dynamic extent requires V2";
                        return false;
                    }
                    value.shape.push_back(0);
                    value.dynamic_shape.push_back(true);
                } else {
                    try {
                        const auto parsed = std::stoll(dim);
                        if (parsed <= 0) throw std::out_of_range("extent");
                        value.shape.push_back(static_cast<uint64_t>(parsed));
                        value.dynamic_shape.push_back(false);
                    } catch (...) {
                        *err = "line " + std::to_string(line_no) + ": invalid VALUE extent '" + dim + "'";
                        return false;
                    }
                }
                value.shape_source.emplace_back();
                value.shape_source_axis.push_back(0);
            }
            std::string trailing;
            if (ss >> trailing) {
                *err = "line " + std::to_string(line_no) + ": trailing VALUE fields";
                return false;
            }
            if (find_buffer_value(doc, value.ssa_id)) {
                *err = "line " + std::to_string(line_no) + ": duplicate SSA value '" + value.ssa_id + "'";
                return false;
            }
            doc.values.push_back(std::move(value));
        } else if (tag == "COLUMN") {
            // COLUMN "<ssa id>" "<column name>": which named column a value is. A table given a representative class
            // gives the row the object's field of that name (the wrapper's object mode).
            std::string id, column;
            ss >> std::quoted(id) >> std::quoted(column);
            BufferValue* value = find_buffer_value(doc, id);
            std::string trailing;
            if (!ss || column.empty() || !value || !value->column.empty() || (ss >> trailing)) {
                *err = "line " + std::to_string(line_no) + ": malformed COLUMN (it follows its VALUE, once)";
                return false;
            }
            value->column = column;
        } else if (tag == "PORT") {
            // PORT "<ssa id>" "<dtype>": an OUTPUT whose port has another dtype than the program's buffer, taken there as
            // a Python row's result is (python_row_tool.cpp from_python): any number to a float, an integer to an
            // integer that can hold it, and nothing else. PORT "<ssa id>" "bytes": an INPUT or OUTPUT of i64 that is bytes.
            std::string id, dtype, trailing;
            ss >> std::quoted(id) >> std::quoted(dtype);
            BufferValue* value = find_buffer_value(doc, id);
            if (doc.version >= 2 && ss && dtype == "bytes" && value && !value->bytes && !value->port_dtype &&
                value->role != BufferValue::Role::Workspace && value->nodus_dtype == 6 && value->shape.size() == 1 && !(ss >> trailing)) {
                value->bytes = true;
                continue;
            }
            const int32_t port = buffer_dtype_id(dtype);
            if (doc.version < 2 || !ss || !value || value->role != BufferValue::Role::Output || value->port_dtype ||
                !port_takes(port, value->nodus_dtype) || (ss >> trailing)) {
                *err = "line " + std::to_string(line_no) + ": malformed PORT (an OUTPUT's port dtype, once, that can take its value)";
                return false;
            }
            value->port_dtype = port;
        } else if (tag == "PASS") {
            // PASS "<output id>" FROM "<id>": the row gives an input back, or one result twice, and the program has one
            // buffer for both.
            std::string id, from, source, trailing;
            ss >> std::quoted(id) >> from >> std::quoted(source);
            BufferValue* value = find_buffer_value(doc, id);
            const BufferValue* input = find_buffer_value(doc, source);
            if (doc.version < 2 || !ss || from != "FROM" || !value || !input || value->role != BufferValue::Role::Output ||
                input->role == BufferValue::Role::Workspace || !input->passed_from.empty() || !value->passed_from.empty() ||
                value->nodus_dtype != input->nodus_dtype || value->shape != input->shape ||
                (!input->bytes && std::count(input->dynamic_shape.begin(), input->dynamic_shape.end(), true)) || (ss >> trailing)) {
                *err = "line " + std::to_string(line_no) + ": malformed PASS (an OUTPUT and the value of its dtype and fixed shape)";
                return false;
            }
            value->passed_from = source;
        } else if (tag == "LENGTH" || tag == "OWNED") {
            // LENGTH "<output id>" FROM "<cell id>": how long a bytes output is, of the room its shape gives it.
            // OWNED "<output id>" LENGTH "<cell id>" CAPACITY "<cell id>": its buffer is the address of the program's own memory.
            std::string id, word, length, capacity, trailing;
            ss >> std::quoted(id) >> word >> std::quoted(length);
            bool good = static_cast<bool>(ss) && word == (tag == "LENGTH" ? "FROM" : "LENGTH");
            if (tag == "OWNED") { ss >> word >> std::quoted(capacity); good = good && ss && word == "CAPACITY"; }
            BufferValue* value = find_buffer_value(doc, id);
            const auto cell = [&](const std::string& name) {
                const BufferValue* c = find_buffer_value(doc, name);
                return c && c->role == BufferValue::Role::Workspace && c->nodus_dtype == 6 &&
                       std::all_of(c->shape.begin(), c->shape.end(), [](uint64_t n) { return n == 1; });
            };
            if (doc.version < 2 || !good || !value || value->role != BufferValue::Role::Output || !value->bytes || !value->passed_from.empty() ||
                !value->length.empty() || !cell(length) || (tag == "OWNED" && !cell(capacity)) || (ss >> trailing)) {
                *err = "line " + std::to_string(line_no) + ": malformed " + tag + " (a bytes OUTPUT, after its PORT, once, and i64 cells of the program)";
                return false;
            }
            value->length = length;
            value->capacity = capacity;
        } else if (tag == "UNUSED") {
            std::string id, trailing;
            ss >> std::quoted(id);
            BufferValue* value = find_buffer_value(doc, id);
            if (doc.version < 2 || !ss || !value || value->role != BufferValue::Role::Input || (ss >> trailing)) {
                *err = "line " + std::to_string(line_no) + ": malformed UNUSED (an INPUT the program does not take)";
                return false;
            }
            value->unused = true;
        } else if (tag == "RELEASE") {
            ss >> std::quoted(doc.release);
        } else if (tag == "BUFFER") {
            std::string id;
            ss >> std::quoted(id);
            if (!ss || id.empty()) {
                *err = "line " + std::to_string(line_no) + ": malformed BUFFER";
                return false;
            }
            doc.buffer_order.push_back(std::move(id));
        } else if (tag == "EXTENT") {
            BufferExtent extent;
            std::string selector;
            ss >> std::quoted(extent.ssa_id) >> selector;
            if (!ss || extent.ssa_id.empty() || selector.empty()) {
                *err = "line " + std::to_string(line_no) + ": malformed EXTENT";
                return false;
            }
            const std::string normalized = lowercase(selector);
            if (normalized == "element_count" || normalized == "numel") {
                extent.kind = BufferExtent::Kind::ElementCount;
            } else if (normalized == "rank") {
                extent.kind = BufferExtent::Kind::Rank;
            } else {
                try {
                    size_t consumed = 0;
                    const long long axis = std::stoll(selector, &consumed, 10);
                    if (consumed != selector.size() || axis < 0 ||
                        static_cast<unsigned long long>(axis) >
                            std::numeric_limits<uint32_t>::max()) {
                        throw std::out_of_range("extent axis");
                    }
                    extent.kind = BufferExtent::Kind::Axis;
                    extent.axis = static_cast<uint32_t>(axis);
                } catch (const std::exception&) {
                    *err = "line " + std::to_string(line_no) +
                           ": unknown EXTENT selector '" + selector + "'";
                    return false;
                }
            }
            std::string trailing;
            if (ss >> trailing) {
                *err = "line " + std::to_string(line_no) + ": trailing EXTENT fields";
                return false;
            }
            doc.extent_order.push_back(std::move(extent));
        } else if (tag == "SHAPE") {
            if (doc.version < 2) {
                *err = "line " + std::to_string(line_no) + ": SHAPE requires V2";
                return false;
            }
            std::string target;
            std::string from;
            std::string source;
            int64_t target_axis = -1;
            int64_t source_axis = -1;
            ss >> std::quoted(target) >> target_axis >> from
               >> std::quoted(source) >> source_axis;
            BufferValue* value = find_buffer_value(doc, target);
            if (!ss || from != "FROM" || !value || target_axis < 0 ||
                static_cast<size_t>(target_axis) >= value->shape.size() ||
                source.empty() || source_axis < 0 ||
                !value->dynamic_shape[static_cast<size_t>(target_axis)] ||
                !value->shape_source[static_cast<size_t>(target_axis)].empty()) {
                *err = "line " + std::to_string(line_no) + ": malformed SHAPE";
                return false;
            }
            std::string trailing;
            if (ss >> trailing) {
                *err = "line " + std::to_string(line_no) + ": trailing SHAPE fields";
                return false;
            }
            value->shape_source[static_cast<size_t>(target_axis)] = source;
            value->shape_source_axis[static_cast<size_t>(target_axis)] =
                static_cast<uint32_t>(source_axis);
        } else {
            *err = "line " + std::to_string(line_no) + ": unknown record '" + tag + "'";
            return false;
        }
    }

    doc.backend = lowercase(doc.backend);
    if (doc.backend != "c" && doc.backend != "llvm") {
        *err = "backend must be 'c' or 'llvm'";
        return false;
    }
    doc.extent_dtype = lowercase(doc.extent_dtype);
    const std::string required_extent_dtype = doc.backend == "llvm" ? "i32" : "i64";
    if (doc.extent_dtype != required_extent_dtype) {
        *err = "EXTENT_DTYPE must be '" + required_extent_dtype + "' for backend '" +
               doc.backend + "'";
        return false;
    }
    if (doc.tool_id.empty() || doc.tool_name.empty() || doc.entry.empty()) {
        *err = "descriptor requires BACKEND, TOOL id/name, and ENTRY";
        return false;
    }
    if (doc.tool_id.find_first_of(" \t\r\n\"") != std::string::npos) {
        *err = "TOOL id must be a non-whitespace manifest token";
        return false;
    }
    size_t input_count = 0;
    size_t output_count = 0;
    for (const auto& value : doc.values) {
        if (value.role == BufferValue::Role::Input) ++input_count;
        else if (value.role == BufferValue::Role::Output) ++output_count;
    }
    if (output_count == 0) {
        *err = "descriptor requires at least one OUTPUT value";
        return false;
    }
    const auto apart = std::count_if(doc.values.begin(), doc.values.end(), [](const BufferValue& v) { return v.unused || !v.passed_from.empty(); });
    if (doc.buffer_order.size() + static_cast<size_t>(apart) != doc.values.size()) {
        *err = "BUFFER order must name every VALUE that is not passed or unused exactly once";
        return false;
    }
    std::vector<std::string> seen;
    for (const auto& id : doc.buffer_order) {
        if (const auto* value = find_buffer_value(doc, id); !value || value->unused || !value->passed_from.empty()) {
            *err = "BUFFER names unknown SSA value '" + id + "'";
            return false;
        }
        if (std::find(seen.begin(), seen.end(), id) != seen.end()) {
            *err = "BUFFER repeats SSA value '" + id + "'";
            return false;
        }
        seen.push_back(id);
    }
    for (const auto& extent : doc.extent_order) {
        const BufferValue* value = find_buffer_value(doc, extent.ssa_id);
        if (!value || (extent.kind == BufferExtent::Kind::Axis &&
                       extent.axis >= value->shape.size())) {
            *err = "EXTENT references unknown value or invalid selector for '" +
                   extent.ssa_id + "'";
            return false;
        }
    }
    for (auto& value : doc.values) {
        for (size_t axis = 0; axis < value.shape.size(); ++axis) {
            if (!value.dynamic_shape[axis] || !value.capacity.empty() || !value.passed_from.empty()) continue;
            if (value.role == BufferValue::Role::Input &&
                value.shape_source[axis].empty()) {
                value.shape_source[axis] = value.ssa_id;
                value.shape_source_axis[axis] = static_cast<uint32_t>(axis);
            }
            const BufferValue* source = find_buffer_value(doc, value.shape_source[axis]);
            if (!source || source->role != BufferValue::Role::Input ||
                value.shape_source_axis[axis] >= source->shape.size()) {
                *err = "dynamic shape for '" + value.ssa_id + "' axis " +
                       std::to_string(axis) + " lacks a valid input extent source";
                return false;
            }
        }
    }
    (void)input_count;
    if (std::any_of(doc.values.begin(), doc.values.end(), [](const BufferValue& v) { return v.bytes; })) {
        for (const auto& value : doc.values) {           // the rows of compiled_payloads.h: numbers and bytes, and the program's cells
            const bool whole = value.role == BufferValue::Role::Workspace || value.bytes || value.shape.empty();
            const BufferValue* from = value.passed_from.empty() ? nullptr : find_buffer_value(doc, value.passed_from);
            if (!whole || value.nodus_dtype == 0 || (value.role == BufferValue::Role::Workspace && std::count(value.dynamic_shape.begin(), value.dynamic_shape.end(), true)) ||
                (from && from->bytes != value.bytes)) {
                *err = "'" + value.ssa_id + "' is no number, bytes or cell of a row with a bytes port";
                return false;
            }
        }
    }
    if (doc.release.empty() != std::none_of(doc.values.begin(), doc.values.end(), [](const BufferValue& v) { return !v.capacity.empty(); })) {
        *err = "RELEASE goes with an OWNED output, and an OWNED output with a RELEASE";
        return false;
    }
    *out = std::move(doc);
    return true;
}

size_t indent_of(const std::string& line) {
    size_t i = 0;
    while (i < line.size() && line[i] == ' ') ++i;
    return i;
}

std::string scalar_value(const std::string& line) {
    auto pos = line.find(':');
    if (pos == std::string::npos) return {};
    std::string v = line.substr(pos + 1);
    while (!v.empty() && (v.front() == ' ')) v.erase(v.begin());
    while (!v.empty() && (v.back() == '\r' || v.back() == ' ')) v.pop_back();
    // strip a single layer of quoting if present
    if (v.size() >= 2 && ((v.front() == '\'' && v.back() == '\'') ||
                          (v.front() == '"' && v.back() == '"'))) {
        v = v.substr(1, v.size() - 2);
    }
    return v;
}

std::string scalar_key(const std::string& line) {
    auto pos = line.find(':');
    if (pos == std::string::npos) return {};
    std::string k = line.substr(0, pos);
    while (!k.empty() && k.front() == ' ') k.erase(k.begin());
    if (!k.empty() && k.rfind("- ", 0) == 0) k = k.substr(2);
    return k;
}

bool parse_api_yaml(const fs::path& path, ApiDoc* out, std::string* err) {
    std::ifstream ifs(path);
    if (!ifs.good()) {
        *err = "cannot open " + path.generic_string();
        return false;
    }
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(ifs, line)) lines.push_back(line);
    if (lines.empty() || scalar_key(lines[0]) != "schema" ||
        scalar_value(lines[0]) != "turing-compiled-program-api-v1") {
        *err = "not a turing-compiled-program-api-v1 document";
        return false;
    }

    ApiDoc doc;
    // Pass 1: top-level scalars.
    for (const auto& l : lines) {
        if (indent_of(l) != 0) continue;
        const std::string key = scalar_key(l);
        if (key == "module") doc.module = scalar_value(l);
        else if (key == "language") doc.language = scalar_value(l);
        else if (key == "entry") doc.entry = scalar_value(l);
    }
    // Pass 1b: metadata.runtime_dependencies block:
    //   metadata:
    //     runtime_dependencies:
    //     - name: libgfortran-5.dll
    //       path: C:/msys64/mingw64/bin/libgfortran-5.dll
    {
        size_t m = 0;
        while (m < lines.size() &&
               !(indent_of(lines[m]) == 0 && scalar_key(lines[m]) == "metadata")) {
            ++m;
        }
        if (m < lines.size()) {
            ++m;
            bool in_deps = false, in_private_python = false;
            ApiRuntimeDependency* dep = nullptr;
            for (; m < lines.size(); ++m) {
                const std::string& l = lines[m];
                if (l.empty()) continue;
                const size_t ind = indent_of(l);
                if (ind == 0) break; // metadata block ended
                const bool is_item = l.compare(ind, 2, "- ") == 0;
                const std::string key = scalar_key(l);
                if (ind == 2 && !is_item) {
                    in_deps = (key == "runtime_dependencies");
                    in_private_python = (key == "private_cpython_runtime");
                    dep = nullptr;
                    continue;
                }
                if (in_private_python && ind == 4 && key == "schema" &&
                    scalar_value(l) == "turing.private-cpython-runtime.v1")
                    doc.private_cpython_runtime = true;
                if (!in_deps) continue;
                if (ind == 2 && is_item) {
                    doc.runtime_dependencies.emplace_back();
                    dep = &doc.runtime_dependencies.back();
                    if (key == "name") dep->name = scalar_value(l);
                    else if (key == "path") dep->path = scalar_value(l);
                    continue;
                }
                if (ind == 4 && dep) {
                    if (key == "name") dep->name = scalar_value(l);
                    else if (key == "path") dep->path = scalar_value(l);
                }
            }
        }
    }
    // Pass 2: entry_points block. Layout emitted by safe_dump:
    //   entry_points:
    //   - name: ...            (indent 0, "- " item)
    //     symbol: ...          (indent 2)
    //     parameters:          (indent 2)
    //     - name: t0           (indent 2, "- " item)
    //       role: input        (indent 4)
    size_t i = 0;
    while (i < lines.size() && scalar_key(lines[i]) != "entry_points") ++i;
    ++i;
    ApiEntryPoint* ep = nullptr;
    ApiParameter* param = nullptr;
    bool in_parameters = false;
    for (; i < lines.size(); ++i) {
        const std::string& l = lines[i];
        if (l.empty()) continue;
        const size_t ind = indent_of(l);
        const bool is_item = l.compare(ind, 2, "- ") == 0;
        if (ind == 0 && !is_item) break; // next top-level key
        const std::string key = scalar_key(l);
        const std::string value = scalar_value(l);
        if (ind == 0 && is_item) {
            doc.entry_points.emplace_back();
            ep = &doc.entry_points.back();
            param = nullptr;
            in_parameters = false;
            if (key == "name") ep->name = value;
            continue;
        }
        if (!ep) continue;
        if (ind == 2 && !is_item) {
            in_parameters = (key == "parameters");
            param = nullptr;
            if (key == "name") ep->name = value;
            else if (key == "symbol") ep->symbol = value;
            else if (key == "kind") ep->kind = value;
            continue;
        }
        if (ind == 2 && is_item && in_parameters) {
            ep->parameters.emplace_back();
            param = &ep->parameters.back();
            if (key == "name") param->name = value;
            continue;
        }
        if (ind == 4 && param) {
            if (key == "name") param->name = value;
            else if (key == "role") param->role = value;
            else if (key == "dtype") param->dtype = value;
            else if (key == "c_type") param->c_type = value;
            else if (key == "passing") param->passing = value;
            else if (key == "source_name") param->source_name = value;
            else if (key == "shape") {
                // inline "[a, b]" form; block form arrives as "- N" at indent 4
                std::string v = value;
                if (!v.empty() && v.front() == '[') {
                    v = v.substr(1, v.size() - 2);
                    std::istringstream ss(v);
                    std::string tok;
                    while (std::getline(ss, tok, ',')) {
                        param->shape.push_back(std::stoll(tok));
                    }
                }
            }
            continue;
        }
        if (ind == 4 && is_item && param) {
            // block-form shape element: "    - 4"
            std::string v = l.substr(ind + 2);
            try { param->shape.push_back(std::stoll(v)); } catch (...) {}
            continue;
        }
    }
    *out = std::move(doc);
    return true;
}

// ---------------------------------------------------------------------------
// Wrapper generation
// ---------------------------------------------------------------------------

std::string sanitize_identifier(const std::string& id) {
    std::string out;
    for (char ch : id) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) {
            out.push_back(ch);
        } else {
            out.push_back('_');
        }
    }
    if (out.empty() || (out[0] >= '0' && out[0] <= '9')) out.insert(out.begin(), '_');
    return out;
}

std::string backend_qualified_stem(const std::string& tool_id, const std::string& backend) {
    std::string stem = sanitize_identifier(tool_id);
    const std::string suffix = "_" + sanitize_identifier(backend);
    if (stem.size() < suffix.size() ||
        stem.compare(stem.size() - suffix.size(), suffix.size(), suffix) != 0) {
        stem += suffix;
    }
    return stem;
}

// Select the entry point a caller should invoke: the named `entry` if it
// exists, else the single control entry, else the single numerical one.
const ApiEntryPoint* select_entry(const ApiDoc& doc) {
    for (const auto& ep : doc.entry_points) {
        if (!doc.entry.empty() && doc.entry != "null" && ep.symbol == doc.entry) return &ep;
    }
    const ApiEntryPoint* control = nullptr;
    const ApiEntryPoint* numerical = nullptr;
    for (const auto& ep : doc.entry_points) {
        if (ep.kind == "control" && !control) control = &ep;
        if (ep.kind == "numerical" && !numerical) numerical = &ep;
    }
    return control ? control : numerical;
}

std::string escape_native_path(const fs::path& p) {
    std::string native = p.string();
    std::string escaped;
    for (char c : native) {
        if (c == '/' || c == '\\') escaped += "\\\\";
        else escaped += c;
    }
    return escaped;
}

std::string escape_cpp_string(const std::string& value) {
    std::string escaped;
    escaped.reserve(value.size());
    for (char c : value) {
        if (c == '\\' || c == '"') escaped.push_back('\\');
        if (c == '\n') escaped += "\\n";
        else if (c == '\r') escaped += "\\r";
        else escaped.push_back(c);
    }
    return escaped;
}

// ---------------------------------------------------------------------------
// GENERATED PLATFORM REGIONS. Each generated wrapper carries exactly one marked platform region that holds every
// dynamic-library call it makes (open / symbol / close). The wrapper class below the region is platform-free.
// The Windows half is the loader behavior the wrappers have always had; the POSIX half uses dlopen/dlsym/dlclose.
// Names carry the wrapper's symbol so several generated wrappers can share one translation unit.
// ---------------------------------------------------------------------------

// Scalar (turing-compiled-program-api-v1) wrapper: open / symbol / close.
void emit_scalar_loader_region(std::ostringstream& ss,
                               const std::string& sym,
                               const ApiDoc& doc,
                               const fs::path& artifact_path) {
    ss << "// ---- PLATFORM REGION BEGIN (generated): every dynamic-library call of this wrapper is in here ----\n";
    ss << "#if defined(_WIN32)\n";
    ss << "void* ImportedLib_" << sym << "_open() {\n";
    // Contract-declared runtime dependencies (E15): register each declared
    // dependency's DIRECTORY with the loader (AddDllDirectory), which the
    // artifact load below honors through LOAD_LIBRARY_SEARCH_DEFAULT_DIRS.
    // Directory registration -- not file preloading -- is the mechanism that
    // resolves the dependencies' own inter-imports order-independently (a
    // preloaded libgfortran still needs the loader to find libquadmath for
    // itself; a registered directory serves every import that lives there).
    if (!doc.runtime_dependencies.empty()) {
        std::vector<std::string> dirs;
        for (const auto& dep : doc.runtime_dependencies) {
            std::string dir = escape_native_path(fs::path(dep.path).parent_path());
            if (std::find(dirs.begin(), dirs.end(), dir) == dirs.end()) {
                dirs.push_back(dir);
            }
        }
        ss << "    static const wchar_t* kRuntimeDepDirs[] = {\n";
        for (const auto& d : dirs) {
            ss << "        L\"" << d << "\",\n";
        }
        ss << "    };\n";
        ss << "    for (const wchar_t* dir : kRuntimeDepDirs) {\n";
        ss << "        if (!AddDllDirectory(dir)) {\n";
        ss << "            fprintf(stderr, \"[imported:" << sym
           << "] AddDllDirectory failed (%lu) for a declared dependency dir\\n\",\n";
        ss << "                    GetLastError());\n";
        ss << "        }\n";
        ss << "    }\n";
    }
    // LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR: the artifact's own directory joins the
    // dependency search, so runtime DLLs placed beside it (or declared in the
    // contract's runtime_dependencies) resolve. Plain LoadLibraryA searches
    // the APPLICATION's directory for dependencies, not the artifact's --
    // which made a missing Fortran runtime fail silently (error register).
    // Native separators, escaped: the LOAD_LIBRARY_SEARCH_* flags only take
    // effect for a fully qualified path, and Windows' qualification check
    // wants backslashes (error register E15).
    ss << "    HMODULE module = LoadLibraryExA(\"" << escape_native_path(artifact_path) << "\",\n";
    ss << "        nullptr,\n";
    ss << "        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);\n";
    // Loud failure: a tool that cannot reach its engine must say so once,
    // not no-op forever (silence is the boundary's default failure mode).
    ss << "    if (!module) {\n";
    ss << "        fprintf(stderr, \"[imported:" << sym << "] LoadLibrary failed (%lu) for %s\\n\",\n";
    ss << "                GetLastError(), \"" << artifact_path.generic_string() << "\");\n";
    ss << "    }\n";
    ss << "    return module;\n";
    ss << "}\n";
    ss << "void* ImportedLib_" << sym << "_symbol(void* module, const char* name) {\n";
    ss << "    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(module), name));\n";
    ss << "}\n";
    ss << "void ImportedLib_" << sym << "_close(void* module) { FreeLibrary(static_cast<HMODULE>(module)); }\n";
    ss << "#else\n";
    ss << "void* ImportedLib_" << sym << "_open() {\n";
    // ELF has no per-process equivalent of AddDllDirectory (LD_LIBRARY_PATH is read at process start), so each
    // declared runtime dependency is loaded by its declared path first, globally: an already-loaded library with the
    // matching soname satisfies the artifact's own DT_NEEDED entries.
    for (const auto& dep : doc.runtime_dependencies) {
        ss << "    if (!dlopen(\"" << escape_cpp_string(fs::path(dep.path).generic_string()) << "\", RTLD_NOW | RTLD_GLOBAL)) {\n";
        ss << "        const char* why = dlerror();\n";
        ss << "        fprintf(stderr, \"[imported:" << sym
           << "] declared dependency not loaded (%s)\\n\", why ? why : \"dlopen failed\");\n";
        ss << "    }\n";
    }
    ss << "    void* module = dlopen(\"" << escape_cpp_string(artifact_path.generic_string())
       << "\", RTLD_NOW | RTLD_LOCAL);\n";
    ss << "    if (!module) {\n";
    ss << "        const char* why = dlerror();\n";
    ss << "        fprintf(stderr, \"[imported:" << sym << "] dlopen failed (%s) for %s\\n\",\n";
    ss << "                why ? why : \"unknown\", \"" << escape_cpp_string(artifact_path.generic_string()) << "\");\n";
    ss << "    }\n";
    ss << "    return module;\n";
    ss << "}\n";
    ss << "void* ImportedLib_" << sym << "_symbol(void* module, const char* name) { return dlsym(module, name); }\n";
    ss << "void ImportedLib_" << sym << "_close(void* module) { dlclose(module); }\n";
    ss << "#endif\n";
    ss << "// ---- PLATFORM REGION END (generated) ----\n\n";
}

// Buffer-ABI wrapper: open / symbol / close. `library_relative` (when set) is tried first, relative to the directory
// the wrapper itself was loaded from; the absolute artifact path is the fallback.
void emit_buffer_loader_region(std::ostringstream& ss,
                               const std::string& sym,
                               const BufferAbiDoc& doc,
                               const fs::path& artifact_path,
                               const fs::path& library_relative) {
    (void)doc;
    ss << "// ---- PLATFORM REGION BEGIN (generated): every dynamic-library call of this wrapper is in here ----\n";
    ss << "#if defined(_WIN32)\n";
    if (!library_relative.empty()) {
        ss << "static void ImportedLib_" << sym << "_anchor() {}\n";
    }
    ss << "void* ImportedLib_" << sym << "_open() {\n";
    ss << "    HMODULE module = nullptr;\n";
    if (!library_relative.empty()) {
        ss << "    {\n";
        ss << "        HMODULE self = nullptr;\n";
        ss << "        char here[MAX_PATH] = {};\n";
        ss << "        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,\n";
        ss << "                reinterpret_cast<LPCSTR>(&ImportedLib_" << sym << "_anchor), &self) &&\n";
        ss << "            GetModuleFileNameA(self, here, MAX_PATH) > 0) {\n";
        ss << "            std::string path(here);\n";
        ss << "            const size_t slash = path.find_last_of(\"\\\\/\");\n";
        ss << "            if (slash != std::string::npos) {\n";
        ss << "                path = path.substr(0, slash) + \"\\\\..\\\\\" + \""
           << escape_native_path(library_relative) << "\";\n";
        ss << "                module = LoadLibraryExA(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);\n";
        ss << "            }\n";
        ss << "        }\n";
        ss << "    }\n";
    }
    ss << "    if (!module) module = LoadLibraryExA(\"" << escape_native_path(artifact_path)
       << "\", nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);\n";
    ss << "    if (!module) {\n";
    ss << "        fprintf(stderr, \"[imported-buffer:" << sym
       << "] LoadLibrary failed (%lu)\\n\", GetLastError());\n";
    ss << "    }\n";
    ss << "    return module;\n";
    ss << "}\n";
    ss << "void* ImportedLib_" << sym << "_symbol(void* module, const char* name) {\n";
    ss << "    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(module), name));\n";
    ss << "}\n";
    ss << "void ImportedLib_" << sym << "_close(void* module) { FreeLibrary(static_cast<HMODULE>(module)); }\n";
    ss << "#else\n";
    if (!library_relative.empty()) {
        ss << "static void ImportedLib_" << sym << "_anchor() {}\n";
    }
    ss << "void* ImportedLib_" << sym << "_open() {\n";
    ss << "    void* module = nullptr;\n";
    if (!library_relative.empty()) {
        ss << "    {\n";
        ss << "        Dl_info info{};\n";
        ss << "        if (dladdr(reinterpret_cast<void*>(&ImportedLib_" << sym << "_anchor), &info) && info.dli_fname) {\n";
        ss << "            std::string path(info.dli_fname);\n";
        ss << "            const size_t slash = path.find_last_of('/');\n";
        ss << "            if (slash != std::string::npos) {\n";
        ss << "                path = path.substr(0, slash) + \"/../\" + \""
           << escape_cpp_string(library_relative.generic_string()) << "\";\n";
        ss << "                module = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);\n";
        ss << "            }\n";
        ss << "        }\n";
        ss << "    }\n";
    }
    ss << "    if (!module) module = dlopen(\"" << escape_cpp_string(artifact_path.generic_string())
       << "\", RTLD_NOW | RTLD_LOCAL);\n";
    ss << "    if (!module) {\n";
    ss << "        const char* why = dlerror();\n";
    ss << "        fprintf(stderr, \"[imported-buffer:" << sym
       << "] dlopen failed (%s)\\n\", why ? why : \"unknown\");\n";
    ss << "    }\n";
    ss << "    return module;\n";
    ss << "}\n";
    ss << "void* ImportedLib_" << sym << "_symbol(void* module, const char* name) { return dlsym(module, name); }\n";
    ss << "void ImportedLib_" << sym << "_close(void* module) { dlclose(module); }\n";
    ss << "#endif\n";
    ss << "// ---- PLATFORM REGION END (generated) ----\n\n";
}

std::string generate_wrapper_source(const ApiDoc& doc,
                                    const ApiEntryPoint& ep,
                                    const std::string& tool_id,
                                    const fs::path& artifact_path,
                                    std::string* shortfall) {
    std::vector<const ApiParameter*> inputs;
    const ApiParameter* output = nullptr;
    for (const auto& p : ep.parameters) {
        if (p.role == "input") inputs.push_back(&p);
        else if (p.role == "output") {
            if (output) { *shortfall = "more than one output parameter (v1 wraps exactly one)"; return {}; }
            output = &p;
        } else if (p.role == "extent") {
            *shortfall = "extent parameters not wired yet (v1 wraps static/scalar entries)";
            return {};
        }
    }
    if (!output) { *shortfall = "no output parameter"; return {}; }
    for (const auto& p : ep.parameters) {
        if (p.dtype != "float64") {
            *shortfall = "parameter '" + p.name + "' dtype '" + p.dtype +
                         "' (v1 wraps float64 only -- the C tensor layer is double-only)";
            return {};
        }
    }

    const std::string sym = sanitize_identifier(tool_id);
    std::ostringstream ss;
    ss << "// Generated by artifact_importer -- DO NOT EDIT.\n";
    ss << "// Artifact:  " << artifact_path.generic_string() << "\n";
    ss << "// Contract:  turing-compiled-program-api-v1, module " << doc.module
       << ", language " << doc.language << "\n";
    ss << "// Entry:     " << ep.symbol << " (kind " << ep.kind << ")\n";
    ss << "#include \"tool_api.h\"\n";
    ss << "#include \"value_types.h\"\n";
    ss << "#include \"common/tensors/abstraction/abstract_tensor_handle.h\"\n";
    ss << "#include \"common/tensors/abstraction/tensor_abi.h\"\n";
    ss << "#include <cstdio>\n";
    ss << "#if defined(_WIN32)\n";
    ss << "#ifndef WIN32_LEAN_AND_MEAN\n#define WIN32_LEAN_AND_MEAN\n#endif\n";
    ss << "#include <windows.h>\n";
    ss << "#else\n";
    ss << "#include <dlfcn.h>\n";
    ss << "#endif\n";
    ss << "\n";
    ss << "namespace {\n";
    emit_scalar_loader_region(ss, sym, doc, artifact_path);
    // Entry signature: value doubles for by-value inputs, double* for
    // by-reference parameters, declared in the YAML's parameter order.
    ss << "using EntryFn = void (*)(";
    {
        bool first = true;
        for (const auto& p : ep.parameters) {
            if (!first) ss << ", ";
            first = false;
            ss << (p.passing == "value" ? "double" : "double*");
        }
    }
    ss << ");\n\n";
    ss << "class ImportedTool_" << sym << " final : public ITool {\n";
    ss << "public:\n";
    ss << "    const char* id_cstr() const noexcept override { return \"" << tool_id << "\"; }\n";
    ss << "    const char* name_cstr() const noexcept override { return \"imported "
       << doc.module << "\"; }\n";
    ss << "    ToolCaps caps() const override { return ToolCaps::"
       << (doc.private_cpython_runtime ? "PythonCallout" : "None") << "; }\n";
    ss << "    void initialize(const ToolInitContext&) override {\n";
    ss << "        if (!module_) {\n";
    ss << "            module_ = ImportedLib_" << sym << "_open();\n";
    ss << "            if (module_) {\n";
    ss << "                entry_ = reinterpret_cast<EntryFn>(ImportedLib_" << sym << "_symbol(module_, \"" << ep.symbol << "\"));\n";
    ss << "                if (!entry_) {\n";
    ss << "                    fprintf(stderr, \"[imported:" << sym << "] entry symbol '"
       << ep.symbol << "' not found\\n\");\n";
    ss << "                }\n";
    ss << "            }\n";
    ss << "        }\n";
    ss << "    }\n";
    ss << "    void shutdown() override {\n";
    ss << "        if (module_) { ImportedLib_" << sym << "_close(module_); module_ = nullptr; }\n";
    ss << "        entry_ = nullptr;\n";
    ss << "    }\n";
    ss << "    void tick(double, HostAPI&) override {}\n";
    ss << "    void render(RenderContext&) override {}\n";
    ss << "    int32_t port_count() const override { return 2; }\n";
    ss << "    ToolPortSpec port_spec(int32_t idx) const override {\n";
    ss << "        if (idx == 0) return ToolPortSpec{ToolPortKind::Argument, "
       << static_cast<int>(inputs.size()) << "};\n";
    ss << "        if (idx == 1) return ToolPortSpec{ToolPortKind::Return, 1};\n";
    ss << "        return ToolPortSpec{};\n";
    ss << "    }\n";
    ss << "    void execute_stack(ToolStackContext& ctx) override {\n";
    ss << "        if (!ctx.stack.raw || !entry_) return;\n";
    ss << "        RawStackFrame& frame = *ctx.stack.raw;\n";
    // Pop input handles in reverse of push order so h0..hN-1 follow the
    // contract's declared input order (feed order).
    ss << "        nodus::tensors::AbstractTensorHandle h["
       << inputs.size() << "]{};\n";
    ss << "        int popped = 0;\n";
    ss << "        for (int i = " << static_cast<int>(inputs.size()) << " - 1; i >= 0; --i) {\n";
    ss << "            if (!raw_stack_pop_abstract_tensor(frame, h[i])) break;\n";
    ss << "            ++popped;\n";
    ss << "        }\n";
    ss << "        auto restore = [&]() {\n";
    ss << "            for (int i = " << static_cast<int>(inputs.size())
       << " - popped; i < " << static_cast<int>(inputs.size()) << "; ++i) {\n";
    ss << "                raw_stack_push_abstract_tensor(frame, h[i]);\n";
    ss << "            }\n";
    ss << "        };\n";
    ss << "        if (popped != " << static_cast<int>(inputs.size()) << ") { restore(); return; }\n";
    // v1: every by-value input is a scalar read from element 0 of its tensor.
    ss << "        double in_vals[" << inputs.size() << "]{};\n";
    ss << "        for (int i = 0; i < " << static_cast<int>(inputs.size()) << "; ++i) {\n";
    ss << "            NodusTensorDesc d{};\n";
    ss << "            if (nodus_tensor_describe(h[i].id, &d) != NODUS_OK ||\n";
    ss << "                d.dtype != NODUS_DTYPE_F64 ||\n";
    ss << "                nodus_tensor_read(h[i].id, 0, &in_vals[i], sizeof(double)) !=\n";
    ss << "                    static_cast<int64_t>(sizeof(double))) {\n";
    ss << "                restore(); return;\n";
    ss << "            }\n";
    ss << "        }\n";
    ss << "        double out_val = 0.0;\n";
    // Call with arguments in the YAML's declared parameter order.
    ss << "        entry_(";
    {
        bool first = true;
        size_t input_index = 0;
        for (const auto& p : ep.parameters) {
            if (!first) ss << ", ";
            first = false;
            if (p.role == "output") ss << "&out_val";
            else ss << "in_vals[" << input_index++ << "]";
        }
    }
    ss << ");\n";
    ss << "        nodus::tensors::AbstractTensorHandle out{};\n";
    ss << "        out.id = nodus_tensor_create(NODUS_DTYPE_F64, 0, nullptr);\n";
    ss << "        if (out.id == 0 ||\n";
    ss << "            nodus_tensor_write(out.id, 0, &out_val, sizeof(double)) !=\n";
    ss << "                static_cast<int64_t>(sizeof(double)) ||\n";
    ss << "            !raw_stack_push_abstract_tensor(frame, out)) {\n";
    ss << "            if (out.id) nodus_tensor_destroy(out.id);\n";
    ss << "            restore(); return;\n";
    ss << "        }\n";
    ss << "    }\n";
    ss << "private:\n";
    ss << "    void* module_ = nullptr;\n";
    ss << "    EntryFn entry_ = nullptr;\n";
    ss << "};\n";
    ss << "} // namespace\n";
    ss << "\n";
    ss << "extern \"C\" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() {\n";
    ss << "    return new ImportedTool_" << sym << "();\n";
    ss << "}\n";
    ss << "extern \"C\" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) {\n";
    ss << "    delete t;\n";
    ss << "}\n";
    ss << "extern \"C\" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() {\n";
    ss << "    return __FILE__;\n";
    ss << "}\n";
    ss << "#if !defined(NODUS_PLUGIN_COMPOSITE)\n";
    ss << "extern \"C\" NODUS_PLUGIN_EXPORT const char* nodus_tool_backend_group() {\n";
    ss << "    return \"compiled-" << doc.language << "\";\n";
    ss << "}\n";
    ss << "#endif\n";
    return ss.str();
}

// `library_relative` is the artifact's path relative to the module library root when the artifact lies under it
// (module_library/products/<entry>/backend/...). The wrapper is installed in <root>/bin, so at run time it resolves
// the product as <its own directory>/../<library_relative>: the module library can move with its products. The
// absolute path stays as the fallback (a wrapper compiled into another image is not in <root>/bin).
// The table-object storage class of a buffer dtype (Turing's C lane storage classes, table_object.h).
const char* object_storage(int32_t nodus_dtype, uint64_t* itemsize) {
    switch (nodus_dtype) {
        case 1: *itemsize = 4; return "float32";
        case 2: *itemsize = 8; return "float64";
        case 3: *itemsize = 1; return "int8";
        case 4: *itemsize = 2; return "int16";
        case 5: *itemsize = 4; return "int32";
        case 6: *itemsize = 8; return "int64";
        case 7: *itemsize = 1; return "uint8";
        case 12: *itemsize = 2; return "uint16";
        case 13: *itemsize = 4; return "uint32";
        case 14: *itemsize = 8; return "uint64";
        case 15: *itemsize = 1; return "bool";
        default: *itemsize = 0; return nullptr;
    }
}

// The C++ type of a buffer dtype's element, as port_value reads and writes it.
const char* element_type(int32_t nodus_dtype) {
    switch (nodus_dtype) {
        case 1: return "float";
        case 2: return "double";
        case 3: return "int8_t";
        case 4: return "int16_t";
        case 5: return "int32_t";
        case 6: return "int64_t";
        case 12: return "uint16_t";
        case 13: return "uint32_t";
        case 14: return "uint64_t";
        default: return "uint8_t";
    }
}

// An output the wrapper takes to its port after the call (PORT, PASS): the statement's condition, true when it fits.
std::string carry(const BufferAbiDoc& doc, size_t i, const std::string& to, const std::string& from, const std::string& count) {
    const auto& value = doc.values[i];
    return "port_value<" + std::string(element_type(value.port())) + ", " + element_type(value.nodus_dtype) + ">(" + to + ", " + from + ", " + count + ")";
}

// Object mode (owner design 2026-12-10, table_object.h): every row of a table with a representative class reads and
// writes the object's fields by name. A compiled row whose every value is a named column of fixed shape (and needs
// no workspace) can run on those fields in place: value i is the field named by its column, or by the name the
// row's saved state binds it to (a machine table's `bind`). A row in a table whose object has none of these fields
// runs on the stack as before; one with only some of them is refused. An output whose field is also an input's is
// written to scratch and copied after the call, so a state column carried back (`heat_next` bound to `heat`) never
// aliases the input it is computed from. Every other row gets run_on_object returning 0: the stack form.
void emit_object_mode(std::ostringstream& ss, const BufferAbiDoc& doc, const std::vector<size_t>& buffer_indices,
                      const std::string& sym) {
    bool eligible = !doc.values.empty();
    for (const auto& value : doc.values) {
        uint64_t itemsize = 0;
        eligible = eligible && !value.column.empty() && value.role != BufferValue::Role::Workspace &&
                   object_storage(value.port(), &itemsize) != nullptr;
        for (bool dynamic : value.dynamic_shape) eligible = eligible && !dynamic;
    }
    if (!eligible) {
        ss << "    int run_on_object(ToolStackContext&) { return 0; }\n";
        return;
    }
    const size_t n = doc.values.size();
    ss << "    static constexpr uint32_t kObjectFieldsMagic = 0x464F424Eu;  // 'NBOF': the fields this row's values are\n";
    // The row's saved state: (column, field) pairs, one for each column whose field is not its own name.
    ss << "    static constexpr std::array<const char*, " << n << "> kColumns = {";
    for (size_t i = 0; i < n; ++i) ss << (i ? ", " : "") << "\"" << escape_cpp_string(doc.values[i].column) << "\"";
    ss << "};\n";
    ss << "    std::array<std::string, " << n << "> fields_ = {";
    for (size_t i = 0; i < n; ++i) ss << (i ? ", " : "") << "\"" << escape_cpp_string(doc.values[i].column) << "\"";
    ss << "};\n";
    ss << "    bool serialize(OutputArchive& out) const override {\n"
          "        auto str = [&](const std::string& v) { uint32_t len = static_cast<uint32_t>(v.size());\n"
          "            return out.write(&len, sizeof(len)) && (len == 0 || out.write(v.data(), len)); };\n"
          "        uint32_t magic = kObjectFieldsMagic, count = 0;\n"
          "        for (size_t i = 0; i < fields_.size(); ++i) count += fields_[i] != kColumns[i];\n"
          "        if (!out.write(&magic, sizeof(magic)) || !out.write(&count, sizeof(count))) return false;\n"
          "        for (size_t i = 0; i < fields_.size(); ++i)\n"
          "            if (fields_[i] != kColumns[i] && !(str(kColumns[i]) && str(fields_[i]))) return false;\n"
          "        return true;\n    }\n";
    ss << "    bool deserialize(InputArchive& in) override {\n"
          "        auto str = [&](std::string& v) { uint32_t len = 0;\n"
          "            if (!in.read(&len, sizeof(len)) || len == 0 || len > 4096) return false;\n"
          "            v.resize(len); return in.read(v.data(), len); };\n"
          "        uint32_t magic = 0, count = 0;\n"
          "        if (!in.read(&magic, sizeof(magic)) || magic != kObjectFieldsMagic || !in.read(&count, sizeof(count)) ||\n"
          "            count > " << n << ") return false;\n"
          "        std::array<std::string, " << n << "> fields;\n"
          "        for (size_t i = 0; i < fields.size(); ++i) fields[i] = kColumns[i];\n"
          "        for (uint32_t k = 0; k < count; ++k) {\n"
          "            std::string column, field;\n"
          "            if (!str(column) || !str(field)) return false;\n"
          "            bool known = false;   // an input and an output may be one column\n"
          "            for (size_t i = 0; i < fields.size(); ++i) if (column == kColumns[i]) { fields[i] = field; known = true; }\n"
          "            if (!known) return false;   // not a column of this row\n        }\n"
          "        fields_ = fields;\n        return true;\n    }\n";
    ss << "    int run_on_object(ToolStackContext& ctx) {\n";
    ss << "        const ToolTableObject& object = *ctx.object;\n";
    ss << "        static constexpr std::array<const char*, " << n << "> kStorage = {";
    for (size_t i = 0; i < n; ++i) {
        uint64_t itemsize = 0;
        ss << (i ? ", " : "") << "\"" << object_storage(doc.values[i].port(), &itemsize) << "\"";
    }
    ss << "};\n";
    ss << "        static constexpr std::array<uint64_t, " << n << "> kCount = {";
    for (size_t i = 0; i < n; ++i) {
        uint64_t count = 1;
        for (auto extent : doc.values[i].shape) count *= extent;
        ss << (i ? ", " : "") << count << "ull";
    }
    ss << "};\n";
    ss << "        static constexpr std::array<uint64_t, " << n << "> kItem = {";
    for (size_t i = 0; i < n; ++i) {
        uint64_t itemsize = 0;
        object_storage(doc.values[i].port(), &itemsize);
        ss << (i ? ", " : "") << itemsize << "ull";
    }
    ss << "};\n";
    ss << "        static constexpr std::array<bool, " << n << "> kOutput = {";
    for (size_t i = 0; i < n; ++i) ss << (i ? ", " : "") << (doc.values[i].role == BufferValue::Role::Output ? "true" : "false");
    ss << "};\n";
    // A result that does not fit its port refuses the whole turn, as a Python row's does, so with one to carry there
    // every output waits in scratch until all of them fit.
    const bool carried = std::any_of(doc.values.begin(), doc.values.end(), [](const BufferValue& v) { return v.carried(); });
    ss << "        static constexpr bool kCarried = " << (carried ? "true" : "false") << ";\n";
    ss << "        std::array<void*, " << n << "> data{};\n"
          "        size_t found = 0;\n"
          "        for (size_t i = 0; i < data.size(); ++i) {\n"
          "            uint64_t count = 0; const char* storage = nullptr;\n"
          "            data[i] = object.field(object.host, fields_[i].c_str(), &count, &storage);\n"
          "            if (!data[i]) continue;\n"
          "            ++found;\n"
          "            if (!storage || std::strcmp(storage, kStorage[i]) != 0 || count < kCount[i]) {\n"
          "                fprintf(stderr, \"[imported-buffer:" << sym << "] table field %s is not %s[>= %llu]\\n\", fields_[i].c_str(),\n"
          "                        kStorage[i], static_cast<unsigned long long>(kCount[i]));\n"
          "                return -1;\n            }\n        }\n"
          "        if (found == 0) return 0;\n"
          "        if (found != data.size()) {\n"
          "            for (size_t i = 0; i < data.size(); ++i) if (!data[i])\n"
          "                fprintf(stderr, \"[imported-buffer:" << sym << "] the table's object has no field %s\\n\", fields_[i].c_str());\n"
          "            return -1;\n        }\n"
          "        if (!entry_) return -1;\n"
          "        std::array<void*, " << n << "> target = data;\n"
          "        std::array<std::vector<unsigned char>, " << n << "> scratch;\n"
          "        for (size_t i = 0; i < data.size(); ++i) {\n"
          "            if (!kOutput[i]) continue;\n"
          "            if (kCarried) { scratch[i].resize(static_cast<size_t>(kCount[i] * kItem[i])); data[i] = scratch[i].data(); continue; }\n"
          "            for (size_t j = 0; j < data.size(); ++j) if (!kOutput[j] && data[j] == target[i]) {\n"
          "                scratch[i].resize(static_cast<size_t>(kCount[i] * kItem[i])); data[i] = scratch[i].data(); break; }\n"
          "        }\n";
    const auto count_of = [&](size_t i) { uint64_t c = 1; for (auto e : doc.values[i].shape) c *= e; return std::to_string(c) + "ull"; };
    for (size_t i = 0; i < n; ++i)
        if (doc.values[i].port_dtype && doc.values[i].passed_from.empty())
            ss << "        std::vector<" << element_type(doc.values[i].nodus_dtype) << "> native_" << i << "(" << count_of(i) << "); data[" << i << "] = native_" << i << ".data();\n";
    ss << "        std::array<void*, " << buffer_indices.size() << "> buffers = {";
    for (size_t i = 0; i < buffer_indices.size(); ++i) ss << (i ? ", " : "") << "data[" << buffer_indices[i] << "]";
    ss << "};\n";
    ss << "        std::array<Extent, " << doc.extent_order.size() << "> extents = {";
    for (size_t i = 0; i < doc.extent_order.size(); ++i) {
        const auto& extent = doc.extent_order[i];
        const auto& value = doc.values[buffer_value_index(doc, extent.ssa_id)];
        uint64_t v = value.shape.size();
        if (extent.kind == BufferExtent::Kind::Axis) v = value.shape[extent.axis];
        else if (extent.kind == BufferExtent::Kind::ElementCount) {
            v = 1;
            for (auto e : value.shape) v *= e;
        }
        ss << (i ? ", " : "") << "static_cast<Extent>(" << v << "ull)";
    }
    ss << "};\n";
    ss << "        if (validation_reset_) validation_reset_();\n"
          "        entry_(buffers.data(), extents.empty() ? nullptr : extents.data());\n"
          "        if (validation_take_) { const uint32_t code = validation_take_(); if (code != 0) {\n"
          "            fprintf(stderr, \"[imported-buffer:" << sym << "] runtime validation failed with code %u\\n\", code); return -1; } }\n"
          ;
    for (size_t i = 0; i < n; ++i) {
        const auto& value = doc.values[i];
        if (!value.carried()) continue;
        const size_t from = value.passed_from.empty() ? i : buffer_value_index(doc, value.passed_from);
        ss << "        if (!" << carry(doc, i, "scratch[" + std::to_string(i) + "].data()", "data[" + std::to_string(from) + "]", count_of(i))
           << ") { fprintf(stderr, \"[imported-buffer:" << sym << "] output %s does not fit its port\\n\", fields_[" << i << "].c_str()); return -1; }\n";
    }
    ss << "        for (size_t i = 0; i < data.size(); ++i)\n"
          "            if (!scratch[i].empty()) std::memcpy(target[i], scratch[i].data(), scratch[i].size());\n"
          "        return 1;\n    }\n";
}

// The turn of a row with a bytes port: what its program's buffers are, for compiled_payloads.h.
void emit_payload_turn(std::ostringstream& ss, const BufferAbiDoc& doc, const std::vector<size_t>& inputs,
                       const std::vector<size_t>& outputs, const std::vector<size_t>& buffers) {
    const auto input_of = [&](size_t value) { return static_cast<int>(std::find(inputs.begin(), inputs.end(), value) - inputs.begin()); };
    const auto count_of = [](const BufferValue& v) { uint64_t n = 1; for (const auto e : v.shape) n *= e; return n; };
    const auto place_of = [&](const std::string& id) { return id.empty() ? -1 : static_cast<int>(buffer_value_index(doc, id)); };
    ss << "    void execute_stack(ToolStackContext& ctx) override {\n        namespace row = nodus::row_payloads;\n";
    for (const auto& [name, ports] : {std::pair{"kIn", &inputs}, std::pair{"kOut", &outputs}}) {
        ss << "        static const std::vector<row::Port> " << name << " = {";
        for (const size_t i : *ports) {
            const auto& v = doc.values[i];
            ss << "{\"" << escape_cpp_string(v.column.empty() ? v.ssa_id : v.column) << "\", " << (v.bytes ? 7 : v.port()) << ", " << (v.bytes ? "true" : "false") << "}, ";
        }
        ss << "};\n";
    }
    ss << "        static const std::vector<row::Value> kValues = {";
    for (size_t i = 0; i < doc.values.size(); ++i) {
        const auto& v = doc.values[i];
        const bool own = !v.capacity.empty(), apart = v.unused || !v.passed_from.empty();      // of no buffer: nothing is laid out for it
        const bool runs = !own && !apart && v.bytes && v.dynamic_shape[0];
        ss << "{" << (own ? 14 : v.nodus_dtype) << ", " << (runs ? 0 : own || apart ? 1 : count_of(v)) << "ull, "
           << (runs ? input_of(buffer_value_index(doc, v.shape_source[0])) : -1) << ", " << (v.role == BufferValue::Role::Input && !v.unused ? input_of(i) : -1) << "}, ";
    }
    ss << "};\n        static const std::vector<int> kBuffers = {";
    for (const size_t i : buffers) ss << i << ", ";
    ss << "};\n        static const std::vector<row::Extent> kExtents = {";
    for (const auto& extent : doc.extent_order) {
        const size_t i = buffer_value_index(doc, extent.ssa_id);
        const auto& v = doc.values[i];
        if (extent.kind == BufferExtent::Kind::Rank) ss << "{-1, " << v.shape.size() << "ull}, ";
        else if (v.bytes) ss << "{" << i << ", 0ull}, ";
        else ss << "{-1, " << (extent.kind == BufferExtent::Kind::Axis ? v.shape[extent.axis] : count_of(v)) << "ull}, ";
    }
    ss << "};\n        static const std::vector<row::Result> kResults = {";
    for (const size_t i : outputs) {
        const std::string& from = doc.values[i].passed_from;
        const size_t at = from.empty() ? i : buffer_value_index(doc, from);
        ss << "{" << at << ", " << place_of(doc.values[at].length) << ", " << place_of(doc.values[at].capacity) << "}, ";
    }
    ss << "};\n        const row::Program<Extent> program{entry_, release_, validation_reset_, validation_take_, kIn, kOut, kValues, kBuffers, kExtents, kResults};\n"
          "        row::take_turn(ctx, program, id_cstr());\n    }\n";
}

std::string generate_buffer_wrapper_source(const BufferAbiDoc& doc,
                                           const fs::path& artifact_path,
                                           const fs::path& library_relative = {}) {
    std::vector<size_t> input_indices;
    std::vector<size_t> output_indices;
    std::vector<size_t> workspace_indices;
    for (size_t i = 0; i < doc.values.size(); ++i) {
        if (doc.values[i].role == BufferValue::Role::Input) input_indices.push_back(i);
        else if (doc.values[i].role == BufferValue::Role::Output) output_indices.push_back(i);
        else workspace_indices.push_back(i);
    }
    std::vector<size_t> buffer_indices;
    for (const auto& id : doc.buffer_order) {
        for (size_t i = 0; i < doc.values.size(); ++i) {
            if (doc.values[i].ssa_id == id) {
                buffer_indices.push_back(i);
                break;
            }
        }
    }

    const bool payloads = std::any_of(doc.values.begin(), doc.values.end(), [](const BufferValue& v) { return v.bytes; });
    const std::string sym = backend_qualified_stem(doc.tool_id, doc.backend);
    std::ostringstream ss;
    ss << "// Generated by artifact_importer -- DO NOT EDIT.\n";
    ss << "// Contract: NODUS BUFFER ABI V1, backend " << doc.backend << "\n";
    ss << "// Artifact: " << artifact_path.generic_string() << "\n";
    ss << "// Entry: " << doc.entry << "\n";
    ss << "#include \"tool_api.h\"\n";
    ss << "#include \"value_types.h\"\n";
    ss << "#include \"common/tensors/abstraction/abstract_tensor_handle.h\"\n";
    ss << "#include \"common/tensors/abstraction/tensor_abi.h\"\n";
    ss << "#include <array>\n#include <cstdint>\n#include <cstdio>\n#include <cstring>\n#include <vector>\n\n";
    ss << "#include <string>\n#include <type_traits>\n#include <utility>\n";
    ss << "#if defined(_WIN32)\n#ifndef WIN32_LEAN_AND_MEAN\n#define WIN32_LEAN_AND_MEAN\n#endif\n#include <windows.h>\n#else\n#include <dlfcn.h>\n#endif\n\n";
    if (payloads) ss << "#include \"compiled_payloads.h\"\n";
    ss << "namespace {\n";
    if (!payloads && std::any_of(doc.values.begin(), doc.values.end(), [](const BufferValue& v) { return v.carried(); }))
        ss << "// A program's results as the row's ports hold them; false when an integer does not fit.\n"
              "template <class To, class From>\n"
              "bool port_value(void* to, const void* from, uint64_t count) {\n"
              "    for (uint64_t i = 0; i < count; ++i) {\n"
              "        From value;\n"
              "        std::memcpy(&value, static_cast<const unsigned char*>(from) + i * sizeof(From), sizeof(From));\n"
              "        if constexpr (std::is_integral_v<To>) { if (!std::in_range<To>(value)) return false; }\n"
              "        const To port = static_cast<To>(value);\n"
              "        std::memcpy(static_cast<unsigned char*>(to) + i * sizeof(To), &port, sizeof(To));\n"
              "    }\n    return true;\n}\n";
    emit_buffer_loader_region(ss, sym, doc, artifact_path, library_relative);
    const char* extent_type = doc.extent_dtype == "i32" ? "int32_t" : "int64_t";
    ss << "using Extent = " << extent_type << ";\n";
    ss << "using EntryFn = void (*)(void**, Extent*);\n";
    ss << "using ValidationResetFn = void (*)();\n";
    if (payloads) ss << "using ReleaseFn = void (*)(void**);\n";
    ss << "using ValidationTakeFn = uint32_t (*)();\n";
    ss << "class ImportedBufferTool_" << sym << " final : public ITool {\npublic:\n";
    ss << "    const char* id_cstr() const noexcept override { return \""
       << escape_cpp_string(doc.tool_id) << "\"; }\n";
    ss << "    const char* name_cstr() const noexcept override { return \""
       << escape_cpp_string(doc.tool_name) << "\"; }\n";
    ss << "    ToolCaps caps() const override { return static_cast<ToolCaps>(0); }\n";
    ss << "    void initialize(const ToolInitContext&) override {\n";
    ss << "        if (!module_) {\n";
    ss << "            module_ = ImportedLib_" << sym << "_open();\n";
    ss << "            if (module_) {\n";
    ss << "                entry_ = reinterpret_cast<EntryFn>(ImportedLib_" << sym << "_symbol(module_, \""
       << escape_cpp_string(doc.entry) << "\"));\n";
    ss << "                if (!entry_) fprintf(stderr, \"[imported-buffer:" << sym
       << "] entry symbol not found: " << escape_cpp_string(doc.entry) << "\\n\");\n";
    ss << "                validation_reset_ = reinterpret_cast<ValidationResetFn>(ImportedLib_" << sym << "_symbol(module_, \"turing_validation_error_reset\"));\n";
    ss << "                validation_take_ = reinterpret_cast<ValidationTakeFn>(ImportedLib_" << sym << "_symbol(module_, \"turing_validation_error_take\"));\n";
    if (payloads && !doc.release.empty())
        ss << "                release_ = reinterpret_cast<ReleaseFn>(ImportedLib_" << sym << "_symbol(module_, \"" << escape_cpp_string(doc.release) << "\"));\n"
              "                if (!release_) { fprintf(stderr, \"[imported-buffer:" << sym << "] release symbol not found\\n\"); entry_ = nullptr; }\n";
    ss << "                if ((validation_reset_ == nullptr) != (validation_take_ == nullptr)) {\n"
          "                    fprintf(stderr, \"[imported-buffer:" << sym
       << "] incomplete validation-error ABI; disabling it\\n\");\n"
          "                    validation_reset_ = nullptr; validation_take_ = nullptr;\n"
          "                }\n";
    ss << "            }\n        }\n    }\n";
    ss << "    void shutdown() override {\n"
          "        if (module_) { ImportedLib_" << sym << "_close(module_); module_ = nullptr; }\n"
          "        entry_ = nullptr; validation_reset_ = nullptr; validation_take_ = nullptr;\n    }\n";
    ss << "    void tick(double, HostAPI&) override {}\n";
    ss << "    void render(RenderContext&) override {}\n";
    ss << "    int32_t port_count() const override { return 2; }\n";
    ss << "    ToolPortSpec port_spec(int32_t idx) const override {\n";
    ss << "        if (idx == 0) return ToolPortSpec{ToolPortKind::Argument, " << input_indices.size() << "};\n";
    ss << "        if (idx == 1) return ToolPortSpec{ToolPortKind::Return, " << output_indices.size() << "};\n";
    ss << "        return ToolPortSpec{};\n    }\n";
    if (payloads) {
        ss << "    ToolTensorRole tensor_role() const override { return ToolTensorRole::Borrower; }\n";
        emit_payload_turn(ss, doc, input_indices, output_indices, buffer_indices);
    } else {
    // The mint table (research case 6393486c): a compiled row only reads its inputs, so the host may return them to the
    // mint once no stack entry names them; each output is taken from the row's own port "blank" (blank1, ... for
    // further outputs) when the mint has lent one of the right size, and created here otherwise.
    ss << "    ToolTensorRole tensor_role() const override { return ToolTensorRole::Borrower; }\n";
    ss << "    int32_t row_port_count() const override { return " << output_indices.size() << "; }\n";
    ss << "    ToolRowPort row_port(int32_t idx) const override {\n";
    for (size_t k = 0; k < output_indices.size(); ++k) {
        const std::string name = k == 0 ? "blank" : "blank" + std::to_string(k);
        const float y = output_indices.size() == 1 ? 0.5f : (static_cast<float>(k) + 0.5f) / static_cast<float>(output_indices.size());
        ss << "        if (idx == " << k << ") return ToolRowPort{ToolPortKind::Argument, 0.0f, " << y << "f, \"" << name
           << "\", 8};\n";
    }
    ss << "        return ToolRowPort{};\n    }\n";
    ss << "    void execute_stack(ToolStackContext& ctx) override {\n";
    // A compiled row succeeds only after every output is published. Missing
    // entry/input previously inherited success=true and advanced an idle row.
    ss << "        ctx.succeeded = false;\n";
    // Object mode first: in a table with a representative class whose fields are this row's columns, the row reads
    // and writes those fields in place and the stack is untouched (table_object.h).
    ss << "        if (ctx.object && ctx.object->field) { const int ran = run_on_object(ctx); "
          "if (ran != 0) { ctx.succeeded = ran > 0; return; } }\n";
    ss << "        if (!ctx.stack.raw || !entry_) return;\n";
    ss << "        RawStackFrame& frame = *ctx.stack.raw;\n";
    ss << "        std::array<nodus::tensors::AbstractTensorHandle, " << doc.values.size() << "> handles{};\n";
    ss << "        constexpr std::array<int, " << input_indices.size() << "> kInputs = {";
    for (size_t i = 0; i < input_indices.size(); ++i) {
        if (i) ss << ", ";
        ss << input_indices[i];
    }
    ss << "};\n";
    ss << "        constexpr std::array<int, " << output_indices.size() << "> kOutputs = {";
    for (size_t i = 0; i < output_indices.size(); ++i) {
        if (i) ss << ", ";
        ss << output_indices[i];
    }
    ss << "};\n";
    ss << "        constexpr std::array<int, " << workspace_indices.size() << "> kWorkspaces = {";
    for (size_t i = 0; i < workspace_indices.size(); ++i) {
        if (i) ss << ", ";
        ss << workspace_indices[i];
    }
    ss << "};\n";
    ss << "        int popped = 0;\n";
    ss << "        for (int i = static_cast<int>(kInputs.size()) - 1; i >= 0; --i) {\n"
          "            if (!raw_stack_pop_abstract_tensor(frame, handles[static_cast<size_t>(kInputs[static_cast<size_t>(i)])])) break;\n"
          "            ++popped;\n        }\n";
    ss << "        auto restore_inputs = [&]() {\n"
          "            for (int idx : kInputs) raw_stack_push_abstract_tensor(frame, handles[static_cast<size_t>(idx)]);\n"
          "        };\n";
    ss << "        if (popped != static_cast<int>(kInputs.size())) {\n"
          "            for (int i = static_cast<int>(kInputs.size()) - popped; i < static_cast<int>(kInputs.size()); ++i)\n"
          "                raw_stack_push_abstract_tensor(frame, handles[static_cast<size_t>(kInputs[static_cast<size_t>(i)])]);\n"
          "            return;\n        }\n";
    ss << "        std::array<void*, " << doc.values.size() << "> data{};\n";
    ss << "        std::array<bool, " << doc.values.size() << "> mapped{};\n";
    ss << "        std::array<NodusTensorDesc, " << doc.values.size() << "> descs{};\n";
    ss << "        auto fail = [&]() {\n"
          "            ctx.succeeded = false;\n"
          "            for (size_t i = 0; i < handles.size(); ++i) if (mapped[i]) nodus_tensor_unmap(handles[i].id);\n"
          "            for (int idx : kOutputs) if (handles[static_cast<size_t>(idx)].id) nodus_tensor_destroy(handles[static_cast<size_t>(idx)].id);\n"
          "            for (int idx : kWorkspaces) if (handles[static_cast<size_t>(idx)].id) nodus_tensor_destroy(handles[static_cast<size_t>(idx)].id);\n"
          "            restore_inputs();\n"
          "        };\n";

    // Describe every input before allocating outputs. Dynamic result shapes
    // may cite any input regardless of buffer order.
    for (size_t i = 0; i < doc.values.size(); ++i) {
        const auto& value = doc.values[i];
        if (value.role == BufferValue::Role::Input) {
            ss << "        if (nodus_tensor_describe(handles[" << i << "].id, &descs[" << i
               << "]) != NODUS_OK || descs[" << i << "].dtype != "
               << value.nodus_dtype << " || descs[" << i << "].rank != " << value.shape.size();
            for (size_t axis = 0; axis < value.shape.size(); ++axis) {
                if (!value.dynamic_shape[axis]) {
                    ss << " || descs[" << i << "].shape[" << axis << "] != "
                       << value.shape[axis] << "ull";
                }
            }
            ss << ") { fail(); return; }\n";
        }
    }
    for (size_t i = 0; i < doc.values.size(); ++i) {
        const auto& value = doc.values[i];
        if (value.role != BufferValue::Role::Input) continue;
        for (size_t axis = 0; axis < value.shape.size(); ++axis) {
            if (!value.dynamic_shape[axis] ||
                value.shape_source[axis] == value.ssa_id) continue;
            const size_t source_index = buffer_value_index(
                doc, value.shape_source[axis]);
            ss << "        if (descs[" << i << "].shape[" << axis << "] != descs["
               << source_index << "].shape[" << value.shape_source_axis[axis]
               << "]) { fail(); return; }\n";
        }
    }
    for (size_t i = 0; i < doc.values.size(); ++i) {
        const auto& value = doc.values[i];
        if (value.role != BufferValue::Role::Input) {
            const auto out_pos = std::find(output_indices.begin(), output_indices.end(), i);
            const bool lent = out_pos != output_indices.end();
            const size_t rank = value.shape.size();
            ss << "        { const std::array<uint64_t, " << std::max<size_t>(rank, 1) << "> shape = {";
            if (rank == 0) ss << "0ull";
            for (size_t axis = 0; axis < rank; ++axis) {
                if (axis) ss << ", ";
                if (value.dynamic_shape[axis]) {
                    const size_t source_index = buffer_value_index(
                        doc, value.shape_source[axis]);
                    ss << "descs[" << source_index << "].shape["
                       << value.shape_source_axis[axis] << "]";
                } else {
                    ss << value.shape[axis] << "ull";
                }
            }
            ss << "};\n";
            if (lent) {
                // A blank the mint lent on this output's port, if it is exactly this output's dtype and shape.
                ss << "          if (ctx.row_ports && ctx.row_ports->consume) { uint64_t blank = 0; size_t got = 0;\n"
                      "            if (ctx.row_ports->consume(ctx.row_ports->host, "
                   << (out_pos - output_indices.begin()) << ", &blank, sizeof(blank), &got) && got == sizeof(blank) && blank) {\n"
                      "              NodusTensorDesc bd{}; bool fits = nodus_tensor_describe(blank, &bd) == NODUS_OK && bd.dtype == "
                   << value.port() << " && bd.rank == " << rank << "u;\n"
                      "              for (uint32_t a = 0; fits && a < " << rank << "u; ++a) fits = bd.shape[a] == shape[a];\n"
                      "              if (fits) handles[" << i << "].id = blank;\n"
                      "              else { fprintf(stderr, \"[imported-buffer:" << sym
                   << "] lent blank does not fit output " << i << "; destroyed\\n\"); nodus_tensor_destroy(blank); }\n"
                      "            } }\n";
            }
            ss << "          if (!handles[" << i << "].id) handles[" << i << "].id = nodus_tensor_create(" << value.port()
               << ", " << rank << ", " << (rank == 0 ? "nullptr" : "shape.data()") << "); }\n";
            ss << "        if (!handles[" << i << "].id) { fail(); return; }\n";
            ss << "        if (nodus_tensor_describe(handles[" << i << "].id, &descs[" << i
               << "]) != NODUS_OK) { fail(); return; }\n";
            if (value.role == BufferValue::Role::Workspace) {
                ss << "        if (nodus_tensor_zero(handles[" << i << "].id, 0, 0) != NODUS_OK) { fail(); return; }\n";
            }
        }
    }
    for (size_t i = 0; i < doc.values.size(); ++i) {
        ss << "        { uint64_t bytes = 0; if (nodus_tensor_map(handles[" << i
           << "].id, &data[" << i << "], &bytes) != NODUS_OK) { fail(); return; } mapped["
           << i << "] = true; }\n";
    }

    for (size_t i = 0; i < doc.values.size(); ++i)
        if (doc.values[i].port_dtype && doc.values[i].passed_from.empty())
            ss << "        std::vector<" << element_type(doc.values[i].nodus_dtype) << "> native_" << i << "(static_cast<size_t>(descs[" << i
               << "].element_count)); void* const port_" << i << " = data[" << i << "]; data[" << i << "] = native_" << i << ".data();\n";
    ss << "        std::array<void*, " << buffer_indices.size() << "> buffers = {";
    for (size_t i = 0; i < buffer_indices.size(); ++i) {
        if (i) ss << ", ";
        ss << "data[" << buffer_indices[i] << "]";
    }
    ss << "};\n";
    ss << "        std::array<Extent, " << doc.extent_order.size() << "> extents = {";
    for (size_t i = 0; i < doc.extent_order.size(); ++i) {
        if (i) ss << ", ";
        const size_t value_index = buffer_value_index(doc, doc.extent_order[i].ssa_id);
        const auto& extent = doc.extent_order[i];
        ss << "static_cast<Extent>(descs[" << value_index << "].";
        if (extent.kind == BufferExtent::Kind::Axis) {
            ss << "shape[" << extent.axis << "]";
        } else if (extent.kind == BufferExtent::Kind::ElementCount) {
            ss << "element_count";
        } else {
            ss << "rank";
        }
        ss << ")";
    }
    ss << "};\n";
    ss << "        if (validation_reset_) validation_reset_();\n";
    ss << "        entry_(buffers.data(), extents.empty() ? nullptr : extents.data());\n";
    ss << "        if (validation_take_) { const uint32_t validation_code = validation_take_(); if (validation_code != 0) { fprintf(stderr, \"[imported-buffer:"
       << sym << "] runtime validation failed with code %u\\n\", validation_code); fail(); return; } }\n";
    for (size_t i = 0; i < doc.values.size(); ++i) {
        const auto& value = doc.values[i];
        if (!value.carried()) continue;
        const std::string at = std::to_string(i);
        const bool passed = !value.passed_from.empty();
        ss << "        if (!" << carry(doc, i, passed ? "data[" + at + "]" : "port_" + at,
                                         "data[" + (passed ? std::to_string(buffer_value_index(doc, value.passed_from)) : at) + "]",
                                         "descs[" + at + "].element_count") << ") { fail(); return; }\n";
    }
    ss << "        for (size_t i = 0; i < handles.size(); ++i) { if (mapped[i]) { nodus_tensor_unmap(handles[i].id); mapped[i] = false; } }\n";
    ss << "        for (int idx : kWorkspaces) { nodus_tensor_destroy(handles[static_cast<size_t>(idx)].id); handles[static_cast<size_t>(idx)].id = 0; }\n";
    // Output connectors pop from the frame in port order.
    ss << "        size_t remaining = kOutputs.size();\n"
          "        while (remaining != 0) {\n"
          "            const int idx = kOutputs[remaining - 1];\n"
          "            if (!raw_stack_push_abstract_tensor(frame, handles[static_cast<size_t>(idx)])) {\n"
          "                for (size_t j = remaining; j < kOutputs.size(); ++j) { nodus::tensors::AbstractTensorHandle undo{}; if (raw_stack_pop_abstract_tensor(frame, undo)) nodus_tensor_destroy(undo.id); }\n"
          "                for (size_t j = 0; j < remaining; ++j) nodus_tensor_destroy(handles[static_cast<size_t>(kOutputs[j])].id);\n"
          "                restore_inputs(); return;\n"
          "            }\n"
          "            --remaining;\n"
          "        }\n"
          "        ctx.succeeded = true;\n"
          "    }\n";
    emit_object_mode(ss, doc, buffer_indices, sym);
    }
    if (payloads) ss << "private:\n    ReleaseFn release_ = nullptr;\n";
    ss << "private:\n    void* module_ = nullptr;\n    EntryFn entry_ = nullptr;\n"
          "    ValidationResetFn validation_reset_ = nullptr;\n"
          "    ValidationTakeFn validation_take_ = nullptr;\n};\n} // namespace\n\n";
    ss << "extern \"C\" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new ImportedBufferTool_"
       << sym << "(); }\n";
    ss << "extern \"C\" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }\n";
    ss << "extern \"C\" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }\n";
    ss << "#if !defined(NODUS_PLUGIN_COMPOSITE)\n"
          "extern \"C\" NODUS_PLUGIN_EXPORT const char* nodus_tool_backend_group() { return \"compiled-"
       << doc.backend << "\"; }\n#endif\n";
    return ss.str();
}

bool write_file(const fs::path& target, const std::string& contents, std::string* err) {
    try {
        auto parent = target.parent_path();
        if (!parent.empty()) fs::create_directories(parent);
        std::ofstream ofs(target, std::ios::binary | std::ios::trunc);
        if (!ofs.good()) { *err = "cannot open " + target.generic_string(); return false; }
        ofs << contents;
        return ofs.good();
    } catch (const std::exception& e) {
        *err = e.what();
        return false;
    }
}

void copy_path_out(const fs::path& path, char* out, int32_t cap) {
    if (!out || cap <= 0) return;
    const std::string value = path.generic_string();
    std::strncpy(out, value.c_str(), static_cast<size_t>(cap) - 1);
    out[cap - 1] = '\0';
}

bool validate_buffer_entry_symbol(const fs::path& artifact_path,
                                  const std::string& entry,
                                  std::string* err) {
    if (!fs::is_regular_file(artifact_path)) {
        *err = "artifact is not a regular file: " + artifact_path.generic_string();
        return false;
    }
    return importer_platform::probe_entry_symbol(fs::absolute(artifact_path), entry, err);
}

} // namespace

extern "C" int gp_artifact_import(const char* api_yaml_path,
                                  const char* artifact_path,
                                  const char* output_root,
                                  GP_ArtifactImportReport* report,
                                  char* out_package_path,
                                  int32_t out_package_cap) {
    if (!api_yaml_path || !artifact_path || !output_root) return 0;
    GP_ArtifactImportReport local{};

    ApiDoc doc;
    std::string err;
    if (!parse_api_yaml(api_yaml_path, &doc, &err)) {
        std::cerr << "artifact_importer: " << err << "\n";
        if (report) *report = local;
        return 0;
    }
    local.entry_points_seen = static_cast<int32_t>(doc.entry_points.size());

    const ApiEntryPoint* ep = select_entry(doc);
    if (!ep) {
        std::cerr << "artifact_importer: no callable entry point in " << api_yaml_path << "\n";
        if (report) *report = local;
        return 0;
    }

    const std::string tool_id = "imported." + doc.module;
    std::string shortfall;
    const std::string wrapper = generate_wrapper_source(
        doc, *ep, tool_id, fs::path(artifact_path), &shortfall);
    if (wrapper.empty()) {
        std::cerr << "artifact_importer: shortfall for entry '" << ep->symbol
                  << "': " << shortfall << "\n";
        ++local.shortfalls;
        if (report) *report = local;
        return 0;
    }

    const fs::path root = output_root;
    const fs::path wrapper_path =
        root / "source" / "tools" / "imported" / (sanitize_identifier(tool_id) + ".cpp");
    if (!write_file(wrapper_path, wrapper, &err)) {
        std::cerr << "artifact_importer: " << err << "\n";
        if (report) *report = local;
        return 0;
    }
    ++local.wrappers_written;

    // NODUSPKG manifest for the real ingest chassis (repo_package.cpp).
    std::ostringstream pkg;
    pkg << "NODUSPKG V1\n";
    pkg << "OWNER \"imported_" << sanitize_identifier(doc.module) << "\"\n";
    pkg << "VERSION \"1\"\n";
    pkg << "ROOT \"" << root.generic_string() << "\"\n";
    pkg << "TOOL " << tool_id << " \"imported " << doc.module << "\" \""
        << wrapper_path.generic_string() << "\" 0 0 \"backend-group compiled-"
        << doc.language << "; entry " << ep->symbol << "\"\n";
    const fs::path pkg_path = root / (sanitize_identifier(doc.module) + ".nodus_package.txt");
    if (!write_file(pkg_path, pkg.str(), &err)) {
        std::cerr << "artifact_importer: " << err << "\n";
        if (report) *report = local;
        return 0;
    }

    if (out_package_path && out_package_cap > 0) {
        const std::string s = pkg_path.generic_string();
        std::strncpy(out_package_path, s.c_str(), static_cast<size_t>(out_package_cap) - 1);
        out_package_path[out_package_cap - 1] = '\0';
    }
    if (report) *report = local;
    std::cerr << "artifact_importer: wrapped " << ep->symbol << " as " << tool_id
              << " (group compiled-" << doc.language << ")\n";
    return 1;
}

int nodus::artifact::import_buffer_abi(const char* descriptor_path,
                                       const char* artifact_path,
                                       const char* output_root,
                                       const char* load_root,
                                       GP_ArtifactImportReport* report,
                                       char* out_wrapper_path,
                                       int32_t out_wrapper_cap,
                                       char* out_package_path,
                                       int32_t out_package_cap) {
    if (!descriptor_path || !artifact_path || !output_root || !load_root) return 0;
    GP_ArtifactImportReport local{};
    local.entry_points_seen = 1;
    BufferAbiDoc doc;
    std::string err;
    if (!parse_buffer_abi(descriptor_path, &doc, &err)) {
        std::cerr << "artifact_importer: buffer ABI refusal: " << err << "\n";
        local.shortfalls = 1;
        if (report) *report = local;
        return 0;
    }
    if (!validate_buffer_entry_symbol(artifact_path, doc.entry, &err)) {
        std::cerr << "artifact_importer: buffer artifact refusal: " << err << "\n";
        local.shortfalls = 1;
        if (report) *report = local;
        return 0;
    }

    const fs::path root = output_root;
    const std::string stem = backend_qualified_stem(doc.tool_id, doc.backend);
    const fs::path wrapper_path = root / "source" / "tools" / (stem + ".cpp");
    // Relative to the module library when the product lives in it (module_library/products/<entry>/...).
    fs::path library_relative;
    {
        std::error_code ec;
        const fs::path abs_root = fs::weakly_canonical(fs::absolute(load_root), ec);
        const fs::path abs_artifact = fs::weakly_canonical(fs::absolute(artifact_path), ec);
        const fs::path rel = abs_artifact.lexically_relative(abs_root);
        if (!rel.empty() && *rel.begin() != "..") library_relative = rel;
    }
    if (!write_file(wrapper_path, generate_buffer_wrapper_source(doc, fs::absolute(artifact_path), library_relative), &err)) {
        std::cerr << "artifact_importer: " << err << "\n";
        if (report) *report = local;
        return 0;
    }
    ++local.wrappers_written;

    std::ostringstream pkg;
    pkg << "NODUSPKG V1\n";
    pkg << "OWNER \"imported_" << stem << "\"\n";
    pkg << "VERSION \"1\"\n";
    pkg << "ROOT \"" << root.generic_string() << "\"\n";
    pkg << "TOOL " << doc.tool_id << " " << std::quoted(doc.tool_name) << " "
        << std::quoted(wrapper_path.generic_string()) << " 0 2 "
        << std::quoted("backend-group compiled-" + doc.backend +
                       "; buffer-abi; entry " + doc.entry) << "\n";
    const fs::path package_path = root / (stem + ".nodus_package.txt");
    if (!write_file(package_path, pkg.str(), &err)) {
        std::cerr << "artifact_importer: " << err << "\n";
        if (report) *report = local;
        return 0;
    }

    copy_path_out(wrapper_path, out_wrapper_path, out_wrapper_cap);
    copy_path_out(package_path, out_package_path, out_package_cap);
    if (report) *report = local;
    std::cerr << "artifact_importer: wrapped buffer entry " << doc.entry << " as "
              << doc.tool_id << " (group compiled-" << doc.backend << ")\n";
    return 1;
}

extern "C" int gp_artifact_import_buffer_abi(const char* descriptor_path,
                                               const char* artifact_path,
                                               const char* output_root,
                                               GP_ArtifactImportReport* report,
                                               char* out_wrapper_path,
                                               int32_t out_wrapper_cap,
                                               char* out_package_path,
                                               int32_t out_package_cap) {
    return nodus::artifact::import_buffer_abi(descriptor_path, artifact_path, output_root, output_root,
                                             report, out_wrapper_path, out_wrapper_cap,
                                             out_package_path, out_package_cap);
}
