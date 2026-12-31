#pragma once

#include "scope_tensor_shader.h"
#include "phosphor_screen.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <numeric>
#include <span>

namespace studio::machines {

// The display's phosphor storage and its configured Vulkan job. A packet's
// two phosphor states alternate between tensor-library addresses on the GPU.
class ScopeTensorScreen {
public:
    explicit ScopeTensorScreen(const PhosphorScreenSettings& screen)
        : pixels_(std::size_t(screen.texels) * screen.texels), exposure_(screen.exposure),
          settings_{std::uint32_t(screen.texels), std::uint32_t(screen.texels), 0.f, 1.f,
                    std::uint32_t(screen.round), std::uint32_t(screen.graticule)} {
        library_.initialize({});
        auto shader = scope_tensor_shader_contract(settings_.width, settings_.height, screen.tensor_shader);
        const auto quota = std::accumulate(shader.minimum_binding_bytes.begin(), shader.minimum_binding_bytes.end(), std::uint64_t{0});
        if (!library_.device_count() || !order({1, 1, 32, 0, quota, quota}, std::array<std::uint32_t, 1>{0}))
            throw std::runtime_error("The scope's tensor library has no Vulkan storage");
        for (std::size_t i = 0; i < shader.minimum_binding_bytes.size(); ++i)
            if (!order({2, 1, 0, i + 1}, std::vector<std::uint32_t>(shader.minimum_binding_bytes[i] / 4)))
                throw std::runtime_error("The scope could not allocate screen tensor " + std::to_string(i));
        jobs_[0] = std::make_unique<nodus::gpu::GpuShaderJobTool>(library_, 0, shader);
        shader.binding_offsets = {3, 1, 2, 0, 4};
        jobs_[1] = std::make_unique<nodus::gpu::GpuShaderJobTool>(library_, 0, std::move(shader));
    }
    ~ScopeTensorScreen() { jobs_ = {}; library_.shutdown(); }

    void take(std::span<const float> deposits, double seconds) {
        settings_.frame_interval = float(seconds);
        settings_.scale = float(exposure_ / peak_);
        if (!order({8, 1, 0, 2}, deposits) ||
            !order({8, 1, 0, 3}, std::span(&settings_, 1)))
            throw std::runtime_error("The scope did not stage its beam deposits");
        const std::array<std::uint64_t, 5> request{1, 1, settings_.width, ++ticket_, settings_.height};
        std::array<std::uint64_t, 9> receipt{};
        if (!invoke(*jobs_[next_], tensor(NODUS_DTYPE_U64, std::span(request)), 0, receipt) ||
            receipt[4] != ticket_) throw std::runtime_error("The scope shader job did not finish");
        if (ticket_ == 1)
            std::fprintf(stderr, "[scope tensor] Vulkan phosphor completed on %s (%u x %u)\n",
                         library_.device_name(0).c_str(), settings_.width, settings_.height);
        next_ ^= 1;
    }

    void picture(std::vector<std::uint8_t>& out) {
        const auto frame = library_.borrow_cpu(1, 5, false);
        const auto state = library_.borrow_cpu(1, next_ ? 4 : 1, false);
        if (!frame || !state) throw std::runtime_error("The scope's finished tensor was not available");
        out.resize(pixels_ * 4);
        std::memcpy(out.data(), frame.data(), out.size());
        // Match the optical display's brightest-thousandth exposure meter.
        std::array<std::size_t, 512> seen{};
        const auto* rgba = static_cast<const float*>(state.data());
        for (std::size_t i = 0; i < pixels_; ++i)
            if (const auto light = rgba[i * 4 + 3]; light > 0 && std::isfinite(light))
                ++seen[std::clamp(int(std::floor((std::log2(light) + 128.) * 2.)), 1, 511)];
        std::size_t above = 0;
        double peak = 0.;
        for (int k = 511; k >= 1; --k)
            if ((above += seen[k]) > pixels_ / 1000) { peak = std::exp2((k + .5) / 2. - 128.); break; }
        peak_ = std::max({peak_ * .97, peak, 1.e-30});
    }

private:
    template<class T, std::size_t Extent>
    static std::uint64_t tensor(std::uint32_t type, std::span<T, Extent> values) {
        const auto word_bytes = type == NODUS_DTYPE_U64 ? sizeof(std::uint64_t) : sizeof(std::uint32_t);
        const std::uint64_t shape[]{values.size_bytes() / word_bytes};
        auto id = nodus_tensor_create(type, 1, shape);
        if (id && nodus_tensor_write(id, 0, values.data(), values.size_bytes()) != std::int64_t(values.size_bytes())) {
            nodus_tensor_destroy(id);
            id = 0;
        }
        return id;
    }
    template<class Data>
    bool order(const std::array<std::uint64_t, 12>& request, const Data& data) {
        std::array<std::uint64_t, 32> receipt{};
        const auto command = tensor(NODUS_DTYPE_U64, std::span(request));
        // A rank-one U8 tensor is reserved for the library's packed order
        // protocol. These are payload words for the two-tensor stack ABI.
        const auto payload = tensor(NODUS_DTYPE_U32, std::span(data));
        if (!payload) { if (command) nodus_tensor_destroy(command); return false; }
        return invoke(library_, command, payload, receipt);
    }
    template<std::size_t N>
    static bool invoke(ITool& row, std::uint64_t command, std::uint64_t payload,
                       std::array<std::uint64_t, N>& reply) {
        RawStackFrame stack{};
        nodus::tensors::AbstractTensorHandle result{};
        const bool opened = command && raw_stack_init_frame(stack, 4096);
        bool good = opened && raw_stack_push_abstract_tensor(stack, {command}) &&
                    (!payload || raw_stack_push_abstract_tensor(stack, {payload}));
        if (good) {
            ToolStackContext call{};
            call.stack.raw = &stack;
            row.execute_stack(call);
            good = call.succeeded && raw_stack_pop_abstract_tensor(stack, result) &&
                   nodus_tensor_read(result.id, 0, reply.data(), sizeof(reply)) == sizeof(reply) && !reply[0];
        }
        if (result.id && result.id != command && result.id != payload) nodus_tensor_destroy(result.id);
        if (command) nodus_tensor_destroy(command);
        if (payload) nodus_tensor_destroy(payload);
        if (opened) raw_stack_free_mask(stack);
        if (stack.backend) gp_mem_backend_release(stack.backend);
        return good;
    }

    nodus::gpu::TensorStateLibraryTool library_;
    std::array<std::unique_ptr<nodus::gpu::GpuShaderJobTool>, 2> jobs_;
    std::size_t pixels_;
    double exposure_, peak_{1.};
    ScopeTensorParameters settings_;
    std::uint64_t ticket_{};
    int next_{};
};

} // namespace studio::machines
