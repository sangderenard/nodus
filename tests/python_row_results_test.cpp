// The lay's "best" Python row (python_row_workflow.h): the row kept ahead exactly while its source, every module it was
// compiled from and the compiler are what they were, and the Python row otherwise. No compiler runs here: the kept row is
// a second Python row that answers something else, so what a turn answers says which of the two was loaded.
#include "plugin_manager.h"
#include "python_row_results.h"
#include "python_row_workflow.h"
#include "tool_registry.h"
#include "common/tensors/abstraction/abstract_tensor_handle.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;
namespace rows = nodus::python_row;

namespace {
void write(const fs::path& p, const std::string& text) { std::ofstream(p, std::ios::binary | std::ios::trunc) << text; }

// What the loaded row answers for 9.5, with two more outputs than a stack of its inputs' size would hold; -1: it refused.
double answer(const char* tool_id) {
    auto tool = tool_registry_global().create(tool_id);
    if (!tool) return -1.;
    tool->initialize(ToolInitContext{});
    const double given = 9.5;
    double got[3] = {-1., -1., -1.};
    RawStackFrame raw{};
    raw_stack_init_frame(raw, 1024);
    uint64_t in[16]{};
    for (auto& h : in) {
        h = nodus_tensor_create(NODUS_DTYPE_F64, 0, nullptr);
        nodus_tensor_write(h, 0, &given, sizeof(given));
        raw_stack_push_abstract_tensor(raw, nodus::tensors::AbstractTensorHandle{h});
    }
    ToolStackContext context{};
    context.stack.raw = &raw;
    tool->execute_stack(context);
    for (int i = 2; context.succeeded && i >= 0; --i) {
        nodus::tensors::AbstractTensorHandle h{};
        if (raw_stack_pop_abstract_tensor(raw, h)) { nodus_tensor_read(h.id, 0, &got[i], sizeof(double)); nodus_tensor_destroy(h.id); }
    }
    for (const auto h : in) nodus_tensor_destroy(h);
    raw_stack_free_mask(raw);
    if (raw.backend) gp_mem_backend_release(raw.backend);
    tool->shutdown();
    return got[0];
}
}  // namespace

int main() {
    const fs::path nodus = NODUS_REPO_ROOT, turing = TURING_REPO_ROOT, root = fs::temp_directory_path() / "nodus_python_row_results_test";
    if (!fs::is_directory(turing / "src")) { std::cout << "python_row_results_test: SKIP (no Turing checkout)\n"; return 0; }
    std::error_code e;
    fs::remove_all(root, e);
    fs::create_directories(root / "library");
    const auto describe = [&](const std::string& module, const std::string& id, const std::string& value) {
        rows::Descriptor d;
        d.tool_id = id;
        d.tool_name = module;
        d.module_name = module;
        d.callable_name = "row";
        d.source_path = (root / (module + ".py")).generic_string();
        write(d.source_path, "def row(*given):\n    return " + value + ", 0.0, 0.0\n");
        for (int i = 0; i < 16; ++i) d.inputs.push_back(rows::Port{"in" + std::to_string(i), rows::PrimitiveType::Float64});
        for (int i = 0; i < 3; ++i) d.outputs.push_back(rows::Port{"out" + std::to_string(i), rows::PrimitiveType::Float64});
        std::string why;
        if (!rows::write_descriptor(d, (root / (module + ".pyabi")).string(), &why)) std::cerr << why << "\n";
        return d;
    };
    const auto as_python = describe("results_test_python", "test.python_row_results", "given[0]");
    const auto as_kept = describe("results_test_kept", "test.python_row_results.kept", "2.0 * given[0]");
    const auto deploy = [&](const rows::Descriptor& d, const char* target, std::string* wrapper = nullptr) {
        GP_PythonRowDeploymentReport report{};
        char id[1024]{}, staged[4096]{};
        if (!gp_python_row_deploy_and_load((root / (d.module_name + ".pyabi")).string().c_str(), target, nullptr, nullptr, nullptr, nullptr, nodus.string().c_str(),
                                           (root / "library").string().c_str(), &report, id, sizeof(id), nullptr, 0, staged, sizeof(staged))) return -2.;
        if (wrapper) *wrapper = staged;
        const double got = answer(id);
        gp_plugin_unload(id);
        return report.built_ahead == (got == 19. && std::string(target) == "best") && !report.compiler_invoked ? got : -3.;
    };
    int wrong = 0;
    const auto expect = [&](const char* what, double got, double want) {
        if (got != want) { std::cerr << what << ": " << got << ", not " << want << "\n"; ++wrong; }
    };
    rows::Result kept;
    expect("a Python row with more ports than its stack holds twice", deploy(as_kept, "cpython", &kept.wrapper), 19.);
    const fs::path other = root / "beside.py", home = rows::results_library(nodus) / "products" / rows::row_name(as_python);
    write(other, "LIMIT = 3\n");
    kept.verdict = "native";
    kept.compared = "8000 turns";
    kept.library = other.generic_string();                 // any file that is there: this kept row calls none
    kept.row = rows::row_hash(as_python);
    kept.turing = turing.generic_string();
    kept.compiler = rows::compiler_version(turing, nodus);
    kept.sources = {{rows::file_hash(as_python.source_path), as_python.source_path}, {rows::file_hash(other), other.generic_string()}};
    const auto keep = [&](const rows::Result& r) { if (!rows::write_result(home / "1", r)) ++wrong; };
    expect("nothing kept", deploy(as_python, "best"), 9.5);
    keep(kept);
    expect("kept and current", deploy(as_python, "best"), 19.);
    expect("asked for the Python", deploy(as_python, "cpython"), 9.5);
    write(other, "LIMIT = 4\n");
    expect("a module it was compiled from is another", deploy(as_python, "best"), 9.5);
    write(other, "LIMIT = 3\n");
    auto r = kept;
    r.compiler += "0";
    keep(r);
    expect("the compiler is another", deploy(as_python, "best"), 9.5);
    r = kept;
    r.verdict = "python";
    keep(r);
    expect("compared, and left Python", deploy(as_python, "best"), 9.5);
    r = kept;
    r.compared.clear();
    keep(r);
    expect("never compared", deploy(as_python, "best"), 9.5);
    r = kept;
    r.library += ".gone";
    keep(r);
    expect("its library is gone", deploy(as_python, "best"), 9.5);
    r = kept;
    r.wrapper += ".gone";
    keep(r);
    expect("the kept row is gone", deploy(as_python, "best"), 9.5);
    keep(kept);
    write(as_python.source_path, "def row(*given):\n    return given[0], 0.0, 1.0\n");
    expect("its source is another", deploy(as_python, "best"), 9.5);
    fs::remove_all(home, e);
    fs::remove_all(root, e);
    if (wrong) return 1;
    std::cout << "python_row_results_test: OK\n";
    return 0;
}
