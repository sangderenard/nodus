#pragma once
// Read the identity of the exact current OpenGL context, before a caller
// admits work or registers a device-backed resource. No context selection.
// Before registration, context_id is the exact native context handle.
#include "kernel_opengl_runner.h"
#include <array>
#include <cstdint>
#include <cstring>

namespace nodus::gpu {

enum class OpenGLIdentityStatus { unavailable, query_failed, available };

struct OpenGLDeviceIdentity {
    std::array<std::uint8_t,8> adapter{};
    std::uint32_t node_mask{};
};

inline OpenGLIdentityStatus query_opengl_device_identity(
    const gp_gl_compute_context& context,OpenGLDeviceIdentity& identity) {
    identity={};
    if (!context.context_id || !context.get_proc || !context.current_context ||
        context.current_context(context.user)!=context.context_id)
        return OpenGLIdentityStatus::unavailable;
#if defined(_WIN32)
    using GetStringi=const unsigned char*(__stdcall*)(unsigned,unsigned);
    using GetUnsignedBytes=void(__stdcall*)(unsigned,unsigned char*);
    using GetInteger=void(__stdcall*)(unsigned,int*);
    using GetError=unsigned(__stdcall*)();
    constexpr const char* extension="GL_EXT_memory_object_win32";
#else
    using GetStringi=const unsigned char*(*)(unsigned,unsigned);
    using GetUnsignedBytes=void(*)(unsigned,unsigned char*);
    using GetInteger=void(*)(unsigned,int*);
    using GetError=unsigned(*)();
    constexpr const char* extension="GL_EXT_memory_object";
#endif
    const auto lookup=[&](const char* name){
        const auto proc=context.get_proc(name,context.user);
        const auto value=reinterpret_cast<std::uintptr_t>(proc);
        return value>3 && value!=UINTPTR_MAX ? proc : nullptr;
    };
    const auto get_string=reinterpret_cast<GetStringi>(lookup("glGetStringi"));
    const auto get_bytes=reinterpret_cast<GetUnsignedBytes>(lookup("glGetUnsignedBytevEXT"));
    const auto get_integer=reinterpret_cast<GetInteger>(lookup("glGetIntegerv"));
    const auto get_error=reinterpret_cast<GetError>(lookup("glGetError"));
    if (!get_string || !get_bytes || !get_integer || !get_error)
        return OpenGLIdentityStatus::unavailable;
    int count{};
    get_integer(0x821d,&count); // GL_NUM_EXTENSIONS
    if (get_error()!=0 || count<0 || count>65536)
        return OpenGLIdentityStatus::unavailable;
    bool supported=false;
    for (int i=0;i<count;++i) {
        const auto* name=get_string(0x1f03,static_cast<unsigned>(i)); // GL_EXTENSIONS
        if (name && std::strcmp(reinterpret_cast<const char*>(name),extension)==0) {
            supported=true;
            break;
        }
    }
    if (!supported) return OpenGLIdentityStatus::unavailable;
#if defined(_WIN32)
    int node_mask{};
    get_bytes(0x9599,identity.adapter.data()); // GL_DEVICE_LUID_EXT
    get_integer(0x959a,&node_mask);            // GL_DEVICE_NODE_MASK_EXT
    identity.node_mask=static_cast<std::uint32_t>(node_mask);
#else
    // Preserve the protected protocol's POSIX identity: the first 8
    // bytes of GL_DEVICE_UUID_EXT and node mask 1.
    std::array<std::uint8_t,16> uuid{};
    get_bytes(0x9597,uuid.data());
    std::memcpy(identity.adapter.data(),uuid.data(),identity.adapter.size());
    identity.node_mask=1;
#endif
    return get_error()==0 ? OpenGLIdentityStatus::available : OpenGLIdentityStatus::query_failed;
}
} // namespace nodus::gpu
