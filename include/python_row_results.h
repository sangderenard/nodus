#pragma once
// What became of a Python row compiled ahead of the lay (nodus_row_build <row>.pyabi). Each build keeps one folder,
//
//     module_library/products/python_rows/products/<row>/<when>-<try>/result.txt
//
// and python_rows is a module library of its own: the wrapper is in its source/tools, the built row in its bin. The lay
// (python_row_workflow.h, target "best") reads the record and never starts a compiler. A record holds for as long as the
// row, every source it was compiled from and the compiler are what they were; anything else leaves the row Python.
#include "python_row_tool.h"

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace nodus::python_row {

struct Result {
    std::string verdict;                                        // "native", "call-outs" or "python"
    std::string row;                                            // row_hash: ports, names and the source's own text
    std::string turing, compiler;                               // the Turing checkout and compiler_version of it
    std::string wrapper;                                        // the staged wrapper source of the compiled row
    std::string library;                                        // the compiled library it calls
    std::string compared;                                       // what was compared with the Python row; empty: nothing was
    std::vector<std::pair<std::string, std::string>> sources;   // text hash, path: every module it was compiled from
    std::vector<std::string> notes;                             // what each try came to, what was compared, the times
};

std::filesystem::path results_library(const std::filesystem::path& nodus_root);
// <module>__<hash of the tool id>: two chips of one Python source are two rows.
std::string row_name(const Descriptor& descriptor);
std::string row_hash(const Descriptor& descriptor);
std::string file_hash(const std::filesystem::path& file);
// The Turing checkout's commit, with a hash of what is changed in its src and extraction contracts without being committed and
// of the driver. Empty when that checkout is not there. Asked of Git once in a process.
std::string compiler_version(const std::filesystem::path& turing_root, const std::filesystem::path& nodus_root);

bool write_result(const std::filesystem::path& folder, const Result& result);
// None: `why` says what is not as it was. A result that is not "python" is returned only when it was compared and its
// library is there.
std::optional<Result> current_result(const Descriptor& descriptor, const std::filesystem::path& nodus_root, std::string* why = nullptr);

}  // namespace nodus::python_row
