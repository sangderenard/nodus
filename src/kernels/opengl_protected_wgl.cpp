// Native child-only context owner. Unsupported affinity/identity is a refusal,
// never a default-adapter link. No dispatch, framebuffer, draw or readback API.
#include "opengl_protected_protocol.h"
#include "opengl_device_identity.h"
#include "opengl_wgl_context_owner.h"
#include "opengl_egl_context_owner.h"
#include "mem_backend.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

// ===== PLATFORM REGION (the only OS-specific code in this file) =====
// Provides, for the shared code below: platform::procedure / current_context
// (the gp_gl_compute_context callbacks), GL entry wrappers, the device-identity
// reader, and platform::ContextOwner (open/close of the exact OpenGL 4.3 core
// context).
// Windows: WGL bootstrap window, WGL_NV_gpu_affinity, GL_EXT_memory_object_win32
// device LUID.
// POSIX: opengl_egl_context_owner.h. Headless: EGL_MESA_platform_surfaceless, or a device
// display picked by EGL_EXT_device_persistent_id, with a 1x1 pbuffer if the
// display lacks EGL_KHR_surfaceless_context. The 8-byte "adapter LUID" of the
// protocol is, on POSIX, the first 8 bytes of GL_DEVICE_UUID_EXT (Linux has no
// LUID); the node mask is the constant 1 (a GL context on Linux has no node mask).
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <GL/gl.h>
namespace nodus::gpu::protected_detail::platform {
using ContextOwner=nodus::gpu::wgl::WglContextOwner;
using nodus::gpu::wgl::procedure;
using nodus::gpu::wgl::current_context;
}
#else
typedef unsigned int GLenum;
typedef int GLint;
typedef unsigned int GLuint;
typedef unsigned char GLubyte;
namespace nodus::gpu::protected_detail::platform {
using ContextOwner=nodus::gpu::egl_context::EglContextOwner;
using nodus::gpu::egl_context::procedure;
using nodus::gpu::egl_context::current_context;
}
#endif
// ===== END PLATFORM REGION =====

namespace nodus::gpu::protected_detail {
namespace {
using platform::ContextOwner;
}

ProtectedLinkOutcome link_in_affinity_context(const ChildRequest& request) {
    ProtectedLinkOutcome out;out.host_id=request.link.host_id;out.contract_id=request.link.contract_id;
    out.generation=request.link.generation;out.requested_luid=request.adapter_luid;
    out.status=ProtectedLinkStatus::IdentityUnavailable;
    ContextOwner owner;
#if !defined(_WIN32)
    owner.ends_display=true;                                  // this child's only one
#endif
    if(!owner.open(request.adapter_luid,request.context_policy,out.message)){out.resources_released=owner.close();return out;}
    out.context_selection=request.context_policy==ProtectedContextPolicy::VerifiedDefaultDc?
        ProtectedContextSelection::VerifiedDefaultDc:ProtectedContextSelection::NvAffinity;
    const auto id=owner.id();
    gp_gl_compute_context context{id,platform::procedure,platform::current_context,nullptr};
    OpenGLDeviceIdentity identity{};
    const auto identity_status=query_opengl_device_identity(context,identity);
    if(identity_status==OpenGLIdentityStatus::unavailable) {
        out.message="Created context cannot expose a verifiable GL device LUID; no shader call";
        out.resources_released=owner.close();return out;
    }
    out.observed_luid=identity.adapter;
    if(identity_status!=OpenGLIdentityStatus::available || out.observed_luid!=request.adapter_luid ||
       identity.node_mask!=request.node_mask) {
        out.message="Actual GL device LUID/node mask differs from the requested GPU; no shader call";
        out.resources_released=owner.close();return out;
    }
    out.identity_verified=true;
    if(!gp_mem_backend_register_gl_context(id,id)) {
        out.message="Native memory backend refused exact child-owned GL context registration";
        out.resources_released=owner.close();return out;
    }
    owner.registered=id;
    gp_gl_compute_program* program=nullptr;
    char error[2048]{};out.attempted=true;
    const bool linked=gp_gl_compute_link(&context,request.link.sources,request.link.source_count,&program,error,sizeof(error))!=0;
    out.message=error;out.status=linked?ProtectedLinkStatus::Linked:ProtectedLinkStatus::LinkFailed;
    // Failed linking may also return a residual cleanup owner. Release only in
    // this child, with this exact context current. Never return the GLuint.
    bool released=true;
    if(program) {
        char cleanup[2048]{};
        released=gp_gl_compute_release(&context,program,cleanup,sizeof(cleanup))!=0;
        if(!released){if(!out.message.empty())out.message+="; ";out.message+=cleanup;}
    }
    const bool context_closed=owner.close();out.resources_released=released && context_closed;
    out.gl_cleanup_verified=out.resources_released;
    out.linked=linked && out.resources_released;
    if(linked && !out.linked) {out.status=ProtectedLinkStatus::LinkFailed;out.message+="; explicit native GL/context cleanup was not verified";}
    return out;
}
} // namespace nodus::gpu::protected_detail
