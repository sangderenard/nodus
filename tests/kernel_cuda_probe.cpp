#include "../src/kernel_isa.h"
#include "kernel_cuda_source.h"
#include "kernel_eigen_runner.h"
#include "kernel_ir_text.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void bytes(const std::filesystem::path& path, const std::vector<std::uint32_t>& values) {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(values.data()), values.size() * sizeof(values.front()));
    if (!out) throw std::runtime_error("Cannot write " + path.string());
}
}

int main(int argc, char** argv) try {
    if (argc != 3) throw std::invalid_argument("kernel_cuda_probe <kernel.kir> <output directory>");
    std::ifstream input(argv[1]);
    if (!input) throw std::runtime_error("Cannot open KernelIR");
    const std::string text{std::istreambuf_iterator<char>(input), {}};
    const auto kernel = nodus::kernels::parse_kernel_ir_text(text);
    const auto cuda = nodus::kernels::emit_pointwise_cuda(kernel);
    if (kernel.instrs.empty()) throw std::runtime_error("Expected a compute fixture");
    auto invalid = kernel;
    invalid.instrs.front().op = nodus::spirv::OpCode::BARRIER;
    bool refused = false;
    try {
        nodus::kernels::emit_pointwise_cuda(invalid);
    } catch (const std::invalid_argument&) {
        refused = true;
    }
    if (!refused) throw std::runtime_error("CUDA emitter accepted an unsupported barrier");

    const auto directory = std::filesystem::path(argv[2]);
    std::filesystem::create_directories(directory);
    std::ofstream source(directory / "kernel.cu");
    source << cuda;
    if (!source) throw std::runtime_error("Cannot write the CUDA translation unit");

    std::vector<std::vector<std::uint32_t>> data(kernel.buffer_value_ids.size());
    std::vector<nodus::kernels::EigenBufferBinding> bindings;
    std::uint32_t state = 0x342175af;
    for (std::size_t i = 0; i < data.size(); ++i) {
        const auto& type = kernel.values.at(kernel.buffer_value_ids[i]).type;
        auto& storage = data[i];
        storage.resize(kernel.element_count);
        for (auto& bits : storage) {
            state = state * 1664525u + 1013904223u;
            // Finite normal F32 values in [-1, 1), including both signs.
            bits = type.scalar == nodus::spirv::ScalarType::F32
                ? ((state & 0x807fffffu) | 0x3f000000u) : state;
        }
        bytes(directory / ("input-" + std::to_string(i) + ".bin"), storage);
        bindings.push_back({storage.data(), storage.size() * sizeof(storage.front()), !type.is_readonly});
    }
    std::string error;
    if (!nodus::kernels::execute_kernel_eigen(kernel, bindings, &error))
        throw std::runtime_error("KernelIR CPU reference failed: " + error);
    for (std::size_t i = 0; i < data.size(); ++i)
        bytes(directory / ("expected-" + std::to_string(i) + ".bin"), data[i]);
    std::cout << kernel.name << ": " << kernel.element_count << " elements, "
              << bindings.size() << " bindings, CPU reference and CUDA source ready\n";
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
