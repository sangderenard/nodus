#include "vulkan_state_bank.h"

#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

int main() {
    using Handle = std::unique_ptr<void, decltype(&gp_mem_backend_release)>;
    gp_mem_backend_vulkan_params_t params{UINT32_MAX, GP_VULKAN_ALLOC_DEVICE_LOCAL};
    nodus::kernels::VulkanDeviceInfo device;
    std::string error;
    Handle context(nodus::kernels::create_vulkan_backend(&params, &device, &error),
                   &gp_mem_backend_release);
    if (!context) { std::cerr << error << '\n'; return 1; }
    constexpr std::size_t bytes = 8 * 1024 * 1024;
    Handle home_a(gp_mem_backend_create_host(bytes), &gp_mem_backend_release);
    Handle home_b(gp_mem_backend_create_host(bytes), &gp_mem_backend_release);
    if (!home_a || !home_b) return 2;
    const auto* host = gp_mem_backend_get_vtable(home_a.get());
    const auto* gpu = gp_mem_backend_get_vtable(context.get());
    std::vector<std::uint8_t> pattern(bytes, 17), changed(bytes, 93), observed(bytes);
    if (!host->copy_to_backend(home_a.get(), 0, pattern.data(), bytes) ||
        !host->copy_to_backend(home_b.get(), 0, pattern.data(), bytes)) return 3;
    nodus::gpu::VulkanStateBank bank(context.get(), bytes);
    if (!bank.add(1001, bytes, home_a.get()) || !bank.add(1002, bytes, home_b.get()))
        return 4;
    {
        auto first = bank.lease(1001, true);
        if (!first || bank.lease(1002)) return 5; // pinned lease blocks eviction
        if (!gpu->copy_to_backend(first.handle(), 0, changed.data(), bytes)) return 6;
    }
    {
        auto second = bank.lease(1002);
        if (!second) return 7;
        if (!gpu->copy_from_backend(second.handle(), 0, observed.data(), bytes) ||
            observed != pattern) return 8;
    }
    if (!host->copy_from_backend(home_a.get(), 0, observed.data(), bytes) ||
        observed != changed) return 9;
    {
        auto first = bank.lease(1001);
        if (!first || !gpu->copy_from_backend(first.handle(), 0, observed.data(), bytes) ||
            observed != changed) return 10;
    }
    if (!bank.flush()) return 11;
    const auto stats = bank.stats();
    if (stats.resident_bytes > stats.budget_bytes || stats.evicted < 2 ||
        stats.reused < 2 || stats.saved != 1 || stats.restored != 3) return 12;
    std::cout << "device=" << device.name << " budget=" << stats.budget_bytes
              << " resident=" << stats.resident_bytes << " reused=" << stats.reused
              << " evicted=" << stats.evicted << " restored=" << stats.restored
              << " saved=" << stats.saved << " keyed_lease=pass\n";
    nodus::gpu::VulkanStateBank warm(context.get(), 2 * bytes);
    if (!warm.add(2001, bytes, home_a.get()) ||
        !warm.add(2002, bytes, home_b.get())) return 13;
    for (int round = 0; round < 3; ++round) {
        auto first = warm.lease(2001);
        if (!first) return 14;
        first.reset();
        auto second = warm.lease(2002);
        if (!second) return 15;
    }
    const auto warm_stats = warm.stats();
    if (warm_stats.evicted || warm_stats.restored != 2 ||
        warm_stats.resident_bytes != 2 * bytes) return 16;
    std::cout << "warm_resident=" << warm_stats.resident_bytes
              << " warm_evictions=" << warm_stats.evicted << '\n';
    nodus::gpu::VulkanStateBank pinned(context.get(), bytes);
    if (!pinned.add(3001, bytes, home_a.get()) ||
        !pinned.add(3002, bytes, home_b.get()) ||
        !pinned.set_pin(3001, true)) return 17;
    if (pinned.stats().pinned_bytes != bytes || pinned.lease(3002)) return 18;
    if (pinned.stats().evicted != 0) return 19;
    {
        auto loan = pinned.lease(3001);
        if (!loan || pinned.set_pin(3001, false)) return 20;
    }
    if (!pinned.set_pin(3001, false) || pinned.stats().pinned_bytes) return 21;
    {
        auto loan = pinned.lease(3002);
        if (!loan || pinned.stats().evicted != 1) return 22;
    }
    // The complete map exceeds this GPU's budget. The library chooses the
    // concrete resident extent, and incoming scatters intersect that extent.
    Handle large(gp_mem_backend_create_host(2*bytes),&gp_mem_backend_release);
    nodus::gpu::VulkanStateBank small(context.get(),bytes);
    if(!large || !small.add(4001,2*bytes,large.get()))return 23;
    const auto* large_host=gp_mem_backend_get_vtable(large.get());
    constexpr std::size_t origin=4096,extent=65536;
    if(!large_host->copy_to_backend(large.get(),origin,pattern.data(),extent))return 24;
    void* resident{};
    {
        auto loan=small.lease_region(4001,origin+4,16,false,origin,extent);
        if(!loan || loan.resident_origin()!=origin || loan.offset()!=4 || loan.bytes()!=extent)return 25;
        resident=loan.handle();
    }
    const std::uint8_t value=93;
    if(!large_host->copy_to_backend(large.get(),origin+8,&value,1))return 26;
    const nodus::gpu::VulkanStateBank::Range update{origin+8,origin+9};
    if(!small.update_ranges(4001,&update,1))return 27;
    {
        auto loan=small.lease_region(4001,origin+8,1);
        std::uint8_t result{};
        if(!loan || loan.handle()!=resident || !gpu->copy_from_backend(loan.handle(),loan.offset(),&result,1) || result!=value)return 28;
    }
    return 0;
}
