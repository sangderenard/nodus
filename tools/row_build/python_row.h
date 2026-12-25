#pragma once
#include <filesystem>

struct PythonRowBuild {
    std::filesystem::path descriptor, repo, program, python, turing;
    int limit = 240;                 // seconds for each try
    bool again = false;              // though a current result is kept
};
int build_python_row(const PythonRowBuild& build);
int compare_python_row(const std::filesystem::path& descriptor, const std::filesystem::path& receipt, const std::filesystem::path& repo);
