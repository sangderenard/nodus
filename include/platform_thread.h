#pragma once
// What a thread asks of the system it runs on.
#if defined(_WIN32)
extern "C" __declspec(dllimport) void* __stdcall GetCurrentThread(void);
extern "C" __declspec(dllimport) int __stdcall SetThreadPriority(void*, int);
#else
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace nodus::platform {
// The calling thread's work is nobody's hurry: it runs when others leave the processor.
inline void yield_to_the_rest() {
#if defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), -2);   // THREAD_PRIORITY_LOWEST
#else
    setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), 15);
#endif
}
}
