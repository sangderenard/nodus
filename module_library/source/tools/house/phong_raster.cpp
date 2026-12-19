// The Phong raster row (phong_raster.h): the PHONG_GL draw, as Nodus code. Machine code like the Phong board's chips.
// Drawing code that used to run on the shell's OpenGL worker threads lives here; the shell keeps no part of it.
#include "phong_raster.h"
#include "phong_view_packet.h"
#include "row_settings.h"
#include "tool_api.h"
#include "tensor_state_library_tool.h"
#include "common/tensors/abstraction/tensor_abi.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#pragma comment(lib,"opengl32.lib")
#pragma comment(lib,"user32.lib")
#pragma comment(lib,"gdi32.lib")

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace studio::machines {
namespace {

// ---- OpenGL 4.3 core, loaded from this row's own context ---------------------------------------------------------
using GLenum = unsigned; using GLuint = unsigned; using GLint = int; using GLsizei = int; using GLboolean = unsigned char;
using GLfloat = float; using GLbitfield = unsigned; using GLsizeiptr = std::ptrdiff_t; using GLchar = char;
enum : unsigned {
    GL_ARRAY_BUFFER = 0x8892, GL_STATIC_DRAW = 0x88E4, GL_STREAM_DRAW = 0x88E0, GL_FLOAT = 0x1406, GL_TRIANGLES = 4, GL_POINTS = 0,
    GL_VERTEX_SHADER = 0x8B31, GL_FRAGMENT_SHADER = 0x8B30, GL_COMPILE_STATUS = 0x8B81, GL_LINK_STATUS = 0x8B82,
    GL_FRAMEBUFFER = 0x8D40, GL_COLOR_ATTACHMENT0 = 0x8CE0, GL_DEPTH_ATTACHMENT = 0x8D00,
    GL_FRAMEBUFFER_COMPLETE = 0x8CD5, GL_TEXTURE_2D = 0x0DE1, GL_RGBA = 0x1908, GL_RGBA16F = 0x881A, GL_RGBA32F = 0x8814,
    GL_DEPTH_COMPONENT24 = 0x81A6, GL_DEPTH_COMPONENT = 0x1902, GL_UNSIGNED_INT = 0x1405, GL_TEXTURE_MIN_FILTER = 0x2801,
    GL_TEXTURE_MAG_FILTER = 0x2800, GL_NEAREST = 0x2600, GL_LINEAR = 0x2601, GL_DEPTH_TEST = 0x0B71,
    GL_COLOR_BUFFER_BIT = 0x4000, GL_DEPTH_BUFFER_BIT = 0x100, GL_NO_ERROR = 0, GL_TRUE = 1, GL_BLEND = 0x0BE2, GL_ONE = 1,
    GL_PROGRAM_POINT_SIZE = 0x8642, GL_LESS = 0x0201
};
#define PR_GL_FUNCTIONS(X) \
    X(void,GenVertexArrays,(GLsizei,GLuint*)) X(void,BindVertexArray,(GLuint)) X(void,DeleteVertexArrays,(GLsizei,const GLuint*)) \
    X(void,GenBuffers,(GLsizei,GLuint*)) X(void,BindBuffer,(GLenum,GLuint)) X(void,DeleteBuffers,(GLsizei,const GLuint*)) \
    X(void,BufferData,(GLenum,GLsizeiptr,const void*,GLenum)) X(void,EnableVertexAttribArray,(GLuint)) \
    X(void,VertexAttribPointer,(GLuint,GLint,GLenum,GLboolean,GLsizei,const void*)) \
    X(GLuint,CreateShader,(GLenum)) X(void,ShaderSource,(GLuint,GLsizei,const GLchar* const*,const GLint*)) \
    X(void,CompileShader,(GLuint)) X(void,GetShaderiv,(GLuint,GLenum,GLint*)) \
    X(void,GetShaderInfoLog,(GLuint,GLsizei,GLsizei*,GLchar*)) X(void,DeleteShader,(GLuint)) X(GLuint,CreateProgram,()) \
    X(void,AttachShader,(GLuint,GLuint)) X(void,LinkProgram,(GLuint)) X(void,GetProgramiv,(GLuint,GLenum,GLint*)) \
    X(void,GetProgramInfoLog,(GLuint,GLsizei,GLsizei*,GLchar*)) X(void,UseProgram,(GLuint)) X(void,DeleteProgram,(GLuint)) \
    X(GLint,GetUniformLocation,(GLuint,const GLchar*)) X(void,UniformMatrix4fv,(GLint,GLsizei,GLboolean,const GLfloat*)) \
    X(void,Uniform1f,(GLint,GLfloat)) X(void,Uniform3f,(GLint,GLfloat,GLfloat,GLfloat)) \
    X(void,GenFramebuffers,(GLsizei,GLuint*)) X(void,BindFramebuffer,(GLenum,GLuint)) X(void,DeleteFramebuffers,(GLsizei,const GLuint*)) \
    X(void,FramebufferTexture2D,(GLenum,GLenum,GLenum,GLuint,GLint)) X(GLenum,CheckFramebufferStatus,(GLenum)) \
    X(void,GenTextures,(GLsizei,GLuint*)) X(void,BindTexture,(GLenum,GLuint)) X(void,DeleteTextures,(GLsizei,const GLuint*)) \
    X(void,TexImage2D,(GLenum,GLint,GLint,GLsizei,GLsizei,GLint,GLenum,GLenum,const void*)) \
    X(void,TexParameteri,(GLenum,GLenum,GLint)) X(void,Viewport,(GLint,GLint,GLsizei,GLsizei)) \
    X(void,ClearColor,(GLfloat,GLfloat,GLfloat,GLfloat)) X(void,Clear,(GLbitfield)) X(void,Enable,(GLenum)) X(void,Disable,(GLenum)) \
    X(void,DepthMask,(GLboolean)) X(void,DepthFunc,(GLenum)) X(void,BlendFunc,(GLenum,GLenum)) \
    X(void,DrawArrays,(GLenum,GLint,GLsizei)) X(void,ReadPixels,(GLint,GLint,GLsizei,GLsizei,GLenum,GLenum,void*)) \
    X(void,Finish,()) X(GLenum,GetError,())

// An OpenGL entry point of the current context: wglGetProcAddress for the extensions, opengl32 for 1.1.
void* proc(const char* name) {
    void* p = reinterpret_cast<void*>(wglGetProcAddress(name));
    if (!p || p == reinterpret_cast<void*>(1) || p == reinterpret_cast<void*>(2) || p == reinterpret_cast<void*>(3) ||
        p == reinterpret_cast<void*>(-1))
        p = reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA("opengl32.dll"),name));
    return p;
}

struct Gl {
#define PR_DECLARE(R,N,A) R (*N) A = nullptr;
    PR_GL_FUNCTIONS(PR_DECLARE)
#undef PR_DECLARE
    bool load() {
        bool ok = true;
#define PR_LOAD(R,N,A) N = reinterpret_cast<R(*)A>(proc("gl" #N)); ok = ok && N;
        PR_GL_FUNCTIONS(PR_LOAD)
#undef PR_LOAD
        return ok;
    }
};

// ---- small matrices (column order, as the scene's Mat) ---------------------------------------------------------------
using M4 = std::array<float,16>;
using V3 = std::array<double,3>;
M4 multiply(const M4& a, const M4& b) {
    M4 r{};
    for (int c = 0; c < 4; ++c) for (int row = 0; row < 4; ++row)
        for (int k = 0; k < 4; ++k) r[std::size_t(c*4+row)] += a[std::size_t(k*4+row)]*b[std::size_t(c*4+k)];
    return r;
}
V3 unit(V3 v) {
    const double n = std::sqrt(v[0]*v[0]+v[1]*v[1]+v[2]*v[2]);
    return n > 1e-12 ? V3{v[0]/n,v[1]/n,v[2]/n} : V3{0.,0.,-1.};
}
M4 look(const double eye[3], const double dir[3]) {
    const auto f = unit({dir[0],dir[1],dir[2]});
    V3 s = unit({-f[2],0.,f[0]});   // f x up(0,1,0)
    if (std::abs(f[1]) > .9999) s = {1.,0.,0.};
    const V3 u{s[1]*f[2]-s[2]*f[1],s[2]*f[0]-s[0]*f[2],s[0]*f[1]-s[1]*f[0]};
    M4 m{};
    const double rows[3][3]{{s[0],s[1],s[2]},{u[0],u[1],u[2]},{-f[0],-f[1],-f[2]}};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) m[std::size_t(c*4+r)] = float(rows[r][c]);
        m[std::size_t(12+r)] = -float(rows[r][0]*eye[0]+rows[r][1]*eye[1]+rows[r][2]*eye[2]);
    }
    m[15] = 1.f;
    return m;
}
M4 perspective(double aspect, double fov_degrees, double near_plane = .05, double far_plane = 200.) {
    const double f = 1./std::tan(fov_degrees*3.14159265358979323846/360.);
    M4 m{};
    m[0] = float(f/aspect);
    m[5] = float(f);
    m[10] = float((far_plane+near_plane)/(near_plane-far_plane));
    m[11] = -1.f;
    m[14] = float(2.*far_plane*near_plane/(near_plane-far_plane));
    return m;
}

// The built-in room: the draw's reduced scene when the package's geometry file is not named: a floor and some blocks.
std::vector<float> test_room() {
    std::vector<float> v;
    using P = std::array<float,3>;
    const auto quad = [&](P a, P b, P c, P d, P n) {
        for (const auto& p : {a,b,c,a,c,d}) v.insert(v.end(),{p[0],p[1],p[2],n[0],n[1],n[2]});
    };
    quad({-12,0,-12},{-12,0,12},{12,0,12},{12,0,-12},{0,1,0});
    const auto box = [&](float x, float z, float s, float h) {
        const float x0 = x-s, x1 = x+s, z0 = z-s, z1 = z+s;
        quad({x0,0,z1},{x1,0,z1},{x1,h,z1},{x0,h,z1},{0,0,1});
        quad({x1,0,z0},{x0,0,z0},{x0,h,z0},{x1,h,z0},{0,0,-1});
        quad({x1,0,z1},{x1,0,z0},{x1,h,z0},{x1,h,z1},{1,0,0});
        quad({x0,0,z0},{x0,0,z1},{x0,h,z1},{x0,h,z0},{-1,0,0});
        quad({x0,h,z1},{x1,h,z1},{x1,h,z0},{x0,h,z0},{0,1,0});
    };
    box(0,-3,1,2); box(-3,-1,.7f,1.2f); box(3,-2,.9f,1.6f); box(1.5f,1,.5f,.8f);
    return v;
}
std::vector<float> read_mesh(const std::string& path) {
    if (path.empty()) return test_room();
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) throw std::runtime_error("Cannot open the Phong geometry " + path);
    const auto bytes = std::size_t(in.tellg());
    std::vector<float> mesh(bytes/sizeof(float)/6*6);
    in.seekg(0);
    in.read(reinterpret_cast<char*>(mesh.data()), std::streamsize(mesh.size()*sizeof(float)));
    return mesh;
}

constexpr const char* mesh_vertex = R"(#version 430 core
layout(location=0) in vec3 position;
layout(location=1) in vec3 normal;
uniform mat4 uMV;
uniform mat4 uMVP;
out vec3 vNormal;
out vec3 vView;
out vec3 vWorld;
void main() {
    vNormal = mat3(uMV)*normal;
    vView = (uMV*vec4(position,1.0)).xyz;
    vWorld = position;
    gl_Position = uMVP*vec4(position,1.0);
})";
constexpr const char* mesh_fragment = R"(#version 430 core
in vec3 vNormal;
in vec3 vView;
in vec3 vWorld;
uniform vec3 uSun;
uniform float uExposure;
out vec4 color;
void main() {
    vec3 n = normalize(vNormal);
    vec3 v = normalize(-vView);
    float checker = mod(floor(vWorld.x)+floor(vWorld.z),2.0);
    vec3 albedo = mix(vec3(.62,.60,.56),vec3(.74,.72,.68),checker);
    float diffuse = max(dot(n,normalize(uSun)),0.0);
    float head = max(dot(n,v),0.0)*.25;
    vec3 h = normalize(normalize(uSun)+v);
    float specular = pow(max(dot(n,h),0.0),48.0)*.35*step(0.0,dot(n,normalize(uSun)));
    vec3 radiance = albedo*(.12+1.6*diffuse+head)+vec3(specular);
    color = vec4(radiance*uExposure,1.0);
})";
// The slime's cloud pass (the old SlimePhongMesh's own point shaders, unchanged).
constexpr const char* cloud_vertex = R"(#version 430 core
layout(location=0) in vec3 sample_state;
out float drop;
void main() {
    gl_Position=vec4(sample_state.x/320.0,1.0-sample_state.y/180.0,0.0,1.0);
    gl_PointSize=3.0;
    drop=sample_state.z;
})";
constexpr const char* cloud_fragment = R"(#version 430 core
in float drop;
out vec4 color;
void main() {
    vec2 xy=2.0*gl_PointCoord-1.0;
    float radius=dot(xy,xy);
    float brightness=0.10*max(0.0,1.0-radius);
    vec3 pigment=mix(vec3(0.10,0.85,0.47),vec3(0.15,0.60,0.85),drop);
    color=vec4(brightness*pigment,0.0);
})";

// A colour target the row draws into: its framebuffer, colour texture and depth.
struct Target {
    GLuint fbo{}, color{}, depth{};
    int width{}, height{};
    GLenum format{};
};

// The row's context and everything it draws with.
class Raster {
public:
    Raster() = default;
    Raster(const Raster&) = delete;
    Raster& operator=(const Raster&) = delete;
    ~Raster() { close(); }

    bool ready() const { return context_ != nullptr; }
    // Opens the hidden window's context and the programs; false (and why) when no context opens.
    bool open(const std::string& geometry, std::string& error) {
        if (context_) return true;
        // A hidden window's device context, a bootstrap context for the extension, then the 4.3 core context.
        static const wchar_t* window_class = L"nodus_phong_raster";
        WNDCLASSW cls{};
        cls.lpfnWndProc = DefWindowProcW;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = window_class;
        RegisterClassW(&cls);
        window_ = CreateWindowExW(0,window_class,L"",WS_POPUP,0,0,1,1,nullptr,nullptr,cls.hInstance,nullptr);
        if (!window_) { error = "Cannot make the Phong raster's window"; return false; }
        dc_ = GetDC(window_);
        PIXELFORMATDESCRIPTOR pixel{};
        pixel.nSize = sizeof(pixel);
        pixel.nVersion = 1;
        pixel.dwFlags = PFD_DRAW_TO_WINDOW|PFD_SUPPORT_OPENGL|PFD_DOUBLEBUFFER;
        pixel.iPixelType = PFD_TYPE_RGBA;
        pixel.cColorBits = 32;
        pixel.cDepthBits = 24;
        const int format = ChoosePixelFormat(dc_,&pixel);
        if (!format || !SetPixelFormat(dc_,format,&pixel)) { error = "No pixel format for the Phong raster"; close(); return false; }
        const HGLRC bootstrap = wglCreateContext(dc_);
        if (!bootstrap || !wglMakeCurrent(dc_,bootstrap)) { error = "No bootstrap OpenGL context"; if (bootstrap) wglDeleteContext(bootstrap); close(); return false; }
        using CreateAttribs = HGLRC (WINAPI*)(HDC,HGLRC,const int*);
        const auto create = reinterpret_cast<CreateAttribs>(proc("wglCreateContextAttribsARB"));
        const int attributes[]{0x2091,4,0x2092,3,0x9126,0x1,0};   // major 4, minor 3, core profile
        context_ = create ? create(dc_,nullptr,attributes) : nullptr;
        wglMakeCurrent(nullptr,nullptr);
        wglDeleteContext(bootstrap);
        if (!context_ || !wglMakeCurrent(dc_,context_)) { error = "No OpenGL 4.3 core context"; close(); return false; }
        if (!gl_.load()) { error = "The OpenGL 4.3 entry points did not load"; close(); return false; }
        try {
            mesh_program_ = program(mesh_vertex,mesh_fragment);
            cloud_program_ = program(cloud_vertex,cloud_fragment);
            const auto mesh = read_mesh(geometry);
            vertices_ = GLsizei(mesh.size()/6);
            gl_.GenVertexArrays(1,&mesh_vao_);
            gl_.GenBuffers(1,&mesh_buffer_);
            gl_.BindVertexArray(mesh_vao_);
            gl_.BindBuffer(GL_ARRAY_BUFFER,mesh_buffer_);
            gl_.BufferData(GL_ARRAY_BUFFER,GLsizeiptr(mesh.size()*sizeof(float)),mesh.data(),GL_STATIC_DRAW);
            for (GLuint slot : {0u,1u}) {
                gl_.EnableVertexAttribArray(slot);
                gl_.VertexAttribPointer(slot,3,GL_FLOAT,0,6*sizeof(float),reinterpret_cast<const void*>(slot*3*sizeof(float)));
            }
            gl_.GenVertexArrays(1,&cloud_vao_);
            gl_.GenBuffers(1,&cloud_buffer_);
            gl_.BindVertexArray(cloud_vao_);
            gl_.BindBuffer(GL_ARRAY_BUFFER,cloud_buffer_);
            gl_.EnableVertexAttribArray(0);
            gl_.VertexAttribPointer(0,3,GL_FLOAT,0,sizeof(SlimeCloud::Point),nullptr);
        } catch (const std::exception& e) {
            error = e.what();
            close();
            return false;
        }
        return true;
    }
    void close() {
        if (context_ && wglMakeCurrent(dc_,context_)) {
            for (auto& feed : feeds_) for (auto& t : feed) release(t);
            release(still_);
            if (mesh_buffer_) gl_.DeleteBuffers(1,&mesh_buffer_);
            if (cloud_buffer_) gl_.DeleteBuffers(1,&cloud_buffer_);
            if (mesh_vao_) gl_.DeleteVertexArrays(1,&mesh_vao_);
            if (cloud_vao_) gl_.DeleteVertexArrays(1,&cloud_vao_);
            if (mesh_program_) gl_.DeleteProgram(mesh_program_);
            if (cloud_program_) gl_.DeleteProgram(cloud_program_);
            mesh_buffer_ = cloud_buffer_ = mesh_vao_ = cloud_vao_ = mesh_program_ = cloud_program_ = 0;
        }
        wglMakeCurrent(nullptr,nullptr);
        if (context_) wglDeleteContext(context_);
        if (window_ && dc_) ReleaseDC(window_,dc_);
        if (window_) DestroyWindow(window_);
        context_ = nullptr;
        window_ = nullptr;
        dc_ = nullptr;
    }

    bool current() const { return context_ && wglMakeCurrent(dc_,context_); }

    // Draws the scene into the target for this view; the target is made or resized to fit.
    void draw_scene(Target& target, int width, int height, GLenum format, const PhongRasterView& view) {
        ensure(target,width,height,format);
        gl_.BindFramebuffer(GL_FRAMEBUFFER,target.fbo);
        gl_.Viewport(0,0,width,height);
        gl_.ClearColor(.05f,.06f,.08f,1.f);
        gl_.Enable(GL_DEPTH_TEST);
        gl_.DepthFunc(GL_LESS);
        gl_.DepthMask(GL_TRUE);
        gl_.Disable(GL_BLEND);
        gl_.Clear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);
        const auto mv = look(view.eye,view.direction);
        const auto mvp = multiply(perspective(double(width)/std::max(1,height),view.fov),mv);
        gl_.UseProgram(mesh_program_);
        gl_.UniformMatrix4fv(gl_.GetUniformLocation(mesh_program_,"uMV"),1,0,mv.data());
        gl_.UniformMatrix4fv(gl_.GetUniformLocation(mesh_program_,"uMVP"),1,0,mvp.data());
        // The sun, in view space.
        const auto sun = unit({.4,.8,.45});
        gl_.Uniform3f(gl_.GetUniformLocation(mesh_program_,"uSun"),
                      float(mv[0]*sun[0]+mv[4]*sun[1]+mv[8]*sun[2]),float(mv[1]*sun[0]+mv[5]*sun[1]+mv[9]*sun[2]),
                      float(mv[2]*sun[0]+mv[6]*sun[1]+mv[10]*sun[2]));
        gl_.Uniform1f(gl_.GetUniformLocation(mesh_program_,"uExposure"),float(std::max(view.exposure,1e-6)));
        gl_.BindVertexArray(mesh_vao_);
        gl_.DrawArrays(GL_TRIANGLES,0,vertices_);
        gl_.Finish();
        if (const auto error = gl_.GetError(); error != GL_NO_ERROR)
            throw std::runtime_error("Phong raster OpenGL error " + std::to_string(error));
    }
    // The slime's cloud pass: additive points, the old SlimePhongMesh's.
    void draw_cloud(Target& target, const SlimeGeometry& geometry) {
        ensure(target,SlimeGeometry::width,SlimeGeometry::height,GL_RGBA16F);
        gl_.BindFramebuffer(GL_FRAMEBUFFER,target.fbo);
        gl_.Viewport(0,0,SlimeGeometry::width,SlimeGeometry::height);
        gl_.ClearColor(.018f,.032f,.044f,1.f);
        gl_.DepthMask(GL_TRUE);
        gl_.Clear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);
        gl_.Disable(GL_DEPTH_TEST);
        gl_.Enable(GL_BLEND);
        gl_.BlendFunc(GL_ONE,GL_ONE);
        gl_.Enable(GL_PROGRAM_POINT_SIZE);
        gl_.UseProgram(cloud_program_);
        gl_.BindVertexArray(cloud_vao_);
        gl_.BindBuffer(GL_ARRAY_BUFFER,cloud_buffer_);
        gl_.BufferData(GL_ARRAY_BUFFER,GLsizeiptr(geometry.cloud.count*sizeof(SlimeCloud::Point)),geometry.cloud.points.data(),
                       GL_STREAM_DRAW);
        gl_.DrawArrays(GL_POINTS,0,GLsizei(geometry.cloud.count));
        gl_.Disable(GL_BLEND);
        gl_.Finish();
    }
    std::vector<float> read(const Target& target) {
        std::vector<float> pixels(std::size_t(target.width)*std::size_t(target.height)*4);
        gl_.BindFramebuffer(GL_FRAMEBUFFER,target.fbo);
        gl_.ReadPixels(0,0,target.width,target.height,GL_RGBA,GL_FLOAT,pixels.data());
        return pixels;
    }
    Target& feed_target(int feed, std::uint64_t sequence) { return feeds_[std::size_t(feed)][sequence & 1]; }
    Target& still_target() { return still_; }

private:
    GLuint compile(GLenum kind, const char* text) {
        const auto shader = gl_.CreateShader(kind);
        gl_.ShaderSource(shader,1,&text,nullptr);
        gl_.CompileShader(shader);
        GLint ok{};
        gl_.GetShaderiv(shader,GL_COMPILE_STATUS,&ok);
        if (!ok) {
            char log[1024]{};
            gl_.GetShaderInfoLog(shader,sizeof(log)-1,nullptr,log);
            throw std::runtime_error(std::string("Phong raster shader: ")+log);
        }
        return shader;
    }
    GLuint program(const char* vertex, const char* fragment) {
        const auto v = compile(GL_VERTEX_SHADER,vertex), f = compile(GL_FRAGMENT_SHADER,fragment);
        const auto id = gl_.CreateProgram();
        gl_.AttachShader(id,v);
        gl_.AttachShader(id,f);
        gl_.LinkProgram(id);
        gl_.DeleteShader(v);
        gl_.DeleteShader(f);
        GLint ok{};
        gl_.GetProgramiv(id,GL_LINK_STATUS,&ok);
        if (!ok) {
            char log[1024]{};
            gl_.GetProgramInfoLog(id,sizeof(log)-1,nullptr,log);
            throw std::runtime_error(std::string("Phong raster program: ")+log);
        }
        return id;
    }
    void release(Target& t) {
        if (t.fbo) gl_.DeleteFramebuffers(1,&t.fbo);
        if (t.color) gl_.DeleteTextures(1,&t.color);
        if (t.depth) gl_.DeleteTextures(1,&t.depth);
        t = {};
    }
    void ensure(Target& t, int width, int height, GLenum format) {
        if (t.fbo && t.width == width && t.height == height && t.format == format) return;
        release(t);
        gl_.GenTextures(1,&t.color);
        gl_.BindTexture(GL_TEXTURE_2D,t.color);
        gl_.TexImage2D(GL_TEXTURE_2D,0,GLint(format),width,height,0,GL_RGBA,GL_FLOAT,nullptr);
        gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
        gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        gl_.GenTextures(1,&t.depth);
        gl_.BindTexture(GL_TEXTURE_2D,t.depth);
        gl_.TexImage2D(GL_TEXTURE_2D,0,GLint(GL_DEPTH_COMPONENT24),width,height,0,GL_DEPTH_COMPONENT,GL_UNSIGNED_INT,nullptr);
        gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
        gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        gl_.GenFramebuffers(1,&t.fbo);
        gl_.BindFramebuffer(GL_FRAMEBUFFER,t.fbo);
        gl_.FramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,t.color,0);
        gl_.FramebufferTexture2D(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_TEXTURE_2D,t.depth,0);
        t.width = width;
        t.height = height;
        t.format = format;
        if (gl_.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            release(t);
            throw std::runtime_error("The Phong raster framebuffer is incomplete");
        }
    }

    Gl gl_;
    HWND window_{};
    HDC dc_{};
    HGLRC context_{};
    GLuint mesh_program_{}, cloud_program_{}, mesh_vao_{}, mesh_buffer_{}, cloud_vao_{}, cloud_buffer_{};
    GLsizei vertices_{};
    std::array<std::array<Target,2>,4> feeds_{};
    Target still_{};
};

nodus::gpu::TensorStateLibraryTool* g_library = nullptr;

std::uint64_t make_u8(const std::vector<std::uint8_t>& bytes) {
    const std::uint64_t shape[1]{bytes.size()};
    const auto h = nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
    if (h && nodus_tensor_write(h,0,bytes.data(),bytes.size()) != std::int64_t(bytes.size())) {
        nodus_tensor_destroy(h);
        return 0;
    }
    return h;
}

// A 24-bit BMP of linear RGBA float pixels (bottom row first, as OpenGL reads them): gamma 2.2.
std::vector<std::uint8_t> bmp_of(const std::vector<float>& rgba, int width, int height) {
    const std::size_t pitch = (std::size_t(width)*3+3)&~std::size_t(3), image = pitch*std::size_t(height);
    std::vector<std::uint8_t> file(54+image,0);
    const auto u32 = [&](std::size_t at, std::uint32_t v) { std::memcpy(file.data()+at,&v,4); };
    file[0] = 'B'; file[1] = 'M';
    u32(2,std::uint32_t(file.size())); u32(10,54); u32(14,40); u32(18,std::uint32_t(width)); u32(22,std::uint32_t(height));
    file[26] = 1; file[28] = 24; u32(34,std::uint32_t(image));
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
        const float* p = &rgba[(std::size_t(y)*std::size_t(width)+std::size_t(x))*4];
        auto* out = &file[54+std::size_t(y)*pitch+std::size_t(x)*3];
        for (int c = 0; c < 3; ++c)
            out[2-c] = std::uint8_t(std::lround(255.*std::pow(std::clamp(double(p[c]),0.,1.),1./2.2)));
    }
    return file;
}

class PhongRasterRowImpl final : public ITool {
public:
    ~PhongRasterRowImpl() override { shutdown(); }
    const char* id_cstr() const noexcept override { return "phong_raster"; }
    const char* name_cstr() const noexcept override { return "Phong raster"; }
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        PhongRasterSettings next;
        if (!next.deserialize(in)) return false;
        if (next.geometry != s_.geometry) raster_.close();
        s_ = std::move(next);
        return true;
    }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override { raster_.close(); }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t port_count() const override { return 2; }
    ToolPortSpec port_spec(int32_t index) const override {
        if (index == 0) return {ToolPortKind::Argument,1};
        if (index == 1) return {ToolPortKind::Return,1};
        return {};
    }
    int32_t row_port_count() const override { return 5; }
    ToolRowPort row_port(int32_t i) const override {
        static constexpr const char* names[]{"player video","studio video","map video","slime video"};
        if (i >= 0 && i < 4) return {ToolPortKind::Return,1.f,.15f+.2f*float(i),names[i],sizeof(VideoSignal)};
        return {ToolPortKind::Return,1.f,.95f,"still preview",sizeof(std::uint64_t)+2*sizeof(double)};
    }

    void execute_stack(ToolStackContext& context) override {
        context.succeeded = false;
        if (!context.stack.raw) return;
        nodus::tensors::AbstractTensorHandle input{};
        if (!raw_stack_pop_abstract_tensor(*context.stack.raw,input)) return;
        NodusTensorDesc desc{};
        if (nodus_tensor_describe(input.id,&desc) != NODUS_OK) { nodus_tensor_destroy(input.id); return; }
        if (desc.dtype == NODUS_DTYPE_U8) {
            const bool done = still(context,input.id,desc);
            nodus_tensor_destroy(input.id);
            context.succeeded = done;
            return;
        }
        context.succeeded = ticket(context,input.id,desc);
        nodus_tensor_destroy(input.id);
    }

private:
    std::string open() {
        std::string error;
        if (!raster_.ready() && !raster_.open(s_.geometry,error)) return error.empty() ? "no context" : error;
        return raster_.current() ? std::string{} : std::string("The Phong raster context is not current");
    }

    // ---- a work ticket: the draw the Phong board ordered, its inputs read from the library.
    bool ticket(ToolStackContext& context, std::uint64_t handle, const NodusTensorDesc& desc) {
        std::array<std::uint64_t,4> t{};
        if (desc.dtype != NODUS_DTYPE_U64 || desc.rank != 1 || desc.shape[0] != 4 ||
            nodus_tensor_read(handle,0,t.data(),sizeof(t)) != sizeof(t)) return false;
        const auto started = std::chrono::steady_clock::now();
        std::uint64_t status = 0;
        try {
            if (!g_library || t[0] != s_.phong.addresses.card) throw std::runtime_error("The Phong raster has no library for this card");
            const auto fail = open();
            if (!fail.empty()) throw std::runtime_error(fail);
            const auto& a = s_.phong.addresses;
            if (t[1] == a.frame) frame(context,t);
            else if (t[1] == a.slime) slime(context,t);
            else throw std::runtime_error("The Phong raster row does not draw this order (inventory images are not ported)");
        } catch (const std::exception& e) {
            std::fprintf(stderr,"[phong_raster] %s\n",e.what());
            status = nodus::gpu::TensorStateLibraryTool::kTerminalWorkFailure;
        }
        const auto elapsed = std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now()-started).count());
        const std::uint64_t device = s_.phong.addresses.devices.empty() ? 0ull : s_.phong.addresses.devices.front().first;
        const std::array<std::uint64_t,9> receipt{status,device,t[2],elapsed,t[3],t[1],0,elapsed,status ? 0ull : 1ull};
        const std::uint64_t shape[1]{9};
        const auto out = nodus_tensor_create(NODUS_DTYPE_U64,1,shape);
        if (!out || nodus_tensor_write(out,0,receipt.data(),sizeof(receipt)) != sizeof(receipt) ||
            !raw_stack_push_abstract_tensor(*context.stack.raw,{out})) {
            if (out) nodus_tensor_destroy(out);
            return false;
        }
        return true;
    }
    void publish_frame(ToolStackContext& context, int feed, const Target& target) {
        const VideoSignal signal{++sequence_,target.color,unsigned(target.width),unsigned(target.height),unsigned(feed)};
        const auto* port = context.row_ports;
        if (port && port->can_publish && port->publish && port->can_publish(port->host,feed,1))
            port->publish(port->host,feed,&signal,sizeof(signal));
    }
    void frame(ToolStackContext& context, const std::array<std::uint64_t,4>& t) {
        const auto& a = s_.phong.addresses;
        std::array<double,4> request{};
        {
            const auto loan = g_library->borrow_cpu(t[0],a.frame,false);
            if (!loan || loan.bytes() != sizeof(request)) throw std::runtime_error("Invalid Phong work context");
            std::memcpy(request.data(),loan.data(),sizeof(request));
        }
        const int width = int(request[0]), height = int(request[1]);
        if (width < 1 || height < 1 || width > 8192 || height > 8192) throw std::runtime_error("Invalid Phong frame size");
        // One draw for each camera feed whose view the board put in the library; the three view slots are feeds 0..2.
        for (int feed = 0; feed < 3; ++feed) {
            const auto loan = g_library->borrow_cpu(t[0],a.view+std::uint64_t(feed),false);
            if (!loan || loan.bytes() < sizeof(double)*2) continue;
            const auto* words = static_cast<const double*>(loan.data());
            const auto count = std::size_t(words[0]);
            if (count == 0 || (count+1)*sizeof(double) > loan.bytes()) continue;
            const std::span<const double> packet(words+1,count);
            if (!phong_view_valid(packet)) continue;
            PhongRasterView view;
            std::copy_n(packet.begin()+phong_view_eye,3,view.eye);
            std::copy_n(packet.begin()+phong_view_direction,3,view.direction);
            view.fov = packet[phong_view_fov];
            view.exposure = std::pow(2.,request[3]);
            auto& target = raster_.feed_target(feed,sequence_+1);
            raster_.draw_scene(target,width,height,GL_RGBA16F,view);
            publish_frame(context,feed,target);
        }
    }
    void slime(ToolStackContext& context, const std::array<std::uint64_t,4>& t) {
        const auto loan = g_library->borrow_cpu(t[0],s_.phong.addresses.slime,false);
        if (!loan || loan.bytes() != sizeof(SlimeGeometry)) throw std::runtime_error("Invalid Phong slime frame");
        auto geometry = std::make_unique<SlimeGeometry>();
        std::memcpy(geometry.get(),loan.data(),sizeof(SlimeGeometry));
        if (!geometry->revision) return;
        if (!geometry->cloud.count) throw std::runtime_error("The slime's tube and drop meshes are not ported (cloud pass only)");
        auto& target = raster_.feed_target(3,sequence_+1);
        raster_.draw_cloud(target,*geometry);
        publish_frame(context,3,target);
    }

    // ---- an HDR still order: width, height, exposure as "key value" lines.
    bool still(ToolStackContext& context, std::uint64_t handle, const NodusTensorDesc& desc) {
        if (desc.rank != 1 || desc.shape[0] == 0 || desc.shape[0] > 4096) return false;
        std::string text(std::size_t(desc.shape[0]),'\0');
        if (nodus_tensor_read(handle,0,text.data(),text.size()) != std::int64_t(text.size())) return false;
        int width = int(s_.still_width), height = int(s_.still_height);
        double exposure = 0.;
        std::istringstream lines(text);
        for (std::string key; lines >> key;) {
            if (key == "width") lines >> width;
            else if (key == "height") lines >> height;
            else if (key == "exposure") lines >> exposure;
            else lines.ignore(1<<12,'\n');
        }
        if (width < 1 || height < 1 || width > 8192 || height > 8192) return false;
        try {
            const auto fail = open();
            if (!fail.empty()) throw std::runtime_error(fail);
            PhongRasterView view;
            view.exposure = std::pow(2.,exposure);
            // The scene-linear preview the HDR board normalizes: F32 [360,640,3].
            raster_.draw_scene(raster_.still_target(),640,360,GL_RGBA32F,view);
            const auto preview = raster_.read(raster_.still_target());
            std::vector<float> rgb(std::size_t(640)*360*3);
            double peak = 0.;
            for (std::size_t i = 0; i < std::size_t(640)*360; ++i) for (std::size_t c = 0; c < 3; ++c) {
                rgb[i*3+c] = preview[i*4+c];
                peak = std::max(peak,double(preview[i*4+c]));
            }
            const std::uint64_t shape[3]{360,640,3};
            const auto image = nodus_tensor_create(NODUS_DTYPE_F32,3,shape);
            if (!image || nodus_tensor_write(image,0,rgb.data(),rgb.size()*sizeof(float)) != std::int64_t(rgb.size()*sizeof(float)))
                throw std::runtime_error("Cannot make the still preview");
            const HdrStillPreviewWire sent{image,peak,exposure};
            const auto* port = context.row_ports;
            if (!port || !port->publish || !port->publish(port->host,4,&sent,sizeof(sent))) nodus_tensor_destroy(image);
            // The still itself, at the order's resolution.
            raster_.draw_scene(raster_.still_target(),width,height,GL_RGBA32F,view);
            const auto bytes = bmp_of(raster_.read(raster_.still_target()),width,height);
            const auto file = make_u8(bytes);
            if (!file) return false;
            if (!raw_stack_push_abstract_tensor(*context.stack.raw,{file})) { nodus_tensor_destroy(file); return false; }
            return true;
        } catch (const std::exception& e) {
            std::fprintf(stderr,"[phong_raster] still: %s\n",e.what());
            return false;
        }
    }

    struct HdrStillPreviewWire { std::uint64_t image; double peak, exposure; };   // hdr_board.h's HdrStillPreview
    PhongRasterSettings s_;
    Raster raster_;
    std::uint64_t sequence_{};
};

} // namespace

void bind_phong_raster_library(nodus::gpu::TensorStateLibraryTool* library) { g_library = library; }

std::vector<float> phong_raster_draw_one(const PhongRasterSettings& settings, int width, int height, const PhongRasterView& view,
                                         std::string* error) {
    Raster raster;
    std::string why;
    if (!raster.open(settings.geometry,why)) {
        if (error) *error = why;
        return {};
    }
    try {
        raster.draw_scene(raster.still_target(),width,height,GL_RGBA32F,view);
        return raster.read(raster.still_target());
    } catch (const std::exception& e) {
        if (error) *error = e.what();
        return {};
    }
}

ITool* make_phong_raster() { return new PhongRasterRowImpl; }
} // namespace studio::machines
