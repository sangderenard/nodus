#pragma once
// How a row with bytes ports takes its turn: one set of rules for the Python row (python_row_tool.cpp) and for the library
// compiled from it (compiled_payloads.h), so that the two can only differ in what they compute. A payload is a port's bytes:
// a number in its own width, a bytes port whatever length it was given.
//
//   on the stack   a number is a tensor of one element of the port's dtype, a bytes port a whole uint8 tensor. An empty
//                  bytes result pushes nothing.
//   on a table     a number is a field of one element of the port's dtype; a bytes port takes its field's whole memory,
//                  whatever numbers another row reads there, and a result must fill its field exactly.
//
// A refusal publishes nothing.
#include "table_object.h"
#include "tool_api.h"
#include "common/tensors/abstraction/abstract_tensor_handle.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <vector>

namespace nodus::row_payloads {

struct Port {
    const char* name;
    int32_t dtype;                                  // NODUS_DTYPE_*; a bytes port's is NODUS_DTYPE_U8
    bool bytes;
};
using Views = std::vector<std::span<const uint8_t>>;
using Payloads = std::vector<std::vector<uint8_t>>;

struct Storage { int32_t dtype; const char* name; size_t width; };
inline constexpr Storage storages[] = {
    {NODUS_DTYPE_F32, "float32", 4}, {NODUS_DTYPE_F64, "float64", 8}, {NODUS_DTYPE_I8, "int8", 1},     {NODUS_DTYPE_I16, "int16", 2},
    {NODUS_DTYPE_I32, "int32", 4},   {NODUS_DTYPE_I64, "int64", 8},   {NODUS_DTYPE_U8, "uint8", 1},    {NODUS_DTYPE_U16, "uint16", 2},
    {NODUS_DTYPE_U32, "uint32", 4},  {NODUS_DTYPE_U64, "uint64", 8},
};
inline const Storage* storage_of(int32_t dtype) {
    for (const auto& s : storages) if (s.dtype == dtype) return &s;
    return nullptr;
}
inline size_t width_of(const char* name) {
    if (name) for (const auto& s : storages) if (!std::strcmp(s.name, name)) return s.width;
    return 0;
}
inline bool refuse(std::string* error, std::string text) {
    if (error) *error = std::move(text);
    return false;
}

// `call(views, payloads, error)` runs the row. `inputs` were taken off the stack, and stay the caller's: to put back when
// this is false.
template <class Call>
bool on_stack(const std::vector<nodus::tensors::AbstractTensorHandle>& inputs, std::span<const Port> in, std::span<const Port> out,
              RawStackFrame& stack, Call&& call, std::string* error) {
    Payloads given(inputs.size()), made;
    Views views;
    for (size_t i = 0; i < inputs.size(); ++i) {
        const Port& port = in[i];
        const std::string name = port.name;
        const Storage* kind = storage_of(port.dtype);
        NodusTensorDesc t{};
        if (!inputs[i].id || nodus_tensor_describe(inputs[i].id, &t) != NODUS_OK) return refuse(error, "input " + name + " is not a tensor");
        if (!kind || t.dtype != static_cast<decltype(t.dtype)>(port.dtype) ||
            (port.bytes ? t.total_bytes > static_cast<uint64_t>((std::numeric_limits<std::ptrdiff_t>::max)()) : t.element_count != 1))
            return refuse(error, "tensor input " + name + " does not match its declared type");
        given[i].resize(port.bytes ? static_cast<size_t>(t.total_bytes) : kind->width);
        if (!given[i].empty() && nodus_tensor_read(inputs[i].id, 0, given[i].data(), given[i].size()) != static_cast<int64_t>(given[i].size()))
            return refuse(error, "could not read tensor input " + name);
        views.emplace_back(given[i]);
    }
    if (!call(views, made, error)) return false;
    std::vector<nodus::tensors::AbstractTensorHandle> outputs;
    for (size_t i = 0; i < made.size(); ++i) {
        if (made[i].empty()) continue;                                 // an empty bytes result pushes nothing
        const uint64_t shape[1] = {static_cast<uint64_t>(made[i].size())};
        const auto dtype = static_cast<decltype(NODUS_DTYPE_U8)>(out[i].dtype);
        uint64_t id = out[i].bytes ? nodus_tensor_create(dtype, 1, shape) : nodus_tensor_create(dtype, 0, nullptr);
        if (id && nodus_tensor_write(id, 0, made[i].data(), made[i].size()) != static_cast<int64_t>(made[i].size())) {
            nodus_tensor_destroy(id);
            id = 0;
        }
        if (!id) {
            for (auto& o : outputs) nodus_tensor_destroy(o.id);
            return refuse(error, std::string("could not materialize row output ") + out[i].name);
        }
        outputs.push_back(nodus::tensors::AbstractTensorHandle{id});
    }
    for (size_t i = 0; i < outputs.size(); ++i) {
        if (raw_stack_push_abstract_tensor(stack, outputs[i])) continue;
        for (size_t k = 0; k < i; ++k) { nodus::tensors::AbstractTensorHandle undo{}; raw_stack_pop_abstract_tensor(stack, undo); }
        for (auto& o : outputs) nodus_tensor_destroy(o.id);
        return refuse(error, "row outputs do not fit the row stack");
    }
    return true;
}

// 1: ran; 0: the table's object has none of the row's fields; -1: refused.
template <class Call>
int on_table(const ToolTableObject& object, std::span<const Port> in, std::span<const Port> out, Call&& call, std::string* error) {
    if (!object.field) return 0;
    size_t found = 0;
    const auto field = [&](const Port& port) -> std::span<uint8_t> {
        uint64_t count = 0;
        const char* storage = nullptr;
        auto* data = static_cast<uint8_t*>(object.field(object.host, port.name, &count, &storage));
        if (!data) return {};
        ++found;
        const size_t width = width_of(storage);
        if (port.bytes) {
            if (!width || count > static_cast<uint64_t>((std::numeric_limits<std::ptrdiff_t>::max)()) / width) return {};
            return {data, static_cast<size_t>(count) * width};
        }
        const Storage* kind = storage_of(port.dtype);
        if (!kind || !storage || std::strcmp(storage, kind->name) || count != 1) return {};
        return {data, width};
    };
    Views inputs;
    std::vector<std::span<uint8_t>> outputs;
    for (const auto& port : in) inputs.push_back(field(port));
    for (const auto& port : out) outputs.push_back(field(port));
    if (!found) return 0;
    for (size_t i = 0; i < inputs.size(); ++i)
        if (inputs[i].empty()) { refuse(error, std::string("missing or incompatible table input ") + in[i].name); return -1; }
    for (size_t i = 0; i < outputs.size(); ++i)
        if (outputs[i].empty()) { refuse(error, std::string("missing or incompatible table output ") + out[i].name); return -1; }
    Payloads made;
    if (!call(inputs, made, error)) return -1;
    for (size_t i = 0; i < outputs.size(); ++i)
        if (made[i].size() != outputs[i].size()) { refuse(error, std::string("row result does not fit table field ") + out[i].name); return -1; }
    for (size_t i = 0; i < outputs.size(); ++i) std::memcpy(outputs[i].data(), made[i].data(), made[i].size());
    return 1;
}

}  // namespace nodus::row_payloads
