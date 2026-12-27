#pragma once

#include "gpu_shader_job_tool.h"

#include <cstdint>
#include <stdexcept>
#include <utility>
#include <vector>

namespace studio::machines {

// These are the five bindings of engine_toy/scope_tensor.comp. The first and
// fourth are separate buffers so the current phosphor survives a failed job.
struct ScopeTensorParameters {
    std::uint32_t width, height;
    float frame_interval, scale;
    std::uint32_t round_face, graticule;
};
static_assert(sizeof(ScopeTensorParameters) == 24);

inline nodus::gpu::GpuShaderJobContract scope_tensor_shader_contract(
        std::uint32_t width, std::uint32_t height, std::vector<std::uint32_t> spirv) {
    if (!width || !height || width > 4096 || height > 4096 || spirv.empty())
        throw std::invalid_argument("Invalid scope shader or surface size");
    const std::uint64_t cells = std::uint64_t(width) * height;
    nodus::gpu::GpuShaderJobContract contract;
    contract.id = "nodus.shader.scope.phosphor";
    contract.program_id = 0x73636f706570686full;
    contract.spirv = std::move(spirv);
    contract.minimum_binding_bytes = {cells * 16, cells * 8, sizeof(ScopeTensorParameters), cells * 16, cells * 4};
    contract.writable = {0, 0, 0, 1, 1};
    contract.local_size_x = contract.local_size_y = 8;
    contract.maximum_invocations = width;
    contract.maximum_invocations_y = height;
    return contract;
}

}  // namespace studio::machines
