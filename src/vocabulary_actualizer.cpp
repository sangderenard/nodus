#include "vocabulary_actualizer.h"

#include "canonical_ops.h"
#include "common/tensors/abstraction/tensor_math_eigen.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

// ---------------------------------------------------------------------------
// Emission helpers
// ---------------------------------------------------------------------------

bool atomic_write_file(const fs::path& target, const std::string& contents, std::string& err) {
    fs::path tmp;
    try {
        auto parent = target.parent_path();
        if (!parent.empty()) fs::create_directories(parent);
        std::random_device rd;
        std::mt19937_64 gen(rd());
        std::ostringstream ss;
        ss << std::hex << gen();
        tmp = parent / (target.filename().string() + ".tmp-" + ss.str());
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs.good()) {
            err = "failed to open temp file: " + tmp.string();
            return false;
        }
        ofs << contents;
        ofs.flush();
        ofs.close();
        // Overwrite-on-regenerate: the catalog is the authority, so stale
        // sources must refresh (unlike the module actualizer's
        // write_placeholder_if_missing policy, which protects hand edits).
        fs::rename(tmp, target);
        return true;
    } catch (const std::exception& e) {
        err = e.what();
        try { if (!tmp.empty() && fs::exists(tmp)) fs::remove(tmp); } catch (...) {}
        return false;
    }
}

std::string sanitize_identifier(const std::string& id) {
    std::string out;
    out.reserve(id.size());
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

// ---------------------------------------------------------------------------
// Per-op source generation
//
// Generated tools speak the cross-image-safe currency end to end:
//   - stack values are AbstractTensorHandle (VT_ABSTRACT_TENSOR) -- an 8-byte
//     POD id, never a C++ object pointer, so a tool loaded from a standalone
//     DLL agrees with in-process tools about what is on the stack;
//   - all allocation, description, payload access and computation go through
//     the nodus_tensor_* C ABI (tensor_abi.h), which is the transport layer
//     this repo built for exactly this crossing.
// The two groups are the same row on another engine: the eigen group names
// NODUS_TENSOR_ENGINE_EIGEN in the call. So shapes, strides, broadcasts and
// refusals are the core's own for both, and no row carries operator math.
//
// Operand contract mirrors register_abstract_tensor_tool_ir: operands popped
// right-then-left, everything restored untouched on failure, one output
// pushed on success. Input handles are consumed from the stack but not
// destroyed -- lifetime stays with the producer, matching the registrar's
// caller-owns policy. The output handle is owned by whoever pops it.
// ---------------------------------------------------------------------------

struct GroupInfo {
    const char* dir_name;   // subdirectory under source/tools/vocab/
    const char* group_tag;  // value returned by nodus_tool_backend_group()
    bool id_qualified;      // prefix the tool id with "<group>." ?
};

void emit_stack_prologue(std::ostringstream& ss, int arity) {
    ss << "        if (!ctx.stack.raw) return;\n";
    ss << "        RawStackFrame& frame = *ctx.stack.raw;\n";
    ss << "        nodus::tensors::AbstractTensorHandle right{};\n";
    ss << "        nodus::tensors::AbstractTensorHandle left{};\n";
    if (arity == 2) {
        ss << "        if (!raw_stack_pop_abstract_tensor(frame, right)) return;\n";
    }
    ss << "        if (!raw_stack_pop_abstract_tensor(frame, left)) {\n";
    if (arity == 2) {
        ss << "            raw_stack_push_abstract_tensor(frame, right);\n";
    }
    ss << "            return;\n";
    ss << "        }\n";
    ss << "        auto restore = [&]() {\n";
    ss << "            raw_stack_push_abstract_tensor(frame, left);\n";
    if (arity == 2) {
        ss << "            raw_stack_push_abstract_tensor(frame, right);\n";
    }
    ss << "        };\n";
    ss << "        NodusTensorDesc left_desc{};\n";
    ss << "        if (nodus_tensor_describe(left.id, &left_desc) != NODUS_OK) {\n";
    ss << "            restore(); return;\n";
    ss << "        }\n";
    if (arity == 2) {
        ss << "        NodusTensorDesc right_desc{};\n";
        ss << "        if (nodus_tensor_describe(right.id, &right_desc) != NODUS_OK) {\n";
        ss << "            restore(); return;\n";
        ss << "        }\n";
    }
    ss << "        nodus::tensors::AbstractTensorHandle output{};\n";
    ss << "        output.id = nodus_tensor_create(left_desc.dtype, left_desc.rank,\n";
    ss << "                                        left_desc.shape);\n";
    ss << "        if (output.id == 0) { restore(); return; }\n";
    ss << "        auto fail = [&]() {\n";
    ss << "            nodus_tensor_destroy(output.id);\n";
    ss << "            restore();\n";
    ss << "        };\n";
}

void emit_stack_epilogue(std::ostringstream& ss) {
    ss << "        if (!raw_stack_push_abstract_tensor(frame, output)) { fail(); return; }\n";
}

// The call of one operation on one engine, `on` being that engine's enumerator
// or null for the calls that name none.
std::string generate_elementwise_body(const nodus::ops::OpDesc& op, const char* on) {
    std::ostringstream ss;
    emit_stack_prologue(ss, op.arity);
    ss << "        if (nodus_tensor_" << (op.arity == 1 ? "unary" : "binary");
    if (on) ss << "_on(" << on << ", "; else ss << "(";
    ss << op.canonical_id << " /* " << op.name << " */, left.id, "
       << (op.arity == 1 ? "" : "right.id, ") << "output.id) != NODUS_OK) {\n";
    ss << "            fail(); return;\n";
    ss << "        }\n";
    emit_stack_epilogue(ss);
    return ss.str();
}

// The matrix product's output has a shape of its own, so its row does too. It
// is the row abstract_tensor.matmul of abstract_tensor_graph_ir.cpp.
std::string generate_matmul_body(const char* on) {
    std::ostringstream ss;
    ss << "        if (!ctx.stack.raw) return;\n";
    ss << "        RawStackFrame& frame = *ctx.stack.raw;\n";
    ss << "        nodus::tensors::AbstractTensorHandle right{}, left{}, output{};\n";
    ss << "        if (!raw_stack_pop_abstract_tensor(frame, right)) return;\n";
    ss << "        if (!raw_stack_pop_abstract_tensor(frame, left)) {\n";
    ss << "            raw_stack_push_abstract_tensor(frame, right);\n";
    ss << "            return;\n";
    ss << "        }\n";
    ss << "        NodusTensorDesc a{}, b{};\n";
    ss << "        if (nodus_tensor_describe(left.id, &a) == NODUS_OK &&\n";
    ss << "            nodus_tensor_describe(right.id, &b) == NODUS_OK && a.rank == 2 && b.rank == 2) {\n";
    ss << "            const uint64_t shape[2] = {a.shape[0], b.shape[1]};\n";
    ss << "            output.id = nodus_tensor_create(a.dtype, 2, shape);\n";
    ss << "        }\n";
    ss << "        if (output.id &&\n            nodus_tensor_matmul";
    if (on) ss << "_on(" << on << ", "; else ss << "(";
    ss << "left.id, right.id, output.id) == NODUS_OK &&\n";
    ss << "            raw_stack_push_abstract_tensor(frame, output)) return;\n";
    ss << "        if (output.id) nodus_tensor_destroy(output.id);\n";
    ss << "        raw_stack_push_abstract_tensor(frame, left);\n";
    ss << "        raw_stack_push_abstract_tensor(frame, right);\n";
    return ss.str();
}

std::string generate_op_source(const nodus::ops::OpDesc& op,
                               const GroupInfo& group,
                               const std::string& tool_id,
                               const std::string& body) {
    const std::string sym = sanitize_identifier(tool_id);
    std::ostringstream ss;
    ss << "// Generated by vocabulary_actualizer -- DO NOT EDIT.\n";
    ss << "// Catalog authority: ops/canonical_ops.json (via include/canonical_ops.h).\n";
    ss << "// op: " << op.name << "  canonical_id: " << op.canonical_id
       << "  arity: " << static_cast<int>(op.arity)
       << "  backend_group: " << group.group_tag << "\n";
    ss << "#include \"tool_api.h\"\n";
    ss << "#include \"value_types.h\"\n";
    ss << "#include \"common/tensors/abstraction/abstract_tensor_handle.h\"\n";
    ss << "#include \"common/tensors/abstraction/tensor_abi.h\"\n";
    ss << "\n";
    ss << "namespace {\n";
    ss << "class VocabTool_" << sym << " final : public ITool {\n";
    ss << "public:\n";
    ss << "    const char* id_cstr() const noexcept override { return \"" << tool_id << "\"; }\n";
    ss << "    const char* name_cstr() const noexcept override { return \""
       << group.group_tag << " " << op.name << "\"; }\n";
    ss << "    ToolCaps caps() const override { return static_cast<ToolCaps>(0); }\n";
    ss << "    void initialize(const ToolInitContext&) override {}\n";
    ss << "    void shutdown() override {}\n";
    ss << "    void tick(double, HostAPI&) override {}\n";
    ss << "    void render(RenderContext&) override {}\n";
    // Its operands are read, never kept nor destroyed: in a table with a tensor_returns row they go back to the mint.
    ss << "    ToolTensorRole tensor_role() const override { return ToolTensorRole::Borrower; }\n";
    ss << "    int32_t port_count() const override { return 2; }\n";
    ss << "    ToolPortSpec port_spec(int32_t idx) const override {\n";
    ss << "        if (idx == 0) return ToolPortSpec{ToolPortKind::Argument, "
       << static_cast<int>(op.arity) << "};\n";
    ss << "        if (idx == 1) return ToolPortSpec{ToolPortKind::Return, 1};\n";
    ss << "        return ToolPortSpec{};\n";
    ss << "    }\n";
    ss << "    void execute_stack(ToolStackContext& ctx) override {\n";
    ss << body;
    ss << "    }\n";
    ss << "};\n";
    ss << "} // namespace\n";
    ss << "\n";
    ss << "extern \"C\" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() {\n";
    ss << "    return new VocabTool_" << sym << "();\n";
    ss << "}\n";
    ss << "extern \"C\" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) {\n";
    ss << "    delete t;\n";
    ss << "}\n";
    ss << "extern \"C\" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() {\n";
    ss << "    return __FILE__;\n";
    ss << "}\n";
    ss << "#if !defined(NODUS_PLUGIN_COMPOSITE)\n";
    ss << "extern \"C\" NODUS_PLUGIN_EXPORT const char* nodus_tool_backend_group() {\n";
    ss << "    return \"" << group.group_tag << "\";\n";
    ss << "}\n";
    ss << "#endif\n";
    return ss.str();
}

} // namespace

extern "C" int gp_vocabulary_actualize_tools(const char* output_root,
                                             uint32_t group_mask,
                                             GP_VocabActualizeReport* report) {
    if (!output_root || !*output_root || group_mask == 0u) return 0;

    GP_VocabActualizeReport local{};
    const fs::path root = output_root;
    const fs::path vocab_dir = root / "source" / "tools" / "vocab";

    std::vector<GroupInfo> groups;
    if (group_mask & GP_VOCAB_GROUP_INMEMORY) groups.push_back({"inmemory", "inmemory", false});
    if (group_mask & GP_VOCAB_GROUP_EIGEN) groups.push_back({"eigen", "eigen", true});

    std::ostringstream manifest;
    manifest << "VOCABLIB V1\n";

    bool io_ok = true;
    for (const auto& op : nodus::ops::kOps) {
        ++local.ops_considered;
        // The membrane gate: exactly the subset the CPU evaluator implements.
        // Same filter as register_abstract_tensor_tool_ir and the canvas
        // bridge -- widening it ahead of the evaluator mints tools that
        // compute wrong, so it must stay in lockstep with them.
        // The matrix product is the one operation let in by name: it has no
        // elementwise code, and nodus_tensor_matmul carries it.
        const bool product =
            op.canonical_id == static_cast<uint16_t>(nodus::ops::CanonicalOp::MATMUL);
        if (!product && (op.ct_value < 0 || (op.arity != 1 && op.arity != 2))) continue;
        ++local.ops_eligible;

        for (const auto& group : groups) {
            const std::string name(op.name);
            const bool eigen = std::string(group.group_tag) == "eigen";
            if (eigen && !product &&
                !nodus::tensors::eigen_math::has(static_cast<nodus::ops::CanonicalOp>(op.canonical_id))) {
                std::cerr << "vocabulary_actualizer: shortfall: op '" << name
                          << "' is not in the eigen lane; source withheld\n";
                ++local.shortfalls;
                continue;
            }
            const char* const on = eigen ? "NODUS_TENSOR_ENGINE_EIGEN" : nullptr;
            const std::string body =
                product ? generate_matmul_body(on) : generate_elementwise_body(op, on);

            const std::string tool_id = group.id_qualified
                ? (std::string(group.group_tag) + ".abstract_tensor." + name)
                : ("abstract_tensor." + name);
            const fs::path out_path =
                vocab_dir / group.dir_name / ("abstract_tensor_" + name + ".cpp");
            const std::string contents = generate_op_source(op, group, tool_id, body);
            std::string err;
            if (!atomic_write_file(out_path, contents, err)) {
                std::cerr << "vocabulary_actualizer: failed to write "
                          << out_path.generic_string() << ": " << err << "\n";
                io_ok = false;
                continue;
            }
            ++local.sources_written;
            manifest << "VOCABTOOL " << tool_id << " " << group.group_tag << " \""
                     << out_path.generic_string() << "\"\n";
            ++local.manifest_entries;
        }
    }

    std::string err;
    if (!atomic_write_file(root / "vocab_manifest.txt", manifest.str(), err)) {
        std::cerr << "vocabulary_actualizer: failed to write manifest: " << err << "\n";
        io_ok = false;
    }

    if (report) *report = local;
    std::cerr << "vocabulary_actualizer: considered=" << local.ops_considered
              << " eligible=" << local.ops_eligible
              << " written=" << local.sources_written
              << " shortfalls=" << local.shortfalls << "\n";
    return io_ok ? 1 : 0;
}
