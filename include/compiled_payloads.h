#pragma once
// A row compiled from Python that has a bytes port: its program between the row's payloads (row_payloads.h) and the buffers
// Turing gives such a program, where a byte is an int64 (artifact_importer.cpp writes the tables from the descriptor).
//
// A bytes result is of a length the program states, or in memory the program made: copied out, then given back to it.
#include "row_payloads.h"

#include <algorithm>
#include <cstdio>
#include <type_traits>
#include <utility>

namespace nodus::row_payloads {

struct Value {
    int32_t dtype;                                  // the program's element
    uint64_t count;                                 // elements; 0: as many as the input `as_long_as` has bytes
    int as_long_as;
    int input;                                      // the row's input it is, or -1: a zeroed buffer
};
struct Result {
    int value;                                      // an output's place in the values; an input the row gives back has the input's
    int length;                                     // the value that says how long it is, or -1: all of it
    int capacity;                                   // -1, or `value` holds the address of the program's own memory, this long
};
struct Extent { int of; uint64_t fixed; };          // a value's elements, or (-1) a number

template <class Size>
struct Program {
    void (*entry)(void**, Size*) = nullptr;
    void (*release)(void**) = nullptr;
    void (*validation_reset)() = nullptr;
    uint32_t (*validation_take)() = nullptr;
    std::span<const Port> in, out;
    std::span<const Value> values;
    std::span<const int> buffers;
    std::span<const Extent> extents;
    std::span<const Result> results;
};

template <class F>
bool of_dtype(int32_t dtype, F&& f) {
    switch (dtype) {
        case NODUS_DTYPE_F32: return f(float{});
        case NODUS_DTYPE_F64: return f(double{});
        case NODUS_DTYPE_I8: return f(int8_t{});
        case NODUS_DTYPE_I16: return f(int16_t{});
        case NODUS_DTYPE_I32: return f(int32_t{});
        case NODUS_DTYPE_I64: return f(int64_t{});
        case NODUS_DTYPE_U8: case NODUS_DTYPE_BOOL: return f(uint8_t{});
        case NODUS_DTYPE_U16: return f(uint16_t{});
        case NODUS_DTYPE_U32: return f(uint32_t{});
        case NODUS_DTYPE_U64: return f(uint64_t{});
        default: return false;
    }
}
// A number as its port holds it; false when an integer does not fit, or a real would have to become one.
inline bool number(int32_t to, std::vector<uint8_t>& out, int32_t from, const void* data) {
    return of_dtype(from, [&](auto source) {
        std::memcpy(&source, data, sizeof(source));
        return of_dtype(to, [&](auto port) {
            using To = decltype(port);
            using From = decltype(source);
            if constexpr (std::is_integral_v<To>) {
                if constexpr (!std::is_integral_v<From>) return false;
                else if (!std::in_range<To>(source)) return false;
            }
            port = static_cast<To>(source);
            out.resize(sizeof(port));
            std::memcpy(out.data(), &port, sizeof(port));
            return true;
        });
    });
}

template <class Size>
bool run(const Program<Size>& p, const Views& in, Payloads& out, std::string* error) {
    std::vector<std::vector<uint64_t>> memory(p.values.size());
    std::vector<uint64_t> count(p.values.size());
    for (size_t i = 0; i < p.values.size(); ++i) {
        const Value& v = p.values[i];
        const Storage* kind = storage_of(v.dtype == NODUS_DTYPE_BOOL ? NODUS_DTYPE_U8 : v.dtype);
        if (!kind) return refuse(error, "the program has a value of no known dtype");
        count[i] = v.count ? v.count : in[static_cast<size_t>(v.as_long_as)].size();
        memory[i].resize(((std::max<uint64_t>)(count[i], 1) * kind->width + 7) / 8);
        if (v.input < 0) continue;
        const auto given = in[static_cast<size_t>(v.input)];
        if (p.in[static_cast<size_t>(v.input)].bytes) std::copy(given.begin(), given.end(), reinterpret_cast<int64_t*>(memory[i].data()));
        else std::memcpy(memory[i].data(), given.data(), given.size());
    }
    std::vector<void*> buffers;
    for (const int i : p.buffers) buffers.push_back(memory[static_cast<size_t>(i)].data());
    std::vector<Size> extents;
    for (const Extent& e : p.extents) {
        const uint64_t n = e.of < 0 ? e.fixed : count[static_cast<size_t>(e.of)];
        if (!std::in_range<Size>(n)) return refuse(error, "a bytes input is longer than the program can be told");
        extents.push_back(static_cast<Size>(n));
    }
    if (p.validation_reset) p.validation_reset();
    p.entry(buffers.data(), extents.empty() ? nullptr : extents.data());
    struct Release {
        const Program<Size>& p; void** buffers;
        ~Release() { if (p.release) p.release(buffers); }
    } release{p, buffers.data()};
    if (const uint32_t code = p.validation_take ? p.validation_take() : 0) return refuse(error, "runtime validation failed with code " + std::to_string(code));
    const auto cell = [&](int i) { int64_t n = 0; std::memcpy(&n, memory[static_cast<size_t>(i)].data(), 8); return n; };
    out.assign(p.out.size(), {});
    for (size_t i = 0; i < p.out.size(); ++i) {
        const Result& r = p.results[i];
        const std::string name = p.out[i].name;
        const void* data = memory[static_cast<size_t>(r.value)].data();
        if (!p.out[i].bytes) {
            if (!number(p.out[i].dtype, out[i], p.values[static_cast<size_t>(r.value)].dtype, data)) return refuse(error, "output " + name + " does not fit its port");
            continue;
        }
        const int64_t room = r.capacity < 0 ? static_cast<int64_t>(count[static_cast<size_t>(r.value)]) : cell(r.capacity), n = r.length < 0 ? room : cell(r.length);
        if (r.capacity >= 0) std::memcpy(&data, data, sizeof(data));
        if (n < 0 || n > room || (n && !data)) return refuse(error, "output " + name + " has no such length");
        const auto* from = static_cast<const int64_t*>(data);
        out[i].resize(static_cast<size_t>(n));
        for (int64_t k = 0; k < n; ++k) {
            if (from[k] < 0 || from[k] > 255) return refuse(error, "output " + name + " has a number that is no byte");
            out[i][static_cast<size_t>(k)] = static_cast<uint8_t>(from[k]);
        }
    }
    return true;
}

// The row's turn, in the order the Python row takes it (python_row_tool.cpp generate_plugin_source).
template <class Size>
void take_turn(ToolStackContext& c, const Program<Size>& p, const char* row) {
    std::string error;
    const auto call = [&](const Views& in, Payloads& out, std::string* why) { return p.entry ? run(p, in, out, why) : refuse(why, "its library did not load"); };
    const auto fail = [&] { c.succeeded = false; std::fprintf(stderr, "compiled row %s: %s\n", row, error.c_str()); };
    c.succeeded = true;
    if (c.object && (!c.stack.raw || !c.stack.raw->byte_count)) {
        const int ran = on_table(*c.object, p.in, p.out, call, &error);
        if (ran < 0) fail();
        if (ran) return;
    }
    if (!c.stack.raw) return;
    std::vector<nodus::tensors::AbstractTensorHandle> inputs(p.in.size());
    size_t popped = 0;
    while (popped < inputs.size() && raw_stack_pop_abstract_tensor(*c.stack.raw, inputs[inputs.size() - 1 - popped])) ++popped;
    if (!popped && !inputs.empty()) return;                            // not asked this turn
    if (popped == inputs.size()) {
        if (on_stack(inputs, p.in, p.out, *c.stack.raw, call, &error)) return;
    } else {
        error = "the stack has not all of its inputs";
    }
    for (size_t i = inputs.size() - popped; i < inputs.size(); ++i) raw_stack_push_abstract_tensor(*c.stack.raw, inputs[i]);
    fail();
}

}  // namespace nodus::row_payloads
