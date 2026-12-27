#include "kernel_library_session.h"
#include "module_library/source/tools/house/scope_tensor_shader.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <vector>

namespace {
constexpr std::uint64_t card = 501;
constexpr std::uint64_t base = 31000;
constexpr std::uint32_t width = 32, height = 32;
constexpr std::size_t cells = width * height;

template <class T>
std::uint64_t tensor(std::uint32_t type, std::span<const T> values) {
    const std::uint64_t shape[]{values.size()};
    const auto handle = nodus_tensor_create(type, 1, shape);
    if (handle && nodus_tensor_write(handle, 0, values.data(), values.size_bytes()) == std::int64_t(values.size_bytes()))
        return handle;
    if (handle) nodus_tensor_destroy(handle);
    return 0;
}

template <std::size_t N>
bool execute(ITool& row, std::uint64_t request, std::uint64_t payload, std::array<std::uint64_t, N>& reply) {
    RawStackFrame stack{};
    if (!request || !raw_stack_init_frame(stack, 4096)) return false;
    bool okay = raw_stack_push_abstract_tensor(stack, {request});
    if (payload) okay = okay && raw_stack_push_abstract_tensor(stack, {payload});
    ToolStackContext context{};
    context.stack.raw = &stack;
    if (okay) row.execute_stack(context);
    nodus::tensors::AbstractTensorHandle result{};
    okay = okay && context.succeeded && raw_stack_pop_abstract_tensor(stack, result) &&
           nodus_tensor_read(result.id, 0, reply.data(), sizeof(reply)) == sizeof(reply) && reply[0] == 0;
    if (result.id && result.id != request && result.id != payload) nodus_tensor_destroy(result.id);
    raw_stack_free_mask(stack);
    if (stack.backend) gp_mem_backend_release(stack.backend);
    return okay;
}

bool library_command(ITool& library, const std::array<std::uint64_t, 12>& order, std::uint64_t payload) {
    const auto command = tensor<std::uint64_t>(NODUS_DTYPE_U64, order);
    std::array<std::uint64_t, 32> reply{};
    const bool okay = payload && execute(library, command, payload, reply);
    if (command) nodus_tensor_destroy(command);
    if (payload) nodus_tensor_destroy(payload);
    return okay;
}

std::uint32_t bits(float x) { return std::bit_cast<std::uint32_t>(x); }
std::uint32_t green(std::uint32_t pixel) { return (pixel >> 8) & 255; }
}

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "Usage: scope_tensor_shader_test <scope-tensor.spv>\n";
        return 2;
    }
    std::ifstream file(argv[1], std::ios::binary);
    const std::vector<char> bytes(std::istreambuf_iterator<char>(file), {});
    if (bytes.empty() || bytes.size() % sizeof(std::uint32_t)) return 2;

    nodus::gpu::KernelLibrarySession session(tool_registry_global());
    if (!session || !session.library().device_count()) {
        std::cerr << "The scope shader test needs a Vulkan tensor-library device\n";
        return 3;
    }
    std::vector<std::uint32_t> spirv(bytes.size() / sizeof(std::uint32_t));
    std::memcpy(spirv.data(), bytes.data(), bytes.size());
    const auto shader = studio::machines::scope_tensor_shader_contract(width, height, std::move(spirv));
    if (!session.register_shader(shader)) return 4;
    auto worker = tool_registry_global().create(shader.id + ".vulkan.0");
    if (!worker) return 4;
    std::cout << "Scope shader device: " << session.library().device_name(0) << '\n';

    auto& library = session.library_row();
    const std::array<std::uint64_t, 1> dummy{0};
    if (!library_command(library, {1, card, 64, 0, 1 << 20, 1 << 20},
                         tensor<std::uint64_t>(NODUS_DTYPE_U64, dummy))) return 5;
    const auto write = [&](std::uint64_t address, std::span<const std::uint32_t> data) {
        using Operation = nodus::gpu::TensorStateLibraryTool::Operation;
        return library_command(library, {std::uint64_t(Operation::Write), card, 0, address},
                               tensor<std::uint32_t>(NODUS_DTYPE_U32, data));
    };
    std::vector<std::uint32_t> previous(cells * 4), deposited(cells * 2), zeros(cells * 4);
    using ScreenWords = std::array<std::uint32_t, 6>;
    studio::machines::ScopeTensorParameters settings{width, height, 1.e-4f, 1.e-11f, 1, 0};
    // One swept trace's asymmetric deposits. The reflected display row should light up,
    // and the same deposits outside the tube's circular coat must have no effect.
    constexpr std::size_t beam_row = 9;
    constexpr float energy = 1.e-10f;
    for (const auto index : {std::size_t(0), beam_row * width + 14, beam_row * width + 15}) {
        deposited[index * 2] = bits(energy);
        deposited[index * 2 + 1] = bits(energy * 5.e-5f);
    }
    if (!write(base, previous) || !write(base + 1, deposited) || !write(base + 2, std::bit_cast<ScreenWords>(settings)) ||
        !write(base + 3, zeros) || !write(base + 4, std::span(zeros).first(cells))) return 6;

    const auto dispatch = [&](std::uint64_t ticket) {
        const std::array<std::uint64_t, 5> order{card, base, width, ticket, height};
        const auto request = tensor<std::uint64_t>(NODUS_DTYPE_U64, order);
        std::array<std::uint64_t, 9> reply{};
        const bool okay = execute(*worker, request, 0, reply) && reply[4] == ticket;
        if (request) nodus_tensor_destroy(request);
        return okay;
    };
    if (!dispatch(1)) { std::cerr << "The Vulkan job refused the beam frame\n"; return 7; }
    constexpr auto trace = (height - 1 - beam_row) * width + 14;
    std::uint32_t lit{};
    {
        const auto picture = session.library().borrow_cpu(card, base + 4, false);
        const auto state = session.library().borrow_cpu(card, base + 3, false);
        if (!picture || !state) return 8;
        const auto* rgba = static_cast<const std::uint32_t*>(picture.data());
        std::memcpy(previous.data(), state.data(), previous.size() * sizeof(std::uint32_t));
        const auto luminance = std::bit_cast<float>(previous[(beam_row * width + 14) * 4 + 3]);
        lit = rgba[trace];
        std::cout << "Trace green=" << green(lit) << " background=" << green(rgba[beam_row * width + 14])
                  << " luminance=" << luminance << '\n';
        if (!std::isfinite(luminance) || luminance <= 0.f || green(lit) <= green(rgba[beam_row * width + 14]) + 4 ||
            (lit >> 24) != 255 || previous[3] != bits(0.f)) return 9;
    }
    settings.frame_interval = .1f;
    std::fill(deposited.begin(), deposited.end(), 0);
    if (!write(base, previous) || !write(base + 1, deposited) ||
        !write(base + 2, std::bit_cast<ScreenWords>(settings)) || !dispatch(2)) return 10;
    const auto picture = session.library().borrow_cpu(card, base + 4, false);
    if (!picture) return 11;
    const auto faded = green(static_cast<const std::uint32_t*>(picture.data())[trace]);
    std::cout << "Trace after beam blanking=" << faded << '\n';
    if (faded >= green(lit)) return 12;
}
