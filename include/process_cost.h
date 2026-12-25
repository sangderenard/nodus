#pragma once
// What this process has used of the processors so far, in nanoseconds: every thread, user and kernel time.
#include <cstdint>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/resource.h>
#endif

namespace nodus {
inline uint64_t process_cpu_ns() {
#ifdef _WIN32
    FILETIME began{}, ended{}, kernel{}, user{};
    if (!GetProcessTimes(GetCurrentProcess(), &began, &ended, &kernel, &user)) return 0;
    const auto of = [](const FILETIME& t) { return (uint64_t(t.dwHighDateTime) << 32 | t.dwLowDateTime) * 100; };
    return of(kernel) + of(user);
#else
    rusage used{};
    if (getrusage(RUSAGE_SELF, &used) != 0) return 0;
    const auto of = [](const timeval& t) { return uint64_t(t.tv_sec) * 1000000000ull + uint64_t(t.tv_usec) * 1000ull; };
    return of(used.ru_utime) + of(used.ru_stime);
#endif
}
}  // namespace nodus
