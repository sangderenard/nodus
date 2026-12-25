// A law with a level, of the compiled form a law worker runs (law_worker.h LawLevel), over 64 values.
//   whole    level_law(a, b, gain -> sum, detail):   sum[i] = a[i] * gain[0] + b[i],   detail[i] = a[i] * b[i]
//   level 1  level_law_plain(a, gain -> sum):        sum[i] = a[i] * gain[0]            b is not read, detail is not written
#ifdef _WIN32   // region: Windows
#define LAW_EXPORT extern "C" __declspec(dllexport)
#endif // endregion
#ifndef _WIN32
#define LAW_EXPORT extern "C" __attribute__((visibility("default")))
#endif
LAW_EXPORT void level_law(void** buffers, int* extents) {
    (void)extents;
    const double* a = static_cast<const double*>(buffers[0]);
    const double* b = static_cast<const double*>(buffers[1]);
    const double* gain = static_cast<const double*>(buffers[2]);
    double* sum = static_cast<double*>(buffers[3]);
    double* detail = static_cast<double*>(buffers[4]);
    for (int i = 0; i < 64; ++i) { sum[i] = a[i] * gain[0] + b[i]; detail[i] = a[i] * b[i]; }
}
LAW_EXPORT void level_law_plain(void** buffers, int* extents) {
    (void)extents;
    const double* a = static_cast<const double*>(buffers[0]);
    const double* gain = static_cast<const double*>(buffers[1]);
    double* sum = static_cast<double*>(buffers[2]);
    for (int i = 0; i < 64; ++i) sum[i] = a[i] * gain[0];
}
