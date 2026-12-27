#include "kernel_cuda_source.h"

#include "../kernel_isa.h"
#include "canonical_ops.h"
#include "kernel_spirv_assembler.h"

#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <type_traits>

namespace nodus::kernels {
namespace {

using spirv::OpCode;
using spirv::Operand;
using spirv::ScalarType;
using ops::CanonicalOp;

enum class Storage { undefined, scalar, buffer, address };

struct Value {
    ScalarType type{};
    Storage storage{};
    bool readonly{};
};

void require(bool valid, const char* reason) {
    if (!valid) throw std::invalid_argument(reason);
}

const char* cuda_type(ScalarType type) {
    switch (type) {
        case ScalarType::F32: return "float";
        case ScalarType::I32: return "int32_t";
        case ScalarType::U32: return "uint32_t";
    }
    throw std::invalid_argument("Unknown CUDA scalar type");
}

std::string name(std::uint32_t id) { return "v" + std::to_string(id); }

struct Scalar {
    ScalarType type;
    std::string source;
};

Scalar scalar(const Operand& operand, const std::vector<Value>& values) {
    return std::visit([&](auto value) -> Scalar {
        using T = decltype(value);
        if constexpr (std::is_same_v<T, spirv::ValueRef>) {
            if (value.id == kGlobalIndexValue) return {ScalarType::U32, "gid"};
            const auto& input = values.at(value.id);
            require(input.storage == Storage::scalar, "Expected a defined CUDA scalar");
            return {input.type, name(value.id)};
        } else if constexpr (std::is_same_v<T, float>) {
            require(std::isfinite(value), "Nonfinite CUDA literal");
            std::ostringstream literal;
            literal.imbue(std::locale::classic());
            literal << std::scientific << std::setprecision(std::numeric_limits<float>::max_digits10)
                    << value << 'f';
            return {ScalarType::F32, literal.str()};
        } else if constexpr (std::is_same_v<T, std::uint32_t>) {
            return {ScalarType::U32, std::to_string(value) + "u"};
        } else {
            return {ScalarType::I32, std::to_string(value)};
        }
    }, operand.v);
}

struct Operation {
    CanonicalOp id;
    OpCode code;
    ScalarType type;
    const char* spelling;
    bool function;
};

constexpr Operation operations[] = {
    {CanonicalOp::ADD, OpCode::BINARY, ScalarType::F32, "+", false},
    {CanonicalOp::SUB, OpCode::BINARY, ScalarType::F32, "-", false},
    {CanonicalOp::MUL, OpCode::BINARY, ScalarType::F32, "*", false},
    {CanonicalOp::TRUEDIV, OpCode::BINARY, ScalarType::F32, "/", false},
    {CanonicalOp::SQRT, OpCode::UNARY, ScalarType::F32, "sqrtf", true},
    {CanonicalOp::TANH, OpCode::UNARY, ScalarType::F32, "tanhf", true},
    {CanonicalOp::BITXOR, OpCode::XOR, ScalarType::U32, "^", false},
    {CanonicalOp::BITAND, OpCode::AND, ScalarType::U32, "&", false},
    {CanonicalOp::BITOR, OpCode::OR, ScalarType::U32, "|", false},
    {CanonicalOp::SHL, OpCode::BINARY, ScalarType::U32, "<<", false},
    {CanonicalOp::SHR, OpCode::BINARY, ScalarType::U32, ">>", false},
};

void emit_instruction(std::ostream& out, const spirv::Instruction& ins,
                      std::vector<Value>& values) {
    const auto arity = [&](std::size_t inputs, std::size_t outputs) {
        require(ins.inputs.size() == inputs && ins.outputs.size() == outputs,
                "Unexpected CUDA instruction arity");
    };
    const auto reference = [&](std::size_t index) {
        return std::get<spirv::ValueRef>(ins.inputs.at(index).v).id;
    };
    const auto define = [&](Storage storage, ScalarType type, bool readonly = false) {
        const auto id = ins.outputs.at(0).id;
        auto& value = values.at(id);
        require(value.storage == Storage::undefined && value.type == type,
                "Invalid CUDA result definition");
        value = {type, storage, readonly};
        return name(id);
    };
    switch (ins.op) {
        case OpCode::ADDR: {
            arity(2, 1);
            const auto id = reference(0);
            const auto buffer = values.at(id);
            require(buffer.storage == Storage::buffer && reference(1) == kGlobalIndexValue,
                    "CUDA pointwise buffers must be indexed by the global invocation");
            const auto pointer = define(Storage::address, buffer.type, buffer.readonly);
            out << "  auto* " << pointer << " = " << name(id) << " + gid;\n";
            return;
        }
        case OpCode::LOAD: {
            arity(1, 1);
            const auto id = reference(0);
            const auto address = values.at(id);
            require(address.storage == Storage::address, "CUDA load needs a buffer address");
            const auto result = define(Storage::scalar, address.type);
            out << "  const " << cuda_type(address.type) << ' ' << result << " = *" << name(id) << ";\n";
            return;
        }
        case OpCode::STORE: {
            arity(2, 0);
            const auto id = reference(0);
            const auto address = values.at(id);
            const auto input = scalar(ins.inputs[1], values);
            require(address.storage == Storage::address && !address.readonly && address.type == input.type,
                    "CUDA store needs a writable buffer address of the same type");
            out << "  *" << name(id) << " = " << input.source << ";\n";
            return;
        }
        default:
            break;
    }
    for (const auto& op : operations) {
        if (op.code != ins.op || static_cast<int>(op.id) != ins.sub_op) continue;
        arity(op.function ? 1 : 2, 1);
        const auto left = scalar(ins.inputs[0], values);
        require(left.type == op.type, "CUDA operation input type is unsupported");
        std::string expression;
        if (op.function) {
            expression = std::string(op.spelling) + "(" + left.source + ")";
        } else {
            const auto right = scalar(ins.inputs[1], values);
            require(right.type == op.type, "CUDA operation input type is unsupported");
            if (op.id == CanonicalOp::SHL || op.id == CanonicalOp::SHR) {
                const auto* shift = std::get_if<std::uint32_t>(&ins.inputs[1].v);
                require(shift && *shift < 32, "CUDA shift requires a bounded unsigned immediate");
            }
            expression = left.source + " " + op.spelling + " " + right.source;
        }
        const auto result = define(Storage::scalar, op.type);
        out << "  const " << cuda_type(op.type) << ' ' << result << " = " << expression << ";\n";
        return;
    }
    throw std::invalid_argument("Unsupported CUDA opcode " + std::to_string(static_cast<int>(ins.op))
                                + ", canonical sub-op " + std::to_string(ins.sub_op));
}
} // namespace

std::string emit_pointwise_cuda(const spirv::KernelIR& kernel) {
    const auto [threads, y, z] = kernel.suggested_local_size;
    require(kernel.element_count && threads && threads <= 1024 && y == 1 && z == 1,
            "CUDA pointwise lowering requires a nonempty one-dimensional launch");
    require(kernel.budget_value_id == spirv::KernelIR::kNoBudget && !kernel.buffer_value_ids.empty(),
            "CUDA pointwise lowering requires buffers and no cooperative budget");

    std::vector<Value> values;
    values.reserve(kernel.values.size());
    for (const auto& def : kernel.values) {
        require(def.type.shape.empty(), "CUDA pointwise lowering supports scalar elements only");
        values.push_back({def.type.scalar});
    }
    std::ostringstream source, arguments;
    source << "#include <cuda_runtime.h>\n#include <stdint.h>\n"
              "__global__ void nodus_pointwise(";
    for (std::size_t i = 0; i < kernel.buffer_value_ids.size(); ++i) {
        const auto id = kernel.buffer_value_ids[i];
        const auto& def = kernel.values.at(id);
        auto& value = values.at(id);
        require(def.type.is_buffer && value.storage == Storage::undefined, "Invalid CUDA buffer binding");
        value.storage = Storage::buffer;
        value.readonly = def.type.is_readonly;
        const auto* qualifier = value.readonly ? "const " : "";
        if (i) { source << ", "; arguments << ", "; }
        source << qualifier << cuda_type(value.type) << "* " << name(id);
        arguments << "static_cast<" << qualifier << cuda_type(value.type) << "*>(buffers[" << i << "])";
    }
    source << ") {\n"
              "  const uint32_t gid = blockIdx.x * blockDim.x + threadIdx.x;\n"
              "  if (gid >= " << kernel.element_count << "u) return;\n";
    for (const auto& inst : kernel.instrs) emit_instruction(source, inst, values);

    const auto blocks = 1u + (kernel.element_count - 1u) / threads;
    source << "}\n"
              "#ifdef _WIN32\n#define NODUS_CUDA_EXPORT __declspec(dllexport)\n"
              "#else\n#define NODUS_CUDA_EXPORT __attribute__((visibility(\"default\")))\n#endif\n"
              "extern \"C\" NODUS_CUDA_EXPORT int nodus_cuda_launch(void* const* buffers, unsigned count, cudaStream_t stream) {\n"
              "  if (!buffers || count != " << kernel.buffer_value_ids.size() << "u) return cudaErrorInvalidValue;\n"
              "  for (unsigned i = 0; i < count; ++i) if (!buffers[i]) return cudaErrorInvalidValue;\n"
              "  nodus_pointwise<<<" << blocks << "u, " << threads << "u, 0, stream>>>("
           << arguments.str() << ");\n"
              "  return cudaGetLastError();\n}\n";
    return source.str();
}

} // namespace nodus::kernels
