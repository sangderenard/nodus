#pragma once

#include <string>

namespace nodus::spirv { struct KernelIR; }

namespace nodus::kernels {

// Emits a CUDA C++ translation unit with nodus_cuda_launch(buffers, count, stream).
// Each binding is a device buffer in KernelIR order, with at least element_count
// elements and no overlapping writable ranges. The launcher enqueues work and
// returns the CUDA launch status. The caller owns buffers, transfers and completion.
// Unsupported IR throws before producing a source artifact.
std::string emit_pointwise_cuda(const spirv::KernelIR& kernel);

} // namespace nodus::kernels
