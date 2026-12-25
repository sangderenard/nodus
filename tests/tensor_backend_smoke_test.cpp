#include "common/tensors/abstraction/abstract_tensor.h"
#include "common/tensors/abstraction/in_memory_backend.h"
#include "common/tensors/abstraction/tensor_types.h"

#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <latch>
#include <thread>

using namespace nodus::tensors;

static TensorDesc make_desc() {
    TensorDesc desc{};
    desc.dtype = TensorDType::F32;
    desc.shape.dims = {2, 3, 4};
    desc.layout = TensorLayout::Dense;
    return desc;
}

static TensorDesc byte_span(uint32_t count) {
    TensorDesc desc{};
    desc.dtype = TensorDType::U8;
    desc.shape.dims = {count};
    desc.layout = TensorLayout::Dense;
    return desc;
}

static void exercise_arena_replacement(InMemoryBackend& backend) {
    constexpr uint32_t small = 8192, medium = 16384, large = 131072;
    InMemoryBackend::set_arena_backing_policy(InMemoryBackend::ArenaBackingPolicy::VirtualOnly);
    InMemoryBackend::set_arena_reserve_bytes(65536);
    InMemoryBackend::set_arena_min_commit_bytes(65536);
    InMemoryBackend::set_arena_span_nodes(128);
    const auto survivor = backend.create(byte_span(small));
    const auto discarded = backend.create(byte_span(medium));
    const auto pinned = backend.create(byte_span(small));
    assert(survivor.id && discarded.id && pinned.id);
    void* survivor_data = nullptr;
    void* pinned_data = nullptr;
    size_t bytes = 0;
    assert(backend.map(survivor, &survivor_data, &bytes));
    std::memset(survivor_data, 0x2B, bytes);
    backend.unmap(survivor);
    std::latch pinned_ready(1), pinned_retired(1);
    std::thread mapped_reader([&] {
        size_t mapped_bytes = 0;
        assert(backend.map(pinned, &pinned_data, &mapped_bytes));
        std::memset(pinned_data, 0xA5, mapped_bytes);
        pinned_ready.count_down();
        pinned_retired.wait();
        assert(static_cast<const uint8_t*>(pinned_data)[mapped_bytes - 1] == 0xA5);
        backend.unmap(pinned);
    });
    pinned_ready.wait();
    backend.destroy(discarded);

    InMemoryBackend::ArenaStats before{}, after{};
    assert(backend.get_arena_stats(&before));
    TensorDesc impossible = byte_span(UINT32_MAX);
    impossible.shape.dims.push_back(UINT32_MAX);
    // This cannot fit a user process. It forces the actual exodus refusal
    // path without consuming system RAM or changing production limits.
    assert(!backend.create(impossible).id);
    assert(backend.get_arena_stats(&after));
    assert(after.active_leased_bytes == before.active_leased_bytes);
    assert(after.free_bytes == before.free_bytes);
    assert(after.reserve_bytes == before.reserve_bytes);
    const auto reused = backend.create(byte_span(medium));
    assert(reused.id);
    void* reused_data = nullptr;
    assert(backend.map(reused, &reused_data, &bytes));
    std::memset(reused_data, 0x37, bytes); // old virtual implementation faulted here or in the cleaner
    backend.unmap(reused);
    backend.destroy(reused);

    // The next exodus commits a replacement and relocates only unmapped
    // owners. The pinned owner still lives in its original reservation.
    InMemoryBackend::set_arena_reserve_bytes(2 * large);
    const auto replacement = backend.create(byte_span(large));
    assert(replacement.id);
    assert(backend.map(survivor, &survivor_data, &bytes));
    assert(static_cast<const uint8_t*>(survivor_data)[bytes - 1] == 0x2B);
    backend.unmap(survivor);
    assert(static_cast<const uint8_t*>(pinned_data)[small - 1] == 0xA5);

    // A swap of the moved owner's lease must free it in that retired book,
    // not at the same offset in the replacement book.
    assert(backend.ensure_zeroed(survivor, byte_span(small)));
    assert(backend.map(survivor, &survivor_data, &bytes));
    assert(static_cast<const uint8_t*>(survivor_data)[bytes - 1] == 0);
    backend.unmap(survivor);
    assert(backend.get_arena_stats(&after));
    assert(after.active_leased_bytes == large + small);

    backend.destroy(pinned);
    assert(static_cast<const uint8_t*>(pinned_data)[small - 1] == 0xA5);
    pinned_retired.count_down();
    mapped_reader.join();
    TensorDesc retired{};
    assert(!backend.describe(pinned, &retired));
    backend.destroy(survivor);
    backend.destroy(replacement);
    assert(backend.get_arena_stats(&after));
    assert(after.active_leases == 0 && after.active_leased_bytes == 0);

    const auto owner = backend.create(byte_span(small));
    assert(owner.id);
    TensorIndexSpec index;
    index.dims.push_back(TensorSlice{0, small / 2, 1, false});
    AbstractTensorHandle view{};
    TensorDesc view_desc{};
    assert(backend.get_item(owner, index, &view, &view_desc));
    void* view_data = nullptr;
    assert(backend.map(view, &view_data, &bytes));
    std::memset(view_data, 0x4F, bytes);
    backend.destroy(owner);
    backend.destroy(view);
    assert(static_cast<const uint8_t*>(view_data)[bytes - 1] == 0x4F);
    assert(backend.get_arena_stats(&after) && after.active_leases == 1);
    backend.unmap(view);
    assert(backend.get_arena_stats(&after) && after.active_leases == 0);
    std::cout << "tensor arena refusal, relocation, and mapped retirement: ok\n";
}

int main() {
    register_in_memory_backend(true);

    TensorDesc desc = make_desc();
    InMemoryBackend& backend = in_memory_backend_singleton();
    exercise_arena_replacement(backend);

    AbstractTensor t1 = AbstractTensor::create(desc, &backend);
    assert(t1.valid());
    assert(t1.backend() == &backend);
    assert(t1.desc().shape.element_count() == 24);

    InMemoryBackend::AllocationInfo info1{};
    assert(backend.get_allocation_info(t1.handle(), &info1));
    assert(info1.alive);
    assert(info1.data != nullptr);
    assert(info1.bucket != 0xFFFFu);

    t1.reset();
    assert(!t1.valid());

    AbstractTensor t2 = AbstractTensor::create(desc, &backend);
    assert(t2.valid());

    InMemoryBackend::AllocationInfo info2{};
    assert(backend.get_allocation_info(t2.handle(), &info2));
    assert(info2.alive);
    assert(info2.bucket == info1.bucket);
    // The default AbstractTensorPool deliberately does not retain handles:
    // released storage returns to the backend allocator. The allocator may
    // reuse the same address, but address identity is not part of the tensor
    // contract and is not deterministic across arena/OS allocation policies.
    assert(info2.data != nullptr);

    void* data = nullptr;
    size_t bytes = 0;
    assert(backend.map(t2.handle(), &data, &bytes));
    assert(data != nullptr);
    assert(bytes == info2.bytes);
    std::memset(data, 0xAB, bytes);
    backend.unmap(t2.handle());

    void* data2 = nullptr;
    size_t bytes2 = 0;
    assert(backend.map(t2.handle(), &data2, &bytes2));
    assert(bytes2 == bytes);
    const uint8_t* probe = static_cast<const uint8_t*>(data2);
    assert(probe[0] == 0xAB);
    assert(probe[bytes2 - 1] == 0xAB);
    backend.unmap(t2.handle());

    AbstractTensorHandle h = t2.handle();
    AbstractTensor wrapped = AbstractTensor::wrap(h, desc, &backend, false);
    assert(wrapped.valid());
    assert(wrapped.refresh_desc());

    std::cout << "tensor_backend_smoke_test: ok\n";
    return 0;
}
