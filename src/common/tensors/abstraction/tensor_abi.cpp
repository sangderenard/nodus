// C ABI over the in-memory tensor backend. See tensor_abi.h for why this
// exists: it is the transport a host language uses to reach nodus tensors
// without any shared dependency beyond its own standard library.
//
// Every function here is a translation, not a policy: the arena's behaviour
// (reserve/commit, span coalescing, clean/dirty leases, exodus) stays entirely
// inside InMemoryBackend. What this file adds is a boundary those C++ types
// cannot cross on their own -- TensorDesc holds vectors, ArenaBackingPolicy and
// TensorDType are enum classes, and AbstractTensorHandle is a struct.

#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cstring>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <map>
#include <mutex>
#include <unordered_map>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <intrin.h>
#include <windows.h>
#endif

#include "canonical_ops.h"
#include "common/tensors/abstraction/abstract_tensor.h"
#include "common/tensors/abstraction/in_memory_backend.h"
#include "common/tensors/abstraction/tensor_math.h"
#include "common/tensors/abstraction/tensor_types.h"

namespace {

using nodus::tensors::AbstractTensorHandle;
using nodus::tensors::InMemoryBackend;
using nodus::tensors::TensorDesc;
using nodus::tensors::TensorDType;
using nodus::tensors::TensorLayout;

InMemoryBackend& backend() {
    return nodus::tensors::in_memory_backend_singleton();
}

AbstractTensorHandle to_handle(uint64_t id) {
    AbstractTensorHandle handle{};
    handle.id = id;
    return handle;
}

bool dtype_from_int(int32_t value, TensorDType* out) {
    if (value < 0 || value > static_cast<int32_t>(TensorDType::Ptr)) {
        return false;
    }
    *out = static_cast<TensorDType>(static_cast<uint8_t>(value));
    return true;
}

// Byte length of a described tensor. Strides are in elements, so a strided
// tensor's footprint is decided by its furthest reachable element rather than
// by the product of its dimensions.
uint64_t payload_bytes(const TensorDesc& desc) {
    const uint64_t element_bytes =
        nodus::tensors::tensor_dtype_size_bytes(desc.dtype);
    if (desc.shape.dims.empty()) {
        return element_bytes;
    }
    if (desc.layout == TensorLayout::Strided &&
        desc.strides.elems.size() == desc.shape.dims.size()) {
        uint64_t furthest = 0;
        for (size_t axis = 0; axis < desc.shape.dims.size(); ++axis) {
            const uint64_t extent = desc.shape.dims[axis];
            if (extent == 0) {
                return 0;
            }
            furthest += (extent - 1) * desc.strides.elems[axis];
        }
        return (furthest + 1) * element_bytes;
    }
    return desc.shape.element_count() * element_bytes;
}

bool op_from_int(int32_t value, nodus::ops::CanonicalOp* out) {
    if (value < 0 || value > static_cast<int32_t>(nodus::ops::CanonicalOp::COUNT)) {
        return false;
    }
    *out = static_cast<nodus::ops::CanonicalOp>(static_cast<uint16_t>(value));
    return true;
}

bool engine_from_int(int32_t value, nodus::tensors::TensorMathEngine* out) {
    if (value != NODUS_TENSOR_ENGINE_BUILTIN && value != NODUS_TENSOR_ENGINE_EIGEN) return false;
    *out = static_cast<nodus::tensors::TensorMathEngine>(value);
    return true;
}

// A borrowed AbstractTensor over a handle the ABI already owns. AbstractTensor
// is move-only and its destructor releases what it owns, so every wrapper here
// is explicitly non-owning: the caller's handle outlives the call, and
// destroying it here would free a tensor the caller still holds.
struct Wrapped {
    nodus::tensors::AbstractTensor tensor;
};

bool wrap_handle(uint64_t handle, Wrapped* out) {
    TensorDesc desc{};
    if (!backend().describe(to_handle(handle), &desc)) {
        return false;
    }
    out->tensor = nodus::tensors::AbstractTensor::wrap(
        to_handle(handle), desc, &backend(), /*owns_handle=*/false);
    return true;
}

// Optional ownership diagnostics for the C ABI. The arena totals also include
// native allocations and views. Track live handles by their creation site.
bool trace_leases() {
    static const bool on = std::getenv("NODUS_TENSOR_TRACE") != nullptr;
    return on;
}
void trace_lease(uint64_t id, uint64_t bytes, const void* caller) {
    using Clock = std::chrono::steady_clock;
    using Site = std::pair<uint64_t, const void*>;
    static std::mutex mutex;
    static std::unordered_map<uint64_t, Site> live;
    static auto next = Clock::now();
    std::lock_guard lock(mutex);
    if (!bytes) { live.erase(id); return; }
    live[id] = {bytes, caller};
    if (Clock::now() < next) return;
    next = Clock::now() + std::chrono::seconds(5);
    NodusArenaStats stats{};
    nodus_tensor_arena_stats(&stats);
    std::map<Site,uint64_t> counts;
    for (const auto& [handle, site] : live) ++counts[site];
    std::fprintf(stderr, "[tensor trace] arena=%llu leases=%llu allocated=%llu freed=%llu\n",
                 (unsigned long long)stats.active_leased_bytes,(unsigned long long)stats.active_leases,
                 (unsigned long long)stats.alloc_calls,(unsigned long long)stats.free_calls);
    for (auto [site, n] : counts) {
        if (site.first*n < (8u << 20) && n < 128) continue;
        char file[1024] = "?";
        auto offset = reinterpret_cast<uintptr_t>(site.second);
#if defined(_WIN32)
        HMODULE module{};
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCSTR>(site.second), &module)) {
            GetModuleFileNameA(module, file, sizeof(file));
            offset -= reinterpret_cast<uintptr_t>(module);
        }
#endif
        const char* base = std::strrchr(file, '\\');
        std::fprintf(stderr, "[tensor trace] %llu x %llu from %s+%llx\n",
                     (unsigned long long)n,(unsigned long long)site.first,base ? base+1 : file,(unsigned long long)offset);
    }
}

}  // namespace

extern "C" {

int32_t nodus_tensor_arena_configure(uint64_t reserve_bytes,
                                     uint64_t min_commit_bytes,
                                     uint64_t span_nodes,
                                     int32_t backing_policy) {
    if (backing_policy != NODUS_ARENA_VIRTUAL_ONLY &&
        backing_policy != NODUS_ARENA_ALLOW_NON_VIRTUAL) {
        return NODUS_ERR_INVALID_ARG;
    }
    // Zero means "leave this one alone", so a caller can set one knob without
    // restating the others it does not care about.
    if (reserve_bytes) {
        InMemoryBackend::set_arena_reserve_bytes(reserve_bytes);
    }
    if (min_commit_bytes) {
        InMemoryBackend::set_arena_min_commit_bytes(min_commit_bytes);
    }
    if (span_nodes) {
        InMemoryBackend::set_arena_span_nodes(span_nodes);
    }
    InMemoryBackend::set_arena_backing_policy(
        backing_policy == NODUS_ARENA_VIRTUAL_ONLY
            ? InMemoryBackend::ArenaBackingPolicy::VirtualOnly
            : InMemoryBackend::ArenaBackingPolicy::AllowNonVirtual);
    return NODUS_OK;
}

int32_t nodus_tensor_arena_stats(NodusArenaStats* out) {
    if (!out) {
        return NODUS_ERR_INVALID_ARG;
    }
    InMemoryBackend::ArenaStats stats{};
    if (!backend().get_arena_stats(&stats)) {
        return NODUS_ERR_UNSUPPORTED;
    }
    out->reserve_bytes = stats.reserve_bytes;
    out->active_leases = stats.active_leases;
    out->active_leased_bytes = stats.active_leased_bytes;
    out->peak_active_leased_bytes = stats.peak_active_leased_bytes;
    out->alloc_calls = stats.alloc_calls;
    out->free_calls = stats.free_calls;
    out->alloc_fail_oom = stats.alloc_fail_oom;
    out->free_drop_no_nodes = stats.free_drop_no_nodes;
    out->span_nodes_capacity = stats.span_nodes_capacity;
    out->span_nodes_free = stats.span_nodes_free;
    out->free_spans = stats.free_spans;
    out->free_bytes = stats.free_bytes;
    out->largest_free_span = stats.largest_free_span;
    return NODUS_OK;
}

uint64_t nodus_tensor_arena_system_available_bytes(void) {
    return InMemoryBackend::get_system_available_bytes();
}

void nodus_tensor_arena_reset(void) {
    InMemoryBackend::reset_arena_for_testing();
}

uint64_t nodus_tensor_create(int32_t dtype, uint32_t rank, const uint64_t* shape) {
    TensorDType typed = TensorDType::Unknown;
    if (!dtype_from_int(dtype, &typed) || typed == TensorDType::Unknown) {
        return 0;
    }
    if (rank > NODUS_TENSOR_MAX_RANK || (rank > 0 && !shape)) {
        return 0;
    }
    TensorDesc desc{};
    desc.dtype = typed;
    desc.layout = TensorLayout::Dense;
    desc.is_buffer = true;
    desc.shape.dims.reserve(rank);
    for (uint32_t axis = 0; axis < rank; ++axis) {
        const uint64_t extent = shape[axis];
        // TensorShape carries 32-bit dimensions; a larger extent would wrap
        // silently and hand back a tensor smaller than the caller asked for.
        if (extent > 0xFFFFFFFFull) {
            return 0;
        }
        desc.shape.dims.push_back(static_cast<uint32_t>(extent));
    }
    auto id = backend().create(desc).id;
    if (id && trace_leases()) {
#ifdef _MSC_VER
        trace_lease(id, payload_bytes(desc), _ReturnAddress());
#else
        trace_lease(id, payload_bytes(desc), nullptr);
#endif
    }
    return id;
}

void nodus_tensor_destroy(uint64_t handle) {
    if (handle) {
        if (trace_leases()) trace_lease(handle, 0, nullptr);
        backend().destroy(to_handle(handle));
    }
}

int32_t nodus_tensor_describe(uint64_t handle, NodusTensorDesc* out) {
    if (!handle || !out) {
        return NODUS_ERR_INVALID_ARG;
    }
    TensorDesc desc{};
    if (!backend().describe(to_handle(handle), &desc)) {
        return NODUS_ERR_UNKNOWN_HANDLE;
    }
    if (desc.shape.dims.size() > NODUS_TENSOR_MAX_RANK) {
        return NODUS_ERR_RANK_TOO_HIGH;
    }
    std::memset(out, 0, sizeof(*out));
    out->dtype = static_cast<uint8_t>(desc.dtype);
    out->layout = static_cast<uint8_t>(desc.layout);
    out->is_readonly = desc.is_readonly ? 1u : 0u;
    out->is_buffer = desc.is_buffer ? 1u : 0u;
    out->rank = static_cast<uint32_t>(desc.shape.dims.size());
    for (uint32_t axis = 0; axis < out->rank; ++axis) {
        out->shape[axis] = desc.shape.dims[axis];
        out->strides[axis] = axis < desc.strides.elems.size()
                                 ? desc.strides.elems[axis]
                                 : 0ull;
    }
    out->element_count = desc.shape.element_count();
    out->element_bytes = nodus::tensors::tensor_dtype_size_bytes(desc.dtype);
    out->total_bytes = payload_bytes(desc);
    return NODUS_OK;
}

int32_t nodus_tensor_map(uint64_t handle, void** out_data, uint64_t* out_bytes) {
    if (!handle || !out_data) {
        return NODUS_ERR_INVALID_ARG;
    }
    void* data = nullptr;
    size_t bytes = 0;
    if (!backend().map(to_handle(handle), &data, &bytes)) {
        return NODUS_ERR_UNKNOWN_HANDLE;
    }
    *out_data = data;
    if (out_bytes) {
        *out_bytes = static_cast<uint64_t>(bytes);
    }
    return NODUS_OK;
}

void nodus_tensor_unmap(uint64_t handle) {
    if (handle) {
        backend().unmap(to_handle(handle));
    }
}

int32_t nodus_tensor_zero(uint64_t handle, uint64_t byte_offset, uint64_t byte_count) {
    if (!handle) {
        return NODUS_ERR_INVALID_ARG;
    }
    TensorDesc desc{};
    if (!backend().describe(to_handle(handle), &desc)) {
        return NODUS_ERR_UNKNOWN_HANDLE;
    }
    // A partial clear must stay in place: swapping the lease would zero the
    // bytes outside the requested span as well.
    const bool keep_in_place = byte_offset != 0 || byte_count != 0;
    return backend().ensure_zeroed(to_handle(handle), desc, keep_in_place,
                                   byte_offset, byte_count)
               ? NODUS_OK
               : NODUS_ERR_UNSUPPORTED;
}

int64_t nodus_tensor_write(uint64_t handle, uint64_t byte_offset,
                           const void* source, uint64_t bytes) {
    if (!handle || !source) {
        return NODUS_ERR_INVALID_ARG;
    }
    TensorDesc desc{};
    if (!backend().describe(to_handle(handle), &desc)) {
        return NODUS_ERR_UNKNOWN_HANDLE;
    }
    void* data = nullptr;
    size_t mapped = 0;
    if (!backend().map(to_handle(handle), &data, &mapped)) {
        return NODUS_ERR_UNKNOWN_HANDLE;
    }
    // The lease is aligned up (64 bytes), so it is routinely larger than the
    // tensor. Clamping to the mapping would let a caller run past the
    // tensor's own extent and still land inside allocated memory, which is
    // the kind of overrun that is not caught until something else reads it.
    const uint64_t limit =
        std::min<uint64_t>(payload_bytes(desc), static_cast<uint64_t>(mapped));
    mapped = static_cast<size_t>(limit);
    int64_t written = 0;
    if (byte_offset < static_cast<uint64_t>(mapped)) {
        const uint64_t room = static_cast<uint64_t>(mapped) - byte_offset;
        const uint64_t count = std::min(room, bytes);
        std::memcpy(static_cast<uint8_t*>(data) + byte_offset, source,
                    static_cast<size_t>(count));
        written = static_cast<int64_t>(count);
    }
    backend().unmap(to_handle(handle));
    return written;
}

int64_t nodus_tensor_read(uint64_t handle, uint64_t byte_offset,
                          void* destination, uint64_t bytes) {
    if (!handle || !destination) {
        return NODUS_ERR_INVALID_ARG;
    }
    TensorDesc desc{};
    if (!backend().describe(to_handle(handle), &desc)) {
        return NODUS_ERR_UNKNOWN_HANDLE;
    }
    void* data = nullptr;
    size_t mapped = 0;
    if (!backend().map(to_handle(handle), &data, &mapped)) {
        return NODUS_ERR_UNKNOWN_HANDLE;
    }
    // The lease is aligned up (64 bytes), so it is routinely larger than the
    // tensor. Clamping to the mapping would let a caller run past the
    // tensor's own extent and still land inside allocated memory, which is
    // the kind of overrun that is not caught until something else reads it.
    const uint64_t limit =
        std::min<uint64_t>(payload_bytes(desc), static_cast<uint64_t>(mapped));
    mapped = static_cast<size_t>(limit);
    int64_t got = 0;
    if (byte_offset < static_cast<uint64_t>(mapped)) {
        const uint64_t room = static_cast<uint64_t>(mapped) - byte_offset;
        const uint64_t count = std::min(room, bytes);
        std::memcpy(destination, static_cast<const uint8_t*>(data) + byte_offset,
                    static_cast<size_t>(count));
        got = static_cast<int64_t>(count);
    }
    backend().unmap(to_handle(handle));
    return got;
}

int32_t nodus_tensor_allocation(uint64_t handle,
                                void** out_data,
                                uint64_t* out_bytes,
                                uint16_t* out_bucket) {
    if (!handle) {
        return NODUS_ERR_INVALID_ARG;
    }
    InMemoryBackend::AllocationInfo info{};
    if (!backend().get_allocation_info(to_handle(handle), &info)) {
        return NODUS_ERR_UNKNOWN_HANDLE;
    }
    if (out_data) {
        *out_data = info.data;
    }
    if (out_bytes) {
        *out_bytes = static_cast<uint64_t>(info.bytes);
    }
    if (out_bucket) {
        *out_bucket = info.bucket;
    }
    return info.alive ? NODUS_OK : NODUS_ERR_UNKNOWN_HANDLE;
}

static int32_t unary_by(nodus::tensors::TensorMathEngine on, int32_t op, uint64_t input, uint64_t output) {
    nodus::ops::CanonicalOp typed{};
    if (!op_from_int(op, &typed) || !input || !output) {
        return NODUS_ERR_INVALID_ARG;
    }
    Wrapped in_wrap;
    Wrapped out_wrap;
    if (!wrap_handle(input, &in_wrap) || !wrap_handle(output, &out_wrap)) {
        return NODUS_ERR_UNKNOWN_HANDLE;
    }
    return nodus::tensors::tensor_elementwise_unary_on(
               on, typed, in_wrap.tensor, &out_wrap.tensor)
               ? NODUS_OK
               : NODUS_ERR_UNSUPPORTED;
}

int32_t nodus_tensor_unary(int32_t op, uint64_t input, uint64_t output) {
    return unary_by(nodus::tensors::TensorMathEngine::Default, op, input, output);
}

int32_t nodus_tensor_unary_on(int32_t engine, int32_t op, uint64_t input, uint64_t output) {
    nodus::tensors::TensorMathEngine on{};
    if (!engine_from_int(engine, &on)) return NODUS_ERR_INVALID_ARG;
    return unary_by(on, op, input, output);
}

static int32_t binary_by(nodus::tensors::TensorMathEngine on, int32_t op, uint64_t left, uint64_t right, uint64_t output) {
    nodus::ops::CanonicalOp typed{};
    if (!op_from_int(op, &typed) || !left || !right || !output) {
        return NODUS_ERR_INVALID_ARG;
    }
    Wrapped left_wrap;
    Wrapped right_wrap;
    Wrapped out_wrap;
    if (!wrap_handle(left, &left_wrap) || !wrap_handle(right, &right_wrap) ||
        !wrap_handle(output, &out_wrap)) {
        return NODUS_ERR_UNKNOWN_HANDLE;
    }
    return nodus::tensors::tensor_elementwise_binary_on(
               on, typed, left_wrap.tensor, right_wrap.tensor, &out_wrap.tensor)
               ? NODUS_OK
               : NODUS_ERR_UNSUPPORTED;
}

int32_t nodus_tensor_binary(int32_t op, uint64_t left, uint64_t right, uint64_t output) {
    return binary_by(nodus::tensors::TensorMathEngine::Default, op, left, right, output);
}

int32_t nodus_tensor_binary_on(int32_t engine, int32_t op, uint64_t left, uint64_t right, uint64_t output) {
    nodus::tensors::TensorMathEngine on{};
    if (!engine_from_int(engine, &on)) return NODUS_ERR_INVALID_ARG;
    return binary_by(on, op, left, right, output);
}

static int32_t scalar_by(nodus::tensors::TensorMathEngine on, int32_t op, uint64_t tensor, double scalar, int32_t scalar_on_left, uint64_t output) {
    nodus::ops::CanonicalOp typed{};
    if (!op_from_int(op, &typed) || !tensor || !output) {
        return NODUS_ERR_INVALID_ARG;
    }
    Wrapped in_wrap;
    Wrapped out_wrap;
    if (!wrap_handle(tensor, &in_wrap) || !wrap_handle(output, &out_wrap)) {
        return NODUS_ERR_UNKNOWN_HANDLE;
    }
    return nodus::tensors::tensor_elementwise_scalar_on(
               on, typed, in_wrap.tensor, scalar, scalar_on_left != 0,
               &out_wrap.tensor)
               ? NODUS_OK
               : NODUS_ERR_UNSUPPORTED;
}

int32_t nodus_tensor_scalar(int32_t op, uint64_t tensor, double scalar, int32_t scalar_on_left, uint64_t output) {
    return scalar_by(nodus::tensors::TensorMathEngine::Default, op, tensor, scalar, scalar_on_left, output);
}

int32_t nodus_tensor_scalar_on(int32_t engine, int32_t op, uint64_t tensor, double scalar, int32_t scalar_on_left, uint64_t output) {
    nodus::tensors::TensorMathEngine on{};
    if (!engine_from_int(engine, &on)) return NODUS_ERR_INVALID_ARG;
    return scalar_by(on, op, tensor, scalar, scalar_on_left, output);
}

int32_t nodus_tensor_reduce_sum_all(uint64_t input, uint64_t output) {
    if (!input || !output) return NODUS_ERR_INVALID_ARG;
    Wrapped in_wrap;
    Wrapped out_wrap;
    if (!wrap_handle(input, &in_wrap) || !wrap_handle(output, &out_wrap)) {
        return NODUS_ERR_UNKNOWN_HANDLE;
    }
    return nodus::tensors::tensor_reduce_sum_all(
               in_wrap.tensor, &out_wrap.tensor)
               ? NODUS_OK
               : NODUS_ERR_UNSUPPORTED;
}

int32_t nodus_tensor_reduce_mean_all(uint64_t input, uint64_t output) {
    if (!input || !output) return NODUS_ERR_INVALID_ARG;
    Wrapped in_wrap;
    Wrapped out_wrap;
    if (!wrap_handle(input, &in_wrap) || !wrap_handle(output, &out_wrap)) {
        return NODUS_ERR_UNKNOWN_HANDLE;
    }
    return nodus::tensors::tensor_reduce_mean_all(
               in_wrap.tensor, &out_wrap.tensor)
               ? NODUS_OK
               : NODUS_ERR_UNSUPPORTED;
}

static int32_t matmul_by(nodus::tensors::TensorMathEngine on, uint64_t left, uint64_t right, uint64_t output) {
    if (!left || !right || !output) {
        return NODUS_ERR_INVALID_ARG;
    }
    Wrapped left_wrap;
    Wrapped right_wrap;
    Wrapped out_wrap;
    if (!wrap_handle(left, &left_wrap) || !wrap_handle(right, &right_wrap) ||
        !wrap_handle(output, &out_wrap)) {
        return NODUS_ERR_UNKNOWN_HANDLE;
    }
    // tensor_matmul_* is declared per scalar type rather than over a dtype
    // enum, so the dispatch is here rather than inside the math. Anything
    // that is not f32/f64 is refused instead of being converted, which would
    // change the caller's numerics without saying so.
    const TensorDType dtype = left_wrap.tensor.desc().dtype;
    if (dtype != right_wrap.tensor.desc().dtype ||
        dtype != out_wrap.tensor.desc().dtype) {
        return NODUS_ERR_INVALID_ARG;
    }
    if (on == nodus::tensors::TensorMathEngine::Default) on = nodus::tensors::tensor_math_default_engine(dtype);
    if (on == nodus::tensors::TensorMathEngine::Eigen) {
        if (dtype != TensorDType::F32 && dtype != TensorDType::F64) return NODUS_ERR_UNSUPPORTED;
        return nodus::tensors::tensor_matmul_eigen_into(
                   left_wrap.tensor, right_wrap.tensor, &out_wrap.tensor)
                   ? NODUS_OK
                   : NODUS_ERR_INVALID_ARG;
    }
    // Rank and inner-extent agreement are checked by TensorMathImpl::matmul
    // itself, which reports a mismatch as an empty tensor; that is handled
    // below with every other mismatch, so this boundary keeps no second copy
    // of the rule.
    if (dtype != TensorDType::F32 && dtype != TensorDType::F64) return NODUS_ERR_UNSUPPORTED;
    nodus::tensors::AbstractTensor product =
        nodus::tensors::tensor_matmul_builtin(left_wrap.tensor, right_wrap.tensor);
    // These helpers report a shape or backend mismatch by returning an empty
    // tensor (see the note in tensor_math.h). Treat that as the error it is
    // rather than letting the caller keep an untouched output buffer.
    if (!product.valid()) {
        return NODUS_ERR_INVALID_ARG;
    }
    const TensorDesc& product_desc = product.desc();
    const TensorDesc& out_desc = out_wrap.tensor.desc();
    if (product_desc.shape.dims != out_desc.shape.dims) {
        return NODUS_ERR_INVALID_ARG;
    }
    const uint64_t bytes = payload_bytes(product_desc);
    void* source = nullptr;
    size_t source_bytes = 0;
    if (!backend().map(product.handle(), &source, &source_bytes)) {
        return NODUS_ERR_UNKNOWN_HANDLE;
    }
    void* destination = nullptr;
    size_t destination_bytes = 0;
    if (!backend().map(to_handle(output), &destination, &destination_bytes)) {
        backend().unmap(product.handle());
        return NODUS_ERR_UNKNOWN_HANDLE;
    }
    // Sized from the descriptors, never from the mappings: a lease is aligned
    // up to 64 bytes and is routinely larger than the tensor it holds.
    const uint64_t limit =
        std::min<uint64_t>({bytes, static_cast<uint64_t>(source_bytes),
                            static_cast<uint64_t>(destination_bytes),
                            payload_bytes(out_desc)});
    std::memcpy(destination, source, static_cast<size_t>(limit));
    backend().unmap(to_handle(output));
    backend().unmap(product.handle());
    return limit == bytes ? NODUS_OK : NODUS_ERR_INVALID_ARG;
}

int32_t nodus_tensor_matmul(uint64_t left, uint64_t right, uint64_t output) {
    return matmul_by(nodus::tensors::TensorMathEngine::Default, left, right, output);
}

int32_t nodus_tensor_matmul_on(int32_t engine, uint64_t left, uint64_t right, uint64_t output) {
    nodus::tensors::TensorMathEngine on{};
    if (!engine_from_int(engine, &on)) return NODUS_ERR_INVALID_ARG;
    return matmul_by(on, left, right, output);
}

uint32_t nodus_tensor_dtype_size(int32_t dtype) {
    TensorDType typed = TensorDType::Unknown;
    if (!dtype_from_int(dtype, &typed)) {
        return 0;
    }
    return nodus::tensors::tensor_dtype_size_bytes(typed);
}

}  // extern "C"
