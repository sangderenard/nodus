#pragma once

#include "kernel_vulkan_runner.h"
#include "nodus_shell_contract.h"

#include <algorithm>
#include <cstdio>
#include <vector>

namespace nodus::shell {

inline NodusShellGpu native_gpu() {
    NodusShellGpu gpu{};
    std::vector<nodus::kernels::VulkanDeviceInfo> devices;
    if (nodus::kernels::enumerate_vulkan_devices(&devices, nullptr)) {
        const auto found = std::find_if(devices.begin(), devices.end(), [](const auto& device) { return device.compute; });
        if (found != devices.end()) {
            std::snprintf(gpu.adapter, sizeof(gpu.adapter), "%s", found->name.c_str());
            gpu.vendor = found->vendor_id;
            gpu.device = found->device_id;
        }
    }
    if (!gpu.adapter[0]) std::fprintf(stderr, "nodus: no native GPU adapter was enumerated for shell.gpu\n");
    return gpu;
}

}  // namespace nodus::shell
