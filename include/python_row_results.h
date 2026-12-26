#pragma once
// What became of a Python row compiled ahead of the lay (nodus_row_build <row>.pyabi). Each build keeps one folder,
//
//     module_library/products/python_rows/products/<row>/<when>-<try>/result.txt
//
// and python_rows is a module library of its own: the wrapper is in its source/tools, the built row in its bin. The lay
// (python_row_workflow.h, target "best") reads the record and never starts a compiler. The .py says what the row is; a build
// of it is a cache, which holds while the row, every source it was compiled from and every compiler module that took part
// are what they were. Anything else leaves the row Python. A commit that touches none of those files changes nothing.
#include "python_row_tool.h"

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace nodus::python_row {

struct Module {                                                 // a file of the compiler that took part in a build
    std::string sha256, name, path;
};

struct Result {
    std::string verdict;                                        // "native", "call-outs" or "python"
    std::string row;                                            // row_hash: ports, names and the source's own text
    std::string turing;                                         // the Turing checkout
    std::string wrapper;                                        // the staged wrapper source of the compiled row
    std::string library;                                        // the compiled library it calls
    std::string compared;                                       // what was compared with the Python row; empty: nothing was
    std::vector<std::pair<std::string, std::string>> sources;   // text hash, path: every module it was compiled from
    // Turing's own record of the build (native_law_kernels.PieceCompilerRecord), with the contract, the driver and the
    // call-out finder; of every try that was made. A try that was stopped has only what was loaded before it began.
    std::vector<Module> compiler;
    std::vector<std::string> notes;                             // what each try came to, what was compared, the times
};

std::filesystem::path results_library(const std::filesystem::path& nodus_root);
// <module>__<hash of the tool id>: two chips of one Python source are two rows.
std::string row_name(const Descriptor& descriptor);
std::string row_hash(const Descriptor& descriptor);
std::string file_hash(const std::filesystem::path& file);
// The driver's python-row-compiler.txt of one try: "<sha256> <module> <path>" a line.
std::vector<Module> read_compiler(const std::filesystem::path& file);

bool write_result(const std::filesystem::path& folder, const Result& result);
// None: `why` says what is not as it was. A result is returned only when it names its compiler, and one that is not "python"
// only when it was compared and has its library.
std::optional<Result> current_result(const Descriptor& descriptor, const std::filesystem::path& nodus_root, std::string* why = nullptr);

}  // namespace nodus::python_row
