// The lay's "best" Python row (python_row_workflow.h): the row kept ahead exactly while its source, every module it was
// compiled from and every compiler module that took part are what they were, and the Python row otherwise. No compiler runs
// here: the kept row is a second Python row that answers something else, so what a turn answers says which of the two was
// loaded, and the compiler is a small repository of its own with one module that took part and one that did not.
#include "nodus_link.h"
#include "plugin_manager.h"
#include "plugin_versions.h"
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

std::string sha256_of(const std::string& text) {
    std::string hex;
    for (const auto byte : nodus::link::sha256(text.data(), text.size())) { char b[3]; std::snprintf(b, sizeof(b), "%02x", unsigned(byte)); hex += b; }
    return hex;
}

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
    const fs::path nodus = NODUS_REPO_ROOT, root = fs::temp_directory_path() / "nodus_python_row_results_test", turing = root / "turing";
    std::error_code e;
    fs::remove_all(root, e);
    fs::create_directories(root / "library");
    fs::create_directories(turing / "src" / "compiler");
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
    const auto commit = [&](const char* message) {
        const std::string git = "git -C \"" + turing.generic_string() + "\" -c user.name=test -c user.email=test@localhost -c commit.gpgsign=false ";
        std::string before, after;
        nodus::plugin_versions::run(git + "rev-parse HEAD 2>&1", &before);
        if (!nodus::plugin_versions::run(git + "add -A 2>&1") || !nodus::plugin_versions::run(git + "commit -m " + message + " 2>&1") ||
            !nodus::plugin_versions::run(git + "rev-parse HEAD", &after) || before == after) { std::cerr << "no commit: " << message << "\n"; ++wrong; }
    };
    const fs::path lowering = turing / "src" / "compiler" / "lowering.py", elsewhere = turing / "src" / "compiler" / "elsewhere.py";
    const std::string lowers = "LOWERS = 1\n";
    write(lowering, lowers);
    write(elsewhere, "OTHER = 1\n");
    if (!nodus::plugin_versions::run("git init \"" + turing.generic_string() + "\" 2>&1")) ++wrong;
    commit("first");
    rows::Result kept;
    expect("a Python row with more ports than its stack holds twice", deploy(as_kept, "cpython", &kept.wrapper), 19.);
    const fs::path other = root / "beside.py", home = rows::results_library(nodus) / "products" / rows::row_name(as_python);
    write(other, "LIMIT = 3\n");
    kept.verdict = "native";
    kept.compared = "8000 turns";
    kept.library = other.generic_string();                 // any file that is there: this kept row calls none
    kept.row = rows::row_hash(as_python);
    kept.turing = turing.generic_string();
    write(root / "python-row-compiler.txt", sha256_of(lowers) + " src.compiler.lowering " + lowering.generic_string() + "\n");
    kept.compiler = rows::read_compiler(root / "python-row-compiler.txt");
    kept.sources = {{rows::file_hash(as_python.source_path), as_python.source_path}, {rows::file_hash(other), other.generic_string()}};
    const auto keep = [&](const rows::Result& r) { if (!rows::write_result(home / "1", r)) ++wrong; };
    expect("nothing kept", deploy(as_python, "best"), 9.5);
    keep(kept);
    expect("kept and current", deploy(as_python, "best"), 19.);
    write(home / "1" / "result.txt", "NODUS PYTHON ROW RESULT V1\nVERDICT python\n");
    expect("a record of an older form", deploy(as_python, "best"), 9.5);
    keep(kept);
    expect("asked for the Python", deploy(as_python, "cpython"), 9.5);
    write(other, "LIMIT = 4\n");
    expect("a module it was compiled from is another", deploy(as_python, "best"), 9.5);
    write(other, "LIMIT = 3\n");
    auto r = kept;
    r.compiler.clear();
    keep(r);
    expect("its compiler is not named", deploy(as_python, "best"), 9.5);
    r.verdict = "python";                                      // left Python by no compiler: it is to be tried
    keep(r);
    if (rows::current_result(as_python, nodus)) { std::cerr << "a row no compiler tried counts as done\n"; ++wrong; }
    keep(kept);
    write(elsewhere, "OTHER = 2\n");
    expect("an unrelated module of the compiler is another, not committed", deploy(as_python, "best"), 19.);
    commit("unrelated");
    expect("an unrelated commit of the compiler", deploy(as_python, "best"), 19.);
    write(lowering, "LOWERS = 2\n");
    expect("a compiler module that took part is another, not committed", deploy(as_python, "best"), 9.5);
    commit("lowering");
    expect("a compiler module that took part is another, committed", deploy(as_python, "best"), 9.5);
    write(lowering, lowers);
    expect("that module as it was", deploy(as_python, "best"), 19.);
    fs::remove(lowering, e);
    expect("that module is gone", deploy(as_python, "best"), 9.5);
    write(lowering, lowers);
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
