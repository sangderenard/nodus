// The logical flow rows (ToolFlow, include/tool_api.h; the table pairs them, include/table_flow.h). One source per row
// id (flow_loop.cpp, flow_if.cpp, ...), each building its own plugin, all of them this one class with its role.
//
// Settings (serialize/deserialize), magic 'NFLW', version 1:
//   condition   the table object's field whose first value is the condition (If, Break, Continue) or the selector
//               (Switch); empty: popped from the top of the stack (a tensor handle's first element -- the handle taken,
//               not destroyed: its producer owns it -- or a stack value). A row with none to read is not taken.
//   expect      1: taken when the condition is nonzero; 0: taken when it is zero (a Break that ends the turn unless a
//               time field lets it through). Break and Continue with no condition and no stack value are taken.
//   case value  a Case row's value.
//   loop mode   a Loop row's turn mode (ToolFlowLoop): 0 Run, 1 once per turn then on below, 2 once per turn then the
//               turn ends.
//   commits     per arrival (0, 1), (destination field, source field) pairs copied in order when the row runs: a Loop
//               header's phi (0 from above, 1 back from its End or a Continue), an If End's merge (0 true arm, 1 false).
//               Fields of a table with a representative class; the copy is the smaller count, same storage only.
#pragma once

#include "tool_api.h"
#include "value_types.h"
#include "common/tensors/abstraction/abstract_tensor_handle.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace nodus_flow {

constexpr std::uint32_t kMagic = 0x574C464Eu;  // 'NFLW'
constexpr std::uint32_t kVersion = 1;

inline std::size_t itemsize(const char* storage) {
    if (!storage) return 0;
    if (!std::strcmp(storage, "float64") || !std::strcmp(storage, "int64") || !std::strcmp(storage, "uint64")) return 8;
    if (!std::strcmp(storage, "float32") || !std::strcmp(storage, "int32") || !std::strcmp(storage, "uint32")) return 4;
    if (!std::strcmp(storage, "int16") || !std::strcmp(storage, "uint16")) return 2;
    if (!std::strcmp(storage, "int8") || !std::strcmp(storage, "uint8") || !std::strcmp(storage, "bool")) return 1;
    return 0;
}

inline bool scalar(const void* p, const char* storage, double* out) {
    if (!std::strcmp(storage, "float64")) { *out = *static_cast<const double*>(p); return true; }
    if (!std::strcmp(storage, "float32")) { *out = *static_cast<const float*>(p); return true; }
    if (!std::strcmp(storage, "int64")) { *out = double(*static_cast<const std::int64_t*>(p)); return true; }
    if (!std::strcmp(storage, "int32")) { *out = *static_cast<const std::int32_t*>(p); return true; }
    if (!std::strcmp(storage, "uint8") || !std::strcmp(storage, "bool")) { *out = *static_cast<const std::uint8_t*>(p); return true; }
    return false;
}

inline bool tensor_first(std::uint64_t id, double* out) {
    NodusTensorDesc d{};
    if (nodus_tensor_describe(id, &d) != NODUS_OK || d.element_count == 0) return false;
    unsigned char b[8] = {};
    const std::size_t n = d.dtype == NODUS_DTYPE_F64 || d.dtype == NODUS_DTYPE_I64 ? 8
                        : d.dtype == NODUS_DTYPE_F32 || d.dtype == NODUS_DTYPE_I32 ? 4
                        : d.dtype == NODUS_DTYPE_U8 || d.dtype == NODUS_DTYPE_BOOL ? 1 : 0;
    if (!n || nodus_tensor_read(id, 0, b, n) != static_cast<std::int64_t>(n)) return false;
    switch (d.dtype) {
        case NODUS_DTYPE_F64: { double v; std::memcpy(&v, b, 8); *out = v; return true; }
        case NODUS_DTYPE_I64: { std::int64_t v; std::memcpy(&v, b, 8); *out = double(v); return true; }
        case NODUS_DTYPE_F32: { float v; std::memcpy(&v, b, 4); *out = v; return true; }
        case NODUS_DTYPE_I32: { std::int32_t v; std::memcpy(&v, b, 4); *out = v; return true; }
        default: *out = b[0]; return true;
    }
}

template <ToolFlow Role>
class FlowRow final : public ITool {
public:
    FlowRow(const char* id, const char* name) : id_(id), name_(name) {}
    const char* id_cstr() const noexcept override { return id_; }
    const char* name_cstr() const noexcept override { return name_; }
    ToolCaps caps() const override { return static_cast<ToolCaps>(0); }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t port_count() const override { return 0; }
    ToolPortSpec port_spec(int32_t) const override { return ToolPortSpec{}; }
    ToolTensorRole tensor_role() const override { return ToolTensorRole::Borrower; }
    ToolFlow flow_role() const override { return Role; }
    double flow_case() const override { return case_value_; }
    ToolFlowLoop flow_loop() const override { return loop_; }
    int8_t* flow_suspended() override { return Role == ToolFlow::Loop ? &suspended_ : nullptr; }

    bool serialize(OutputArchive& out) const override {
        auto u32 = [&](std::uint32_t v) { return out.write(&v, 4); };
        auto str = [&](const std::string& s) { return u32(static_cast<std::uint32_t>(s.size())) && (s.empty() || out.write(s.data(), s.size())); };
        if (!u32(kMagic) || !u32(kVersion) || !str(condition_) || !u32(expect_ ? 1u : 0u) || !out.write(&case_value_, 8) ||
            !u32(static_cast<std::uint32_t>(loop_))) return false;
        for (const auto& list : commits_) {
            if (!u32(static_cast<std::uint32_t>(list.size()))) return false;
            for (const auto& c : list) if (!str(c.first) || !str(c.second)) return false;
        }
        return true;
    }
    bool deserialize(InputArchive& in) override {
        auto u32 = [&](std::uint32_t& v) { return in.read(&v, 4); };
        auto str = [&](std::string& s) {
            std::uint32_t n = 0;
            if (!u32(n) || n > 4096) return false;
            s.assign(n, '\0');
            return n == 0 || in.read(s.data(), n);
        };
        std::uint32_t magic = 0, version = 0, expect = 0, loop = 0;
        std::string condition;
        double case_value = 0;
        std::vector<std::pair<std::string, std::string>> commits[2];
        if (!u32(magic) || !u32(version) || magic != kMagic || version != kVersion || !str(condition) || !u32(expect) ||
            expect > 1 || !in.read(&case_value, 8) || !u32(loop) || loop > 2)
            return false;
        for (auto& list : commits) {
            std::uint32_t n = 0;
            if (!u32(n) || n > 4096) return false;
            list.resize(n);
            for (auto& c : list) if (!str(c.first) || !str(c.second)) return false;
        }
        condition_ = std::move(condition);
        expect_ = expect != 0;
        case_value_ = case_value;
        loop_ = static_cast<ToolFlowLoop>(loop);
        commits_[0] = std::move(commits[0]);
        commits_[1] = std::move(commits[1]);
        return true;
    }

    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        const int arrival = ctx.flow_arrival == 1 ? 1 : 0;
        if (ctx.object && ctx.object->field)
            for (const auto& c : commits_[arrival]) commit(*ctx.object, c.first, c.second);
        if constexpr (Role == ToolFlow::If || Role == ToolFlow::Break || Role == ToolFlow::Continue || Role == ToolFlow::Switch) {
            double v = 0.0;
            const bool read = condition(ctx, &v);
            if constexpr (Role == ToolFlow::Switch) {
                ctx.flow_value = v;
            } else if (!read) {
                // Nothing to read: an If is not taken; an unconditional Break or Continue is.
                ctx.flow_taken = Role != ToolFlow::If && condition_.empty();
            } else {
                ctx.flow_taken = (v != 0.0) == expect_;
            }
        }
    }

private:
    static void commit(const ToolTableObject& o, const std::string& dst, const std::string& src) {
        std::uint64_t nd = 0, ns = 0;
        const char* sd = nullptr;
        const char* ss = nullptr;
        void* d = o.field(o.host, dst.c_str(), &nd, &sd);
        void* s = o.field(o.host, src.c_str(), &ns, &ss);
        if (!d || !s || d == s || !sd || !ss || std::strcmp(sd, ss) != 0) return;
        const std::size_t size = itemsize(sd);
        if (size) std::memmove(d, s, static_cast<std::size_t>(nd < ns ? nd : ns) * size);
    }

    bool condition(ToolStackContext& ctx, double* v) const {
        if (!condition_.empty()) {
            if (!ctx.object || !ctx.object->field) return false;
            std::uint64_t count = 0;
            const char* storage = nullptr;
            const void* p = ctx.object->field(ctx.object->host, condition_.c_str(), &count, &storage);
            return p && count && storage && scalar(p, storage, v);
        }
        if (!ctx.stack.raw) return false;
        nodus::tensors::AbstractTensorHandle h{};
        if (raw_stack_peek_abstract_tensor(*ctx.stack.raw, h)) {
            if (!raw_stack_pop_abstract_tensor(*ctx.stack.raw, h)) return false;
            return h.id && tensor_first(h.id, v);
        }
        ValueTypeId top = kInvalidValueTypeId;
        if (!raw_stack_peek_type(*ctx.stack.raw, top)) return false;
        *v = tool_stack_pop(ctx.stack);
        return true;
    }

    const char* id_;
    const char* name_;
    std::string condition_;
    bool expect_ = true;
    double case_value_ = 0.0;
    ToolFlowLoop loop_ = ToolFlowLoop::Run;
    int8_t suspended_ = 0;
    std::vector<std::pair<std::string, std::string>> commits_[2];
};

}  // namespace nodus_flow

#define NODUS_FLOW_ROW(ROLE, ID, NAME)                                                                               \
    extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() {                                              \
        return new nodus_flow::FlowRow<ToolFlow::ROLE>(ID, NAME);                                                     \
    }                                                                                                                 \
    extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }                            \
    extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
