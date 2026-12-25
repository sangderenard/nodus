// An OpenGL context for a row, whatever the system: the owner a worker verifies against its assigned GPU
// (gl_context::ContextOwner: WGL on Windows, EGL elsewhere), and a plain offscreen one on the default device.
// ===== PLATFORM REGION: this whole file. Rows that draw name no window system of their own. =====
#pragma once
#include "opengl_wgl_context_owner.h"
#include "opengl_egl_context_owner.h"

namespace nodus::gpu::gl_context {
#if defined(_WIN32)
#pragma comment(lib,"opengl32.lib")
#pragma comment(lib,"user32.lib")
#pragma comment(lib,"gdi32.lib")
using ContextOwner=wgl::WglContextOwner;
using wgl::procedure;
using wgl::current_context;

// What is current on this thread, to put back later.
struct Current {
    HDC dc=wglGetCurrentDC();
    HGLRC context=wglGetCurrentContext();
    bool restore() const {return !context || wglMakeCurrent(dc,context);}
};

// A context of its own on a hidden window: OpenGL 4.3 core, or the system's usual (compatibility) one.
class Offscreen {
public:
    Offscreen()=default;
    Offscreen(const Offscreen&)=delete;
    Offscreen& operator=(const Offscreen&)=delete;
    ~Offscreen(){close();}
    std::uintptr_t id() const {return reinterpret_cast<std::uintptr_t>(context_);}
    // Leaves the context current.
    bool open(bool core,std::string& error) {
        if(!make_window(error)){close();return false;}
        const HGLRC usual=wglCreateContext(dc_);
        if(!usual || !wglMakeCurrent(dc_,usual)) {error="No OpenGL context";if(usual)wglDeleteContext(usual);close();return false;}
        if(!core){context_=usual;return true;}
        using CreateAttribs=HGLRC(WINAPI*)(HDC,HGLRC,const int*);
        const auto create=reinterpret_cast<CreateAttribs>(procedure("wglCreateContextAttribsARB",nullptr));
        const int attributes[]{0x2091,4,0x2092,3,0x9126,0x1,0};   // major 4, minor 3, core profile
        context_=create?create(dc_,nullptr,attributes):nullptr;
        wglMakeCurrent(nullptr,nullptr);
        wglDeleteContext(usual);
        if(!context_ || !wglMakeCurrent(dc_,context_)) {error="No OpenGL 4.3 core context";close();return false;}
        return true;
    }
    bool make_current() {
        if(!context_)return false;
        // A window goes with the thread that made it. The context does not: it needs only another window of its format.
        std::string error;
        return (IsWindow(window_) || make_window(error)) && wglMakeCurrent(dc_,context_);
    }
    void release_current() const {if(context_ && wglGetCurrentContext()==context_)wglMakeCurrent(nullptr,nullptr);}
    void close() {
        release_current();
        if(context_)wglDeleteContext(context_);
        if(window_ && dc_)ReleaseDC(window_,dc_);
        if(window_)DestroyWindow(window_);
        context_=nullptr;window_=nullptr;dc_=nullptr;
    }
private:
    bool make_window(std::string& error) {
        static const wchar_t* window_class=L"nodus_offscreen_gl";
        WNDCLASSW cls{};
        cls.lpfnWndProc=DefWindowProcW;cls.hInstance=GetModuleHandleW(nullptr);cls.lpszClassName=window_class;
        RegisterClassW(&cls);
        window_=CreateWindowExW(0,window_class,L"",WS_POPUP,0,0,1,1,nullptr,nullptr,cls.hInstance,nullptr);
        if(!window_){error="Cannot make the offscreen OpenGL window";return false;}
        dc_=GetDC(window_);
        PIXELFORMATDESCRIPTOR pixel{};
        pixel.nSize=sizeof(pixel);pixel.nVersion=1;pixel.dwFlags=PFD_DRAW_TO_WINDOW|PFD_SUPPORT_OPENGL|PFD_DOUBLEBUFFER;
        pixel.iPixelType=PFD_TYPE_RGBA;pixel.cColorBits=32;pixel.cDepthBits=24;
        const int format=ChoosePixelFormat(dc_,&pixel);
        if(!format || !SetPixelFormat(dc_,format,&pixel)){error="No pixel format for an offscreen OpenGL context";return false;}
        return true;
    }
    HWND window_{};
    HDC dc_{};
    HGLRC context_{};
};
#else
using ContextOwner=egl_context::EglContextOwner;
using egl_context::procedure;
using egl_context::current_context;

struct Current {
    egl_context::EGLDisplay display=nullptr;
    egl_context::EGLSurface surface=nullptr;
    egl_context::EGLContext context=nullptr;
    Current() {
        auto& api=egl_context::egl();
        if(!api.load() || !(context=api.get_current_context()))return;
        const auto get_display=reinterpret_cast<egl_context::EGLDisplay(*)()>(api.get_proc("eglGetCurrentDisplay"));
        const auto get_surface=reinterpret_cast<egl_context::EGLSurface(*)(egl_context::EGLint)>(api.get_proc("eglGetCurrentSurface"));
        if(get_display)display=get_display();
        if(get_surface)surface=get_surface(0x3059);              // EGL_DRAW
    }
    bool restore() const {return !context || egl_context::egl().make_current(display,surface,surface,context);}
};

class Offscreen {
public:
    std::uintptr_t id() const {return owner_.id();}
    bool open(bool core,std::string& error) {if(owner_.open_default(error,core))return true;owner_.close();return false;}
    bool make_current() {return owner_.make_current();}
    void release_current() const {owner_.release_current();}
    void close() {owner_.close();}
private:
    egl_context::EglContextOwner owner_;
};
#endif
} // namespace nodus::gpu::gl_context
