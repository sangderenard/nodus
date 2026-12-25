#pragma once
// Run-time library loading for rows that run a compiled law: the only system calls such a row makes.
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
inline void* platform_library_open(const char* path) {
    return LoadLibraryExA(path, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
}
inline void* platform_library_symbol(void* module, const char* name) {
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(module), name));
}
inline void platform_library_close(void* module) { if (module) FreeLibrary(static_cast<HMODULE>(module)); }
#else
#include <dlfcn.h>
inline void* platform_library_open(const char* path) { return dlopen(path, RTLD_NOW | RTLD_LOCAL); }
inline void* platform_library_symbol(void* module, const char* name) { return dlsym(module, name); }
inline void platform_library_close(void* module) { if (module) dlclose(module); }
#endif
