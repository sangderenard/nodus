#include "row_guard.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <malloc.h>
#endif
#include <cstdio>

namespace nodus {
std::atomic<uint32_t> row_guard_faults{0};

#ifdef _WIN32
namespace {
struct Fault { DWORD code; void* at; ULONG_PTR kind, address; };
int take(const EXCEPTION_POINTERS* e, Fault* out) {
    const auto& r = *e->ExceptionRecord;
    if (r.ExceptionCode == 0xE06D7363 || r.ExceptionCode == EXCEPTION_BREAKPOINT || r.ExceptionCode == EXCEPTION_SINGLE_STEP)
        return EXCEPTION_CONTINUE_SEARCH;   // a C++ exception has its own handlers; a debugger has its own stops
    *out = {r.ExceptionCode, r.ExceptionAddress, r.NumberParameters > 1 ? r.ExceptionInformation[0] : 0,
            r.NumberParameters > 1 ? r.ExceptionInformation[1] : 0};
    return EXCEPTION_EXECUTE_HANDLER;
}
// Nothing here may need unwinding.
bool run(void (*call)(void*), void* self, Fault* fault) {
    __try {
        call(self);
        return true;
    } __except (take(GetExceptionInformation(), fault)) {
        if (fault->code == EXCEPTION_STACK_OVERFLOW) _resetstkoflw();
        return false;
    }
}
}  // namespace

bool guarded_call(void (*call)(void*), void* self, std::string& why) {
    Fault f{};
    if (run(call, self, &f)) return true;
    char text[640], file[260] = "an unknown module";
    HMODULE module = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<const char*>(f.at), &module))
        GetModuleFileNameA(module, file, sizeof(file));
    const char* name = file;
    for (const char* p = file; *p; ++p) if (*p == '\\' || *p == '/') name = p + 1;
    const auto offset = static_cast<unsigned long long>(static_cast<const char*>(f.at) - reinterpret_cast<const char*>(module));
    if (f.code == EXCEPTION_ACCESS_VIOLATION)
        std::snprintf(text, sizeof(text), "bad memory access (%s 0x%llx) in %s+0x%llx", f.kind == 1 ? "writing" : f.kind == 8 ? "running" : "reading",
                      static_cast<unsigned long long>(f.address), name, offset);
    else
        std::snprintf(text, sizeof(text), "%s (0x%08lx) in %s+0x%llx",
                      f.code == EXCEPTION_INT_DIVIDE_BY_ZERO ? "divided by zero" : f.code == EXCEPTION_STACK_OVERFLOW ? "ran out of stack" : "hardware fault",
                      f.code, name, offset);
    why = text;
    return false;
}
#else
bool guarded_call(void (*call)(void*), void* self, std::string&) { call(self); return true; }
#endif
}  // namespace nodus
