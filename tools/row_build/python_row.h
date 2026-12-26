#pragma once
#include <filesystem>
#include <map>
#include <string>

struct PythonRowBuild {
    std::filesystem::path descriptor, repo, program, python, turing;
    int limit = 240;                 // seconds for each try
    bool again = false;              // though a current result is kept
    std::map<std::string, size_t> sizes;     // how long a bytes port is given, where the row takes one length only
};
int build_python_row(const PythonRowBuild& build);
int compare_python_row(const std::filesystem::path& descriptor, const std::filesystem::path& receipt, const std::filesystem::path& repo,
                       const std::map<std::string, size_t>& sizes);
