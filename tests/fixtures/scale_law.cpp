// A law of the compiled form a law worker runs: out[i] = in[i] * factor[0] + i, over 4096 values.
#if defined(_WIN32)
#define LAW_EXPORT extern "C" __declspec(dllexport)
#else
#define LAW_EXPORT extern "C" __attribute__((visibility("default")))
#endif
LAW_EXPORT void scale_law(void** buffers, int* extents) {
    (void)extents;
    const double* in = static_cast<const double*>(buffers[0]);
    const double* factor = static_cast<const double*>(buffers[1]);
    double* out = static_cast<double*>(buffers[2]);
    for (int i = 0; i < 4096; ++i) out[i] = in[i] * factor[0] + i;
}
