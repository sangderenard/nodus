#pragma once
// The widest vectors this processor and its system run, of the sizes the
// tensor kernels are built for: 512 (AVX-512 F, DQ, BW and VL), 256 (AVX2 with
// FMA) or 0 (what every processor of the kind has). CMake asks it of the
// building machine (cmake/cpu_vector_level.cpp), the tensor core of the
// running one.
#if defined(_MSC_VER) && defined(_M_X64)
  #include <intrin.h>
#endif

namespace nodus::tensors {

inline int cpu_vector_level() {
#if defined(_MSC_VER) && defined(_M_X64)
    int r[4] = {};
    __cpuid(r, 0);
    if (r[0] < 7) return 0;
    __cpuid(r, 1);
    const bool fma = r[2] & (1 << 12), saves = r[2] & (1 << 27), avx = r[2] & (1 << 28);
    if (!fma || !saves || !avx) return 0;
    // Which registers the system keeps when it changes threads.
    const unsigned long long kept = _xgetbv(0);
    __cpuidex(r, 7, 0);
    const unsigned b = static_cast<unsigned>(r[1]);
    if ((kept & 0x6) != 0x6 || !(b & (1u << 5))) return 0;
    const unsigned wide = (1u << 16) | (1u << 17) | (1u << 30) | (1u << 31);
    return (kept & 0xE6) == 0xE6 && (b & wide) == wide ? 512 : 256;
#elif defined(__x86_64__)
    __builtin_cpu_init();
    if (!__builtin_cpu_supports("avx2") || !__builtin_cpu_supports("fma")) return 0;
    return __builtin_cpu_supports("avx512f") && __builtin_cpu_supports("avx512dq") &&
           __builtin_cpu_supports("avx512bw") && __builtin_cpu_supports("avx512vl") ? 512 : 256;
#else
    return 0;
#endif
}

}  // namespace nodus::tensors
