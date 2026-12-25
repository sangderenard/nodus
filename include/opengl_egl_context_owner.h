// Own one OpenGL context without a window system, by EGL: the POSIX twin of opengl_wgl_context_owner.h, with the same
// calls. It performs no graph work, chooses no adapter for a caller that was assigned one, and never falls back between
// policies. EGL is loaded with dlopen (libEGL.so.1 / libOpenGL.so.0 or libGL.so.1) and the few types and entry points are
// declared here, so no EGL/GL headers or link libraries are needed.
#pragma once
#if !defined(_WIN32)
#include "mem_backend.h"
#include "opengl_device_identity.h"
#include "opengl_protected_process.h"
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <dlfcn.h>

namespace nodus::gpu::egl_context {

// ---- minimal EGL 1.5 / EGL_EXT declarations (no system headers) ----
using EGLDisplay=void*;using EGLConfig=void*;using EGLContext=void*;using EGLSurface=void*;using EGLDeviceEXT=void*;
using EGLint=int32_t;using EGLBoolean=unsigned int;using EGLenum=unsigned int;
constexpr EGLint egl_none=0x3038,egl_extensions=0x3055,egl_surface_type=0x3033,egl_pbuffer_bit=0x0001,
    egl_renderable_type=0x3040,egl_opengl_bit=0x0008,egl_width=0x3057,egl_height=0x3056,
    egl_context_major=0x3098,egl_context_minor=0x30fb,egl_context_profile=0x30fd,egl_core_profile_bit=0x1,
    egl_device_uuid=0x335c;
constexpr EGLenum egl_opengl_api=0x30a2,egl_platform_device=0x313f,egl_platform_surfaceless=0x31dd;

struct EglApi {
    void* egl_lib=nullptr;void* gl_lib=nullptr;bool loaded=false,attempted=false;
    void* (*get_proc)(const char*)=nullptr;
    EGLDisplay (*get_display)(void*)=nullptr;
    EGLBoolean (*initialize)(EGLDisplay,EGLint*,EGLint*)=nullptr;
    EGLBoolean (*terminate)(EGLDisplay)=nullptr;
    const char* (*query_string)(EGLDisplay,EGLint)=nullptr;
    EGLBoolean (*bind_api)(EGLenum)=nullptr;
    EGLBoolean (*choose_config)(EGLDisplay,const EGLint*,EGLConfig*,EGLint,EGLint*)=nullptr;
    EGLContext (*create_context)(EGLDisplay,EGLConfig,EGLContext,const EGLint*)=nullptr;
    EGLBoolean (*destroy_context)(EGLDisplay,EGLContext)=nullptr;
    EGLSurface (*create_pbuffer)(EGLDisplay,EGLConfig,const EGLint*)=nullptr;
    EGLBoolean (*destroy_surface)(EGLDisplay,EGLSurface)=nullptr;
    EGLBoolean (*make_current)(EGLDisplay,EGLSurface,EGLSurface,EGLContext)=nullptr;
    EGLContext (*get_current_context)()=nullptr;
    // Never unloaded: the driver may keep threads and handlers alive.
    bool load() {
        if(attempted)return loaded;
        attempted=true;
        egl_lib=dlopen("libEGL.so.1",RTLD_NOW|RTLD_LOCAL);
        if(!egl_lib)return false;
        gl_lib=dlopen("libOpenGL.so.0",RTLD_NOW|RTLD_LOCAL);
        if(!gl_lib)gl_lib=dlopen("libGL.so.1",RTLD_NOW|RTLD_LOCAL);
        const auto sym=[&](const char* name){return dlsym(egl_lib,name);};
#define NODUS_EGL(field,name) *reinterpret_cast<void**>(&field)=sym(name)
        NODUS_EGL(get_proc,"eglGetProcAddress");NODUS_EGL(get_display,"eglGetDisplay");
        NODUS_EGL(initialize,"eglInitialize");NODUS_EGL(terminate,"eglTerminate");
        NODUS_EGL(query_string,"eglQueryString");NODUS_EGL(bind_api,"eglBindAPI");
        NODUS_EGL(choose_config,"eglChooseConfig");NODUS_EGL(create_context,"eglCreateContext");
        NODUS_EGL(destroy_context,"eglDestroyContext");NODUS_EGL(create_pbuffer,"eglCreatePbufferSurface");
        NODUS_EGL(destroy_surface,"eglDestroySurface");NODUS_EGL(make_current,"eglMakeCurrent");
        NODUS_EGL(get_current_context,"eglGetCurrentContext");
#undef NODUS_EGL
        loaded=get_proc && get_display && initialize && terminate && query_string && bind_api && choose_config &&
               create_context && destroy_context && create_pbuffer && destroy_surface && make_current && get_current_context;
        return loaded;
    }
};
inline EglApi& egl() {static EglApi api;return api;}
inline bool has_token(const char* list,const char* token) {
    if(!list)return false;
    const size_t n=std::strlen(token);
    for(const char* p=list;*p;) {
        while(*p==' ')++p;
        const char* end=p;while(*end && *end!=' ')++end;
        if(static_cast<size_t>(end-p)==n && !std::strncmp(p,token,n))return true;
        p=end;
    }
    return false;
}

inline void* procedure(const char* name,void*) {
    auto& api=egl();if(!api.load())return nullptr;
    if(void* address=api.get_proc(name))return address;
    return api.gl_lib?dlsym(api.gl_lib,name):nullptr;
}
inline uintptr_t current_context(void*) {
    auto& api=egl();return api.load()?reinterpret_cast<uintptr_t>(api.get_current_context()):0;
}

struct EglContextOwner {
    EGLDisplay display=nullptr;EGLContext context=nullptr;EGLSurface surface=nullptr;
    uintptr_t registered=0;
    // Contexts of one process share the display: only a process whose one owner this is may end it.
    bool ends_display=false;
    uintptr_t id()const{return reinterpret_cast<uintptr_t>(context);}
    bool close() {
        bool ok=true;auto& api=egl();
        if(display && context && api.get_current_context()==context)
            if(!api.make_current(display,nullptr,nullptr,nullptr))ok=false;
        if(registered){if(!gp_mem_backend_unregister_gl_context(registered))ok=false;registered=0;}
        if(context){if(!api.destroy_context(display,context))ok=false;context=nullptr;}
        if(surface){if(!api.destroy_surface(display,surface))ok=false;surface=nullptr;}
        if(display){if(ends_display && !api.terminate(display))ok=false;display=nullptr;}
        return ok;
    }
    EglContextOwner()=default;
    EglContextOwner(const EglContextOwner&)=delete;
    EglContextOwner& operator=(const EglContextOwner&)=delete;
    ~EglContextOwner(){close();}
    bool make_current() const {return context && egl().make_current(display,surface,surface,context);}
    bool release_current() const {return current_context(nullptr)!=id() || egl().make_current(display,nullptr,nullptr,nullptr);}
    gp_gl_compute_context callbacks() const {return {id(),procedure,current_context,nullptr};}
    bool register_verified_context(const OpenGLDeviceIdentity& expected,std::string& error) {
        OpenGLDeviceIdentity actual{};
        if(!expected.node_mask || query_opengl_device_identity(callbacks(),actual)!=OpenGLIdentityStatus::available ||
           actual.adapter!=expected.adapter || actual.node_mask!=expected.node_mask) {
            error="Actual GL device identity differs from the assigned GPU";
            return false;
        }
        if(registered==id())return true;
        if(registered || !gp_mem_backend_register_gl_context(id(),id())) {
            error="Native memory backend refused assigned GL context registration";
            return false;
        }
        registered=id();
        return true;
    }
    // OpenGL 4.3 core on an initialized display; no fallback to an older context. Not core: the display's usual context.
    bool make_context(EGLDisplay candidate,std::string& error,const char* failure,bool core=true) {
        auto& api=egl();EGLint major=0,minor=0;
        if(!api.initialize(candidate,&major,&minor)){error="EGL display initialization failed";return false;}
        display=candidate;
        if(!api.bind_api(egl_opengl_api)){error="EGL cannot bind desktop OpenGL";return false;}
        const EGLint config_attributes[]{egl_surface_type,egl_pbuffer_bit,egl_renderable_type,egl_opengl_bit,egl_none};
        EGLConfig config=nullptr;EGLint count=0;
        if(!api.choose_config(display,config_attributes,&config,1,&count) || count<1){error="EGL has no desktop OpenGL configuration";return false;}
        const EGLint attributes[]{egl_context_major,4,egl_context_minor,3,egl_context_profile,egl_core_profile_bit,egl_none};
        const EGLint usual[]{egl_none};
        context=api.create_context(display,config,nullptr,core?attributes:usual);
        if(!context){error=failure;return false;}
        // Prefer no surface at all; a 1x1 pbuffer only where the display needs one.
        if(!has_token(api.query_string(display,egl_extensions),"EGL_KHR_surfaceless_context")) {
            const EGLint size[]{egl_width,1,egl_height,1,egl_none};
            surface=api.create_pbuffer(display,config,size);
            if(!surface){error="EGL pbuffer surface creation failed";return false;}
        }
        if(!api.make_current(display,surface,surface,context)){error=failure;return false;}
        return true;
    }
    // The default display. It does not claim exact-device selection or try other GPUs: a caller that was assigned one
    // MUST prove the actual device identity before any shader call. A mismatch returns immediately, without retry.
    bool open_default(std::string& error,bool core=true) {
        auto& api=egl();
        if(!api.load()){error="The EGL library (libEGL.so.1) could not be loaded";return false;}
        using GetPlatformDisplay=EGLDisplay(*)(EGLenum,void*,const EGLint*);
        const auto get_platform_display=reinterpret_cast<GetPlatformDisplay>(api.get_proc("eglGetPlatformDisplayEXT"));
        EGLDisplay candidate=nullptr;
        if(get_platform_display && has_token(api.query_string(nullptr,egl_extensions),"EGL_MESA_platform_surfaceless"))
            candidate=get_platform_display(egl_platform_surfaceless,nullptr,nullptr);
        if(candidate && make_context(candidate,error,"Default-display OpenGL context creation failed",core))return true;
        if(candidate){close();error.clear();}
        candidate=api.get_display(nullptr);
        if(!candidate){error="EGL has no default display";return false;}
        return make_context(candidate,error,"Default-display OpenGL context creation failed",core);
    }
    bool open(const std::array<std::uint8_t,8>& adapter,ProtectedContextPolicy policy,std::string& error) {
        auto& api=egl();
        if(!api.load()){error="The EGL library (libEGL.so.1) could not be loaded";return false;}
        using GetPlatformDisplay=EGLDisplay(*)(EGLenum,void*,const EGLint*);
        const auto get_platform_display=reinterpret_cast<GetPlatformDisplay>(api.get_proc("eglGetPlatformDisplayEXT"));
        if(policy==ProtectedContextPolicy::VerifiedDefaultDc) {
            return open_default(error);
        }
        // Exact selection: the EGL device whose persistent UUID matches the request.
        using QueryDevices=EGLBoolean(*)(EGLint,EGLDeviceEXT*,EGLint*);
        using QueryBinary=EGLBoolean(*)(EGLDeviceEXT,EGLint,EGLint,void*,EGLint*);
        const auto query_devices=reinterpret_cast<QueryDevices>(api.get_proc("eglQueryDevicesEXT"));
        const auto query_binary=reinterpret_cast<QueryBinary>(api.get_proc("eglQueryDeviceBinaryEXT"));
        if(!get_platform_display || !query_devices || !query_binary) {
            error="Verified EGL_EXT_device_persistent_id is unavailable; refusing default-adapter shader link";return false;
        }
        EGLDeviceEXT devices[64]{};EGLint count=0;
        if(!query_devices(64,devices,&count) || count<0){error="EGL device enumeration failed";return false;}
        EGLDeviceEXT selected=nullptr;
        for(EGLint i=0;i<count && i<64;++i) {
            uint8_t uuid[16]{};EGLint size=0;
            if(!query_binary(devices[i],egl_device_uuid,sizeof(uuid),uuid,&size) || size!=16)continue;
            if(std::memcmp(uuid,adapter.data(),adapter.size())==0) {
                if(selected && selected!=devices[i]){error="Requested adapter identity maps ambiguously to EGL devices";return false;}
                selected=devices[i];
            }
        }
        if(!selected){error="Requested adapter identity has no verified EGL device mapping";return false;}
        const EGLDisplay candidate=get_platform_display(egl_platform_device,selected,nullptr);
        if(!candidate){error="EGL refused the exact requested device";return false;}
        return make_context(candidate,error,"Exact-device OpenGL 4.3 context creation failed");
    }
};
}
#endif
