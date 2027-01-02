// The Phong raster row (phong_raster.h): the PHONG_GL draw, as Nodus code. Machine code like the Phong board's chips.
// Drawing code that used to run on the shell's OpenGL worker threads lives here; the shell keeps no part of it.
#include "confine_claim.h"
#include "house/video_profile.h"
#include "nodus_video_frame_key.h"
#include "phong_raster.h"
#include "photo_order.h"
#include "terminal.h"
#include "pather_signals.h"
#if defined(STUDIO_ARCHIVE_PHONG_BOUND)
#include "archive_phong_renderer.h"
#include "archive_render_input.h"
#include "render_package_archive.h"
#endif
#include "panorama_projection.h"
#include "hdr_board.h"
#include "display_curve.h"
#include "vcr_capture.h"
#include "stb_easy_font.h"
#include "phong_view_packet.h"
#include "studio_view_geometry.h"
#include "pose_change.h"
#include "data_dish.h"
#include "archive_gl_geometry_views.h"
#include "archived_render_exposure.h"
#include "house/light_board.h"
#include "house/heavens_ephemeris.h"
#include "house/heavens_atmosphere.h"
#include "house/heavens_clouds.h"
#include "row_settings.h"
#include "tool_api.h"
#include "opengl_device_identity.h"
#include "opengl_context_owner.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <set>
#include <fstream>
#include <map>
#include <numbers>
#include <random>
#include <iomanip>
#include <string_view>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <deque>
#include <span>
#include <sstream>
#include <tuple>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace studio::machines {
namespace {

// ---- OpenGL 4.3 core, loaded from this row's own context ---------------------------------------------------------
using GLenum = unsigned; using GLuint = unsigned; using GLint = int; using GLsizei = int; using GLboolean = unsigned char;
using GLfloat = float; using GLbitfield = unsigned; using GLsizeiptr = std::ptrdiff_t; using GLintptr = std::ptrdiff_t; using GLchar = char;
enum : unsigned {
    GL_ARRAY_BUFFER = 0x8892, GL_STATIC_DRAW = 0x88E4, GL_RG16 = 0x822C, GL_STREAM_DRAW = 0x88E0, GL_FLOAT = 0x1406, GL_TRIANGLES = 4, GL_POINTS = 0,
    GL_VERTEX_SHADER = 0x8B31, GL_FRAGMENT_SHADER = 0x8B30, GL_COMPILE_STATUS = 0x8B81, GL_LINK_STATUS = 0x8B82,
    GL_FRAMEBUFFER = 0x8D40, GL_COLOR_ATTACHMENT0 = 0x8CE0, GL_DEPTH_ATTACHMENT = 0x8D00,
    GL_FRAMEBUFFER_COMPLETE = 0x8CD5, GL_TEXTURE_2D = 0x0DE1, GL_RGBA = 0x1908, GL_RGBA16F = 0x881A, GL_RGBA32F = 0x8814,
    GL_DEPTH_COMPONENT24 = 0x81A6, GL_DEPTH_COMPONENT = 0x1902, GL_UNSIGNED_INT = 0x1405, GL_TEXTURE_MIN_FILTER = 0x2801,
    GL_TEXTURE_MAG_FILTER = 0x2800, GL_NEAREST = 0x2600, GL_LINEAR = 0x2601, GL_DEPTH_TEST = 0x0B71,
    GL_COLOR_BUFFER_BIT = 0x4000, GL_DEPTH_BUFFER_BIT = 0x100, GL_NO_ERROR = 0, GL_TRUE = 1, GL_BLEND = 0x0BE2, GL_ONE = 1,
    GL_PROGRAM_POINT_SIZE = 0x8642, GL_LESS = 0x0201,
    GL_TEXTURE0 = 0x84C0, GL_TEXTURE_2D_ARRAY = 0x8C1A, GL_TEXTURE_BUFFER = 0x8C2A, GL_TEXTURE_3D = 0x806F, GL_R32F = 0x822E,
    GL_RED = 0x1903, GL_RG = 0x8227, GL_RG32F = 0x8230, GL_RGBA8 = 0x8058, GL_INT = 0x1404, GL_DRAW_INDIRECT_BUFFER = 0x8F3F, GL_DYNAMIC_DRAW = 0x88E8,
    GL_CLAMP_TO_EDGE = 0x812F, GL_TEXTURE_WRAP_S = 0x2802, GL_TEXTURE_WRAP_T = 0x2803, GL_UNSIGNED_BYTE = 0x1401, GL_NONE = 0,
    GL_POLYGON_OFFSET_FILL = 0x8037, GL_ONE_MINUS_SRC_ALPHA = 0x0303, GL_READ_FRAMEBUFFER = 0x8CA8, GL_DRAW_FRAMEBUFFER = 0x8CA9,
    GL_RENDERBUFFER = 0x8D41, GL_NUM_SAMPLE_COUNTS = 0x9380, GL_SAMPLES = 0x80A9, GL_CULL_FACE = 0x0B44, GL_FALSE = 0,
    GL_VIEWPORT = 0x0BA2, GL_SRGB8_ALPHA8 = 0x8C43, GL_RGB32F = 0x8815, GL_RGB = 0x1907, GL_REPEAT = 0x2901,
    GL_COLOR_ATTACHMENT1 = 0x8CE1, GL_TRIANGLE_STRIP = 5, GL_TEXTURE_WRAP_R = 0x8072, GL_LEQUAL = 0x0203,
    GL_TEXTURE_COMPARE_MODE = 0x884C, GL_TEXTURE_COMPARE_FUNC = 0x884D, GL_COMPARE_REF_TO_TEXTURE = 0x884E,
    GL_MAX_SAMPLES = 0x8D57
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
    X(void,GenQueries,(GLsizei,GLuint*)) X(void,DeleteQueries,(GLsizei,const GLuint*)) \
    X(void,QueryCounter,(GLuint,GLenum)) X(void,GetQueryObjectui64v,(GLuint,GLenum,std::uint64_t*)) \
    X(void,Finish,()) X(GLenum,GetError,()) \
    X(void,VertexAttribIPointer,(GLuint,GLint,GLenum,GLsizei,const void*)) X(void,VertexAttribDivisor,(GLuint,GLuint)) \
    X(void,VertexAttribI4i,(GLuint,GLint,GLint,GLint,GLint)) X(void,ActiveTexture,(GLenum)) \
    X(void,TexImage3D,(GLenum,GLint,GLint,GLsizei,GLsizei,GLsizei,GLint,GLenum,GLenum,const void*)) \
    X(void,TexBuffer,(GLenum,GLenum,GLuint)) X(void,Uniform1i,(GLint,GLint)) X(void,Uniform2f,(GLint,GLfloat,GLfloat)) \
    X(void,UniformMatrix3fv,(GLint,GLsizei,GLboolean,const GLfloat*)) \
    X(void,FramebufferTextureLayer,(GLenum,GLenum,GLuint,GLint,GLint)) \
    X(void,MultiDrawArraysIndirect,(GLenum,const void*,GLsizei,GLsizei)) \
    X(void,GenRenderbuffers,(GLsizei,GLuint*)) X(void,BindRenderbuffer,(GLenum,GLuint)) \
    X(void,DeleteRenderbuffers,(GLsizei,const GLuint*)) X(void,FramebufferRenderbuffer,(GLenum,GLenum,GLenum,GLuint)) \
    X(void,RenderbufferStorageMultisample,(GLenum,GLsizei,GLenum,GLsizei,GLsizei)) \
    X(void,BlitFramebuffer,(GLint,GLint,GLint,GLint,GLint,GLint,GLint,GLint,GLbitfield,GLenum)) \
    X(void,GetInternalformativ,(GLenum,GLenum,GLenum,GLsizei,GLint*)) X(void,DrawBuffer,(GLenum)) X(void,ReadBuffer,(GLenum)) \
    X(void,PolygonOffset,(GLfloat,GLfloat)) X(void,GetIntegerv,(GLenum,GLint*)) \
    X(void,BufferSubData,(GLenum,GLintptr,GLsizeiptr,const void*)) X(void,TexSubImage2D,(GLenum,GLint,GLint,GLint,GLsizei,GLsizei,GLenum,GLenum,const void*)) \
    X(void,Uniform4f,(GLint,GLfloat,GLfloat,GLfloat,GLfloat))

// An OpenGL entry point of the current context.
void* proc(const char* name) { return nodus::gpu::gl_context::procedure(name,nullptr); }

struct Gl {
#define PR_DECLARE(R,N,A) R (*N) A = nullptr;
    PR_GL_FUNCTIONS(PR_DECLARE)
#undef PR_DECLARE
    void (*TexBufferRange)(GLenum,GLenum,GLuint,GLintptr,GLsizeiptr)=nullptr;
    // What only the live shaders call. A context without them draws Marble Studio Phong alone.
    void (*DrawBuffers)(GLsizei,const GLenum*)=nullptr;
    void (*GenSamplers)(GLsizei,GLuint*)=nullptr;
    void (*DeleteSamplers)(GLsizei,const GLuint*)=nullptr;
    void (*SamplerParameteri)(GLuint,GLenum,GLint)=nullptr;
    void (*BindSampler)(GLuint,GLuint)=nullptr;
    bool live() const { return DrawBuffers && GenSamplers && DeleteSamplers && SamplerParameteri && BindSampler; }
    bool load() {
        bool ok = true;
#define PR_LOAD(R,N,A) N = reinterpret_cast<R(*)A>(proc("gl" #N)); ok = ok && N;
        PR_GL_FUNCTIONS(PR_LOAD)
#undef PR_LOAD
        TexBufferRange=reinterpret_cast<decltype(TexBufferRange)>(proc("glTexBufferRange"));
        DrawBuffers=reinterpret_cast<decltype(DrawBuffers)>(proc("glDrawBuffers"));
        GenSamplers=reinterpret_cast<decltype(GenSamplers)>(proc("glGenSamplers"));
        DeleteSamplers=reinterpret_cast<decltype(DeleteSamplers)>(proc("glDeleteSamplers"));
        SamplerParameteri=reinterpret_cast<decltype(SamplerParameteri)>(proc("glSamplerParameteri"));
        BindSampler=reinterpret_cast<decltype(BindSampler)>(proc("glBindSampler"));
        return ok;
    }
};

// ---- small matrices (column order, as the scene's Mat) ---------------------------------------------------------------
using M4 = std::array<float,16>;
using V3 = std::array<double,3>;
M4 multiply(const M4& a, const M4& b) {
    return studio::machines::pose_product(a,b);
}
V3 unit(V3 v) {
    const double n = std::sqrt(v[0]*v[0]+v[1]*v[1]+v[2]*v[2]);
    return n > 1e-12 ? V3{v[0]/n,v[1]/n,v[2]/n} : V3{0.,0.,-1.};
}
M4 look(const double eye[3], const double dir[3]) {
    return studio::machines::studio_view_look(eye,dir);
}
M4 perspective(double aspect, double fov_degrees, double near_plane = .05, double far_plane = 200.) {
    return studio::machines::studio_view_perspective(aspect,fov_degrees,near_plane,far_plane);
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
// A panel's picture over the part that shows it (panel_surface): the picture's place is the part's as it was built, seen along
// the panel's normal, so a mesh that bends and a wall that moves carry it with them.
constexpr const char* panel_surface_vertex = R"(#version 430 core
layout(location=0) in vec3 position;
layout(location=1) in vec3 normal;
uniform mat4 uViewProj;
uniform mat4 uPlaced;
uniform mat4 uPose;
uniform vec3 uCenter;
uniform vec3 uRight;
uniform vec3 uUp;
uniform samplerBuffer uLines;
uniform int uLineFirst;     // of the part's corners, or -1: it has no lines of its own
out vec2 vPicture;
out float vFacing;
void main() {
    vec4 built = uPlaced*vec4(position,1.0);
    vec3 from = built.xyz-uCenter;
    vPicture = vec2(dot(from,uRight)+.5,.5-dot(from,uUp));
    vFacing = dot(normalize(mat3(uPlaced)*normal),normalize(cross(uRight,uUp)));
    if (uLineFirst >= 0) { vPicture = texelFetch(uLines,gl_VertexID-uLineFirst).xy; vFacing = 1.0; }
    gl_Position = uViewProj*(uPose*built);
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

void release_target(Gl& gl, Target& t) {
    if (t.fbo) gl.DeleteFramebuffers(1,&t.fbo);
    if (t.color) gl.DeleteTextures(1,&t.color);
    if (t.depth) gl.DeleteTextures(1,&t.depth);
    t = {};
}
void ensure_target(Gl& gl, Target& t, int width, int height, GLenum format) {
    if (t.fbo && t.width == width && t.height == height && t.format == format) return;
    release_target(gl,t);
    gl.GenTextures(1,&t.color);
    gl.BindTexture(GL_TEXTURE_2D,t.color);
    gl.TexImage2D(GL_TEXTURE_2D,0,GLint(format),width,height,0,GL_RGBA,GL_FLOAT,nullptr);
    gl.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    gl.GenTextures(1,&t.depth);
    gl.BindTexture(GL_TEXTURE_2D,t.depth);
    gl.TexImage2D(GL_TEXTURE_2D,0,GLint(GL_DEPTH_COMPONENT24),width,height,0,GL_DEPTH_COMPONENT,GL_UNSIGNED_INT,nullptr);
    gl.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    gl.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    gl.GenFramebuffers(1,&t.fbo);
    gl.BindFramebuffer(GL_FRAMEBUFFER,t.fbo);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,t.color,0);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_TEXTURE_2D,t.depth,0);
    t.width = width;
    t.height = height;
    t.format = format;
    if (gl.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        release_target(gl,t);
        throw std::runtime_error("The Phong raster framebuffer is incomplete");
    }
}

// ---- the Studio draw: the old Renderer's scene, shadows and materials, on this row's context ---------------------------
GLuint compile_shader(Gl& gl, GLenum kind, const char* text) {
    const auto shader = gl.CreateShader(kind);
    gl.ShaderSource(shader,1,&text,nullptr);
    gl.CompileShader(shader);
    GLint ok{};
    gl.GetShaderiv(shader,GL_COMPILE_STATUS,&ok);
    if (!ok) {
        char log[4096]{};
        gl.GetShaderInfoLog(shader,sizeof(log)-1,nullptr,log);
        throw std::runtime_error(std::string("Phong raster shader: ")+log);
    }
    return shader;
}
GLuint link_program(Gl& gl, const char* vertex, const char* fragment) {
    const auto v = compile_shader(gl,GL_VERTEX_SHADER,vertex), f = compile_shader(gl,GL_FRAGMENT_SHADER,fragment);
    const auto id = gl.CreateProgram();
    gl.AttachShader(id,v);
    gl.AttachShader(id,f);
    gl.LinkProgram(id);
    gl.DeleteShader(v);
    gl.DeleteShader(f);
    GLint ok{};
    gl.GetProgramiv(id,GL_LINK_STATUS,&ok);
    if (!ok) {
        char log[4096]{};
        gl.GetProgramInfoLog(id,sizeof(log)-1,nullptr,log);
        throw std::runtime_error(std::string("Phong raster program: ")+log);
    }
    return id;
}

V3 cross_of(const V3& a, const V3& b) { return V3{a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]}; }
// A view's right axis. Looking along its own up (a camera straight down on a table), it is +X made square to the view,
// or +Z where the view runs along X.
V3 view_right(const V3& forward, const V3& up) {
    if (std::abs(forward[0]*up[0]+forward[1]*up[1]+forward[2]*up[2]) <= .9999) return unit(cross_of(forward,up));
    const V3 across = std::abs(forward[0]) < .9 ? V3{1.,0.,0.} : V3{0.,0.,1.};
    const double along = across[0]*forward[0]+across[1]*forward[1]+across[2]*forward[2];
    return unit(V3{across[0]-along*forward[0],across[1]-along*forward[1],across[2]-along*forward[2]});
}
// The Studio's matrices, as the old view built them (eye_view, camera_projection, orthographic_light).
M4 eye_view(const V3& eye, const V3& forward, const V3& up = {0.,1.,0.}) {
    const V3 z{-forward[0],-forward[1],-forward[2]};
    const V3 x = view_right(forward,up), y = cross_of(z,x);
    M4 view{};
    view[0] = view[5] = view[10] = view[15] = 1.f;
    for (int row = 0; row < 3; ++row) {
        const V3& axis = row == 0 ? x : row == 1 ? y : z;
        for (int col = 0; col < 3; ++col) view[std::size_t(4*col+row)] = float(axis[std::size_t(col)]);
        view[std::size_t(12+row)] = float(-(axis[0]*eye[0]+axis[1]*eye[1]+axis[2]*eye[2]));
    }
    return view;
}
M4 camera_projection(double aspect, double fov, double near_plane = .055, double far_plane = 175.) {
    const double scale = 1./std::tan(fov*std::numbers::pi/360.);
    return {float(scale/aspect),0,0,0, 0,float(scale),0,0,
            0,0,float((far_plane+near_plane)/(near_plane-far_plane)),-1,
            0,0,float(2.*far_plane*near_plane/(near_plane-far_plane)),0};
}
// The orthographic view over the whole property along the light's travel (the sun's shadow map).
M4 orthographic_light(const V3& low, const V3& high, const V3& travel) {
    const V3 z{-travel[0],-travel[1],-travel[2]};
    const V3 x = unit(cross_of(std::abs(z[1]) > .98 ? V3{0.,0.,1.} : V3{0.,1.,0.},z)), y = cross_of(z,x);
    M4 result{};
    result[0] = result[5] = result[10] = result[15] = 1.f;
    for (int row = 0; row < 3; ++row) {
        const V3& axis = row == 0 ? x : row == 1 ? y : z;
        double lo = -.08, hi = .08;
        for (std::size_t i = 0; i < 3; ++i) {
            lo += axis[i]*(axis[i] < 0 ? high[i] : low[i]);
            hi += axis[i]*(axis[i] < 0 ? low[i] : high[i]);
        }
        const double sign = row == 2 ? -1. : 1.;
        for (std::size_t i = 0; i < 3; ++i) result[4*i+std::size_t(row)] = float(sign*2.*axis[i]/(hi-lo));
        result[std::size_t(12+row)] = float(-sign*(hi+lo)/(hi-lo));
    }
    return result;
}
V3 point_of(const M4& m, const V3& p) {
    return {m[0]*p[0]+m[4]*p[1]+m[8]*p[2]+m[12],m[1]*p[0]+m[5]*p[1]+m[9]*p[2]+m[13],m[2]*p[0]+m[6]*p[1]+m[10]*p[2]+m[14]};
}
V3 direction_of(const M4& m, const V3& d) {
    return {m[0]*d[0]+m[4]*d[1]+m[8]*d[2],m[1]*d[0]+m[5]*d[1]+m[9]*d[2],m[2]*d[0]+m[6]*d[1]+m[10]*d[2]};
}

// GL_DRAW_INDIRECT_BUFFER record layout, and the per-instance record (the old Draw and Instance).
struct Draw { GLuint count, instances, first, instance; };
struct Instance { M4 transform; GLint material, pose, phong_segment, light_surface; float emitter_gain{1.f}; };
static_assert(sizeof(Draw) == 4*sizeof(GLuint));
constexpr int fixed_shadow_size = 2048, mesh_shadow_size = 128, studio_light_slots = 100, live_shadow_unit = 18,
              light_profile_unit = 25, lab_tv_unit = 26, sky_unit = 27, sky_shadow_unit = 28, sky_shadow_size = 1024,
              cloud_unit = 29;
// The live shaders' texture units, and the lamp block's cells (x, y, z over the walking bounds).
constexpr int live_surfaces_unit = 30, live_lamp_light_unit = 31, live_lamp_aim_unit = 32, live_lamp_table_unit = 33,
              live_sun_compare_unit = 34, live_sky_compare_unit = 35, live_paint_unit = 36, live_cells_unit = 37,
              live_depth_unit = 38, live_picture_unit = 39, live_overlay_unit = 40, live_wall_unit = 41,
              live_lamp_shadow_unit = 42, live_lines_unit = 43;
// The lamp block's shadows (the SHADOWS switch on FULL): the strongest lamps have shadow pictures, strongest first,
// until the lamps left without carry under this share of the house's lamp power, and never more than the limit.
// A few of the pictures are drawn a frame once the casters have stood still.
constexpr double live_lamp_shadow_rest = .02;
constexpr std::size_t live_lamp_shadow_limit = 64;
constexpr int live_lamp_shadow_faces_a_frame = 3;
constexpr int live_box_cells[3]{128,40,128};
constexpr double point_near = .02;
// The Camera board's orders this row makes (camera_rack.h's camera_order::shadow and ::light).
constexpr double camera_order_shadow = 13., camera_order_light = 14.;
constexpr const char* shadow_fragment = "#version 430 core\nvoid main() {}";
constexpr M4 identity_matrix{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
constexpr int phong_sample_counts[]{0,2,4,8};   // the panel's AA positions

// A light as the property declares it (the old Light): the sun first, the wall projector's lamp, then the emissive lamps.
struct StudioLight {
    V3 position{}, color{}, axis{};
    double intensity{};
    double cone[2]{};
    std::string profile, group;
    double intensity_gain{1.}, priority{}, falloff{2.};
    int pose{};                          // the posed part the lamp is on (0: fixed)
    V3 built_position{}, built_axis{};   // as built; a posed lamp's position and axis are its pose's of these
};
struct StudioPlacement {
    unsigned first{}, count{}, detail_first{}, detail_count{};
    std::size_t source{};
    int material{}, pose{}, phong_segment{-1}, light_surface{};
    bool opaque{};
    V3 center{};
    M4 transform{identity_matrix};
    std::string emitter_profile, emitter_group;
    // What lies over this part (panel_surface): the panel_screen whose picture it is, the region of that picture (left, top,
    // width, height, of 1), and the face it lies on as it was built: its middle, and its right and up a whole picture long.
    int panel{-1}, lines{-1};      // lines: or, of StudioScene::lines, where in the picture each of its corners is (panel_paint)
    std::array<float,4> panel_region{0.f,0.f,1.f,1.f};
    V3 panel_center{}, panel_right{}, panel_up{};
};
// A screen the house declares: its centre, its right and up and its normal, in the house frame, and its picture's size.
struct ScreenSurface { V3 center{}, right{}, up{}, normal{}; int width{}, height{}; };
struct MonitorScreen : ScreenSurface { int material{}; std::optional<ScreenSurface> roster; };
struct MaterialScreen : ScreenSurface { int material{}; };
struct WallProjector { V3 lens{}, target{}; double half[2]{}; int width{}, height{}; };
// A curtain's pose track: the placement's vertex range, and the product file of its frames (read from the package).
struct CurtainTrack { unsigned first{}, capacity{}; int open_frame{}, close_frame{}, sample{}; std::vector<float> frames; };

// What the property text declares that the draw takes (the old Scene's lines of the same keys).
struct StudioScene {
    std::map<std::string,std::size_t> materials;
    std::vector<std::vector<std::uint16_t>> lines;     // panel_paint: a placement's corners in its picture
    std::size_t vertices{};
    std::vector<StudioPlacement> placements;
    V3 sun_direction{0.,-1.,0.};
    std::vector<StudioLight> lights;     // the sun, the wall projector's lamp, then the emissive lamps
    std::vector<StudioLight> grouped;    // the same with the declared groups consolidated (empty: none declared)
    std::vector<std::array<float,16>> poses;
    std::uint64_t light_revision{};         // counts the times pose_lights moved a lamp
    std::set<int> avatar_poses;             // all dynamic occupant bodies, including the Resident
    int local_avatar_pose{-1};             // the first-person viewer's own body
    V3 minimum{}, maximum{};             // the walking bounds: the sun's shadow map covers them
    double far_plane{175.};              // metres: nothing farther is drawn (far_plane)
    bool has_bounds{};
    int phong_led{-1};
    V3 light_center{};
    double light_radius{1.};
    std::optional<MonitorScreen> monitor;
    std::vector<ScreenSurface> panels;                       // the panel_screen lines, in order
    std::optional<MaterialScreen> light_profile, lab_tv, projection;   // projection: the Blueprint's wall display
    std::array<std::optional<ScreenSurface>,2> hdr_monitors;           // linear, hdr
    int hdr_monitor_material{-1};
    std::optional<WallProjector> wall;
    std::map<std::size_t,std::string> transfer_throws;                 // placement source -> its panel
    std::map<std::size_t,std::pair<std::string,int>> hal_indicators;    // placement source -> (key, material slot)
    std::vector<CurtainTrack> curtains;
};
V3 read_v3(std::istream& in) { V3 v{}; in >> v[0] >> v[1] >> v[2]; return v; }
void read_surface(std::istream& row, ScreenSurface& s) {
    row >> s.width >> s.height;
    s.center = read_v3(row); s.right = read_v3(row); s.up = read_v3(row); s.normal = read_v3(row);
}
StudioScene parse_scene(const std::string& text, const std::string& folder,bool load_pose_tracks=true) {
    StudioScene scene;
    std::istringstream file(text);
    std::string line;
    if (!std::getline(file,line) || line.substr(0,line.find_last_not_of("\r\n")+1) != "nodus.machine-studio-property.v1")
        throw std::runtime_error("Invalid Studio property text");
    std::vector<StudioLight> lamps, grouped_lamps;
    std::map<std::string,int> light_poses;   // light group -> pose
    StudioLight sun{};
    bool has_sun = false;
    while (std::getline(file,line)) {
        std::istringstream row(line);
        std::string key, name;
        if (!(row >> key)) continue;
        if (key == "sun") {
            scene.sun_direction = unit(read_v3(row));
            sun.color = read_v3(row);
            sun.intensity = 1.;
            sun.profile = sun.group = "Sun";
            has_sun = true;
        } else if (key == "emissive_light" || key == "grouped_emissive_light") {
            StudioLight light;
            light.position = read_v3(row);
            light.color = read_v3(row);
            row >> light.intensity;
            row >> std::ws;
            if (!row.eof()) row >> std::quoted(light.profile) >> std::quoted(light.group);
            (key == "emissive_light" ? lamps : grouped_lamps).push_back(light);
        } else if (key == "light_pose") {
            int pose{};
            if (!(row >> std::quoted(name) >> pose) || pose < 0) throw std::runtime_error("Invalid light pose");
            light_poses[name] = pose;
        } else if (key == "material") {
            std::size_t count{};
            row >> name >> count;
            scene.materials[name] = count;
        } else if (key == "resident") {
            int pose{};
            if(!(row>>pose) || pose<=0)throw std::runtime_error("Invalid Resident pose");
            scene.avatar_poses.insert(pose);
        } else if (key == "map_avatar_pose") {
            int slot{},pose{},local{};
            if(!(row>>slot>>pose>>local) || slot<0 || pose<=0 || (local!=0 && local!=1))
                throw std::runtime_error("Invalid avatar body pose");
            scene.avatar_poses.insert(pose);
            if(local) {
                if(scene.local_avatar_pose>=0)throw std::runtime_error("Several local avatar bodies");
                scene.local_avatar_pose=pose;
            }
        } else if (key == "vertices") row >> scene.vertices;
        else if (key == "instance") {
            StudioPlacement p;
            p.source = scene.placements.size();
            int opaque{};
            row >> p.first >> p.count >> p.material >> p.pose >> opaque;
            p.opaque = opaque != 0;
            p.center = read_v3(row);
            const auto translation = read_v3(row);
            for (int col = 0; col < 3; ++col) {
                const auto axis = read_v3(row);
                for (std::size_t i = 0; i < 3; ++i) p.transform[4*std::size_t(col)+i] = float(axis[i]);
            }
            if (row.rdbuf()->in_avail()) row >> p.phong_segment;
            if (row.rdbuf()->in_avail()) row >> p.light_surface;
            if (!row || p.phong_segment < -1 || p.phong_segment >= 240) throw std::runtime_error("Invalid Studio instance line");
            for (std::size_t i = 0; i < 3; ++i) p.transform[12+i] = float(translation[i]);
            scene.placements.push_back(p);
        } else if (key == "emitter_surface" && !scene.placements.empty()) {
            auto& p=scene.placements.back();
            row>>std::quoted(p.emitter_profile)>>std::quoted(p.emitter_group);
            if (!row) throw std::runtime_error("Invalid emissive surface source");
        } else if (key == "mesh_detail" && !scene.placements.empty()) {
            auto& p = scene.placements.back();
            row >> p.detail_first >> p.detail_count;
        } else if (key == "transfer_throw" && !scene.placements.empty()) {
            row >> std::quoted(scene.transfer_throws[scene.placements.back().source]);
        } else if (key == "hal_indicator" && !scene.placements.empty()) {
            auto& led = scene.hal_indicators[scene.placements.back().source];
            row >> std::quoted(led.first) >> led.second;
            if (!row || led.second < 0) throw std::runtime_error("Invalid HAL indicator");
        } else if (key == "far_plane") {
            if (!(row >> scene.far_plane) || !(scene.far_plane > 1.)) throw std::runtime_error("Invalid far plane");
        } else if (key == "minimum") { scene.minimum = read_v3(row); scene.has_bounds = true; }
        else if (key == "maximum") { scene.maximum = read_v3(row); scene.has_bounds = true; }
        else if (key == "phong_led") row >> scene.phong_led;
        else if (key == "light_mesh_center") {
            scene.light_center = read_v3(row);
            row >> scene.light_radius;
            if (!(scene.light_radius > 0.)) throw std::runtime_error("Invalid Light mesh radius");
        } else if (key == "lab_tv") {
            auto& panel = scene.lab_tv.emplace();
            row >> panel.material;
            read_surface(row,panel);
            if (!row || panel.material < 0 || panel.width < 1 || panel.height < 1) throw std::runtime_error("Invalid Lab TV screen");
        } else if (key == "hdr_monitor") {
            std::string layer;
            int material{};
            row >> layer >> material;
            const int index = layer == "linear" ? 0 : layer == "hdr" ? 1 : -1;
            if (index < 0 || scene.hdr_monitors[std::size_t(index)] ||
                (scene.hdr_monitor_material >= 0 && scene.hdr_monitor_material != material))
                throw std::runtime_error("Invalid exposure rack monitor");
            scene.hdr_monitor_material = material;
            read_surface(row,scene.hdr_monitors[std::size_t(index)].emplace());
        } else if (key == "blueprint_screen") {
            auto& panel = scene.projection.emplace();
            row >> panel.material;
            read_surface(row,panel);
        } else if (key == "wall_projector") {
            auto& wall = scene.wall.emplace();
            row >> wall.width >> wall.height;
            wall.lens = read_v3(row); wall.target = read_v3(row);
            row >> wall.half[0] >> wall.half[1];
            if (!row || wall.width < 1 || wall.height < 1 || wall.half[0] <= 0 || wall.half[1] <= 0 ||
                wall.target[2]-wall.lens[2] <= .15)
                throw std::runtime_error("Invalid ceiling projector installation");
        } else if (key == "monitor") {
            auto& panel = scene.monitor.emplace();
            row >> panel.material;
            read_surface(row,panel);
        } else if (key == "monitor_roster" && scene.monitor) read_surface(row,scene.monitor->roster.emplace());
        else if (key == "light_profile_display") {
            auto& panel = scene.light_profile.emplace();
            row >> panel.material;
            read_surface(row,panel);
        } else if (key == "panel_screen") {
            // "<glass>", its middle, right and up (unit vectors), half its width and height, its pixels.
            auto& panel = scene.panels.emplace_back();
            std::string glass;
            std::array<double,2> half{};
            row >> std::quoted(glass);
            for (auto* v : {&panel.center,&panel.right,&panel.up}) for (double& x : *v) row >> x;
            row >> half[0] >> half[1] >> panel.width >> panel.height;
            if (!row || !(half[0]>0.) || !(half[1]>0.) || panel.width<1 || panel.height<1)
                throw std::runtime_error("Invalid panel screen "+glass);
            panel.normal = cross_of(panel.right,panel.up);
            for (double& x : panel.right) x /= 2.*half[0];
            for (double& x : panel.up) x /= 2.*half[1];
        } else if (key == "panel_surface" && !scene.placements.empty()) {
            // The part before shows the panel_screen of this number (from 0) over itself, bent and moved as it is: the region of
            // the picture, then the face's middle, right and up (unit vectors) and half its width and height.
            auto& p = scene.placements.back();
            std::array<double,2> half{};
            row >> p.panel;
            for (float& v : p.panel_region) row >> v;
            for (auto* v : {&p.panel_center,&p.panel_right,&p.panel_up}) for (double& x : *v) row >> x;
            row >> half[0] >> half[1];
            if (!row || p.panel < 0 || !(half[0]>0.) || !(half[1]>0.)) throw std::runtime_error("Invalid panel surface");
            for (double& x : p.panel_right) x /= 2.*half[0];
            for (double& x : p.panel_up) x /= 2.*half[1];
        } else if (key == "panel_paint" && !scene.placements.empty()) {
            // The part before shows the panel_screen of this number over itself, each corner of it a place in the picture of its
            // own: the package's file has two numbers a corner, across and down, 65535 the whole way.
            auto& p = scene.placements.back();
            std::string product;
            row >> p.panel >> std::quoted(product);
            const auto file = std::filesystem::path(product);
            if (!row || p.panel < 0 || file != file.filename() || !p.count) throw std::runtime_error("Invalid panel paint");
            auto& corners = scene.lines.emplace_back(std::size_t(p.count)*2);
            std::ifstream input(std::filesystem::path(folder)/file,std::ios::binary | std::ios::ate);
            if (!input || std::size_t(input.tellg()) != corners.size()*sizeof(std::uint16_t)) throw std::runtime_error("Incomplete panel paint "+product);
            input.seekg(0);
            input.read(reinterpret_cast<char*>(corners.data()),std::streamsize(corners.size()*sizeof(std::uint16_t)));
            if (!input) throw std::runtime_error("Cannot read panel paint "+product);
            p.lines = int(scene.lines.size())-1;
        } else if (key == "curtain" && !scene.placements.empty()) {
            const auto& placement = scene.placements.back();
            auto& track = scene.curtains.emplace_back();
            std::string product;
            double fps{}, pull{};
            row >> std::quoted(product) >> fps >> track.open_frame >> track.close_frame >> track.sample >> pull;
            const auto file = std::filesystem::path(product);
            if (!row || file != file.filename() || !placement.count || track.open_frame <= 0 || track.close_frame <= track.open_frame)
                throw std::runtime_error("Invalid curtain pose track");
            track.first = placement.first;
            track.capacity = placement.count;
            if(load_pose_tracks) {
                std::ifstream input(std::filesystem::path(folder)/file,std::ios::binary | std::ios::ate);
                const auto count = (std::size_t(track.close_frame)+1)*track.capacity*6;
                if (!input || std::size_t(input.tellg()) != count*sizeof(float)) throw std::runtime_error("Incomplete curtain pose product");
                track.frames.resize(count);
                input.seekg(0);
                input.read(reinterpret_cast<char*>(track.frames.data()),std::streamsize(count*sizeof(float)));
                if (!input) throw std::runtime_error("Cannot read curtain pose product");
            }
        }
    }
    if (!has_sun) throw std::runtime_error("The Studio property has no sun");
    int poses = 1;
    for (const auto& p : scene.placements) {
        if (p.first+std::size_t(p.count) > scene.vertices || p.detail_first+std::size_t(p.detail_count) > scene.vertices || p.pose < 0)
            throw std::runtime_error("Invalid Studio instance range");
        poses = std::max(poses,p.pose+1);
    }
    scene.poses.assign(std::size_t(poses),std::array<float,16>{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1});
    for(int pose:scene.avatar_poses) {
        if(pose>=poses)throw std::runtime_error("Avatar body has no mesh pose");
        scene.poses[std::size_t(pose)]=pose_hidden();
    }
    for (auto* list : {&lamps,&grouped_lamps}) for (auto& light : *list) {
        const auto found = light_poses.find(light.group);
        if (found == light_poses.end() || !found->second) continue;
        if (found->second >= poses) throw std::runtime_error("Light pose has no mesh pose");
        light.pose = found->second;
        light.built_position = light.position;
        light.built_axis = light.axis;
    }
    scene.lights.push_back(sun);
    if (scene.wall) {
        StudioLight projector;
        projector.position = scene.wall->lens;
        projector.color = {1.,1.,1.};
        projector.intensity = 18.;
        projector.profile = projector.group = "Blueprint projector";
        scene.lights.push_back(projector);
    }
    if (!grouped_lamps.empty()) {
        scene.grouped = scene.lights;
        scene.grouped.insert(scene.grouped.end(),grouped_lamps.begin(),grouped_lamps.end());
    }
    scene.lights.insert(scene.lights.end(),lamps.begin(),lamps.end());
    return scene;
}
// Carries each posed lamp with its part: its position and axis are its pose's of the as-built ones (never of the last
// posed ones), in both lists, so every reader takes them as they stand. True when a lamp moved.
bool pose_lights(StudioScene& scene, std::span<const std::array<float,16>> poses) {
    bool moved = false;
    for (auto* list : {&scene.lights,&scene.grouped}) for (auto& light : *list) {
        if (!light.pose || std::size_t(light.pose) >= poses.size()) continue;
        const auto& m = poses[std::size_t(light.pose)];
        const auto position = point_of(m,light.built_position), axis = direction_of(m,light.built_axis);
        if (position == light.position && axis == light.axis) continue;
        light.position = position;
        light.axis = axis;
        moved = true;
    }
    if (moved) ++scene.light_revision;
    return moved;
}

// What the Phong panel's switches and dials mean to the draw (the old PhongPanelSettings).
struct PanelSettings {
    double exposure_trim{}, shadow_radius{1.};
    bool full_shadows{};
    int samples{4};
    bool narrow_redraw{};
    int shader{};     // a PhongShader: which scene shader draws the feed
    int layers{};     // a position of phong_layer_names: the layer the LAYERS switch turns off (0: none)
    int marks{};      // a position of phong_mark_mixes: what the cartoon shader draws its shade with
    double bounce{phong_bounce_start};   // the LAMP BOUNCE knob: the live shaders' share of lamp light off the room
};
PanelSettings lane_settings(const PhongPanelState& panel, int lane) {
    if (!panel.revision) return {0.,1.,false,phong_sample_counts[2],false};   // the board's own starting positions
    const auto& l = panel.lanes[std::size_t(std::clamp(lane,0,phong_lanes-1))];
    return {l.ev,l.softness,l.coverage != 0,phong_sample_counts[std::clamp<std::int64_t>(l.aa,0,3)],l.redraw != 0,
            int(std::clamp<std::int64_t>(l.shader,0,phong_shader_count-1)),
            int(std::clamp<std::int64_t>(l.layers,0,phong_layer_count-1)),
            int(std::clamp<std::int64_t>(l.marks,0,phong_mark_count-1)),
            std::clamp(panel.bounce,0.,phong_bounce_limit)};
}

// What Light says (the old LightReading): its state and source mix, read against its sources.
constexpr std::array<int,5> light_scene_limits{16,32,64,100,500};
struct LightReading {
    using Source = std::pair<std::string,std::string>;
    const std::vector<Source>* sources{};
    LightState state{};
    std::vector<double> mix;
    struct Value { double intensity{1.}, priority{}, falloff{2.}; };
    Value value(const std::string& profile, const std::string& group) const {
        if (!sources || profile.empty()) return {};
        const auto it = std::lower_bound(sources->begin(),sources->end(),Source{profile,group});
        if (it == sources->end() || it->first != profile || it->second != group) return {};
        const auto at = std::size_t(3*(it-sources->begin()));
        if (at+2 >= mix.size()) return {};
        return {mix[at],mix[at+1],mix[at+2]};
    }
    std::uint64_t revision() const { return sources && !sources->empty() ? std::uint64_t(state.selection[4]) : 0; }
    int lights_limit() const {
        return light_scene_limits[std::size_t(std::clamp<std::int64_t>(state.light_limit,0,std::int64_t(light_scene_limits.size())-1))];
    }
    // The lighting record (a LightState, then the mix): false if it does not fit the sources.
    bool read(const std::vector<std::uint8_t>& record) {
        if (record.size() < sizeof(state) || (record.size()-sizeof(state))%sizeof(double)) return false;
        std::memcpy(&state,record.data(),sizeof(state));
        mix.resize((record.size()-sizeof(state))/sizeof(double));
        if (!mix.empty()) std::memcpy(mix.data(),record.data()+sizeof(state),mix.size()*sizeof(double));
        return true;
    }
};
// The light surface the draw uploads: the hull's shape and the thermal temperatures.
struct LightSurface {
    V3 hull{};
    std::array<float,48> temperature{};
    float gain{.025f}, hull_amount{1.f};
    bool operator==(const LightSurface&) const = default;
};
LightSurface surface_of(const LightReading& reading) {
    LightSurface result;
    result.gain = float(reading.state.settings[light_slot_gain]);
    result.hull_amount = float(reading.state.settings[light_slot_hull]);
    std::copy_n(reading.state.hull.data(),3,result.hull.begin());
    std::transform(reading.state.temperature.begin(),reading.state.temperature.end(),result.temperature.begin(),
                   [](double kelvin) { return float(kelvin); });
    return result;
}

// Everything the draw reads that does not come from the property text: what the row's ports brought (the old
// PhongDrawInputs), kept by the row and read by the draw.
struct StudioInputs {
    std::array<PanelSettings,phong_lanes> lanes{};
    bool have_lanes{};
    std::array<int,30> digits{};
    std::optional<LightReading> lighting;
    std::optional<std::vector<std::size_t>> importance;
    std::optional<SkyState> sky;
    std::shared_ptr<SkyTexture> sky_texture;
    std::shared_ptr<CloudTexture> clouds;
    struct Camera { bool present{}, sampled{}, high_detail{true}; std::uint64_t request{}, group_revision{}; std::vector<double> group_mask; } camera;
    std::map<std::string,std::array<double,4>> lamps;   // HAL key -> active, r, g, b
    std::map<std::string,int> supply;                    // transfer panel -> its blade's position
    std::array<double,4> console_view{0.,0.,1.,1.};      // crop x y w h, as fractions of the monitor
    std::array<double,2> console_inset{1.,1.};
    std::array<double,2> player_pixel{};
    std::map<std::string,double> light_levels;   // house power's level of each light group, scaling its gain
    std::vector<std::pair<std::string,std::string>> light_sources;   // Light's own (profile, group) list, sorted
    bool light_sources_given{};
    // The Camera board's answers (ports 30..32): the caster masks (each ordered view's words, then the order's serial), the
    // light influence mask (a value per ordered light, then its serial) and the geometry groups' identities, in group order.
    std::vector<double> shadow_reply, light_reply;
    std::vector<std::string> group_names;
    // The orders the draw asks the Camera board for (camera orders 13 and 14: shadow and light), newest of each; the row sends
    // them on port 35 and clears them.
    std::vector<double> shadow_order, light_order;
};
// The screens' pictures a port can bring (the old frame textures); 8-bit RGBA, top row first.
enum class Screen { projector, lab_tv, console_overlay, console_roster, blueprint, light_profile, hdr_linear, hdr_display, count };

// PhongMultisampling: a multisampled colour and depth target resolved into the frame's own.
class Multisampling {
public:
    explicit Multisampling(Gl& gl) : gl_(gl) {}
    ~Multisampling() {
        if (framebuffer_) gl_.DeleteFramebuffers(1,&framebuffer_);
        if (renderbuffers_[0]) gl_.DeleteRenderbuffers(2,renderbuffers_.data());
    }
    GLuint target(GLuint output, int width, int height, int requested, GLenum color) {
        if (width_ != width || height_ != height || requested_ != requested || color_ != color) {
            if (requested_ != requested || color_ != color) samples_ = requested ? supported(requested,color) : 0;
            width_ = width; height_ = height; requested_ = requested; color_ = color;
            if (samples_) {
                if (!framebuffer_) {
                    gl_.GenFramebuffers(1,&framebuffer_);
                    gl_.GenRenderbuffers(2,renderbuffers_.data());
                }
                gl_.BindFramebuffer(GL_FRAMEBUFFER,framebuffer_);
                for (int i = 0; i < 2; ++i) {
                    gl_.BindRenderbuffer(GL_RENDERBUFFER,renderbuffers_[std::size_t(i)]);
                    gl_.RenderbufferStorageMultisample(GL_RENDERBUFFER,samples_,i ? GL_DEPTH_COMPONENT24 : color_,width,height);
                    gl_.FramebufferRenderbuffer(GL_FRAMEBUFFER,i ? GL_DEPTH_ATTACHMENT : GL_COLOR_ATTACHMENT0,GL_RENDERBUFFER,
                                                renderbuffers_[std::size_t(i)]);
                }
                if (gl_.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
                    throw std::runtime_error("Cannot create Phong's multisample target");
            }
        }
        return samples_ ? framebuffer_ : output;
    }
    void resolve(GLuint output, int width, int height, bool depth) const {
        if (!samples_) return;
        gl_.BindFramebuffer(GL_READ_FRAMEBUFFER,framebuffer_);
        gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER,output);
        gl_.BlitFramebuffer(0,0,width,height,0,0,width,height,GL_COLOR_BUFFER_BIT|(depth ? GL_DEPTH_BUFFER_BIT : 0),GL_NEAREST);
        gl_.BindFramebuffer(GL_FRAMEBUFFER,output);
    }
private:
    int supported(int requested, GLenum color) const {
        const auto counts = [&](GLenum format) {
            GLint size{};
            gl_.GetInternalformativ(GL_RENDERBUFFER,format,GL_NUM_SAMPLE_COUNTS,1,&size);
            std::vector<GLint> values(std::size_t(std::max(0,size)));
            if (size) gl_.GetInternalformativ(GL_RENDERBUFFER,format,GL_SAMPLES,size,values.data());
            return values;
        };
        const auto colors = counts(color), depths = counts(GL_DEPTH_COMPONENT24);
        int best{};
        for (const int count : colors)
            if (count > 1 && count <= requested && std::find(depths.begin(),depths.end(),count) != depths.end())
                best = std::max(best,count);
        return best;
    }
    Gl& gl_;
    GLuint framebuffer_{};
    std::array<GLuint,2> renderbuffers_{};
    int width_{}, height_{}, requested_{}, samples_{};
    GLenum color_{};
};

// A linked program of the package's own shader files, its uniform locations by name.
struct Prog {
    Gl& gl;
    GLuint id{};
    Prog(Gl& g, const std::string& vertex, const std::string& fragment) : gl(g), id(link_program(g,vertex.c_str(),fragment.c_str())) {}
    ~Prog() { if (id) gl.DeleteProgram(id); }
    Prog(const Prog&) = delete;
    Prog& operator=(const Prog&) = delete;
    GLint location(const std::string& name) const { return gl.GetUniformLocation(id,name.c_str()); }
    void integer(const char* name, int v) const { gl.Uniform1i(location(name),v); }
    void scalar(const char* name, float v) const { gl.Uniform1f(location(name),v); }
};

// The camera's lens pass (CameraLensPass): the scene drawn linear into a colour and depth target, then exposed through the
// lens (depth of field, the film's irradiance) into the frame.
struct CameraOptics { double focal_mm{}, focus_m{}, f_number{}, gate_width{}, gate_height{}, image_distance{}, pupil_radius{}, film_irradiance{}; };
class CameraLensPass {
public:
    double far_plane{175.};              // the scene's
    CameraLensPass(Gl& gl, const std::filesystem::path& folder, const std::string& vert, const std::string& frag)
        : gl_(gl), program_(gl,vert,frag) {
        (void)folder;
        gl_.GenFramebuffers(1,&target_);
        gl_.GenTextures(GLsizei(textures_.size()),textures_.data());
    }
    ~CameraLensPass() {
        gl_.DeleteTextures(GLsizei(textures_.size()),textures_.data());
        gl_.DeleteFramebuffers(1,&target_);
    }
    GLuint target(int width, int height) {
        if (width_ == width && height_ == height) return target_;
        gl_.BindFramebuffer(GL_FRAMEBUFFER,target_);
        for (int i = 0; i < 2; ++i) {
            gl_.ActiveTexture(GL_TEXTURE0+21+unsigned(i));
            gl_.BindTexture(GL_TEXTURE_2D,textures_[std::size_t(i)]);
            gl_.TexImage2D(GL_TEXTURE_2D,0,GLint(i ? GL_DEPTH_COMPONENT24 : GL_RGBA32F),width,height,0,
                           i ? GL_DEPTH_COMPONENT : GL_RGBA,i ? GL_UNSIGNED_INT : GL_FLOAT,nullptr);
            gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
            gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
            gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
            gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
            gl_.FramebufferTexture2D(GL_FRAMEBUFFER,i ? GL_DEPTH_ATTACHMENT : GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,textures_[std::size_t(i)],0);
        }
        if (gl_.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            throw std::runtime_error("Studio Camera lens pass needs a complete linear color and depth target");
        width_ = width;
        height_ = height;
        return target_;
    }
    // `painted`: the target holds a finished picture in display values and this is its depth picture. The lens then only
    // blurs it (in light, as it does a scene's) and gives display values back, with no exposure of its own.
    void expose(GLuint output, const CameraOptics& optics, double fov, double ev, bool blur, bool linear, GLuint painted = 0) {
        gl_.BindFramebuffer(GL_FRAMEBUFFER,output);
        gl_.Viewport(0,0,width_,height_);
        gl_.Disable(GL_DEPTH_TEST);
        gl_.Disable(GL_BLEND);
        gl_.DepthMask(0);
        gl_.UseProgram(program_.id);
        gl_.ActiveTexture(GL_TEXTURE0+21);
        gl_.BindTexture(GL_TEXTURE_2D,textures_[0]);
        gl_.ActiveTexture(GL_TEXTURE0+22);
        gl_.BindTexture(GL_TEXTURE_2D,painted ? painted : textures_[1]);
        program_.integer("uColor",21);
        program_.integer("uDepth",22);
        program_.integer("uSceneLinear",!painted);
        program_.integer("uLinearFilm",linear);
        gl_.Uniform2f(program_.location("uSize"),float(width_),float(height_));
        gl_.Uniform2f(program_.location("uOutputOrigin"),0.f,0.f);
        gl_.Uniform4f(program_.location("uInputTile"),0.f,0.f,float(width_),float(height_));
        gl_.Uniform2f(program_.location("uClip"),.055f,float(far_plane));
        const auto tangent = std::tan(fov*std::numbers::pi/360.);
        const auto pupil_pixels = optics.pupil_radius*height_/(2.*tangent);
        gl_.Uniform4f(program_.location("uOptics"),1.f,float(optics.focus_m),blur ? float(pupil_pixels) : 0.f,64.f);
        gl_.Uniform4f(program_.location("uPlane"),0.f,0.f,float(tangent*width_/height_),float(tangent));
        gl_.Uniform2f(program_.location("uShift"),0.f,0.f);
        program_.scalar("uGain",painted ? 1.f : float(optics.film_irradiance));
        program_.scalar("uExposure",float(std::exp2(ev)));
        gl_.DrawArrays(GL_TRIANGLES,0,3);
        gl_.DepthMask(GL_TRUE);
    }
private:
    Gl& gl_;
    Prog program_;
    GLuint target_{};
    std::array<GLuint,2> textures_{};
    int width_{}, height_{};
};

// What a lamp's shadow picture is of: the counts of the real changes to what casts, the meshes' detail, and whether the
// occupants are left out.
struct Casting {
    std::uint64_t casters{}, avatars{};
    bool high_detail{}, background{};
    bool operator==(const Casting&) const = default;
    // Nothing moved between the two; the detail or the occupants' place in the picture may differ.
    bool moved_like(const Casting& other) const { return casters == other.casters && avatars == other.avatars; }
};

// A 24- or 32-bit uncompressed BMP as 8-bit RGBA, top row first (the package's map-screen and slide images).
// The live shaders (spectral-analyzer live_*.glsl, carried in the package beside studio.*.glsl): the base and the
// cartoon scene programs, the lamp block's fill, the cartoon's ink pass and the screens, with the tables and targets
// they draw with. The Phong panel's SHADER switch picks between Marble Studio Phong and these. They are written fresh
// and share no text with Studio Phong.
//   surfaces    two texels a material: (base colour, coverage), (glow colour, gloss)
//   lamp table  two texels a lamp: its place and its emitter's size term, its colour times its strength
//   lamp block  two volumes over the walking bounds: every lamp's light summed a cell (and the sky's share), and the
//               way that light mostly comes from
//   compare     a sampler that has the card compare and filter a depth picture
//   cartoon     paint, cells and depth as textures the ink pass reads, drawn multisampled when asked
struct LiveShaders {
    Gl& gl;
    Prog base, cel, ink, lamps, screen_linear, screen_layers, screen_surface;
    std::vector<GLuint> lines;             // panel_paint's corners, made as they are first drawn
    GLuint no_lines{}, surfaces_buffer{}, surfaces{}, lamp_buffer{}, lamp_table{}, compare{}, box_target{}, cel_target{}, cel_samples_target{};
    std::array<GLuint,2> box{};
    std::array<GLuint,3> cel_textures{}, cel_samples{};
    int cel_width{}, cel_height{}, cel_requested{-1}, cel_used{};
    std::vector<float> lamp_rows;          // what the lamp block was last filled from
    std::uint64_t sky_draws{};             // the sky depth picture it was filled from
    bool filled{};
    V3 low{}, size{1.,1.,1.};              // the lamp block's low corner and size, metres
    // The lamp block's shadows: six square depth pictures a shadowed lamp, as Marble Studio Phong's point lights have.
    GLuint lamp_shadows{};
    std::vector<std::size_t> lamp_order;   // the house's lamps (places in the scene's lights), strongest first
    std::size_t lamp_first{}, lamp_count{}; // the lights the order was made from
    std::size_t shadowed{};                // how many of the order have shadow pictures
    std::size_t shadow_face{};             // the next picture to draw, of 6 a lamp
    bool shadows_drawing{};                // a set of pictures is being drawn
    std::optional<Casting> shadow_casters;   // what the pictures being drawn, or drawn last, are of
    std::uint64_t shadow_sets{};           // how many whole sets have been drawn
    std::uint64_t filled_shadows{};        // the set the lamp block was filled from, 0 none

    static std::string text(const std::filesystem::path& folder, const char* name) {
        std::ifstream in(folder/name,std::ios::binary);
        if (!in) throw std::runtime_error(std::string("Missing live shader ")+name);
        return std::string(std::istreambuf_iterator<char>(in),{});
    }
    // A screen's picture, on the side of its part that faces as the panel does.
    static std::string surface_picture(std::string fragment) {
        const std::string head="void main() {";
        const auto at=fragment.find(head);
        if (at==std::string::npos) throw std::runtime_error("The live screen shader has no main");
        fragment.insert(at+head.size(),"\n    if (vFacing <= 0.02 || any(lessThan(vPicture,vec2(0.0))) || any(greaterThan(vPicture,vec2(1.0)))) discard;");
        // To an eye in the space the machine holds, the picture is what the machine drew: 1 its display values as they are,
        // 2 the light a lens pass at this exposure turns back into them.
        const auto end=fragment.rfind('}');
        fragment.insert(end,R"(
    if (uAsDrawn == 1) FragColor = vec4(as_display(texture(uPicture,in_region()).rgb),1.0);
    if (uAsDrawn == 2) FragColor = vec4(before_curve(as_display(texture(uPicture,in_region()).rgb))/max(uPictureGain,1e-6),1.0);
)");
        for (std::size_t seen=0;(seen=fragment.find("texture(uPicture, vPicture)",seen))!=std::string::npos;)
            fragment.replace(seen,27,"texture(uPicture,in_region())");
        fragment.insert(fragment.find(head),R"(in float vFacing;
uniform vec4 uRegion;
uniform vec4 uInside;
vec2 in_region() { return clamp(uRegion.xy+vPicture*uRegion.zw,uInside.xy,uInside.zw); }
uniform int uAsDrawn;
vec3 as_display(vec3 c) { return mix(c*12.92,1.055*pow(c,vec3(1.0/2.4))-0.055,step(vec3(0.0031308),c)); }
vec3 before_curve(vec3 d) {
    vec3 y = min(mix(d/12.92,pow((d+0.055)/1.055,vec3(2.4)),step(vec3(0.04045),d)),vec3(0.98));
    vec3 a = 2.51-2.43*y, b = 0.03-0.59*y, c = -0.14*y;
    return (-b+sqrt(max(b*b-4.0*a*c,vec3(0.0))))/(2.0*a);
}
)");
        return fragment;
    }
    LiveShaders(Gl& g, const std::filesystem::path& folder)
        : gl(g), base(g,text(folder,"live_base.vert.glsl"),text(folder,"live_base.frag.glsl")),
          cel(g,text(folder,"live_base.vert.glsl"),text(folder,"live_cel.frag.glsl")),
          ink(g,text(folder,"live_fullscreen.vert.glsl"),text(folder,"live_cel_ink.frag.glsl")),
          lamps(g,text(folder,"live_fullscreen.vert.glsl"),text(folder,"live_lamps.frag.glsl")),
          screen_linear(g,text(folder,"live_screen.vert.glsl"),text(folder,"live_screen_linear.frag.glsl")),
          screen_layers(g,text(folder,"live_screen.vert.glsl"),text(folder,"live_screen_layers.frag.glsl")),
          screen_surface(g,panel_surface_vertex,surface_picture(text(folder,"live_screen_linear.frag.glsl"))) {
        gl.GenBuffers(1,&surfaces_buffer);
        gl.GenBuffers(1,&lamp_buffer);
        gl.GenTextures(1,&surfaces);
        gl.GenTextures(1,&lamp_table);
        gl.GenTextures(1,&no_lines);
        gl.GenTextures(2,box.data());
        gl.GenTextures(3,cel_textures.data());
        gl.GenRenderbuffers(3,cel_samples.data());
        gl.GenFramebuffers(1,&box_target);
        gl.GenFramebuffers(1,&cel_target);
        gl.GenFramebuffers(1,&cel_samples_target);
        gl.GenSamplers(1,&compare);
        gl.SamplerParameteri(compare,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
        gl.SamplerParameteri(compare,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        gl.SamplerParameteri(compare,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        gl.SamplerParameteri(compare,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        gl.SamplerParameteri(compare,GL_TEXTURE_COMPARE_MODE,GL_COMPARE_REF_TO_TEXTURE);
        gl.SamplerParameteri(compare,GL_TEXTURE_COMPARE_FUNC,GL_LEQUAL);
        for (int i = 0; i < 2; ++i) {
            gl.ActiveTexture(GL_TEXTURE0+unsigned(live_lamp_light_unit+i));
            gl.BindTexture(GL_TEXTURE_3D,box[std::size_t(i)]);
            gl.TexImage3D(GL_TEXTURE_3D,0,GLint(GL_RGBA16F),live_box_cells[0],live_box_cells[1],live_box_cells[2],0,GL_RGBA,
                          GL_FLOAT,nullptr);
            gl.TexParameteri(GL_TEXTURE_3D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
            gl.TexParameteri(GL_TEXTURE_3D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
            gl.TexParameteri(GL_TEXTURE_3D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
            gl.TexParameteri(GL_TEXTURE_3D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
            gl.TexParameteri(GL_TEXTURE_3D,GL_TEXTURE_WRAP_R,GL_CLAMP_TO_EDGE);
        }
    }
    ~LiveShaders() {
        gl.DeleteSamplers(1,&compare);
        gl.DeleteFramebuffers(1,&box_target);
        gl.DeleteFramebuffers(1,&cel_target);
        gl.DeleteFramebuffers(1,&cel_samples_target);
        gl.DeleteRenderbuffers(3,cel_samples.data());
        gl.DeleteTextures(3,cel_textures.data());
        gl.DeleteTextures(2,box.data());
        if (lamp_shadows) gl.DeleteTextures(1,&lamp_shadows);
        gl.DeleteTextures(1,&lamp_table);
        gl.DeleteTextures(1,&surfaces);
        gl.DeleteBuffers(1,&lamp_buffer);
        gl.DeleteBuffers(1,&surfaces_buffer);
    }
    LiveShaders(const LiveShaders&) = delete;
    LiveShaders& operator=(const LiveShaders&) = delete;
};

bool read_bmp(const std::filesystem::path& path, std::vector<std::uint8_t>& rgba, int& width, int& height) {
    std::ifstream in(path,std::ios::binary);
    std::vector<std::uint8_t> file((std::istreambuf_iterator<char>(in)),{});
    if (file.size() < 54 || file[0] != 'B' || file[1] != 'M') return false;
    const auto u32 = [&](std::size_t at) { std::uint32_t v; std::memcpy(&v,&file[at],4); return v; };
    const auto offset = u32(10);
    const auto w = std::int32_t(u32(18)), h = std::int32_t(u32(22));
    const auto bits = int(file[28]) | int(file[29])<<8;
    if (w < 1 || h == 0 || (bits != 24 && bits != 32) || u32(30) != 0 && u32(30) != 3) return false;
    const int rows = std::abs(h), bytes = bits/8;
    const std::size_t pitch = (std::size_t(w)*std::size_t(bytes)+3)&~std::size_t(3);
    if (offset+pitch*std::size_t(rows) > file.size()) return false;
    width = w; height = rows;
    rgba.assign(std::size_t(w)*std::size_t(rows)*4,255);
    for (int y = 0; y < rows; ++y) {
        const int source = h > 0 ? rows-1-y : y;   // a positive height is stored bottom row first
        for (int x = 0; x < w; ++x) {
            const auto* p = &file[offset+std::size_t(source)*pitch+std::size_t(x)*std::size_t(bytes)];
            auto* o = &rgba[(std::size_t(y)*std::size_t(w)+std::size_t(x))*4];
            o[0] = p[2]; o[1] = p[1]; o[2] = p[0];
            if (bits == 32) o[3] = p[3];
        }
    }
    return true;
}
// A picture resampled to another size (bilinear), as the projector's raster takes the Blueprint display.
std::vector<std::uint8_t> resample(const std::vector<std::uint8_t>& s, int sw, int sh, int dw, int dh) {
    if (sw == dw && sh == dh) return s;
    std::vector<std::uint8_t> d(std::size_t(dw)*std::size_t(dh)*4);
    for (int y = 0; y < dh; ++y) for (int x = 0; x < dw; ++x) {
        const double fx = std::max(0.,(x+.5)*sw/dw-.5), fy = std::max(0.,(y+.5)*sh/dh-.5);
        const int x0 = std::min(sw-1,int(fx)), y0 = std::min(sh-1,int(fy)), x1 = std::min(sw-1,x0+1), y1 = std::min(sh-1,y0+1);
        const double tx = fx-x0, ty = fy-y0;
        for (int c = 0; c < 4; ++c) {
            const auto at = [&](int xx, int yy) { return double(s[(std::size_t(yy)*std::size_t(sw)+std::size_t(xx))*4+std::size_t(c)]); };
            d[(std::size_t(y)*std::size_t(dw)+std::size_t(x))*4+std::size_t(c)] = std::uint8_t(std::lround(
                (at(x0,y0)*(1-tx)+at(x1,y0)*tx)*(1-ty)+(at(x0,y1)*(1-tx)+at(x1,y1)*tx)*ty));
        }
    }
    return d;
}

// The Player Camera's plan for a view (the view packet's header and masks): which placements the Geometry Filter lets
// through, the detail, and the lens.
struct PhongRasterPlan {
    bool present{}, high_detail{true}, has_optics{};
    bool filtered{}, sampled{};
    double exposure{}, revision{};
    std::vector<double> visible;
    std::vector<std::size_t> passes;
    std::array<double,8> optics{};   // focal_mm, focus_m, f_number, gate_w, gate_h, image_distance, pupil_radius, film_irradiance
};
// What a draw is asked: the target and its size, the view and the plan for it, the feed's lane, whether the redraw key
// moved (the sun's shadow is drawn again), and whether the target takes scene-linear radiance.
struct DrawRequest {
    const navigation::Signs* signs{};
    Target* target{};
    int width{}, height{};
    V3 eye{0.,1.7,0.}, direction{0.,0.,-1.};
    double fov{55.}, ev{};
    double player_focal_mm{};
    panorama::Projection player_projection{};
    PhongRasterPlan plan;
    bool linear{};
    int fallback_samples{4};      // the multisample count when no panel record has come
    int feed{-1};                 // 0 player, 1 studio head, -1 the direct view (the still)
    bool full_shadows{};          // a direct view asking for the SHADOWS switch's FULL (a feed has its lane's)
    bool changed{};
    bool blur{true};
    std::uint64_t frame_order{};
    V3 up{0.,1.,0.};
    bool panorama{};
    bool panorama_preview{};
    bool static_background{};     // an archive exposure excludes current occupants
    int shader{};                 // a PhongShader a direct view asks for (phong_raster_draw_one); a feed's is its lane's
    int marks{};                  // and a position of phong_mark_mixes, likewise
    std::uint64_t level{};        // a live feed's: how many of phong_level_steps it is stripped by
    std::optional<std::array<V3,2>> lamp_room;   // a still's: the light of the lamps in this box only (PhotoOrder::studio)
};

// Process-wide diagnostic settings, read once on the raster lane. They never
// change the laid house, the camera packets, the feed sizes or their routing.
struct PhongDiagnostics {
    bool shadows=true, lighting=true, sky=true, optics=true, msaa=true, glass=true, specular=true;
    bool direct=true, skylight=true, background=true, blur=true, emission=true;
    bool fast_shader=false, sky_occlusion=true;
    bool profile = nodus::video_profile::enabled();
    bool sweep = profile && std::getenv("NODUS_PHONG_SWEEP") != nullptr;
    PhongDiagnostics() {
        const char* disabled = std::getenv("NODUS_PHONG_DISABLE");
        if (!disabled || !*disabled) return;
        disable(disabled);
    }
    // Turns one pass off by its name; false for a name that is not a pass. The panel's LAYERS switch uses the same
    // names (phong_layer_names).
    bool off(std::string_view name) {
        if (name=="shadows") shadows=false;
        else if (name=="lighting") lighting=shadows=false;
        else if (name=="sky") sky=false;
        else if (name=="optics") optics=false;
        else if (name=="msaa") msaa=false;
        else if (name=="glass") glass=false;
        else if (name=="direct") direct=false;
        else if (name=="skylight") skylight=false;
        else if (name=="background") background=false;
        else if (name=="blur") blur=false;
        else if (name=="emission") emission=false;
        else if (name=="specular") specular=false;
        else if (name=="fast shader") fast_shader=true;
        else if (name=="sky occlusion") sky_occlusion=false;
        else return false;
        return true;
    }
    void off_all(const char* names) {
        std::istringstream tokens(names);
        for (std::string name; std::getline(tokens,name,',');)
            if (!off(name)) std::fprintf(stderr,"[phong_raster] unknown disabled pass '%s'\n",name.c_str());
    }
    void disable(const char* disabled) {
        off_all(disabled);
        if (!sweep) std::fprintf(stderr,"[phong_raster] disabled passes %s\n",disabled);
    }
};
const PhongDiagnostics& diagnostics() {
    static const PhongDiagnostics settings;
    return settings;
}

// The Studio program and its scene: the old Renderer's constructor and draw_frame, on this row's context.
// The native scene's resolved CPU geometry. The raster and the data dish
// share this exact owner; the GL draw only uploads changed resident ranges.
struct StudioGeometryState {
    explicit StudioGeometryState(StudioScene parsed):scene(std::move(parsed)),base_poses(scene.poses){}
    StudioScene scene;
    std::vector<GeometryPose> base_poses;
    std::array<std::vector<PoseChange>,6> pose_changes;    // five live pose groups, then a photo's stands
    static constexpr std::size_t photo_stands=5;
    GeometryMeshes meshes;
    std::set<unsigned> live_meshes;
    std::uint64_t mesh_order{};
    bool curtain_applied{};
    void set_poses(const float* data,std::size_t count) {
        if(count<base_poses.size())return;
        std::vector<GeometryPose> poses(count);std::memcpy(poses.data(),data,count*sizeof(GeometryPose));
        if(base_poses!=poses)base_poses=std::move(poses);
        refresh_poses();
    }
    void set_pose_changes(std::size_t group,const std::vector<PoseChange>& changes) {
        if(group>=pose_changes.size()||changes==pose_changes[group])return;
        pose_changes[group]=changes;refresh_poses();
    }
    void refresh_poses() {
        auto poses=base_poses;
        for(const auto& group:pose_changes)apply_pose_changes(poses,group);
        if(poses!=scene.poses)scene.poses=std::move(poses);
    }
    void update_mesh(unsigned first,unsigned vertices,std::uint64_t revision,const float* data) {
        if(!revision)return;
        if(first>scene.vertices||vertices>scene.vertices-first)throw std::runtime_error("Studio mesh update exceeds its authored range");
        if(revision>>63)live_meshes.insert(first);
        if(const auto seen=meshes.find(first);seen!=meshes.end()&&seen->second.header.revision==revision)return;
        GeometrySlice slice{{first,vertices,revision},{},++mesh_order};
        if(vertices)slice.vertices.assign(data,data+std::size_t(vertices)*6);
        meshes[first]=std::move(slice);
    }
    void set_curtain_samples(const double* samples,std::size_t count) {
        for(std::size_t i=0;i<scene.curtains.size()&&i<count;++i) {
            auto& track=scene.curtains[i];if(live_meshes.contains(track.first))continue;
            const int sample=int(std::clamp(std::lround(samples[i]),0l,long(track.close_frame)));
            if(sample==track.sample&&curtain_applied)continue;
            track.sample=sample;const auto* frame=track.frames.data()+std::size_t(sample)*track.capacity*6;
            update_mesh(track.first,track.capacity,std::uint64_t(sample)+1+(std::uint64_t(i)<<32),frame);
        }
        curtain_applied=true;
    }
};

// Where a photo subject's part goes: subject * pose * its as-built transform. Nothing for a hidden pose.
std::optional<M4> subject_transform(const std::array<double,16>& subject,const GeometryPose& pose,const M4& transform) {
    bool shown=false;
    for (const int i : {0,1,2,4,5,6,8,9,10}) shown = shown || pose[std::size_t(i)]!=0.f;
    if (!shown) return std::nullopt;
    M4 to{};
    for (std::size_t i = 0; i < 16; ++i) to[i] = float(subject[i]);
    return multiply(to,multiply(pose,transform));
}
// The stands of a photo, where its order puts them, whatever the walker has said of them so far: while no window is open
// and no journey is recorded, the renderer is sent no poses at all.
std::vector<PoseChange> photo_stands(std::span<const GeometryPose> poses,const PhotoOrder& order) {
    std::vector<PoseChange> out;
    for (const auto& [number,wanted] : order.stands) {
        if (number < 0 || std::size_t(number) >= poses.size()) throw std::runtime_error("A photo's stand has no pose in the scene");
        auto& change = out.emplace_back();
        change.pose = std::uint32_t(number);
        for (std::size_t i = 0; i < 16; ++i) change.matrix[i] = float(wanted[i]);
    }
    return out;
}

class Studio {
public:
    Studio(Gl& gl, const std::string& vertex, const std::string& fragment, std::shared_ptr<StudioGeometryState> geometry,
           std::span<const std::uint8_t> mesh, const std::map<std::string,std::vector<std::uint8_t>>& blobs,
           const std::filesystem::path& folder,const ArchiveGlGeometryViews* external=nullptr)
        : gl_(gl), geometry_(std::move(geometry)), scene_(geometry_->scene), msaa_(gl), folder_(folder) {
        const auto& scene=scene_;
        if(external)bound_geometry_=*external;
        phong_ = link_program(gl_,vertex.c_str(),fragment.c_str());
        shadow_ = link_program(gl_,vertex.c_str(),shadow_fragment);
        if ((!external || !scene.has_bounds) && mesh.size() < scene.vertices*6*sizeof(float))
            throw std::runtime_error("The Studio mesh is shorter than the property's vertices");
        gl_.GenVertexArrays(1,&vao_);
        gl_.BindVertexArray(vao_);
        if(external) {
            mesh_buffer_=external->mesh.buffer;
            mesh_buffer_offset_=external->mesh.offset;
            gl_.BindBuffer(GL_ARRAY_BUFFER,mesh_buffer_);
        } else {
            gl_.GenBuffers(1,&mesh_buffer_);
            gl_.BindBuffer(GL_ARRAY_BUFFER,mesh_buffer_);
            gl_.BufferData(GL_ARRAY_BUFFER,GLsizeiptr(scene.vertices*6*sizeof(float)),mesh.data(),GL_DYNAMIC_DRAW);
        }
        for (GLuint slot : {0u,1u}) {
            gl_.EnableVertexAttribArray(slot);
            gl_.VertexAttribPointer(slot,3,GL_FLOAT,GL_FALSE,6*sizeof(float),
                reinterpret_cast<const void*>(mesh_buffer_offset_+slot*3*sizeof(float)));
        }
        // Sort the opaque instance ranges once. Repeated knobs, plates and fasteners share one vertex range and one
        // indirect draw for the shape.
        std::stable_sort(scene_.placements.begin(),scene_.placements.end(),[](const auto& a, const auto& b) { return a.first < b.first; });
        std::vector<Instance> instances;
        instances.reserve(scene_.placements.size());
        for (const bool solid : {true,false}) for (const auto& p : scene_.placements) {
            if (p.opaque != solid) continue;
            if(external) {
                authored_mesh_counts_.try_emplace(p.first,p.count);
                if(p.detail_count)authored_mesh_counts_.try_emplace(p.detail_first,p.detail_count);
            }
            const Draw command{p.count,1,p.first,GLuint(instances.size())};
            const Draw detail = p.detail_count ? Draw{p.detail_count,1,p.detail_first,command.instance} : command;
            if (!solid) {
                glass_.push_back({command,p});
                alternate_glass_.push_back({detail,p});
            } else {
                opaque_instances_.emplace_back(command,p.source);
                alternate_opaque_instances_.emplace_back(detail,p.source);
                if (!opaque_.empty() && opaque_.back().first == p.first) ++opaque_.back().instances;
                else opaque_.push_back(command);
                if (!alternate_opaque_.empty() && alternate_opaque_.back().first == detail.first) ++alternate_opaque_.back().instances;
                else alternate_opaque_.push_back(detail);
            }
            if (const auto blade = scene_.transfer_throws.find(p.source); blade != scene_.transfer_throws.end())
                throws_.push_back({blade->second,instances.size(),p.transform[13]});
            if (scene_.hal_indicators.contains(p.source))
                key_lamps_.push_back({p.source,instances.size(),p.material,p.material});
            if (!p.emitter_profile.empty())
                emitter_surfaces_.push_back({instances.size(),p.emitter_profile,p.emitter_group,1.f});
            if (p.source >= buffer_of_source_.size()) buffer_of_source_.resize(p.source+1,~std::size_t(0));
            buffer_of_source_[p.source] = instances.size();
            instances.push_back({p.transform,p.material,p.pose,p.phong_segment,p.light_surface});
        }
        instances_ = instances;
        instance_room_ = instances.size();
        for (const auto* lights : {&scene_.lights,&scene_.grouped})
            for (const auto& light : *lights) if (!light.profile.empty()) sources_.emplace_back(light.profile,light.group);
        std::sort(sources_.begin(),sources_.end());
        sources_.erase(std::unique(sources_.begin(),sources_.end()),sources_.end());
        // The sun's shadow map covers the walking bounds; a house that declares none is covered by its own geometry.
        if (!scene_.has_bounds) {
            V3 low{1e30,1e30,1e30}, high{-1e30,-1e30,-1e30};
            const auto* vertices = reinterpret_cast<const float*>(mesh.data());
            for (const auto& p : scene_.placements) for (unsigned v = 0; v < p.count; ++v) {
                const float* at = vertices+(std::size_t(p.first)+v)*6;
                const auto world = point_of(p.transform,{at[0],at[1],at[2]});
                for (std::size_t i = 0; i < 3; ++i) { low[i] = std::min(low[i],world[i]); high[i] = std::max(high[i],world[i]); }
            }
            if (low[0] > high[0]) { low = {-1,-1,-1}; high = {1,1,1}; }
            scene_.minimum = low;
            scene_.maximum = high;
        }
        sun_ = orthographic_light(scene_.minimum,scene_.maximum,scene_.sun_direction);
        shadow_sun_direction_ = scene_.sun_direction;
        gl_.GenBuffers(1,&instances_buffer_);
        gl_.BindBuffer(GL_ARRAY_BUFFER,instances_buffer_);
        gl_.BufferData(GL_ARRAY_BUFFER,GLsizeiptr(instances.size()*sizeof(Instance)),instances.data(),GL_DYNAMIC_DRAW);
        instance_attributes();
        gl_.GenBuffers(1,&draws_);
        gl_.BindBuffer(GL_DRAW_INDIRECT_BUFFER,draws_);
        gl_.BufferData(GL_DRAW_INDIRECT_BUFFER,GLsizeiptr(opaque_.size()*sizeof(Draw)),opaque_.data(),GL_STATIC_DRAW);
        select_mesh_detail(true);
        gl_.GenBuffers(1,&visible_draws_);
        gl_.GenBuffers(1,&glass_draws_);
        if(external)pose_buffer_=external->poses.buffer;
        else {
            gl_.GenBuffers(1,&pose_buffer_);
            upload_poses_buffer(scene_.poses);
        }
        texture(11,GL_TEXTURE_BUFFER);
        pose_texture_ = bound_;
        bind_pose_buffer();

        gl_.UseProgram(phong_);
        integer(phong_,"uPoseRows",11);
        if (scene_.phong_led >= 0) integer(phong_,"uPhongLedOn",scene_.phong_led);
        if (std::filesystem::exists(folder_/"camera-optics.txt")) {
            const auto read_text = [&](const char* name) {
                std::ifstream in(folder_/name,std::ios::binary);
                if (!in) throw std::runtime_error(std::string("Missing Studio lens shader ")+name);
                return std::string(std::istreambuf_iterator<char>(in),{});
            };
            lens_ = std::make_unique<CameraLensPass>(gl_,folder_,read_text("studio-camera-dof.vert.glsl"),
                                                     read_text("studio-camera-dof.frag.glsl"));
            lens_->far_plane = scene_.far_plane;
            gl_.UseProgram(phong_);
        }
        // The live shaders, when the package carries them and the context has what they call. One that does not build
        // is reported and left out: the SHADER switch then draws Marble Studio Phong whatever it says.
        if (gl_.live() && std::filesystem::exists(folder_/"live_base.frag.glsl")) {
            try { live_ = std::make_unique<LiveShaders>(gl_,folder_); }
            catch (const std::exception& error) {
                std::fprintf(stderr,"[phong_raster] the live shaders are left out: %s\n",error.what());
            }
            gl_.UseProgram(phong_);
        }
        // The material tables: one float a texel, rows of 256 (turing_ssbo_*), and the thermal table (zero rows).
        constexpr int width = 256;
        for (const auto& [name,unit] : {std::pair{"pbr",0},{"phong",1},{"enamel",2},{"texstack",3},{"thermal_k",10}}) {
            const std::size_t count = unit == 10 ? 0 : scene_.materials.at(name);
            const auto padded = std::max<std::size_t>(width,(count+width-1)/width*width);
            std::vector<float> values(padded);
            if (count) {
                const auto blob = blobs.find(name);
                if (blob == blobs.end() || blob->second.size() != count*sizeof(float))
                    throw std::runtime_error(std::string("Wrong Studio material table ")+name);
                std::memcpy(values.data(),blob->second.data(),count*sizeof(float));
            }
            texture(unit,GL_TEXTURE_2D);
            gl_.TexImage2D(GL_TEXTURE_2D,0,GLint(GL_R32F),width,GLsizei(padded/width),0,GL_RED,GL_FLOAT,values.data());
            if (unit == 0 && live_) live_surfaces(values.data(),count);
            if (unit == 0 && !key_lamps_.empty()) {
                lamp_pbr_ = bound_;
                for (const auto& [source,led] : scene_.hal_indicators) {
                    const auto start = std::size_t(led.second)*16+8;
                    for (int c = 0; c < 3; ++c) lamp_radiance_[std::size_t(c)] = std::max(lamp_radiance_[std::size_t(c)],values.at(start+std::size_t(c)));
                }
            }
            integer(phong_,(std::string("turing_ssbo_")+name).c_str(),unit);
            if (unit < 4) { material_textures_[std::size_t(unit)] = bound_; material_floats_[std::size_t(unit)] = count; }
        }
        for (const auto& [name,unit,texel] : {std::tuple{"uEmitUv",4,std::array<std::uint8_t,4>{0,255,128,255}},
                {"uColorUv",5,{255,255,255,255}},{"uDepthUv",6,{128,255,255,255}},{"uRemitUv",7,{0,0,0,0}}}) {
            texture(unit,GL_TEXTURE_2D_ARRAY);
            const std::array layers{texel,texel};
            gl_.TexImage3D(GL_TEXTURE_2D_ARRAY,0,GLint(GL_RGBA8),1,1,2,0,GL_RGBA,GL_UNSIGNED_BYTE,layers.data());
            integer(phong_,name,unit);
        }
        const auto basis = [&](const char* prefix, const ScreenSurface& screen) {
            for (const auto& [part,v] : {std::pair{"Center",screen.center},{"Right",screen.right},{"Up",screen.up},{"Normal",screen.normal}})
                gl_.Uniform3f(loc(phong_,std::string(prefix)+part),float(v[0]),float(v[1]),float(v[2]));
        };
        // The map console: the map's image from the package, then the people over it and the roster, which arrive as pictures.
        if (const auto& monitor = scene_.monitor) {
            screen_from_file("map-screen.bmp",12,true);
            map_texture_ = bound_;
            integer(phong_,"uMonitorBlueprint",12);
            integer(phong_,"uMonitorMaterial",monitor->material);
            basis("uMonitor",*monitor);
            if (monitor->roster) {
                make_screen(Screen::console_overlay,13,monitor->width,monitor->height);
                make_screen(Screen::console_roster,14,monitor->roster->width,monitor->roster->height);
                integer(phong_,"uMonitorOverlay",13);
                integer(phong_,"uMonitorRoster",14);
                basis("uRoster",*monitor->roster);
            } else {
                screen_from_file("map-player.bmp",13,false);
                integer(phong_,"uMonitorLabel",13);
            }
        }
        for (std::size_t i = 0; i < std::min(scene_.panels.size(),panels_.size()); ++i)
            make_screen(panels_[i],live_picture_unit,scene_.panels[i].width,scene_.panels[i].height);
        if (const auto& panel = scene_.light_profile) {
            make_screen(Screen::light_profile,light_profile_unit,panel->width,panel->height);
            integer(phong_,"uLightProfileFrame",light_profile_unit);
            integer(phong_,"uLightProfileMaterial",panel->material);
            basis("uLightProfile",*panel);
        }
        if (const auto& screen = scene_.lab_tv) {
            integer(phong_,"uLabTvFrame",lab_tv_unit);
            integer(phong_,"uLabTvMaterial",screen->material);
            basis("uLabTv",*screen);
            make_screen(Screen::lab_tv,lab_tv_unit,screen->width,screen->height);
        }
        if (scene_.hdr_monitor_material >= 0) {
            integer(phong_,"uRackMonitorMaterial",scene_.hdr_monitor_material);
            for (int i = 0; i < 2; ++i) {
                if (!scene_.hdr_monitors[std::size_t(i)]) continue;
                const auto& screen = *scene_.hdr_monitors[std::size_t(i)];
                const std::string prefix = i ? "uRackHdr" : "uRackLinear";
                make_screen(i ? Screen::hdr_display : Screen::hdr_linear,19+i,screen.width,screen.height);
                integer(phong_,(prefix+"Frame").c_str(),19+i);
                basis(prefix.c_str(),screen);
            }
        }
        if (const auto& screen = scene_.projection) {
            make_screen(Screen::blueprint,16,screen.value().width,screen.value().height);
            std::vector<std::uint8_t> slide;
            int w{}, h{};
            if (read_bmp(folder_/"blueprint-projection.bmp",slide,w,h)) {
                if (w != screen->width || h != screen->height) throw std::runtime_error("Invalid Blueprint projection slide over LC fiber");
                set_screen(Screen::blueprint,slide.data(),w,h);
                screens_[std::size_t(Screen::blueprint)].uploaded = false;
            }
            integer(phong_,"uBlueprintFrame",16);
            integer(phong_,"uBlueprintMaterial",screen->material);
            basis("uBlueprint",*screen);
        }
        if (const auto& projector = scene_.wall) {
            wall_ = wall_projection(*projector);
            make_screen(Screen::projector,17,projector->width,projector->height);
            integer(phong_,"uWallFrame",17);
        }
        texture(8,GL_TEXTURE_3D);
        const float zero = 0;
        gl_.TexImage3D(GL_TEXTURE_3D,0,GLint(GL_R32F),1,1,1,0,GL_RED,GL_FLOAT,&zero);
        integer(phong_,"uFieldVolume",8);
        texture(9,GL_TEXTURE_2D_ARRAY);
        shadow_texture_ = bound_;
        gl_.TexImage3D(GL_TEXTURE_2D_ARRAY,0,GLint(GL_DEPTH_COMPONENT24),fixed_shadow_size,fixed_shadow_size,wall_ ? 2 : 1,0,GL_DEPTH_COMPONENT,
                       GL_FLOAT,nullptr);
        gl_.GenFramebuffers(1,&fbo_);
        gl_.BindFramebuffer(GL_FRAMEBUFFER,fbo_);
        gl_.FramebufferTextureLayer(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,shadow_texture_,0,0);
        gl_.DrawBuffer(GL_NONE);
        gl_.ReadBuffer(GL_NONE);
        if (gl_.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            throw std::runtime_error("Studio sun shadow framebuffer is incomplete");
        gl_.BindFramebuffer(GL_FRAMEBUFFER,0);
        gl_.UseProgram(phong_);
        integer(phong_,"uShadowMaps",9);
        integer(phong_,"uCaptureFixedMaps",23);
        integer(phong_,"uCapturePointMaps",24);
        integer(phong_,"uLivePointShadowMaps",live_shadow_unit);
        integer(phong_,"uSkyShadow",sky_shadow_unit);
        integer(phong_,"uShadowEnabled",1);
        integer(phong_,"uShadowLightCount",wall_ ? 2 : 1);
        gl_.UniformMatrix4fv(loc(phong_,"uShadowMatrices[0]"),1,GL_FALSE,sun_.data());
        if (wall_) gl_.UniformMatrix4fv(loc(phong_,"uShadowMatrices[1]"),1,GL_FALSE,wall_->data());
        gl_.Uniform2f(loc(phong_,"uShadowTexelSize"),1.f/fixed_shadow_size,1.f/fixed_shadow_size);
        scalar(phong_,"uShadowBias",.0015f);
        scalar(phong_,"uLightCalibration",1.f);
        scalar(phong_,"uAmbientFloorGain",0.f);
        scalar(phong_,"uThermalGain",.025f);
        scalar(phong_,"uThermalRefK",1000.f);
        scalar(phong_,"uThermalFloorK",720.f);
        scalar(phong_,"uLightRadius",float(scene_.light_radius));
        gl_.Uniform3f(loc(phong_,"uLightCenter"),float(scene_.light_center[0]),float(scene_.light_center[1]),float(scene_.light_center[2]));
        integer(phong_,"uStudioSunIndex",0);
        integer(phong_,"uEnableSpecular",1);
        constexpr float ccm[] = {1,0,0, 0,1,0, 0,0,1};
        gl_.UniformMatrix3fv(loc(phong_,"uCatCcmMatrix"),1,GL_FALSE,ccm);
        for (int i = 0; i < studio_light_slots; ++i) {
            const std::string suffix = "["+std::to_string(i)+"]";
            fields_.push_back({loc(phong_,"uLightPos"+suffix),loc(phong_,"uLightColor"+suffix),loc(phong_,"uLightIntensity"+suffix),
                               loc(phong_,"uLightSpotDir"+suffix),loc(phong_,"uLightSpotCone"+suffix),
                               loc(phong_,"uLiveLightPosition"+suffix),loc(phong_,"uLightFalloffPower"+suffix)});
            gl_.Uniform1i(loc(phong_,"uLightGroupId"+suffix),-1);
        }
        gl_.UseProgram(shadow_);
        integer(shadow_,"uPoseRows",11);
        gl_.Uniform3f(loc(shadow_,"uLightCenter"),float(scene_.light_center[0]),float(scene_.light_center[1]),float(scene_.light_center[2]));
        if (const auto error = gl_.GetError(); error != GL_NO_ERROR)
            throw std::runtime_error("Studio OpenGL setup error "+std::to_string(error));
        apply_curtains_to_scene();
    }
    ~Studio() {
        if (sign_texture_) gl_.DeleteTextures(1,&sign_texture_);
        release_target(gl_,small_);
        if (queries_[0]) gl_.DeleteQueries(GLsizei(queries_.size()),queries_.data());
        for (const GLuint buffer : {instances_buffer_,draws_,visible_draws_,glass_draws_,shadow_draws_,subject_draws_})
            if (buffer) gl_.DeleteBuffers(1,&buffer);
        if(!bound_geometry_) {
            if(mesh_buffer_)gl_.DeleteBuffers(1,&mesh_buffer_);
            if(pose_buffer_)gl_.DeleteBuffers(1,&pose_buffer_);
        }
        gl_.DeleteVertexArrays(1,&vao_);
        gl_.DeleteFramebuffers(1,&fbo_);
        if (!textures_.empty()) gl_.DeleteTextures(GLsizei(textures_.size()),textures_.data());
        if (sky_texture_) gl_.DeleteTextures(1,&sky_texture_);
        if (cloud_texture_) gl_.DeleteTextures(1,&cloud_texture_);
        if (sky_shadow_) gl_.DeleteTextures(1,&sky_shadow_);
        if (live_shadow_texture_) gl_.DeleteTextures(1,&live_shadow_texture_);
        for (auto& shadows : capture_shadows_) if (shadows.texture) gl_.DeleteTextures(1,&shadows.texture);
        if (slime_ready_) {
            gl_.DeleteVertexArrays(2,slime_vaos_.data());
            gl_.DeleteBuffers(4,slime_buffers_.data());
            gl_.DeleteTextures(1,&slime_poses_);
        }
        gl_.DeleteProgram(phong_);
        gl_.DeleteProgram(shadow_);
    }
    Studio(const Studio&) = delete;
    Studio& operator=(const Studio&) = delete;

    StudioInputs& inputs() { return in_; }
    // Keep the actual library CPU pose loan alive for this scope. The GL
    // mesh and pose views remain owned by the assigned OpenGLBank.
    class GeometryMetadata {
    public:
        explicit GeometryMetadata(Studio& studio):studio_(&studio){}
        GeometryMetadata(const GeometryMetadata&)=delete;
        GeometryMetadata& operator=(const GeometryMetadata&)=delete;
        GeometryMetadata(GeometryMetadata&& other) noexcept:studio_(std::exchange(other.studio_,nullptr)){}
        ~GeometryMetadata(){if(studio_)studio_->bound_cpu_poses_={};}
    private:
        Studio* studio_;
    };
    GeometryMetadata bind_geometry_metadata(std::span<const GeometryPose> poses,
        const std::map<std::uint32_t,GeometrySliceHeader>& meshes) {
        if(!bound_geometry_ || poses.size_bytes()!=bound_geometry_->poses.bytes || poses.size()<scene_.poses.size())
            throw std::runtime_error("Archive CPU pose metadata does not match its library geometry view");
        for(const auto& [first,mesh]:meshes)
            if(first!=mesh.first || !mesh.revision || first>scene_.vertices || mesh.vertices>scene_.vertices-first)
                throw std::runtime_error("Archive mesh draw range exceeds its exact library geometry view");
        bool changed=meshes.size()!=mesh_revisions_.size();
        if(!changed)for(const auto& [first,mesh]:meshes) {
            const auto found=mesh_revisions_.find(first);
            if(found==mesh_revisions_.end() || found->second!=mesh.revision){changed=true;break;}
        }
        if(changed) {
            // Replace CPU indirect-draw metadata only; the actual bytes have
            // already reached the library-owned buffers through accepted patches.
            for(const auto& [first,revision]:mesh_revisions_)
                if(auto authored=authored_mesh_counts_.find(first);authored!=authored_mesh_counts_.end())
                    mesh_draw_count(first,authored->second);
            mesh_revisions_.clear();
            live_meshes_.clear();
            for(const auto& [first,mesh]:meshes) {
                mesh_draw_count(first,mesh.vertices);
                mesh_revisions_[first]=mesh.revision;
                if(mesh.revision>>63)live_meshes_.insert(first);
            }
            filter_revision_=-1.;
            mesh_changed_=true;
        }
        bound_cpu_poses_=poses;
        dirty_=true;
        ++casters_;
        return GeometryMetadata(*this);
    }
    // Light's lighting record (a LightState, then the source mix), read against the (profile, group) sources of the lights.
    bool set_lighting(const std::vector<std::uint8_t>& record) {
        if (in_.light_sources_given) sources_ = in_.light_sources;
        LightReading reading;
        reading.sources = &sources_;
        if (!reading.read(record)) return false;
        if (reading.mix.size() != 3*sources_.size()) {
            if (!reading.mix.empty()) return false;
            reading.sources = &no_sources_;
        }
        in_.lighting = std::move(reading);
        return true;
    }
    const StudioScene& scene() const { return scene_; }

    // The material library's tables, changed in place (the same size as the scene loaded with): each a float a texel,
    // rows of 256. False when one is not the size the scene drew with: then the scene loads again.
    bool set_material_tables(const std::map<std::string,std::vector<std::uint8_t>>& blobs) {
        static constexpr const char* names[]{"pbr","phong","enamel","texstack"};
        for (std::size_t k = 0; k < 4; ++k) {
            const auto found = blobs.find(names[k]);
            if (found != blobs.end() && found->second.size() != material_floats_[k]*sizeof(float)) return false;
        }
        constexpr std::size_t width = 256;
        for (std::size_t k = 0; k < 4; ++k) {
            const auto found = blobs.find(names[k]);
            if (found == blobs.end() || !material_floats_[k]) continue;
            const std::size_t padded = std::max<std::size_t>(width,(material_floats_[k]+width-1)/width*width);
            std::vector<float> values(padded);
            std::memcpy(values.data(),found->second.data(),found->second.size());
            gl_.ActiveTexture(GL_TEXTURE0+GLenum(k));
            gl_.BindTexture(GL_TEXTURE_2D,material_textures_[k]);
            gl_.TexSubImage2D(GL_TEXTURE_2D,0,0,0,GLsizei(width),GLsizei(padded/width),GL_RED,GL_FLOAT,values.data());
            if (k == 0 && live_) live_surfaces(values.data(),material_floats_[0]);
            if (k == 0) for (auto& lamp : key_lamps_) lamp.rgb = {-1.,-1.,-1.};   // the lamps' radiance goes back on
        }
        return true;
    }
    std::span<const GeometryPose> pose_table() const {
        return bound_cpu_poses_.empty() ? std::span<const GeometryPose>(scene_.poses) : bound_cpu_poses_;
    }
    // A second copy of a machine, where the order puts it: instances after the package's own, with their own draw
    // lists. The copy takes what the real instances show now. An order with no parts removes it.
    void set_subject(const PhotoOrder& order) {
        apply_effects();
        const auto package = scene_.placements.size();
        std::vector<std::size_t> placement_of(buffer_of_source_.size(),package);
        for (std::size_t i = 0; i < package; ++i) placement_of[scene_.placements[i].source] = i;
        const auto poses = pose_table();
        std::vector<Instance> copies;
        std::vector<Draw> opaque;
        std::vector<std::pair<Draw,V3>> glass;
        std::vector<std::size_t> asked;
        for (const auto& [first,count] : order.parts)
            for (std::size_t source = first; source < std::min(std::size_t(first)+count,placement_of.size()); ++source)
                if (placement_of[source] != package) asked.push_back(placement_of[source]);
        // The placements are sorted by mesh, so in their order one draw covers a shape's copies, as the package's do.
        std::sort(asked.begin(),asked.end());
        asked.erase(std::unique(asked.begin(),asked.end()),asked.end());
        for (const auto at : asked) {
            const auto& p = scene_.placements[at];
            if (std::size_t(p.pose) >= poses.size()) continue;
            Instance copy = shown_instance(buffer_of_source_[p.source]);
            const auto placed = subject_transform(order.subject,poses[std::size_t(p.pose)],copy.transform);
            if (!placed) continue;
            copy.transform = *placed;
            copy.pose = 0;
            const Draw command{p.count,1,p.first,GLuint(package+copies.size())};
            if (!p.opaque) glass.emplace_back(command,point_of(*placed,p.center));
            else if (!opaque.empty() && opaque.back().first == command.first && opaque.back().count == command.count &&
                     opaque.back().instance+opaque.back().instances == command.instance) ++opaque.back().instances;
            else opaque.push_back(command);
            copies.push_back(copy);
        }
        // Two parts can share an instance record and differ in mesh, so the draws are compared too.
        const auto same_glass = [](const auto& a, const auto& b) {
            return !std::memcmp(&a.first,&b.first,sizeof(Draw)) && a.second == b.second;
        };
        const auto same_draw = [](const Draw& a, const Draw& b) { return !std::memcmp(&a,&b,sizeof(Draw)); };
        if (copies.size() == instances_.size()-package && std::ranges::equal(opaque,subject_opaque_,same_draw) &&
            std::ranges::equal(glass,subject_glass_,same_glass) &&
            (copies.empty() || !std::memcmp(copies.data(),instances_.data()+package,copies.size()*sizeof(Instance)))) return;
        instances_.resize(package);
        instances_.insert(instances_.end(),copies.begin(),copies.end());
        gl_.BindBuffer(GL_ARRAY_BUFFER,instances_buffer_);
        if (instances_.size() > instance_room_) {
            std::vector<Instance> all;
            all.reserve(instances_.size());
            for (std::size_t at = 0; at < instances_.size(); ++at) all.push_back(shown_instance(at));
            instance_room_ = all.size();
            gl_.BufferData(GL_ARRAY_BUFFER,GLsizeiptr(all.size()*sizeof(Instance)),all.data(),GL_DYNAMIC_DRAW);
        } else if (!copies.empty())
            gl_.BufferSubData(GL_ARRAY_BUFFER,GLintptr(package*sizeof(Instance)),GLsizeiptr(copies.size()*sizeof(Instance)),copies.data());
        subject_opaque_ = std::move(opaque);
        subject_glass_ = std::move(glass);
        if (!subject_draws_) gl_.GenBuffers(1,&subject_draws_);
        gl_.BindBuffer(GL_DRAW_INDIRECT_BUFFER,subject_draws_);
        gl_.BufferData(GL_DRAW_INDIRECT_BUFFER,GLsizeiptr(subject_opaque_.size()*sizeof(Draw)),subject_opaque_.data(),GL_DYNAMIC_DRAW);
        dirty_ = true;  // other casters: the next draw makes the shadows again, once
        ++casters_;
    }
    // An instance as the buffer shows it: the transfer blades and key lamps are written there, not in instances_.
    Instance shown_instance(std::size_t at) const {
        Instance out = instances_[at];
        for (const auto& blade : throws_) if (blade.instance == at) out.transform[13] = blade.center+float(blade.last)*.026f;
        for (const auto& lamp : key_lamps_) if (lamp.instance == at && lamp.last >= 0) out.material = lamp.last;
        return out;
    }
    void draw_subject() {
        if (subject_opaque_.empty()) return;
        gl_.BindBuffer(GL_DRAW_INDIRECT_BUFFER,subject_draws_);
        gl_.MultiDrawArraysIndirect(GL_TRIANGLES,nullptr,GLsizei(subject_opaque_.size()),0);
    }
    // What each instance is made of (the material library's pairs: instance, render record), into the instance buffer.
    // An instance keeps its pass (opaque or glass) as the scene sorted it.
    void set_instance_materials(const std::uint32_t* pairs, std::size_t count) {
        bool changed = false;
        for (std::size_t i = 0; i < count; ++i) {
            const std::size_t source = pairs[2*i];
            const GLint material = GLint(pairs[2*i+1]);
            if (source >= buffer_of_source_.size() || buffer_of_source_[source] == ~std::size_t(0)) continue;
            const std::size_t at = buffer_of_source_[source];
            if (std::size_t(material) >= material_floats_[0]/16 || instances_[at].material == material) continue;
            instances_[at].material = material;
            changed = true;
            for (auto& lamp : key_lamps_)
                if (lamp.instance == at) { lamp.off = material; lamp.last = -1; }
        }
        if (!changed) return;
        ++casters_;
        gl_.BindBuffer(GL_ARRAY_BUFFER,instances_buffer_);
        gl_.BufferSubData(GL_ARRAY_BUFFER,0,GLsizeiptr(instances_.size()*sizeof(Instance)),instances_.data());
    }

    // A screen's picture, 8-bit RGBA with its top row first. A screen the house did not declare is ignored. The video
    // screens (projector, Lab TV, the exposure rack's monitors) take frames as the render targets hold them, bottom row
    // first and raw; the drawn surfaces (console, blueprint, light profile) keep their top row first and sRGB.
    void set_claims(const std::map<int,ConfineClaim>& claims) { claims_ = claims; }
    // A machine's own screens show its picture only while it holds the picture of its space.
    const ConfineClaim* claim_of(std::size_t panel) const {
        for (const auto& [machine,claim] : claims_) if (claim.has_panel(int(panel))) return &claim;
        return nullptr;
    }
    bool panel_dark(std::size_t panel) const { const auto* claim = claim_of(panel); return claim && !claim->picture; }
    // A face that looks into the machine's space is never dark: it shows its own glass, which the machine draws, until the
    // picture comes. `placed`: the face at rest.
    template<class Placed> bool face_dark(const Placed& placed) const {
        const auto* claim = claim_of(std::size_t(placed.panel));
        if (!claim || claim->picture) return false;
        const auto& r = placed.panel_right;
        const auto& u = placed.panel_up;
        const auto& m = placed.transform;
        const V3 local{r[1]*u[2]-r[2]*u[1],r[2]*u[0]-r[0]*u[2],r[0]*u[1]-r[1]*u[0]};
        double inward{};
        for (std::size_t i = 0; i < 3; ++i) {
            double at = m[12+i], facing{};
            for (std::size_t c = 0; c < 3; ++c) { at += m[4*c+i]*placed.panel_center[c]; facing += m[4*c+i]*local[c]; }
            inward += facing*(.5*(claim->low[i]+claim->high[i])-at);
        }
        return !(inward > 0.);
    }
    void set_panel(std::size_t which, const std::uint8_t* rgba, int width, int height) {
        auto& s = panels_[which];
        if (!s.id || width < 1 || height < 1) return;
        upload(s,rgba,width,height,false,GL_SRGB8_ALPHA8);
        s.uploaded = true;
    }
    void set_screen(Screen which, const std::uint8_t* rgba, int width, int height) {
        auto& s = screens_[std::size_t(which)];
        if (!s.id || width < 1 || height < 1) return;
        const bool video = which == Screen::projector || which == Screen::lab_tv || which == Screen::hdr_linear ||
                           which == Screen::hdr_display;
        if (which == Screen::blueprint && scene_.wall) {
            // The Blueprint's display goes to the ceiling projector's raster, scaled to the projector's size, while no
            // live video holds it.
            const std::vector<std::uint8_t> source(rgba,rgba+std::size_t(width)*std::size_t(height)*4);
            const auto& wall = *scene_.wall;
            const auto scaled = resample(source,width,height,wall.width,wall.height);
            auto& slide = screens_[std::size_t(Screen::projector)];
            if (slide.id && !slide.live) { upload(slide,scaled.data(),wall.width,wall.height,false,GL_SRGB8_ALPHA8); slide.uploaded = true; }
        }
        upload(s,rgba,width,height,video,video ? GL_RGBA8 : GL_SRGB8_ALPHA8);
        if (which == Screen::console_overlay) map_dirty_ = true;
        s.uploaded = true;
        if (which == Screen::projector || which == Screen::lab_tv) s.live = true;
    }
    // Matrix input 2 is the Map Console DVI output. Use the same top-down crop, inset and overlay
    // as monitorEmission in the Studio shader. The feed target itself is bottom-up, display RGB.
    bool map_due() const {
        return map_dirty_ || map_crop_ != in_.console_view || map_inset_ != in_.console_inset;
    }
    void map_sent() {
        map_crop_ = in_.console_view;
        map_inset_ = in_.console_inset;
        map_dirty_ = false;
    }
    void draw_map(const Target& target) {
        if (!map_program_) map_program_ = std::make_unique<Prog>(gl_,R"(#version 430 core
out vec2 uv;
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    uv = vec2(p.x, 1.0-p.y);
    gl_Position = vec4(2.0*p-1.0, 0.0, 1.0);
})",R"(#version 430 core
in vec2 uv;
out vec4 color;
uniform vec4 crop;
uniform vec2 inset;
uniform sampler2D blueprint, overlay;
uniform int hasOverlay;
void main() {
    vec2 p = (uv - .5) / inset + .5;
    vec3 c = vec3(.013, .025, .046);
    if (all(greaterThanEqual(p, vec2(0))) && all(lessThanEqual(p, vec2(1)))) {
        p = crop.xy + p * crop.zw;
        c = texture(blueprint, p).rgb;
        if (hasOverlay != 0) {
            vec4 a = texture(overlay, p);
            c = mix(c, a.rgb, a.a);
        }
    }
    color = vec4(mix(12.92*c, 1.055*pow(c, vec3(1.0/2.4))-.055, greaterThan(c, vec3(.0031308))), 1.0);
})");
        const auto& p = *map_program_;
        const auto& overlay = screens_[std::size_t(Screen::console_overlay)];
        const auto& crop = in_.console_view;
        gl_.BindFramebuffer(GL_FRAMEBUFFER,target.fbo);
        gl_.Viewport(0,0,target.width,target.height);
        gl_.BindVertexArray(vao_);
        gl_.UseProgram(p.id);
        gl_.ActiveTexture(GL_TEXTURE0+12);
        gl_.BindTexture(GL_TEXTURE_2D,map_texture_);
        gl_.ActiveTexture(GL_TEXTURE0+13);
        gl_.BindTexture(GL_TEXTURE_2D,overlay.id);
        p.integer("blueprint",12);
        p.integer("overlay",13);
        p.integer("hasOverlay",overlay.uploaded);
        gl_.Uniform4f(p.location("crop"),float(crop[0]),float(crop[1]),float(crop[2]),float(crop[3]));
        gl_.Uniform2f(p.location("inset"),float(in_.console_inset[0]),float(in_.console_inset[1]));
        gl_.Disable(GL_BLEND);
        gl_.Disable(GL_DEPTH_TEST);
        gl_.DrawArrays(GL_TRIANGLES,0,3);
        gl_.Enable(GL_DEPTH_TEST);
    }
    // Synchronise only geometry received by the native CPU owner. A browser
    // may consume many source updates between server draws without a GL call.
    void sync_geometry() {
        if(bound_geometry_)return;
        if(uploaded_poses_!=scene_.poses){upload_poses_buffer(scene_.poses);dirty_=true;}
        const auto ordered=ordered_meshes(geometry_->meshes);
        for(const auto* slice:ordered)if(slice->order>uploaded_mesh_order_) {
            const auto& header=slice->header;
            gl_.BindBuffer(GL_ARRAY_BUFFER,mesh_buffer_);
            gl_.BufferSubData(GL_ARRAY_BUFFER,GLintptr(header.first)*6*sizeof(float),GLsizeiptr(header.vertices)*6*sizeof(float),slice->vertices.data());
            mesh_draw_count(header.first,header.vertices);mesh_revisions_[header.first]=header.revision;
            uploaded_mesh_order_=slice->order;filter_revision_=-1.;mesh_changed_=true;++casters_;
        }
    }
    void update_mesh(unsigned first,unsigned vertices,std::uint64_t revision,const float* data) {if(bound_geometry_)throw std::runtime_error("Library-owned mesh cannot be overwritten by Studio");geometry_->update_mesh(first,vertices,revision,data);sync_geometry();}
    const GeometryMeshes& streamed_meshes() const{return geometry_->meshes;}
    // The inventory image's and the slime's draws (see draw_image, draw_slime) use this program.
    GLuint program() const { return phong_; }

    // draw_frame: the sky, the shadows (the sun's, the sky's top-down map, the wall projector's second, the live point
    // lights'), the clear, the sky behind, the opaque draws and the glass over them; into the target, multisampled when
    // asked, through the camera's lens when the plan has optics.
    // Timestamp the GPU queue without introducing waits between passes.
    void stamp(int index) {
        if (!timed_) return;
        gl_.QueryCounter(queries_[index],0x8E28); // GL_TIMESTAMP
        times_[index]=std::chrono::steady_clock::now();
    }
    enum class AvatarVisibility { all, others, background };
    void select_avatar_visibility(const DrawRequest& request) {
        const auto next=request.static_background && !scene_.avatar_poses.empty() ? AvatarVisibility::background :
            scene_.local_avatar_pose>=0 && (request.feed==0 || (request.feed==-1 && !request.linear))
                ? AvatarVisibility::others : AvatarVisibility::all;
        if(next==avatar_visibility_)return;
        if(next==AvatarVisibility::background || avatar_visibility_==AvatarVisibility::background)dirty_=true;
        avatar_visibility_=next;
        filter_revision_=-1.;
    }
    bool avatar_color_visible(std::size_t source) const {
        const auto pose=scene_.placements[source].pose;
        if(avatar_visibility_==AvatarVisibility::background)return !scene_.avatar_poses.contains(pose);
        return avatar_visibility_!=AvatarVisibility::others || pose!=scene_.local_avatar_pose;
    }
    bool filtered_draws(const PhongRasterPlan& plan) const {
        return plan.present || avatar_visibility_!=AvatarVisibility::all;
    }
    void prepare_visible_draws(const PhongRasterPlan& plan) {
        if(!filtered_draws(plan) || (filter_revision_>=0. && plan.visible==applied_mask_))return;
        filter_revision_=plan.revision;
        applied_mask_=plan.visible;
        visible_.clear();
        for (const auto& [command,source] : opaque_instances_) {
            if ((plan.present && plan.visible[source]==0.) || !group_enabled(source) || !avatar_color_visible(source)) continue;
            if (!visible_.empty() && visible_.back().first==command.first &&
                visible_.back().instance+visible_.back().instances==command.instance) ++visible_.back().instances;
            else visible_.push_back(command);
        }
        gl_.BindBuffer(GL_DRAW_INDIRECT_BUFFER,visible_draws_);
        gl_.BufferData(GL_DRAW_INDIRECT_BUFFER,GLsizeiptr(visible_.size()*sizeof(Draw)),visible_.data(),GL_DYNAMIC_DRAW);
    }
    // The picture a smaller frame is drawn into. Making one leaves the texture units as they were.
    void prepare_small(int width, int height, GLenum format) {
        if (small_.fbo && small_.width == width && small_.height == height && small_.format == format) return;
        GLint previous{};
        gl_.GetIntegerv(0x8069,&previous); // GL_TEXTURE_BINDING_2D
        ensure_target(gl_,small_,width,height,format);
        gl_.BindTexture(GL_TEXTURE_2D,GLuint(previous));
    }
    static bool strips(const DrawRequest& request) {
        return request.level && request.feed >= 0 && !request.linear;
    }
    // How many shadow pictures the live feeds' lamps have had drawn.
    std::uint64_t lamp_shadow_passes() const { return lamp_shadow_passes_; }
    int shadow_passes() const { return shadow_passes_; }
    std::uint64_t sky_shadow_draws() const { return sky_shadow_draws_; }
    bool can_skip_live_sky_occlusion() {
        return live_ && live_->lamps.location("uSkipSkyOcclusion") >= 0;
    }
    void draw(const DrawRequest& request) {
        if(bound_geometry_ && bound_cpu_poses_.empty())
            throw std::runtime_error("Archive draw requires its exact borrowed pose and mesh metadata");
        passes_=diagnostics();
        if(request.panorama_preview) {
            passes_.shadows=false;
            passes_.msaa=false;
            passes_.blur=false;
            passes_.optics=false;
        }
        timed_=passes_.profile && request.feed==0;
        const char* phase="fixed";
        unsigned within=0;
        if (timed_) {
            if (passes_.sweep) {
                // Repeat the reference between groups to expose machine load changes.
                static constexpr const char* phases[]{"full","direct","shadows","specular","full","skylight","background",
                    "sky","full","blur","optics","msaa","full","glass","emission","lighting","full",
                    "lighting,sky,optics,msaa,glass"};
                constexpr unsigned block=48;
                phase=phases[(sweep_frame_/block)%std::size(phases)];
                within=sweep_frame_++%block;
                if (std::string_view(phase)!="full") passes_.disable(phase);
            }
            if (!queries_[0]) gl_.GenQueries(GLsizei(queries_.size()),queries_.data());
            stamp(0);
        }
        // A level may draw the frame smaller, into a picture of its own that is enlarged into the target at the end.
        drawn_size_ = strips(request) ? phong_level_steps[std::min(request.level,phong_levels)-1].size : 1.;
        const bool smaller = drawn_size_ < 1.;
        const auto part = [&](int whole) { return smaller ? std::max(1,int(std::lround(whole*drawn_size_))) : whole; };
        const int width = part(request.width), height = part(request.height);
        if (smaller) prepare_small(width,height,request.target->format);
        auto& target = smaller ? small_ : *request.target;
        gl_.BindVertexArray(vao_);
        gl_.Enable(GL_DEPTH_TEST);
        gl_.DepthFunc(GL_LESS);
        gl_.DepthMask(GL_TRUE);
        const auto& plan = request.plan;
        apply_sky_to_sun();
        sync_lights();
        sync_geometry_groups();
        select_avatar_visibility(request);
        panel_ = in_.have_lanes ? in_.lanes[std::size_t(std::clamp(request.feed,0,phong_lanes-1))]
                                : PanelSettings{0.,1.,false,request.fallback_samples,false};
        if (request.panorama && request.feed < 0) panel_.full_shadows=!request.panorama_preview;
        // Scene-linear captures use Studio. Every live feed uses its own lane.
        if (request.feed < 0 || request.linear) panel_.shader = panel_.layers = panel_.marks = 0;
        if (request.feed < 0 && !request.panorama && !request.linear) {
            panel_.shader = std::clamp(request.shader,0,int(phong_shader_auto)-1);
            panel_.marks = std::clamp(request.marks,0,phong_mark_count-1);
        }
        // A direct view may ask for the SHADOWS switch's FULL itself; otherwise it has its lane's.
        if (request.feed < 0 && request.full_shadows) panel_.full_shadows = true;
        // AUTO is settled by the panel chip; a record that still says it draws with Marble Studio Phong.
        if (panel_.shader >= int(phong_shader_auto)) panel_.shader = int(phong_shader_studio);
        if (panel_.layers > 0) passes_.off(phong_layer_names[panel_.layers]);
        if (strips(request))
            for (std::uint64_t k = 0; k < std::min(request.level,phong_levels); ++k) passes_.off_all(phong_level_steps[k].drops);
        if (passes_.fast_shader) {
            if (live_) panel_.shader = phong_shader_base;
            panel_.full_shadows = false;
        }
        double ev = request.ev;
        if (plan.present) ev = plan.exposure; else if (in_.have_lanes) ev += panel_.exposure_trim;
        if (request.feed != last_feed_) { last_feed_ = request.feed; filter_revision_ = -1.; }
        select_mesh_detail(plan.present ? plan.high_detail : !request.panorama_preview);
        prepare_visible_draws(plan);
        gl_.UseProgram(phong_);
        prepare_displays();
        const PhongView active{request.eye,unit(request.direction),request.fov,double(request.width)/std::max(1,request.height),ev,
                               request.up,request.panorama};
        shadow_passes_ = masked_passes_ = 0;
        stamp(1);
        const auto shadows = prepare_live_shadows(request.changed || dirty_,active,plan,request.feed,
                                                  strips(request) ? request.level : 0);
        draw_frame(target,width,height,shadows,plan,active,request.blur,request.linear,request.signs);
        if (smaller) {
            gl_.BindFramebuffer(GL_READ_FRAMEBUFFER,small_.fbo);
            gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER,request.target->fbo);
            gl_.BlitFramebuffer(0,0,width,height,0,0,request.width,request.height,GL_COLOR_BUFFER_BIT,GL_LINEAR);
            gl_.BindFramebuffer(GL_FRAMEBUFFER,request.target->fbo);
            drawn_size_ = 1.;
        }
        dirty_ = false;
        stamp(6);
        gl_.Finish();
        if (timed_) {
            const auto done=std::chrono::steady_clock::now();
            std::array<std::uint64_t,7> ns{};
            for (int i=0;i<7;++i) gl_.GetQueryObjectui64v(queries_[i],0x8866,&ns[i]); // GL_QUERY_RESULT
            const auto gpu=[&](int k){return double(ns[k+1]-ns[k])/1e6;};
            const auto cpu=[&](int k){return std::chrono::duration<double,std::milli>(times_[k+1]-times_[k]).count();};
            std::fprintf(stderr,"[shader profile] off=%s index=%u lights=%zu samples=%d optics=%d gpu_ms=%.4f,%.4f,%.4f,%.4f,%.4f,%.4f cpu_ms=%.4f,%.4f,%.4f,%.4f,%.4f,%.4f wait_ms=%.4f\n",
                         phase,within,passes_.direct ? shadows.lights->size() : 0,passes_.msaa ? int(panel_.samples) : 0,
                         int(passes_.optics && lens_ && plan.has_optics),gpu(0),gpu(1),gpu(2),gpu(3),gpu(4),gpu(5),
                         cpu(0),cpu(1),cpu(2),cpu(3),cpu(4),cpu(5),std::chrono::duration<double,std::milli>(done-times_[6]).count());
        }
        if (const auto error = gl_.GetError(); error != GL_NO_ERROR)
            throw std::runtime_error("Studio draw OpenGL error "+std::to_string(error));
    }

    // The original Marble Studio HDR capture uses a baseline exposure followed
    // by windows of lights (uCapturePass/uCaptureCount). Keep the same linear
    // accumulation and shadow atlas convention on the raster's own GPU lane.
    // Multiple perspectives share each window's shadows before moving on.
    // The sky's light on a face that looks up and on one that looks down, from the heavens (which must be present).
    // Under clouds: the sky's light that gets through, plus the sun's light the clouds scatter down; the ground's
    // light from below follows the ground's own light.
    std::pair<V3,V3> sky_irradiance() const {
        V3 up{}, down{};
        const auto* clouds = in_.clouds.get();
        const auto& sky_now = *in_.sky;
        for (std::size_t c = 0; c < 3; ++c) {
            up[c] = in_.sky_texture->irradiance_up[c];
            down[c] = in_.sky_texture->irradiance_down[c];
            if (!clouds) continue;
            const double sun_color = sky_now.sun[1] > 0. ? sky_now.light_color[c] : 0.;
            const double cloudy = up[c]*clouds->sky_through+sun_color*clouds->sun_scattered;
            const double direct = sun_color*std::max(0.,sky_now.sun[1]);
            const double clear_ground = direct+up[c];
            if (clear_ground > 0.) down[c] *= (direct*(1.-sky_now.cloud_cover)+cloudy)/clear_ground;
            up[c] = cloudy;
        }
        return {up,down};
    }
    void set_sky_irradiance(const M4& view) {
            gl_.ActiveTexture(GL_TEXTURE0+sky_shadow_unit);
            gl_.BindTexture(GL_TEXTURE_2D_ARRAY,sky_shadow_);
            integer(phong_,"uSkyLight",1);
            integer(phong_,"uSkyShadow",sky_shadow_unit);
            gl_.UniformMatrix4fv(loc(phong_,"uSkyShadowMatrix"),1,GL_FALSE,sky_matrix_.data());
            // World up in the view frame: the view matrix's second column.
            gl_.Uniform3f(loc(phong_,"uSkyUpView"),view[4],view[5],view[6]);
            const auto [up,down] = sky_irradiance();
            gl_.Uniform3f(loc(phong_,"uSkyIrradianceUp"),float(up[0]),float(up[1]),float(up[2]));
            gl_.Uniform3f(loc(phong_,"uSkyIrradianceDown"),float(down[0]),float(down[1]),float(down[2]));
            gl_.Uniform2f(loc(phong_,"uSkyShadowTexel"),1.f/sky_shadow_size,1.f/sky_shadow_size);
    }

    // An exposure taken a few lamps at a time, so that the live picture is drawn between its parts. Its lamps are the ones that
    // burned when it began.
    struct Exposing {
        std::vector<StudioLight> points;
        std::size_t strong{}, next{};
        std::vector<std::vector<float>> linear;
        bool begun{}, done{};
    };
    static constexpr std::size_t lamps_a_part = 4;
    // With `part`, exposes until `until` has passed, at least once, and leaves the rest for the next call; what it returns is then
    // empty and the picture is in `part` when that is done.
    std::vector<std::vector<float>> capture_hdr(std::span<const DrawRequest> views, int tile_size = 0,
                                                 std::optional<PhotoWindow> window = {}, Exposing* part = nullptr,
                                                 std::chrono::steady_clock::time_point until = {}) {
        if (views.empty() || !views.front().target) throw std::runtime_error("Empty HDR exposure");
        const int width=views.front().width,height=views.front().height;
        auto& target=*views.front().target;
        if (target.format!=GL_RGBA32F) throw std::runtime_error("HDR capture needs a linear target");
        const auto crop=window.value_or(PhotoWindow{0,0,width,height});
        const int sensor_y=height-crop.y-crop.height;
        const int tile_width=tile_size ? std::min(crop.width,tile_size) : crop.width;
        const int tile_height=tile_size ? std::min(crop.height,tile_size) : crop.height;
        passes_=PhongDiagnostics{};
        passes_.shadows=passes_.lighting=passes_.sky=passes_.specular=passes_.glass=passes_.direct=passes_.emission=true;
        passes_.msaa=passes_.background=passes_.skylight=true;
        timed_=false;
        panel_={0.,1.,true,4,false};
        apply_sky_to_sun();
        sync_lights();
        sync_geometry_groups();
        select_avatar_visibility(views.front());
        select_mesh_detail(true);
        const PhongRasterPlan plan{};
        prepare_visible_draws(plan);
        prepare_displays();
        upload_light();
        sync_sun();
        apply_effects();
        gl_.Enable(GL_DEPTH_TEST);
        gl_.DepthFunc(GL_LESS);
        gl_.DepthMask(GL_TRUE);

        const auto& lamp_room=views.front().lamp_room;
        const bool sky_light=in_.sky_texture && in_.sky && !lamp_room;
        if (sky_light) {
            if (!sky_shadow_) {
                gl_.GenTextures(1,&sky_shadow_);
                shadow_atlas(sky_shadow_,sky_shadow_unit,sky_shadow_size,1);
            }
            sky_matrix_=orthographic_light(scene_.minimum,scene_.maximum,{0.,-1.,0.});
            shadow_pass(sky_matrix_,0,{},sky_shadow_,sky_shadow_size);
            sky_shadow_ready_=true;
        }
        const auto& lights=scene_.lights;
        const std::size_t fixed=std::min(lights.size(),std::size_t(wall_?2:1));
        std::vector<StudioLight> fixed_lights(lights.begin(),lights.begin()+std::ptrdiff_t(fixed));
        if (lamp_room) for (auto& light : fixed_lights) light.intensity=0.;
        std::vector<std::pair<double,StudioLight>> burning;
        for (std::size_t i=fixed;i<lights.size();++i) {
            const auto& light=lights[i];
            const auto mix=in_.lighting ? in_.lighting->value(light.profile,light.group) : LightReading::Value{};
            const auto level=in_.light_levels.find(light.group);
            if (light.intensity*light.intensity_gain*mix.intensity<=0. ||
                (level!=in_.light_levels.end() && level->second<=0.) ||
                std::ranges::all_of(light.color,[](double c){return c==0.;})) continue;
            if (lamp_room && !std::ranges::all_of(std::array{0,1,2},[&](int k) {
                    return light.position[k]>=(*lamp_room)[0][k] && light.position[k]<=(*lamp_room)[1][k];
                })) continue;
            burning.emplace_back(light.intensity*light.intensity_gain*mix.intensity*
                                 (light.color[0]+light.color[1]+light.color[2])*(level!=in_.light_levels.end() ? level->second : 1.),light);
        }
        // The lamps that light the scene come first and share the memory for sharp shadows: few of them can each have a
        // sharper one. An indicator lamp's own light is too weak for its shadow's edge to be seen.
        std::ranges::stable_sort(burning,std::greater{},[](const auto& lamp){return lamp.first;});
        std::vector<StudioLight> points;
        std::size_t strong=0;
        for (const auto& [power,light] : burning) {
            strong+=power>=burning.front().first*.001;
            points.push_back(light);
        }
        const bool going_on=part && part->begun;
        if (going_on) {
            points=part->points;
            strong=part->strong;
        } else if (part) {
            part->points=points;
            part->strong=strong;
            part->begun=true;
        }
        const int strong_shadow_size=strong<=24 ? 1024 : strong<=48 ? 512 : mesh_shadow_size;
        const auto point_lights=std::span(points);
        const bool projector=wall_ && screens_[std::size_t(Screen::projector)].uploaded;
        struct Atlases {
            Gl& gl;
            GLuint fixed{};
            ~Atlases() { if(fixed) gl.DeleteTextures(1,&fixed); }
        } atlas{gl_};
        gl_.GenTextures(1,&atlas.fixed);
        shadow_atlas(atlas.fixed,23,fixed_shadow_size,int(std::max<std::size_t>(1,fixed)));
        if (fixed && !lamp_room && !going_on) shadow_pass(sun_,0,{},atlas.fixed);
        if (fixed>1 && !lamp_room && !going_on) shadow_pass(*wall_,1,{},atlas.fixed);
        const auto capture_far=point_shadow_far();
        struct Restore {
            Studio& studio;
            ~Restore() {
                studio.gl_.UseProgram(studio.phong_);
                studio.integer(studio.phong_,"uCapturePass",0);
                studio.integer(studio.phong_,"uLinearOutput",0);
                studio.integer(studio.phong_,"uSkyLight",0);
                studio.gl_.BindFramebuffer(GL_FRAMEBUFFER,studio.fbo_);
                studio.gl_.FramebufferTextureLayer(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,studio.shadow_texture_,0,0);
                studio.gl_.BindFramebuffer(GL_FRAMEBUFFER,0);
                studio.gl_.DepthMask(GL_TRUE);
                studio.gl_.Disable(GL_BLEND);
                studio.dirty_=true;
            }
        } restore{*this};
        gl_.UseProgram(phong_);
        integer(phong_,"uCaptureFixedCount",int(fixed));
        integer(phong_,"uCapturePointShadows",1);
        integer(phong_,"uStudioAlbedoOnly",0);
        integer(phong_,"uEnableSpecular",1);
        integer(phong_,"uShadowEnabled",1);
        integer(phong_,"uLinearOutput",1);
        scalar(phong_,"uExposure",1.f);
        gl_.UniformMatrix4fv(loc(phong_,"uCaptureShadowMatrices[0]"),1,GL_FALSE,sun_.data());
        if (wall_) gl_.UniformMatrix4fv(loc(phong_,"uCaptureShadowMatrices[1]"),1,GL_FALSE,wall_->data());
        gl_.Uniform2f(loc(phong_,"uCaptureShadowPlanes"),float(point_near),float(capture_far));
        gl_.ActiveTexture(GL_TEXTURE0+23);
        gl_.BindTexture(GL_TEXTURE_2D_ARRAY,atlas.fixed);

        const std::size_t count=std::size_t(crop.width)*crop.height*4;
        std::vector<std::vector<float>> whole;
        auto& linear=part ? part->linear : whole;
        if (!going_on) linear.assign(views.size(),std::vector<float>(count));
        std::vector<float> exposure(std::size_t(tile_width)*tile_height*4);
        const auto expose=[&](std::span<const StudioLight> batch,int first,int samples) {
            for (std::size_t face=0;face<views.size();++face) {
                const auto& request=views[face];
                const PhongView camera{request.eye,unit(request.direction),request.fov,double(width)/height,0.,request.up,true};
                const auto view=eye_view(camera.eye,camera.direction,camera.up);
                const auto mvp=multiply(camera_projection(camera.aspect,camera.fov,.055,scene_.far_plane),view);
                const bool optical=lens_ && request.plan.has_optics;
                if (tile_size && (optical || request.signs)) throw std::runtime_error("This capture needs a full sensor");
                const auto color_target=optical ? lens_->target(width,height) : target.fbo;
                for (int y=0;y<crop.height;y+=tile_height) for (int x=0;x<crop.width;x+=tile_width) {
                    const int w=std::min(tile_width,crop.width-x), h=std::min(tile_height,crop.height-y);
                    gl_.BindFramebuffer(GL_FRAMEBUFFER,msaa_.target(color_target,w,h,panel_.samples,GL_RGBA32F));
                    // Crop the original sensor without changing the eye, lens or sky rays.
                    gl_.Viewport(-crop.x-x,-sensor_y-y,width,height);
                    gl_.Enable(GL_DEPTH_TEST);
                    gl_.DepthMask(GL_TRUE);
                    gl_.Disable(GL_BLEND);
                    gl_.ClearColor(0,0,0,0);
                    gl_.Clear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);
                    if (first<0) draw_sky(camera,true);
                    gl_.UseProgram(phong_);
                    gl_.UniformMatrix4fv(loc(phong_,"uMV"),1,GL_FALSE,view.data());
                    gl_.UniformMatrix4fv(loc(phong_,"uMVP"),1,GL_FALSE,mvp.data());
                    integer(phong_,"uCapturePass",first);
                    integer(phong_,"uCaptureCount",samples);
                    upload_lights(view,projector,fixed_lights,batch);
                    if (first<0 && sky_light) set_sky_irradiance(view);
                    else integer(phong_,"uSkyLight",0);
                    if (first<0) panel_view_ = PanelView{mvp,camera.eye,1.f,true};
                    draw_materials(plan,prepare_glass(plan,camera.eye,camera.direction));
                    if (first<0 && request.signs && request.signs->count)
                        draw_signs(*request.signs,mvp,width,height);
                    msaa_.resolve(color_target,w,h,optical);
                    if (optical) {
                        const auto& o=request.plan.optics;
                        const CameraOptics optics{o[0],o[1],o[2],o[3],o[4],o[5],o[6],o[7]};
                        lens_->expose(target.fbo,optics,request.fov,0.,request.blur,true);
                    }
                    gl_.BindFramebuffer(GL_FRAMEBUFFER,target.fbo);
                    gl_.ReadPixels(0,0,w,h,GL_RGBA,GL_FLOAT,exposure.data());
                    for (int row=0;row<h;++row) {
                        const auto* source=exposure.data()+std::size_t(row)*w*4;
                        auto* destination=linear[face].data()+(std::size_t(y+row)*crop.width+x)*4;
                        if (first<0) std::copy_n(source,std::size_t(w)*4,destination);
                        else for (int pixel=0;pixel<w;++pixel) for (int c=0;c<3;++c)
                            destination[4*pixel+c]+=source[4*pixel+c];
                    }
                }
            }
        };
        if (!going_on) expose({},-1,0);
        const auto configured_limit=tile_size && in_.lighting ? in_.lighting->lights_limit() : studio_light_slots;
        const auto batch_limit=std::clamp<std::size_t>(configured_limit,fixed+1,studio_light_slots);
        const std::size_t capacity=part ? std::min(batch_limit-fixed,lamps_a_part) : batch_limit-fixed;
        std::size_t kept=0;
        std::size_t group=0;
        for (std::size_t begin=part ? part->next : 0,end=0;begin<point_lights.size() || begin==0;begin=end) {
            const std::size_t last=begin<strong ? strong : point_lights.size();
            end=std::max(begin+std::min(capacity,last-begin),begin+1);
            const auto batch=point_lights.subspan(begin,std::min(end,point_lights.size())-begin);
            const int size=begin<strong ? strong_shadow_size : mesh_shadow_size;
            const auto point=batch.empty() ? atlas.fixed : capture_shadows(part ? std::size_t(begin>=strong) : group++,batch,size,kept);
            gl_.UseProgram(phong_);
            gl_.Uniform2f(loc(phong_,"uCaptureShadowTexel"),1.f/fixed_shadow_size,1.f/size);
            gl_.ActiveTexture(GL_TEXTURE0+24);
            gl_.BindTexture(GL_TEXTURE_2D_ARRAY,point);
            expose(batch,begin ? int(fixed)+1 : 1,int(batch.size()+(begin?0:fixed)));
            if (part) {
                part->next=std::max<std::size_t>(end,1);
                part->done=part->next>=point_lights.size();
                if (part->done || std::chrono::steady_clock::now()>=until) break;
            }
        }
        if (const auto error=gl_.GetError(); error!=GL_NO_ERROR) {
            for (auto& shadows : capture_shadows_) shadows.views.clear();
            throw std::runtime_error("Studio HDR exposure error "+std::to_string(error));
        }
        if (diagnostics().profile && (!part || part->done))
            std::fprintf(stderr,"[phong HDR] %zu perspectives, %zu active point lights (%zu with their shadows kept), %zu fixed lights\n",
                views.size(),points.size(),kept,fixed);
        return whole;
    }


    // The slime's tube and drops (the old SlimePhongMesh): drawn with this program's material, lit from the camera side.
    void draw_slime(Target& target, const SlimeGeometry& geometry, int material) {
        if (!slime_ready_) build_slime(material);
        gl_.BindBuffer(GL_TEXTURE_BUFFER,slime_buffers_[3]);
        gl_.BufferData(GL_TEXTURE_BUFFER,GLsizeiptr(sizeof(geometry.poses)),geometry.poses.data(),GL_STREAM_DRAW);
        gl_.ActiveTexture(GL_TEXTURE0+11);
        gl_.BindTexture(GL_TEXTURE_BUFFER,slime_poses_);
        gl_.TexBuffer(GL_TEXTURE_BUFFER,GL_RGBA32F,slime_buffers_[3]);
        gl_.BindFramebuffer(GL_FRAMEBUFFER,target.fbo);
        gl_.Viewport(0,0,SlimeGeometry::width,SlimeGeometry::height);
        gl_.Enable(GL_DEPTH_TEST);
        gl_.DepthMask(GL_TRUE);
        gl_.ClearColor(.018f,.032f,.044f,1.f);
        gl_.Clear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);
        const V3 eye{.20,1.52,5.6};
        const auto mv = eye_view(eye,unit({0.-eye[0],1.35-eye[1],0.-eye[2]}));
        const auto mvp = multiply(camera_projection(double(SlimeGeometry::width)/SlimeGeometry::height,32.),mv);
        gl_.UseProgram(phong_);
        gl_.UniformMatrix4fv(loc(phong_,"uMV"),1,GL_FALSE,mv.data());
        gl_.UniformMatrix4fv(loc(phong_,"uMVP"),1,GL_FALSE,mvp.data());
        integer(phong_,"uLinearOutput",0);
        integer(phong_,"uShadowEnabled",0);
        integer(phong_,"uLiveFirstPoint",0);
        scalar(phong_,"uExposure",1.f);
        // Slot 1 belongs to the house projector: dark. The shot is lit from the camera side, apart from the house sun.
        StudioLight key{}, dark{}, fill{};
        key.color = {.82,1.,.92}; key.intensity = 1.25; key.cone[0] = key.cone[1] = -1.;
        fill.position = {1.6,1.5,2.6}; fill.color = {.48,.83,1.}; fill.intensity = 14.;
        const std::array<StudioLight,3> lights{key,dark,fill};
        upload_light_list(mv,lights.data(),lights.size());
        const auto aimed = direction_of(mv,unit({-.38,.28,1.}));
        gl_.Uniform3f(loc(phong_,"uStudioSunDirection"),float(aimed[0]),float(aimed[1]),float(aimed[2]));
        gl_.Enable(GL_CULL_FACE);
        for (std::size_t mesh = 0; mesh < slime_vaos_.size(); ++mesh) {
            gl_.BindVertexArray(slime_vaos_[mesh]);
            gl_.BindBuffer(GL_DRAW_INDIRECT_BUFFER,slime_buffers_[2]);
            gl_.MultiDrawArraysIndirect(GL_TRIANGLES,reinterpret_cast<const void*>(mesh*sizeof(Draw)),1,0);
        }
        gl_.Disable(GL_CULL_FACE);
        integer(phong_,"uShadowEnabled",1);
        gl_.BindTexture(GL_TEXTURE_BUFFER,pose_texture_);
        gl_.Finish();
        if (const auto error = gl_.GetError(); error != GL_NO_ERROR)
            throw std::runtime_error("Slime mesh OpenGL error "+std::to_string(error));
    }

    // An inventory image (render_inventory_image): the mesh file's groups seen from a corner, display-referred.
    void draw_image(Target& target, const std::vector<std::uint8_t>& file, const std::map<std::string,int>& catalogue) {
        std::size_t at = 0;
        const auto take = [&](void* out, std::size_t n) {
            if (at+n > file.size()) throw std::runtime_error("Incomplete Phong inventory image mesh");
            std::memcpy(out,file.data()+at,n);
            at += n;
        };
        char signature[4]{};
        std::uint32_t groups{};
        take(signature,4);
        take(&groups,4);
        const bool resident = !std::memcmp(signature,"PIR1",4);
        if ((!resident && std::memcmp(signature,"PIM1",4)) || !groups || groups > 32768)
            throw std::runtime_error("Invalid Phong inventory image mesh");
        std::vector<float> points;
        std::vector<Instance> instances;
        std::vector<Draw> draws;
        V3 low{1e30,1e30,1e30}, high{-1e30,-1e30,-1e30};
        if (resident) {
            float bounds[6]{};
            take(bounds,sizeof(bounds));
            for (std::size_t axis = 0; axis < 3; ++axis) {
                low[axis] = bounds[axis];
                high[axis] = bounds[axis+3];
                if (!std::isfinite(low[axis]) || !std::isfinite(high[axis]) || high[axis] < low[axis])
                    throw std::runtime_error("Invalid resident image bounds");
            }
        }
        for (std::uint32_t group = 0; group < groups; ++group) {
            if (resident) {
                std::uint32_t range[3]{};
                M4 transform{};
                take(range,sizeof(range));
                take(transform.data(),sizeof(transform));
                if (!range[1] || range[1]%3 || range[0] > scene_.vertices || range[1] > scene_.vertices-range[0])
                    throw std::runtime_error("Invalid resident image range");
                draws.push_back({range[1],1,range[0],GLuint(instances.size())});
                instances.push_back({transform,GLint(range[2]),0,-1,0});
                continue;
            }
            std::uint32_t length{}, vertices{};
            take(&length,4);
            take(&vertices,4);
            if (!length || length > 256 || !vertices || vertices%3 || points.size()/6+vertices > 1'500'000)
                throw std::runtime_error("Invalid Phong inventory image group");
            std::string material(length,' ');
            take(material.data(),length);
            const auto slot = catalogue.find(material);
            if (slot == catalogue.end()) throw std::runtime_error("Unknown Studio inventory material "+material);
            draws.push_back({vertices,1,GLuint(points.size()/6),GLuint(instances.size())});
            instances.push_back({identity_matrix,slot->second,0,-1,0});
            const auto first = points.size();
            points.resize(first+6*std::size_t(vertices));
            take(points.data()+first,std::size_t(vertices)*6*sizeof(float));
            for (std::size_t vertex = first; vertex < points.size(); vertex += 6)
                for (std::size_t axis = 0; axis < 3; ++axis) {
                    const auto value = double(points[vertex+axis]);
                    if (!std::isfinite(value)) throw std::runtime_error("Invalid Phong inventory vertex");
                    low[axis] = std::min(low[axis],value);
                    high[axis] = std::max(high[axis],value);
                }
        }
        GLuint vao{}, buffers[4]{}, pose_texture{};
        gl_.GenVertexArrays(1,&vao);
        gl_.BindVertexArray(vao);
        gl_.GenBuffers(4,buffers);
        gl_.BindBuffer(GL_ARRAY_BUFFER,resident ? mesh_buffer_ : buffers[0]);
        if (!resident) gl_.BufferData(GL_ARRAY_BUFFER,GLsizeiptr(points.size()*sizeof(float)),points.data(),GL_STREAM_DRAW);
        for (GLuint slot : {0u,1u}) {
            gl_.EnableVertexAttribArray(slot);
            gl_.VertexAttribPointer(slot,3,GL_FLOAT,GL_FALSE,6*sizeof(float),reinterpret_cast<const void*>((resident?mesh_buffer_offset_:0)+slot*3*sizeof(float)));
        }
        gl_.BindBuffer(GL_ARRAY_BUFFER,buffers[1]);
        gl_.BufferData(GL_ARRAY_BUFFER,GLsizeiptr(instances.size()*sizeof(Instance)),instances.data(),GL_STREAM_DRAW);
        instance_attributes();
        const float identity[16]{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
        gl_.BindBuffer(GL_TEXTURE_BUFFER,buffers[2]);
        gl_.BufferData(GL_TEXTURE_BUFFER,sizeof(identity),identity,GL_STREAM_DRAW);
        gl_.ActiveTexture(GL_TEXTURE0+11);
        gl_.GenTextures(1,&pose_texture);
        gl_.BindTexture(GL_TEXTURE_BUFFER,pose_texture);
        gl_.TexBuffer(GL_TEXTURE_BUFFER,GL_RGBA32F,buffers[2]);
        gl_.BindBuffer(GL_DRAW_INDIRECT_BUFFER,buffers[3]);
        gl_.BufferData(GL_DRAW_INDIRECT_BUFFER,GLsizeiptr(draws.size()*sizeof(Draw)),draws.data(),GL_STREAM_DRAW);
        gl_.BindFramebuffer(GL_FRAMEBUFFER,target.fbo);
        gl_.Viewport(0,0,target.width,target.height);
        gl_.Enable(GL_DEPTH_TEST);
        gl_.ClearColor(.035f,.075f,.12f,1.f);
        gl_.Clear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);
        const auto camera = unit({-.7,-.55,-1.});
        const V3 centre{(low[0]+high[0])*.5,(low[1]+high[1])*.5,(low[2]+high[2])*.5};
        const V3 span{high[0]-low[0],high[1]-low[1],high[2]-low[2]};
        const double radius = std::max(.001,std::sqrt(span[0]*span[0]+span[1]*span[1]+span[2]*span[2])*.5);
        const auto view = eye_view({centre[0]-camera[0]*3.*radius,centre[1]-camera[1]*3.*radius,centre[2]-camera[2]*3.*radius},camera);
        // Frame tiny components at a common scale while keeping the Studio near plane.
        auto model_view = view;
        const auto scale = std::max(1.,.5/radius);
        for (std::size_t col = 0; col < 4; ++col) for (std::size_t row = 0; row < 3; ++row) model_view[col*4+row] *= float(scale);
        gl_.UseProgram(phong_);
        gl_.UniformMatrix4fv(loc(phong_,"uMV"),1,GL_FALSE,model_view.data());
        const auto mvp = multiply(camera_projection(double(target.width)/target.height,42.),model_view);
        gl_.UniformMatrix4fv(loc(phong_,"uMVP"),1,GL_FALSE,mvp.data());
        integer(phong_,"uShadowEnabled",0);
        integer(phong_,"uLinearOutput",0);
        scalar(phong_,"uExposure",1.f);
        integer(phong_,"uEnableEmissionDirect",1);
        StudioLight sun{};
        sun.color = {1.,1.,1.}; sun.intensity = 2.; sun.cone[0] = sun.cone[1] = -1.;
        upload_light_list(view,&sun,1);
        gl_.MultiDrawArraysIndirect(GL_TRIANGLES,nullptr,GLsizei(draws.size()),0);
        integer(phong_,"uShadowEnabled",1);
        gl_.Finish();
        gl_.BindTexture(GL_TEXTURE_BUFFER,pose_texture_);
        gl_.DeleteTextures(1,&pose_texture);
        gl_.DeleteBuffers(4,buffers);
        gl_.DeleteVertexArrays(1,&vao);
        if (const auto error = gl_.GetError(); error != GL_NO_ERROR)
            throw std::runtime_error("Inventory image OpenGL error "+std::to_string(error));
    }


private:
    struct LightFields { GLint position, color, power, axis, cone, world, falloff; };
    struct PhongView { V3 eye, direction; double fov, aspect, exposure; V3 up{0.,1.,0.}; bool panorama{}; };
    struct LiveShadows {
        bool sun{}, wall{}, projector{};
        const std::vector<StudioLight>* lights{};
        std::vector<M4> views;
        std::vector<std::uint32_t> masks;   // each view's casters, one bit a placement (empty: every opaque caster)
        Casting casting;                    // what casts in them
    };
    struct ScreenTexture { GLuint id{}; int unit{}, width{}, height{}; GLenum internal{}; bool live{}, uploaded{}; };
    struct Blade { std::string panel; std::size_t instance; float center; int last{}; };
    struct KeyLamp { std::size_t source, instance; GLint off, last; std::array<double,3> rgb{}; };
    struct EmitterSurface { std::size_t instance; std::string profile,group; float gain; };

    GLint loc(GLuint program, const std::string& name) { return gl_.GetUniformLocation(program,name.c_str()); }
    void integer(GLuint program, const char* name, int value) { gl_.Uniform1i(loc(program,name),value); }
    void scalar(GLuint program, const char* name, float value) { gl_.Uniform1f(loc(program,name),value); }
    // The instance record's attributes on the bound array buffer.
    void instance_attributes() {
        for (GLuint col = 0; col < 4; ++col) {
            gl_.EnableVertexAttribArray(8+col);
            gl_.VertexAttribPointer(8+col,4,GL_FLOAT,GL_FALSE,sizeof(Instance),
                                    reinterpret_cast<const void*>(offsetof(Instance,transform)+col*4*sizeof(float)));
            gl_.VertexAttribDivisor(8+col,1);
        }
        for (const auto& [slot,offset] : {std::pair{2u,offsetof(Instance,material)},{12u,offsetof(Instance,pose)},
                                          {13u,offsetof(Instance,phong_segment)},{14u,offsetof(Instance,light_surface)}}) {
            gl_.EnableVertexAttribArray(slot);
            gl_.VertexAttribIPointer(slot,1,GL_INT,sizeof(Instance),reinterpret_cast<const void*>(offset));
            gl_.VertexAttribDivisor(slot,1);
        }
        gl_.VertexAttribI4i(4,0,0,0,0);
        gl_.VertexAttribI4i(5,1,0,0,0);
        gl_.EnableVertexAttribArray(15);
        gl_.VertexAttribPointer(15,1,GL_FLOAT,GL_FALSE,sizeof(Instance),reinterpret_cast<const void*>(offsetof(Instance,emitter_gain)));
        gl_.VertexAttribDivisor(15,1);
    }
    // A texture of this unit's own, bound (the old bind_texture).
    void texture(int unit, GLenum target) {
        GLuint id{};
        gl_.GenTextures(1,&id);
        textures_.push_back(id);
        gl_.ActiveTexture(GL_TEXTURE0+unsigned(unit));
        gl_.BindTexture(target,id);
        bound_ = id;
        if (target == GL_TEXTURE_BUFFER) return;
        gl_.TexParameteri(target,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
        gl_.TexParameteri(target,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        gl_.TexParameteri(target,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        gl_.TexParameteri(target,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    }
    // A screen's texture: linear filtered, empty until its picture arrives.
    void make_screen(Screen which, int unit, int width, int height) {
        make_screen(screens_[std::size_t(which)],unit,width,height);
    }
    void make_screen(ScreenTexture& s, int unit, int width, int height) {
        texture(unit,GL_TEXTURE_2D);
        gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
        gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        s.id = bound_;
        s.unit = unit;
        s.internal = GL_SRGB8_ALPHA8;
        s.width = width;
        s.height = height;
        gl_.TexImage2D(GL_TEXTURE_2D,0,GLint(s.internal),width,height,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);
    }
    void upload(ScreenTexture& s, const std::uint8_t* rgba, int width, int height, bool flip, GLenum internal) {
        gl_.ActiveTexture(GL_TEXTURE0+unsigned(s.unit));
        gl_.BindTexture(GL_TEXTURE_2D,s.id);
        std::vector<std::uint8_t> turned;
        if (flip) {
            turned.resize(std::size_t(width)*std::size_t(height)*4);
            const auto pitch = std::size_t(width)*4;
            for (int y = 0; y < height; ++y) std::memcpy(turned.data()+std::size_t(y)*pitch,rgba+std::size_t(height-1-y)*pitch,pitch);
            rgba = turned.data();
        }
        if (width != s.width || height != s.height || internal != s.internal) {
            gl_.TexImage2D(GL_TEXTURE_2D,0,GLint(internal),width,height,0,GL_RGBA,GL_UNSIGNED_BYTE,rgba);
            s.width = width;
            s.height = height;
            s.internal = internal;
        } else gl_.TexSubImage2D(GL_TEXTURE_2D,0,0,0,width,height,GL_RGBA,GL_UNSIGNED_BYTE,rgba);
    }
    // A package image as a screen's texture (the map console's map, its label), loaded once.
    void screen_from_file(const char* name, int unit, bool srgb) {
        std::vector<std::uint8_t> rgba;
        int w{}, h{};
        // The map console's images are the package's; without them the screen shows black until its picture arrives.
        if (!read_bmp(folder_/name,rgba,w,h)) { rgba.assign(4,0); rgba[3] = 255; w = h = 1; }
        texture(unit,GL_TEXTURE_2D);
        gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
        gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        gl_.TexImage2D(GL_TEXTURE_2D,0,GLint(srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8),w,h,0,GL_RGBA,GL_UNSIGNED_BYTE,rgba.data());
    }
    void mesh_draw_count(unsigned first,unsigned vertices) {
        for (auto* commands : {&opaque_,&alternate_opaque_})
            for (auto& command : *commands) if (command.first == first) command.count = vertices;
        for (auto* commands : {&opaque_instances_,&alternate_opaque_instances_})
            for (auto& [command,source] : *commands) if (command.first == first) command.count = vertices;
        for (auto* commands : {&glass_,&alternate_glass_})
            for (auto& [command,placement] : *commands) if (command.first == first) command.count = vertices;
    }
    void bind_pose_buffer() {
        if(bound_geometry_ && (bound_geometry_->poses.offset || bound_geometry_->poses.buffer==bound_geometry_->mesh.buffer)) {
            GLint alignment{};
            gl_.GetIntegerv(0x919f,&alignment); // GL_TEXTURE_BUFFER_OFFSET_ALIGNMENT
            const auto& poses=bound_geometry_->poses;
            if(!gl_.TexBufferRange || alignment<=0 || poses.offset%std::size_t(alignment))
                throw std::runtime_error("Archive pose view is not a valid GL texture-buffer range");
            gl_.TexBufferRange(GL_TEXTURE_BUFFER,GL_RGBA32F,pose_buffer_,GLintptr(poses.offset),GLsizeiptr(poses.bytes));
        } else gl_.TexBuffer(GL_TEXTURE_BUFFER,GL_RGBA32F,pose_buffer_);
    }
    void upload_poses_buffer(const std::vector<GeometryPose>& poses) {
        gl_.BindBuffer(GL_TEXTURE_BUFFER,pose_buffer_);
        if(uploaded_poses_.size()!=poses.size()) {
            gl_.BufferData(GL_TEXTURE_BUFFER,GLsizeiptr(poses.size()*sizeof(GeometryPose)),poses.data(),GL_DYNAMIC_DRAW);
            ++casters_;
            uploaded_poses_=poses;return;
        }
        for(std::size_t first=0;first<poses.size();) {
            if(poses[first]==uploaded_poses_[first]){++first;continue;}
            auto end=first+1;while(end<poses.size()&&poses[end]!=uploaded_poses_[end])++end;
            for(auto pose=first;pose<end;++pose)++(scene_.avatar_poses.contains(int(pose)) ? avatar_casters_ : casters_);
            gl_.BufferSubData(GL_TEXTURE_BUFFER,GLintptr(first*sizeof(GeometryPose)),GLsizeiptr((end-first)*sizeof(GeometryPose)),poses.data()+first);
            std::copy(poses.begin()+first,poses.begin()+end,uploaded_poses_.begin()+first);first=end;
        }
    }
    // The wall projector's view: the lens looking +z with the film plane parallel to the wall (the old wall_projection).
    static M4 wall_projection(const WallProjector& wall) {
        const double throw_distance = wall.target[2]-wall.lens[2];
        const double fov = 2*std::atan(wall.half[1]/throw_distance)*180/std::numbers::pi;
        auto projection = camera_projection(wall.half[0]/wall.half[1],fov,.15,throw_distance+1.);
        projection[8] = float((wall.lens[0]-wall.target[0])/wall.half[0]);
        projection[9] = float((wall.target[1]-wall.lens[1])/wall.half[1]);
        return multiply(projection,eye_view(wall.lens,{0,0,1}));
    }

    // The mesh's detail: the dense mesh where a placement has one (high) or the base mesh (the old select_mesh_detail).
    void select_mesh_detail(bool high) {
        if (high_detail_ == high) return;
        high_detail_ = high;
        mesh_changed_ = true;
        filter_revision_ = -1.;
        opaque_.swap(alternate_opaque_);
        opaque_instances_.swap(alternate_opaque_instances_);
        glass_.swap(alternate_glass_);
        gl_.BindBuffer(GL_DRAW_INDIRECT_BUFFER,draws_);
        gl_.BufferData(GL_DRAW_INDIRECT_BUFFER,GLsizeiptr(opaque_.size()*sizeof(Draw)),opaque_.data(),GL_STATIC_DRAW);
    }
    // The geometry groups the Camera enabled (its status's mask over the placements): drawn, shadow-casting and glass.
    void sync_geometry_groups() {
        if (!in_.camera.present) return;
        const auto revision = in_.camera.group_revision;
        if (revision == group_revision_) return;
        group_revision_ = revision;
        const auto& mask = in_.camera.group_mask;
        const auto rebuild = [&](auto& output, const auto& source) {
            output.clear();
            for (const auto& [command,id] : source) {
                if (!mask.empty() && id < mask.size() && !mask[id]) continue;
                if (!output.empty() && output.back().first == command.first &&
                    output.back().instance+output.back().instances == command.instance) ++output.back().instances;
                else output.push_back(command);
            }
        };
        rebuild(opaque_,opaque_instances_);
        rebuild(alternate_opaque_,alternate_opaque_instances_);
        gl_.BindBuffer(GL_DRAW_INDIRECT_BUFFER,draws_);
        gl_.BufferData(GL_DRAW_INDIRECT_BUFFER,GLsizeiptr(opaque_.size()*sizeof(Draw)),opaque_.data(),GL_STATIC_DRAW);
        mesh_changed_ = true;
        filter_revision_ = -1.;
        ++casters_;
    }
    // The curtains' first frames are the geometry file's own; their tracks only move them.
    void apply_curtains_to_scene() {}

    // The sun as the heavens say it: the light's direction of travel, its colour after the air and its strength.
    void apply_sky_to_sun() {
        if (!in_.sky) return;
        const auto& sky = *in_.sky;
        if (!sun_base_color_) sun_base_color_ = scene_.lights.front().color;
        const V3 color{(*sun_base_color_)[0]*sky.light_color[0],(*sun_base_color_)[1]*sky.light_color[1],(*sun_base_color_)[2]*sky.light_color[2]};
        for (auto* list : {&scene_.lights,&scene_.grouped}) {
            if (list->empty()) continue;
            list->front().color = color;
            list->front().intensity = sky.light_intensity;
        }
    }
    V3 sun_direction() const {
        if (in_.sky) return {in_.sky->light[0],in_.sky->light[1],in_.sky->light[2]};
        return scene_.sun_direction;
    }
    bool sync_sun() {
        const auto now = sun_direction();
        if (shadow_sun_direction_ == now) return false;
        shadow_sun_direction_ = now;
        sun_ = orthographic_light(scene_.minimum,scene_.maximum,now);
        gl_.UseProgram(phong_);
        gl_.UniformMatrix4fv(loc(phong_,"uShadowMatrices[0]"),1,GL_FALSE,sun_.data());
        return true;
    }
    // The lamps by the poses this draw's geometry has: the archive's borrowed table, else the scene's.
    void sync_lights() {
        pose_lights(scene_,pose_table());
    }
    // What a lamp's shadow picture is of, as it stands now.
    Casting casting() const {
        return {casters_,avatar_casters_,high_detail_,avatar_visibility_ == AvatarVisibility::background};
    }
    double point_shadow_far() const {
        const V3 extent{scene_.maximum[0]-scene_.minimum[0],scene_.maximum[1]-scene_.minimum[1],scene_.maximum[2]-scene_.minimum[2]};
        return std::sqrt(extent[0]*extent[0]+extent[1]*extent[1]+extent[2]*extent[2])+1.;
    }
    void append_point_shadow_views(std::vector<M4>& views, std::span<const StudioLight> lights) const {
        constexpr V3 directions[]{{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
        const auto projection = camera_projection(1.,110.,point_near,point_shadow_far());
        for (const auto& light : lights)
            for (int face = 0; face < 6; ++face) {
                const auto up = face == 2 || face == 3 ? V3{0,0,1} : V3{0,1,0};
                views.push_back(multiply(projection,eye_view(light.position,directions[face],up)));
            }
    }
    // The light's hull and thermal state: uploaded when Light's reading changes. True when the hull's shape moved.
    bool upload_light() {
        const auto next = in_.lighting ? std::optional(surface_of(*in_.lighting)) : std::nullopt;
        if (!next || next == light_surface_) return false;
        const bool changed = !light_surface_ || light_surface_->hull != next->hull || light_surface_->hull_amount != next->hull_amount;
        light_surface_ = next;
        const auto& hull = next->hull;
        gl_.UseProgram(phong_);
        gl_.Uniform3f(loc(phong_,"uLightHull"),float(hull[0]),float(hull[1]),float(hull[2]));
        scalar(phong_,"uLightHullAmount",next->hull_amount);
        scalar(phong_,"uThermalGain",next->gain);
        for (std::size_t i = 0; i < next->temperature.size(); ++i)
            scalar(phong_,("uLightTemperature["+std::to_string(i)+"]").c_str(),next->temperature[i]);
        if (changed) {
            ++casters_;
            gl_.UseProgram(shadow_);
            gl_.Uniform3f(loc(shadow_,"uLightHull"),float(hull[0]),float(hull[1]),float(hull[2]));
            scalar(shadow_,"uLightHullAmount",next->hull_amount);
        }
        return changed;
    }
    // The lights the draw uses and the shadow views to draw them: the budget's selection of the sources by priority, the
    // sun's shadow when the scene, the sun or the geometry's detail changed, the projector's second, the point lights'.
    LiveShadows prepare_live_shadows(bool changed, const PhongView& view, const PhongRasterPlan& plan, int feed,
                                    std::uint64_t level) {
        LiveShadows frame;
        frame.projector = wall_ && screens_[std::size_t(Screen::projector)].uploaded;
        const bool hull_changed = upload_light();
        const bool density_changed = std::exchange(mesh_changed_,false);
        const bool direction_changed = sync_sun();
        // A frame drawn without shadows leaves the sun's map as it was; the next one with them draws it again.
        const bool shadow_changed = changed || hull_changed || density_changed || direction_changed;
        if (shadow_changed) sky_shadow_ready_ = false;
        frame.sun = shadow_changed || sun_owed_;
        sun_owed_ = frame.sun && !passes_.shadows;
        // What casts changed (the sun turning, or a photograph drawn between two frames, is not that): the lamps' shadow
        // pictures are of the casters.
        const auto now = std::chrono::steady_clock::now();
        frame.casting = casting();
        if (!frame.casting.moved_like(casting_seen_)) caster_changed_ = now;
        casting_seen_ = frame.casting;
        whole_at_once_ = feed < 0;
        frame.wall = frame.projector && (frame.sun || !wall_shadow_ready_);
        const auto& lit = in_.lighting;
        const auto limit = std::min<std::size_t>(studio_light_slots,lit && (feed >= 0 || !view.panorama)
            ? std::size_t(lit->lights_limit()) : std::size_t(studio_light_slots));
        const auto revision = lit ? lit->revision() : 0;
        const auto& candidates = scene_.lights.size() > limit && !scene_.grouped.empty() ? scene_.grouped : scene_.lights;
        const auto fixed = std::min(candidates.size(),std::size_t(wall_ ? 2 : 1));
        // The Camera board's reach mask: which point lights can touch the view (asked on port 35, answered on port 31).
        std::span<const double> influence;
        if (candidates.size() > fixed && !view.panorama) {
            const auto points = std::span<const StudioLight>(candidates).subspan(fixed);
            std::vector<LightReading::Value> mixes;
            mixes.reserve(points.size());
            for (const auto& source : points)
                mixes.push_back(in_.lighting ? in_.lighting->value(source.profile,source.group) : LightReading::Value{});
            influence = live_light_mask(points,mixes,view,.055,scene_.far_plane,feed);
        }
        auto importance = candidates.size() > limit && in_.importance ? *in_.importance : std::vector<std::size_t>{};
        const bool sun_power_changed = !preview_lights_.empty() && !candidates.empty() &&
                                       (preview_lights_.front().intensity != candidates.front().intensity ||
                                        preview_lights_.front().color != candidates.front().color);
        if (preview_mix_revision_ != revision || preview_light_limit_ != limit || preview_emissive_order_ != importance ||
            sun_power_changed || preview_empty_ || preview_passes_!=plan.passes || preview_pose_revision_!=scene_.light_revision ||
            !std::ranges::equal(preview_influence_mask_,influence)) {
            preview_pose_revision_=scene_.light_revision;
            preview_passes_=plan.passes;
            preview_empty_ = false;
            preview_mix_revision_ = revision;
            preview_light_limit_ = limit;
            preview_emissive_order_ = std::move(importance);
            preview_influence_mask_.assign(influence.begin(),influence.end());
            auto selected = candidates;
            // The camera plan carries full catalogue indices. A grouped light
            // survives if one of its registered pieces sees the view. Apply
            // reach and visibility together before priority and the panel cap.
            if (!influence.empty() || !plan.passes.empty()) {
                std::size_t index{};
                selected.erase(std::remove_if(selected.begin()+std::ptrdiff_t(fixed),selected.end(),
                    [&](const StudioLight& lamp) {
                        const auto point=index++;
                        if (!influence.empty() && influence[point]==0.) return true;
                        if (plan.passes.empty()) return false;
                        // The Camera board judged the lamps where they were built, and with what moves standing where it was
                        // built: one on a body that moves stays, also while it stands there.
                        if (lamp.pose) return false;
                        if (&candidates==&scene_.lights)
                            return !std::ranges::binary_search(plan.passes,point+fixed);
                        return std::ranges::none_of(plan.passes,[&](auto id) {
                            return id>=fixed && id<scene_.lights.size() && scene_.lights[id].group==lamp.group &&
                                   scene_.lights[id].profile==lamp.profile;
                        });
                    }),selected.end());
            }
            const auto first_point = selected.begin()+std::ptrdiff_t(fixed);
            for (auto light = first_point; light != selected.end(); ++light)
                light->priority = lit ? lit->value(light->profile,light->group).priority : 0.;
            // Importance orders the emissive groups; the group a light belongs to ranks by its place in that order.
            std::map<std::string_view,std::size_t> rank;
            for (std::size_t i = 0; i < preview_emissive_order_.size(); ++i) {
                const auto group = preview_emissive_order_[i];
                if (group < in_.group_names.size()) rank.emplace(in_.group_names[group],i);
            }
            const auto order = [&](std::string_view group) {
                const auto match = rank.find(group);
                return match == rank.end() ? rank.size() : match->second;
            };
            // The Camera board's order is of lamps where they were built. One on a body that moves ranks by the light it gives who
            // looks, in powers of two so that a step does not choose anew, and one that gives nearly none has no claim.
            const auto given = [&](const StudioLight& lamp) {
                if (!lamp.pose) return 0;
                double square = .04;
                for (std::size_t i = 0; i < 3; ++i) square += (lamp.position[i]-view.eye[i])*(lamp.position[i]-view.eye[i]);
                const double power = lamp.intensity*lamp.intensity_gain/square;
                return square < 400. && power > 0. ? 64+std::clamp(int(std::floor(std::log2(power))),-63,63) : -1;
            };
            std::stable_sort(first_point,selected.end(),[&](const auto& a, const auto& b) {
                if (a.priority != b.priority) return a.priority > b.priority;
                if (const int x = given(a), y = given(b); x != y) return x > y;
                return order(a.group) < order(b.group);
            });
            if (selected.size() > limit) selected.resize(limit);
            // Only another choice of lamps invalidates all the shadow layers; a lamp that its pose moved owes its own six.
            if (!std::equal(selected.begin(),selected.end(),preview_lights_.begin(),preview_lights_.end(),
                            [](const StudioLight& a, const StudioLight& b) {
                                return a.pose == b.pose && (a.pose ? a.built_position == b.built_position : a.position == b.position);
                            }))
                live_sources_valid_ = false;
            else for (std::size_t i = fixed; i < selected.size(); ++i)
                if (selected[i].position != preview_lights_[i].position) live_moved_.insert(i-fixed);
            preview_lights_ = std::move(selected);
        }
        frame.lights = &preview_lights_;
        if (diagnostics().profile)
            std::fprintf(stderr,"[light profile] feed=%d selected=%zu passes=%zu reach=%zu shadows=%d full=%d point_maps=%zu level=%llu shader=%d\n",
                feed,preview_lights_.size(),plan.passes.size(),influence.size(),int(passes_.shadows),int(panel_.full_shadows),
                passes_.shadows && panel_.full_shadows && loc(phong_,"uLiveFirstPoint")>=0 && preview_lights_.size()>fixed ?
                    6*(preview_lights_.size()-fixed):size_t(0),static_cast<unsigned long long>(level),
                live_ ? panel_.shader : int(phong_shader_studio));
        if (!passes_.shadows) {
            frame.sun = frame.wall = false;
            return frame;
        }
        if (frame.sun) frame.views.push_back(sun_);
        if (frame.wall) frame.views.push_back(*wall_);
        const auto first = std::size_t(wall_ ? 2 : 1);
        const auto points = preview_lights_.size() > first ? std::span(preview_lights_).subspan(first) : std::span<const StudioLight>{};
        // Marble Studio Phong reads these pictures and a live shader does not: while one draws the feed they are not
        // drawn, and the next Studio frame finds them of other casters if anything moved meanwhile.
        const bool studio_draws = !live_ || panel_.shader == phong_shader_studio;
        // Keep the complete map during motion and refresh it when casters settle; another detail of the same casters is
        // drawn at once.
        if (studio_draws && panel_.full_shadows && !points.empty() && loc(phong_,"uLiveFirstPoint") >= 0 &&
            (!live_sources_valid_ || (live_casting_ != frame.casting &&
             (live_casting_.moved_like(frame.casting) || now-caster_changed_ >= std::chrono::milliseconds(150)))))
            append_point_shadow_views(frame.views,points);
        frame.masks = shadow_masks(frame.views);
        return frame;
    }
    // The Camera board's light influence mask for the point lights and the view (the old ViewRack::live_light_mask): the order
    // is posted when the lights or the view changed; the mask is the answer to the newest order that changed a light, once it
    // is in and fits; until then, none (every light stays).
    std::span<const double> live_light_mask(std::span<const StudioLight> sources, const std::vector<LightReading::Value>& mixes,
                                            const PhongView& view, double near_plane, double far_plane, int feed) {
        if (sources.empty() || sources.size() != mixes.size()) return {};
        std::vector<double> key{view.eye[0],view.eye[1],view.eye[2],view.direction[0],view.direction[1],view.direction[2],view.fov,
                                view.aspect,near_plane,far_plane};
        key.reserve(key.size()+sources.size()*9);
        for (std::size_t i = 0; i < sources.size(); ++i) {
            const auto& light = sources[i];
            key.insert(key.end(),{light.position[0],light.position[1],light.position[2],light.color[0],light.color[1],light.color[2],
                                  light.intensity,light.intensity_gain*mixes[i].intensity,mixes[i].falloff});
        }
        // The camera has one return wire. Tag its requests by feed, so a
        // delayed studio answer can never cull the player's lights or vice versa.
        const auto index=std::size_t(std::clamp(feed+1,0,2));
        auto& lane=reach_[index];
        if (!in_.light_reply.empty()) {
            const auto serial=std::uint64_t(in_.light_reply.back());
            auto& reply=reach_[serial%reach_.size()];
            if (serial>reply.received && serial>=reply.first && serial<=reply.serial) {
                reply.mask.assign(in_.light_reply.begin(),in_.light_reply.end()-1);
                reply.received=serial;
            }
            in_.light_reply.clear();
        }
        if (key!=lane.key) {
            constexpr std::size_t header=10;
            // The mask stands while only posed lamps' places change (the first three of a lamp's nine words).
            bool other = key.size()!=lane.key.size();
            for (std::size_t j=header; !other && j<key.size(); ++j)
                other = key[j]!=lane.key[j] && !((j-header)%9<3 && sources[(j-header)/9].pose);
            if (other) {
                lane.mask.clear();
                lane.first=lane.serial+1;
            }
            lane.key=std::move(key);
            lane.pending=true;
        }
        // Hold the first unsent request through pressure. Coalesce newer
        // camera poses upstream of that wire, never overwrite another feed.
        if (lane.pending && in_.light_order.empty()) {
            lane.serial=++light_serial_*reach_.size()+index;
            in_.light_order.assign({camera_order_light,double(lane.serial)});
            in_.light_order.insert(in_.light_order.end(),lane.key.begin(),lane.key.end());
            lane.pending=false;
        }
        if (lane.mask.size()!=sources.size()) return {};
        return lane.mask;
    }
    // The Camera board's shadow caster masks for these views (the old ViewRack::shadow_casters): the order is posted once per
    // set of views; until the reply for exactly these views is in, none (every opaque draw casts).
    std::vector<std::uint32_t> shadow_masks(const std::vector<M4>& views) {
        if (views.empty()) return {};
        std::vector<double> key;
        key.reserve(views.size()*16);
        for (const auto& view : views) key.insert(key.end(),view.begin(),view.end());
        if (key != shadow_key_ || shadow_groups_ != in_.camera.group_revision) {
            shadow_key_ = std::move(key);
            shadow_groups_ = in_.camera.group_revision;
            in_.shadow_order.assign({camera_order_shadow,double(++shadow_serial_)});
            in_.shadow_order.insert(in_.shadow_order.end(),shadow_key_.begin(),shadow_key_.end());
        }
        if (!in_.shadow_reply.empty()) {
            shadow_received_ = std::uint64_t(in_.shadow_reply.back());
            shadow_words_.assign(in_.shadow_reply.begin(),in_.shadow_reply.end()-1);
            in_.shadow_reply.clear();
        }
        const auto stride = (scene_.placements.size()+31)/32;
        if (shadow_received_ != shadow_serial_ || stride == 0 || shadow_words_.size() != views.size()*stride) return {};
        std::vector<std::uint32_t> masks;
        masks.reserve(shadow_words_.size());
        for (const double word : shadow_words_) masks.push_back(static_cast<std::uint32_t>(word));
        return masks;
    }
    std::span<const std::uint32_t> caster_mask(const std::vector<std::uint32_t>& masks, std::size_t view) const {
        if (masks.empty()) return {};
        const auto words = (scene_.placements.size()+31)/32;
        return std::span<const std::uint32_t>(masks).subspan(view*words,words);
    }
    void update_live_shadows(const LiveShadows& frame, std::size_t first_view) {
        const auto& lights = *frame.lights;
        const std::size_t first = wall_ ? 2 : 1;
        const auto points = lights.size() > first ? std::span(lights).subspan(first) : std::span<const StudioLight>{};
        const int layers = int(6*points.size());
        if (panel_.full_shadows && layers > 0 && loc(phong_,"uLiveFirstPoint") >= 0) {
            if (!live_sources_valid_) {
                if (!live_shadow_texture_) gl_.GenTextures(1,&live_shadow_texture_);
                shadow_atlas(live_shadow_texture_,live_shadow_unit,mesh_shadow_size,layers);
                if (gl_.GetError() != GL_NO_ERROR) throw std::runtime_error("Cannot allocate live Phong point shadows");
                live_sources_valid_ = true;
            }
            if (first_view < frame.views.size()) {
                for (std::size_t i = first_view; i < frame.views.size(); ++i)
                    shadow_pass(frame.views[i],int(i-first_view),caster_mask(frame.masks,i),live_shadow_texture_,mesh_shadow_size);
                live_casting_ = frame.casting;
                lamp_shadow_passes_ += frame.views.size()-first_view;
            } else for (const auto lamp : live_moved_) {
                // Only the lamps that moved, every caster, while the rest keep their pictures.
                if (lamp >= points.size()) continue;
                std::vector<M4> views;
                append_point_shadow_views(views,points.subspan(lamp,1));
                for (std::size_t face = 0; face < views.size(); ++face)
                    shadow_pass(views[face],int(6*lamp+face),{},live_shadow_texture_,mesh_shadow_size);
                lamp_shadow_passes_ += views.size();
            }
            live_moved_.clear();
            gl_.UseProgram(phong_);
            integer(phong_,"uLiveFirstPoint",int(first));
            scalar(phong_,"uLiveShadowTexel",1.f/mesh_shadow_size);
            gl_.Uniform2f(loc(phong_,"uLiveShadowPlanes"),float(point_near),float(point_shadow_far()));
        } else {
            gl_.UseProgram(phong_);
            integer(phong_,"uLiveFirstPoint",0);
        }
    }
    // The point lights' shadow maps of a full HDR capture, one array for each group of lights a pass takes. They do not
    // depend on the eye, so they stay for the next capture until a light or something that casts has changed.
    struct CaptureShadows {
        GLuint texture{};
        int size{};
        std::vector<M4> views;
        std::uint64_t casters{}, avatar_casters{};
        AvatarVisibility avatars{AvatarVisibility::all};
    };
    GLuint capture_shadows(std::size_t group, std::span<const StudioLight> lights, int size, std::size_t& kept) {
        if (capture_shadows_.size()<=group) capture_shadows_.resize(group+1);
        auto& held=capture_shadows_[group];
        std::vector<M4> views;
        append_point_shadow_views(views,lights);
        const auto avatars=avatar_visibility_==AvatarVisibility::background ? 0 : avatar_casters_;
        if (held.texture && held.size==size && held.views==views && held.casters==casters_ && held.avatar_casters==avatars &&
            held.avatars==avatar_visibility_) {
            kept+=lights.size();
            return held.texture;
        }
        if (!held.texture) gl_.GenTextures(1,&held.texture);
        if (held.size!=size || held.views.size()!=views.size()) shadow_atlas(held.texture,24,size,int(views.size()));
        held.views.clear();
        const auto masks=shadow_masks(views);
        for (std::size_t i=0;i<views.size();++i)
            shadow_pass(views[i],int(i),caster_mask(masks,i),held.texture,size);
        held.size=size;
        held.views=std::move(views);
        held.casters=casters_;
        held.avatar_casters=avatars;
        held.avatars=avatar_visibility_;
        return held.texture;
    }
    void shadow_atlas(GLuint texture, int unit, int size, int layers) {
        gl_.ActiveTexture(GL_TEXTURE0+unsigned(unit));
        gl_.BindTexture(GL_TEXTURE_2D_ARRAY,texture);
        gl_.TexImage3D(GL_TEXTURE_2D_ARRAY,0,GLint(GL_DEPTH_COMPONENT24),size,size,layers,0,GL_DEPTH_COMPONENT,GL_UNSIGNED_INT,nullptr);
        gl_.TexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
        gl_.TexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        gl_.TexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        gl_.TexParameteri(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    }
    // One shadow view of the opaque draws (the old shadow_pass): every opaque caster, or those the Camera board's mask lets cast.
    void shadow_pass(const M4& matrix, int layer, std::span<const std::uint32_t> casters = {}, GLuint texture = 0,
                     int size = fixed_shadow_size) {
        ++shadow_passes_;
        if (!casters.empty()) ++masked_passes_;
        gl_.BindVertexArray(vao_);
        GLsizei count = GLsizei(opaque_.size());
        if (casters.empty() && avatar_visibility_!=AvatarVisibility::background) gl_.BindBuffer(GL_DRAW_INDIRECT_BUFFER,draws_);
        else {
            // Only the placements the Camera board's mask lets cast, their draws joined where they run on.
            caster_draws_.clear();
            for (const auto& [command,source] : opaque_instances_) {
                if ((!casters.empty() && !(casters[source/32] & (std::uint32_t{1} << (source%32)))) ||
                    !group_enabled(source) || (avatar_visibility_==AvatarVisibility::background && !avatar_color_visible(source))) continue;
                if (!caster_draws_.empty() && caster_draws_.back().first == command.first &&
                    caster_draws_.back().instance+caster_draws_.back().instances == command.instance)
                    ++caster_draws_.back().instances;
                else caster_draws_.push_back(command);
            }
            if (!shadow_draws_) gl_.GenBuffers(1,&shadow_draws_);
            gl_.BindBuffer(GL_DRAW_INDIRECT_BUFFER,shadow_draws_);
            gl_.BufferData(GL_DRAW_INDIRECT_BUFFER,GLsizeiptr(caster_draws_.size()*sizeof(Draw)),caster_draws_.data(),GL_STREAM_DRAW);
            count = GLsizei(caster_draws_.size());
        }
        gl_.BindFramebuffer(GL_FRAMEBUFFER,fbo_);
        gl_.FramebufferTextureLayer(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,texture ? texture : shadow_texture_,0,layer);
        gl_.Viewport(0,0,size,size);
        gl_.Clear(GL_DEPTH_BUFFER_BIT);
        gl_.UseProgram(shadow_);
        gl_.UniformMatrix4fv(loc(shadow_,"uMVP"),1,GL_FALSE,matrix.data());
        gl_.ActiveTexture(GL_TEXTURE0+11);
        gl_.BindTexture(GL_TEXTURE_BUFFER,pose_texture_);
        bind_pose_buffer();
        gl_.Enable(GL_POLYGON_OFFSET_FILL);
        gl_.PolygonOffset(2.f,4.f);
        if (count) gl_.MultiDrawArraysIndirect(GL_TRIANGLES,nullptr,count,0);
        draw_subject();
        gl_.Disable(GL_POLYGON_OFFSET_FILL);
    }
    // The blades of the transfer switches and the key lamps' materials follow their cables' state (the old upload_poses).
    void apply_effects() {
        gl_.UseProgram(phong_);
        integer(phong_,"uUseEmitterGain",1);
        for (auto& source:emitter_surfaces_) {
            double gain=in_.lighting?in_.lighting->value(source.profile,source.group).intensity:1.;
            if (const auto level=in_.light_levels.find(source.group);level!=in_.light_levels.end()) gain*=level->second;
            const float value=float(gain);
            if (value==source.gain) continue;
            gl_.BindBuffer(GL_ARRAY_BUFFER,instances_buffer_);
            gl_.BufferSubData(GL_ARRAY_BUFFER,GLintptr(source.instance*sizeof(Instance)+offsetof(Instance,emitter_gain)),sizeof(value),&value);
            instances_[source.instance].emitter_gain=value;
            source.gain=value;
        }
        for (auto& blade : throws_) {
            const auto found = in_.supply.find(blade.panel);
            const int position = found == in_.supply.end() ? 0 : found->second;
            if (position == blade.last) continue;
            const float y = blade.center+float(position)*.026f;
            gl_.BindBuffer(GL_ARRAY_BUFFER,instances_buffer_);
            gl_.BufferSubData(GL_ARRAY_BUFFER,GLintptr(blade.instance*sizeof(Instance)+offsetof(Instance,transform)+13*sizeof(float)),sizeof(y),&y);
            blade.last = position;
            ++casters_;
        }
        for (auto& lamp : key_lamps_) {
            const auto& led = scene_.hal_indicators.at(lamp.source);
            GLint material = lamp.off;
            const auto found = in_.lamps.find(led.first);
            if (found != in_.lamps.end() && found->second[0] != 0.) {
                const std::array<double,3> rgb{found->second[1],found->second[2],found->second[3]};
                if (std::max({rgb[0],rgb[1],rgb[2]}) > 0.) material = led.second;
                if (material == led.second && rgb != lamp.rgb) {
                    std::array<float,3> radiance{};
                    for (std::size_t i = 0; i < 3; ++i) radiance[i] = float(rgb[i])*lamp_radiance_[i];
                    gl_.ActiveTexture(GL_TEXTURE0);
                    gl_.BindTexture(GL_TEXTURE_2D,lamp_pbr_);
                    const auto start = led.second*16+8;
                    gl_.TexSubImage2D(GL_TEXTURE_2D,0,start%256,start/256,3,1,GL_RED,GL_FLOAT,radiance.data());
                    if (live_) live_glow(std::size_t(led.second),radiance);
                    lamp.rgb = rgb;
                }
            }
            if (material == lamp.last) continue;
            gl_.BindBuffer(GL_ARRAY_BUFFER,instances_buffer_);
            gl_.BufferSubData(GL_ARRAY_BUFFER,GLintptr(lamp.instance*sizeof(Instance)+offsetof(Instance,material)),sizeof(material),&material);
            lamp.last = material;
        }
    }
    // The Phong LED digits, from the panel's record (the old prepare_phong_display).
    void prepare_phong_display() {
        if (scene_.phong_led < 0) return;
        for (std::size_t i = 0; i < in_.digits.size(); ++i)
            integer(phong_,("uPhongDigits["+std::to_string(i)+"]").c_str(),in_.digits[i]);
    }
    // The monitors the shader paints from the pictures that arrived: the digits, the console's crop, the map's player.
    void prepare_displays() {
        gl_.UseProgram(phong_);
        prepare_phong_display();
        if (scene_.monitor) {
            if (scene_.monitor->roster) {
                gl_.Uniform4f(loc(phong_,"uMonitorCrop"),float(in_.console_view[0]),float(in_.console_view[1]),
                              float(in_.console_view[2]),float(in_.console_view[3]));
                gl_.Uniform2f(loc(phong_,"uMonitorInset"),float(in_.console_inset[0]),float(in_.console_inset[1]));
            } else gl_.Uniform2f(loc(phong_,"uMonitorPlayer"),float(in_.player_pixel[0]),float(in_.player_pixel[1]));
        }
        // The screens' units hold their pictures for this draw.
        if (wall_) integer(phong_,"uWallLiveVideo",screens_[std::size_t(Screen::projector)].live);
        if (scene_.lab_tv) integer(phong_,"uLabTvEnabled",screens_[std::size_t(Screen::lab_tv)].uploaded);
        for (const auto which : {Screen::console_overlay,Screen::console_roster,Screen::blueprint,Screen::light_profile,
                                 Screen::hdr_linear,Screen::hdr_display,Screen::projector,Screen::lab_tv}) {
            const auto& s = screens_[std::size_t(which)];
            if (!s.id) continue;
            gl_.ActiveTexture(GL_TEXTURE0+unsigned(s.unit));
            gl_.BindTexture(GL_TEXTURE_2D,s.id);
        }
    }
    // upload_lights: the sun's direction in view space, then each source's position, colour, power, axis and cone, each at
    // Light's mix (intensity, falloff) for its profile and group.
    std::size_t upload_lights(const M4& view, bool project_wall, std::span<const StudioLight> fixed, std::span<const StudioLight> mesh) {
        const auto sun = direction_of(view,{-sun_direction()[0],-sun_direction()[1],-sun_direction()[2]});
        gl_.Uniform3f(loc(phong_,"uStudioSunDirection"),float(sun[0]),float(sun[1]),float(sun[2]));
        const auto count = fixed.size()+mesh.size();
        if (count > fields_.size()) throw std::runtime_error("Studio Phong light batch exceeds the shader array");
        integer(phong_,"uNumLights",int(count));
        const auto xyz = [&](GLint at, const V3& v) { gl_.Uniform3f(at,float(v[0]),float(v[1]),float(v[2])); };
        std::size_t active{};
        for (std::size_t i = 0; i < count; ++i) {
            const auto& light = i < fixed.size() ? fixed[i] : mesh[i-fixed.size()];
            auto mix = in_.lighting ? in_.lighting->value(light.profile,light.group) : LightReading::Value{};
            mix.intensity *= light.intensity_gain;
            if (const auto level = in_.light_levels.find(light.group); level != in_.light_levels.end()) mix.intensity *= level->second;
            const auto& f = fields_[i];
            const auto power = wall_ && i == 1 && !project_wall ? 0.f : float(light.intensity);
            if (power > 0.f && mix.intensity > 0. && (light.color[0] != 0. || light.color[1] != 0. || light.color[2] != 0.)) ++active;
            xyz(f.position,point_of(view,light.position));
            xyz(f.color,V3{light.color[0]*mix.intensity,light.color[1]*mix.intensity,light.color[2]*mix.intensity});
            xyz(f.axis,direction_of(view,light.axis));
            gl_.Uniform1f(f.power,power);
            gl_.Uniform2f(f.cone,float(light.cone[0]),float(light.cone[1]));
            xyz(f.world,light.position);
            gl_.Uniform1f(f.falloff,float(mix.falloff));
        }
        return active;
    }
    // The glass behind the opaque draws, far to near, those the plan and the group mask let through.
    bool group_enabled(std::size_t source) const {
        const auto& groups = in_.camera.group_mask;
        return !in_.camera.present || groups.empty() || (source < groups.size() && groups[source] != 0.);
    }
    GLsizei prepare_glass(const PhongRasterPlan& plan, const V3& eye, const V3& forward) {
        std::vector<std::pair<double,Draw>> keyed;
        keyed.reserve(glass_.size());
        for (const auto& [command,p] : glass_) {
            if (!group_enabled(p.source) || !avatar_color_visible(p.source) || (plan.present && plan.visible[p.source] == 0.)) continue;
            const auto& pose=bound_geometry_?bound_cpu_poses_[std::size_t(p.pose)]:scene_.poses[std::size_t(p.pose)];
            const auto center = point_of(pose,point_of(p.transform,p.center));
            keyed.emplace_back((center[0]-eye[0])*forward[0]+(center[1]-eye[1])*forward[1]+(center[2]-eye[2])*forward[2],command);
        }
        for (const auto& [command,center] : subject_glass_)
            keyed.emplace_back((center[0]-eye[0])*forward[0]+(center[1]-eye[1])*forward[1]+(center[2]-eye[2])*forward[2],command);
        std::stable_sort(keyed.begin(),keyed.end(),[](const auto& a, const auto& b) { return a.first > b.first; });
        std::vector<Draw> sorted;
        sorted.reserve(keyed.size());
        for (const auto& key : keyed) sorted.push_back(key.second);
        gl_.BindBuffer(GL_DRAW_INDIRECT_BUFFER,glass_draws_);
        gl_.BufferData(GL_DRAW_INDIRECT_BUFFER,GLsizeiptr(sorted.size()*sizeof(Draw)),sorted.data(),GL_STREAM_DRAW);
        return GLsizei(sorted.size());
    }
    void draw_materials(const PhongRasterPlan& plan, GLsizei glass_count) {
        const auto& color_draws = filtered_draws(plan) ? visible_ : opaque_;
        if (diagnostics().profile && plan.present) {
            std::size_t instances{}, vertices{}, total{};
            for (const auto& command : color_draws) {
                instances += command.instances;
                vertices += std::size_t(command.count)*command.instances;
            }
            for (const auto& item : opaque_instances_) total += item.first.count;
            const auto allowed = std::count_if(plan.visible.begin(),plan.visible.end(),[](double v){return v != 0.;});
            std::fprintf(stderr,"[geometry profile] feed=%d filtered=%d sampled=%d revision=%.0f mask=%zu/%zu opaque=%zu/%zu vertices=%zu/%zu glass=%d/%zu commands=%zu shadows_masked=%d/%d\n",
                         last_feed_,int(plan.filtered),int(plan.sampled),plan.revision,std::size_t(allowed),plan.visible.size(),
                         instances,opaque_instances_.size(),vertices,total,int(glass_count),glass_.size(),color_draws.size(),
                         masked_passes_,shadow_passes_);
        }
        gl_.BindBuffer(GL_DRAW_INDIRECT_BUFFER,filtered_draws(plan) ? visible_draws_ : draws_);
        integer(phong_,"uEnableEmissionDirect",passes_.emission);
        if (!color_draws.empty()) gl_.MultiDrawArraysIndirect(GL_TRIANGLES,nullptr,GLsizei(color_draws.size()),0);
        draw_subject();
        integer(phong_,"uEnableEmissionDirect",0);
        if (panel_view_) {
            const auto at = *panel_view_;
            panel_view_.reset();
            draw_panels(at.mvp,at.eye,at.exposure,at.linear);
            gl_.UseProgram(phong_);
        }
        if (!glass_count) return;
        gl_.BindBuffer(GL_DRAW_INDIRECT_BUFFER,glass_draws_);
        gl_.Enable(GL_BLEND);
        gl_.BlendFunc(GL_ONE,GL_ONE_MINUS_SRC_ALPHA);
        gl_.DepthMask(0);
        gl_.MultiDrawArraysIndirect(GL_TRIANGLES,nullptr,glass_count,0);
        gl_.DepthMask(GL_TRUE);
        gl_.Disable(GL_BLEND);
    }

    // The atlas is made only on page changes. Paint it in 16 px point sprites
    // against the existing depth buffer. No mesh, shadow caster or map placement.
    void draw_signs(const navigation::Signs& page,const M4& m,int width,int height) {
        constexpr int w=208,h=64;
        if (!sign_program_) {
            sign_program_=std::make_unique<Prog>(gl_,R"(#version 430 core
uniform vec4 rect;
uniform vec2 viewport;
uniform float depth;
void main(){
    int columns=int(rect.z)/16;
    vec2 xy=rect.xy+vec2(gl_VertexID%columns,gl_VertexID/columns)*16.+8.;
    gl_Position=vec4(2.*xy/viewport-1.,depth,1.);
    gl_PointSize=16.;
})",R"(#version 430 core
uniform vec4 rect;
uniform int panel;
uniform sampler2D atlas;
out vec4 color;
void main(){
    ivec2 uv=ivec2((gl_FragCoord.xy-rect.xy)*vec2(208.,64.)/rect.zw);
    uv.y=64*(panel+1)-1-uv.y;
    color=texelFetch(atlas,uv,0);
    if(color.a<.5) discard;
})");
            gl_.GenTextures(1,&sign_texture_);
        }
        GLint unit{},previous{};
        gl_.GetIntegerv(0x84E0,&unit); // GL_ACTIVE_TEXTURE
        gl_.ActiveTexture(GL_TEXTURE0);
        gl_.GetIntegerv(0x8069,&previous); // GL_TEXTURE_BINDING_2D
        gl_.BindTexture(GL_TEXTURE_2D,sign_texture_);
        if (std::memcmp(&atlas_page_,&page,sizeof(page))) {
            atlas_page_=page;
            using Pixel=std::array<unsigned char,4>;
            std::vector<Pixel> pixels(w*h*page.count);
            constexpr Pixel navy{13,34,51,255}, gold{255,200,68,255}, white{245,250,255,255};
            for (int i=0;i<page.count;++i) {
                const auto& sign=page.panels[i];
                auto fill=[&](int x,int y,int right,int bottom,Pixel ink){
                    for (int j=y;j<bottom;++j)
                        std::fill_n(pixels.data()+(i*h+j)*w+x,right-x,ink);
                };
                auto text=[&](int x,int y,auto& name,int maxWidth,Pixel ink) {
                    std::string str(name,std::find(std::begin(name),std::end(name),'\0'));
                    for (auto& c:str) if (c<32 || c>126) c=' ';
                    while (!str.empty() && stb_easy_font_width(str.data())>maxWidth) str.pop_back();
                    struct V { float x,y,z; unsigned char color[4]; };
                    std::array<V,2048> buf;
                    const int n=stb_easy_font_print(float(x),float(y),str.data(),nullptr,buf.data(),sizeof(buf));
                    for (int k=0;k<n;++k) {
                        const auto* v=&buf[4*k];
                        fill(int(v[0].x),int(v[0].y),int(v[2].x),int(v[2].y),ink);
                    }
                };
                const int top=sign.onward[0].name[0]?0:20;
                fill(0,top,w,h-top,navy);
                fill(0,top,4,h-top,gold);
                text(12,top+7,sign.heading,187,gold);
                if (top) continue;
                fill(12,20,198,21,Pixel{72,99,118,255});
                for (int j=0;j<3;++j) {
                    const auto& dest=sign.onward[j];
                    if (!dest.name[0]) continue;
                    char metres[16]{};
                    std::snprintf(metres,sizeof(metres),"%.0f m",dest.metres);
                    text(12,25+j*13,dest.name,142,white);
                    text(198-std::min(40,stb_easy_font_width(metres)),25+j*13,metres,40,gold);
                }
            }
            gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
            gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
            gl_.TexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,w,h*page.count,0,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());
        }
        auto& prog=*sign_program_;
        gl_.UseProgram(prog.id);
        prog.integer("atlas",0);
        gl_.Uniform2f(prog.location("viewport"),float(width),float(height));
        gl_.Enable(GL_PROGRAM_POINT_SIZE);
        gl_.DepthMask(GL_FALSE);
        for (int i=0;i<page.count;++i) {
            const auto& p=page.panels[i].threshold;
            auto project=[&](int k){return m[k]*p[0]+m[k+4]*(p[1]+1.73)+m[k+8]*p[2]+m[k+12];};
            const double z=project(3);
            if (z<.21 || z>15.) continue;
            // Whole pixels for each of the sign's, so a frame drawn smaller has signs as large or larger, and legible.
            const int scale=int(std::ceil((height>=640*drawn_size_ && z<4. ? 2 : 1)*drawn_size_));
            const int x=int(std::round((1.+project(0)/z)*width*.5))-w*scale/2;
            const int y=int(std::round((1.+project(1)/z)*height*.5))-h*scale/2;
            if (x+w*scale<=0 || y+h*scale<=0 || x>=width || y>=height) continue;
            gl_.Uniform4f(prog.location("rect"),float(x),float(y),float(w*scale),float(h*scale));
            // Place the ink just ahead of the door leaf, behind nearer obstructions.
            prog.scalar("depth",float(project(2)/z-.11*(1./(z-.14)-1./z)));
            prog.integer("panel",i);
            gl_.DrawArrays(GL_POINTS,0,(w*scale/16)*(h*scale/16));
        }
        gl_.DepthMask(GL_TRUE);
        gl_.Disable(GL_PROGRAM_POINT_SIZE);
        gl_.BindTexture(GL_TEXTURE_2D,previous);
        gl_.ActiveTexture(unit);
        gl_.UseProgram(phong_);
    }

    void draw_frame(Target& target, int width, int height, const LiveShadows& shadows, const PhongRasterPlan& plan,
                    const PhongView& camera, bool blur, bool linear, const navigation::Signs* signs) {
        gl_.BindVertexArray(vao_);
        gl_.Enable(GL_DEPTH_TEST);
        const bool project_wall = shadows.projector;
        const auto& passes = passes_;
        const bool sky_light = passes.sky && passes.skylight && passes.lighting && in_.sky_texture && in_.sky;
        if (passes.shadows && sky_light && !sky_shadow_ready_) {
            // The sky's top-down map: what has open sky above it, redrawn with the sun's map.
            draw_sky_shadow();
        }
        std::size_t first_view{};
        if (shadows.sun) {
            shadow_pass(sun_,0,caster_mask(shadows.masks,first_view));
            wall_shadow_ready_ = false;
            ++first_view;
        }
        apply_effects();
        if (shadows.wall) {
            shadow_pass(*wall_,1,caster_mask(shadows.masks,first_view));
            wall_shadow_ready_ = true;
            ++first_view;
        }
        const auto& live_lights = *shadows.lights;
        const auto fixed = std::min<std::size_t>(wall_ ? 2 : 1,live_lights.size());
        const bool live_draws = live_ && panel_.shader != phong_shader_studio;
        if (passes.shadows && !live_draws) update_live_shadows(shadows,first_view);
        stamp(2);
        if (live_draws) {
            draw_live(target,width,height,plan,camera,blur,signs,project_wall);
            return;
        }
        const bool optical = passes.optics && lens_ && plan.has_optics;
        const auto color_target = optical ? lens_->target(width,height) : target.fbo;
        gl_.BindFramebuffer(GL_FRAMEBUFFER,msaa_.target(color_target,width,height,!passes.msaa || (linear && !optical) ? 0 : panel_.samples,
                                                        optical ? GL_RGBA32F : target.format));
        gl_.Viewport(0,0,width,height);
        gl_.ClearColor(.035f,.075f,.12f,1.f);
        gl_.Clear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);
        if (passes.sky && passes.background) draw_sky(camera,optical || linear);
        stamp(3);
        gl_.UseProgram(phong_);
        integer(phong_,"uStudioAlbedoOnly",!passes.lighting);
        integer(phong_,"uEnableSpecular",passes.specular);
        integer(phong_,"uShadowEnabled",passes.shadows);
        if (!passes.shadows) integer(phong_,"uLiveFirstPoint",0);
        integer(phong_,"uLinearOutput",optical || linear);
        scalar(phong_,"uExposure",float(std::exp2(camera.exposure)));
        scalar(phong_,"uPanelShadowRadius",float(panel_.shadow_radius));
        const auto filter_texel = float(panel_.shadow_radius)/fixed_shadow_size;
        gl_.Uniform2f(loc(phong_,"uShadowTexelSize"),filter_texel,filter_texel);
        if (wall_) integer(phong_,"uShadowLightCount",project_wall ? 2 : 1);
        const auto view = eye_view(camera.eye,camera.direction,camera.up);
        gl_.UniformMatrix4fv(loc(phong_,"uMV"),1,GL_FALSE,view.data());
        const auto mvp = multiply(camera_projection(camera.aspect,camera.fov,.055,scene_.far_plane),view);
        gl_.UniformMatrix4fv(loc(phong_,"uMVP"),1,GL_FALSE,mvp.data());
        const std::span<const StudioLight> all(live_lights);
        upload_lights(view,project_wall,all.first(fixed),all.subspan(fixed));
        if (!passes.direct) integer(phong_,"uNumLights",0);
        if (sky_light && (sky_shadow_ready_ || !passes.shadows)) set_sky_irradiance(view);
        panel_view_ = PanelView{mvp,camera.eye,float(std::exp2(camera.exposure)),optical || linear};
        draw_materials(plan,passes.glass ? prepare_glass(plan,camera.eye,camera.direction) : 0);
        if (signs && signs->count) draw_signs(*signs,mvp,width,height);
        integer(phong_,"uSkyLight",0);
        if (!passes.lighting) integer(phong_,"uStudioAlbedoOnly",0);
        if (!passes.specular) integer(phong_,"uEnableSpecular",1);
        if (!passes.shadows) integer(phong_,"uShadowEnabled",1);
        stamp(4);
        msaa_.resolve(color_target,width,height,optical);
        stamp(5);
        if (optical) {
            const CameraOptics optics{plan.optics[0],plan.optics[1],plan.optics[2],plan.optics[3],plan.optics[4],plan.optics[5],
                                      plan.optics[6],plan.optics[7]};
            lens_->expose(target.fbo,optics,camera.fov,camera.exposure,blur && passes.blur,linear);
            gl_.UseProgram(phong_);
            integer(phong_,"uLinearOutput",0);
            gl_.Enable(GL_DEPTH_TEST);
        }
    }

    // The sky's top-down depth picture: what has open sky above it.
    void draw_sky_shadow() {
        if (!sky_shadow_) {
            gl_.GenTextures(1,&sky_shadow_);
            shadow_atlas(sky_shadow_,sky_shadow_unit,sky_shadow_size,1);
        }
        sky_matrix_ = orthographic_light(scene_.minimum,scene_.maximum,{0.,-1.,0.});
        shadow_pass(sky_matrix_,0,{},sky_shadow_,sky_shadow_size);
        sky_shadow_ready_ = true;
        ++sky_shadow_draws_;
    }

    // ---- the live shaders (LiveShaders): what the SHADER switch draws when it is not on Studio ------------------------
    // The surfaces table from the material table (sixteen floats a material: albedo 0..2, roughness 3, transmission 5,
    // opacity 7, emission 8..10). A key lamp's colour comes after, through live_glow.
    void live_surfaces(const float* pbr, std::size_t floats) {
        const std::size_t materials = floats/16;
        std::vector<float> rows(std::max<std::size_t>(materials,1)*8);
        for (std::size_t m = 0; m < materials; ++m) {
            const float* v = pbr+m*16;
            float* o = rows.data()+m*8;
            const bool solid = v[5] <= 0.f && v[7] >= 1.f;
            const float brightest = std::max({v[8],v[9],v[10],1.f});
            for (int c = 0; c < 3; ++c) { o[c] = v[c]; o[4+c] = std::max(v[8+c],0.f)/brightest; }
            o[3] = solid ? 1.f : std::clamp(std::max(v[7],1.f-v[5]),.08f,.9f);
            o[7] = std::pow(std::clamp(1.f-v[3],0.f,1.f),1.5f);
        }
        gl_.BindBuffer(GL_TEXTURE_BUFFER,live_->surfaces_buffer);
        gl_.BufferData(GL_TEXTURE_BUFFER,GLsizeiptr(rows.size()*sizeof(float)),rows.data(),GL_DYNAMIC_DRAW);
        gl_.ActiveTexture(GL_TEXTURE0+unsigned(live_surfaces_unit));
        gl_.BindTexture(GL_TEXTURE_BUFFER,live_->surfaces);
        gl_.TexBuffer(GL_TEXTURE_BUFFER,GL_RGBA32F,live_->surfaces_buffer);
    }
    // One material's glow in the surfaces table, when a key lamp takes its key's colour (apply_effects).
    void live_glow(std::size_t material, const std::array<float,3>& radiance) {
        const float brightest = std::max({radiance[0],radiance[1],radiance[2],1.f});
        const float glow[3]{std::max(radiance[0],0.f)/brightest,std::max(radiance[1],0.f)/brightest,
                            std::max(radiance[2],0.f)/brightest};
        gl_.BindBuffer(GL_TEXTURE_BUFFER,live_->surfaces_buffer);
        gl_.BufferSubData(GL_TEXTURE_BUFFER,GLintptr((material*8+4)*sizeof(float)),GLsizeiptr(sizeof(glow)),glow);
    }
    // A light's colour times its strength with the Lighting board's mix on it, as upload_lights weighs one.
    V3 live_light(const StudioLight& light) {
        auto mix = in_.lighting ? in_.lighting->value(light.profile,light.group) : LightReading::Value{};
        mix.intensity *= light.intensity_gain;
        if (const auto level = in_.light_levels.find(light.group); level != in_.light_levels.end()) mix.intensity *= level->second;
        const double power = light.intensity*mix.intensity;
        return V3{light.color[0]*power,light.color[1]*power,light.color[2]*power};
    }
    // Fills the lamp block when the lamps, their mix or the sky's depth picture changed: every emissive lamp of the house
    // (after the sun and the wall projector's lamp), one draw a layer.
    // The house's lamps strongest first, and how many of them have shadow pictures. A lamp's strength here is its own,
    // before the Lighting board's mix, so the choice stands still while lamps are dimmed.
    void live_order_lamps() {
        auto& live = *live_;
        const std::size_t first = wall_ ? 2 : 1;
        if (live.lamp_first == first && live.lamp_count == scene_.lights.size()) return;
        live.lamp_first = first;
        live.lamp_count = scene_.lights.size();
        auto power = [&](std::size_t i) {
            const auto& light = scene_.lights[i];
            return std::max(0.,light.intensity*light.intensity_gain)*
                   std::max(0.,.2126*light.color[0]+.7152*light.color[1]+.0722*light.color[2]);
        };
        live.lamp_order.clear();
        double all = 0.;
        for (std::size_t i = first; i < scene_.lights.size(); ++i) live.lamp_order.push_back(i), all += power(i);
        std::stable_sort(live.lamp_order.begin(),live.lamp_order.end(),
                         [&](std::size_t a, std::size_t b) { return power(a) > power(b); });
        GLint layers = 0;
        gl_.GetIntegerv(0x88FF,&layers); // GL_MAX_ARRAY_TEXTURE_LAYERS
        const auto most = std::min({live_lamp_shadow_limit,live.lamp_order.size(),std::size_t(std::max<GLint>(layers,0))/6});
        double left = all;
        live.shadowed = 0;
        while (live.shadowed < most && left > all*live_lamp_shadow_rest) left -= power(live.lamp_order[live.shadowed++]);
        live.shadow_casters.reset();
        live.shadows_drawing = false;
        live.shadow_sets = live.filled_shadows = 0;
        live.filled = false;
    }
    // The lamp block's shadow pictures, when the SHADOWS switch is on FULL: six square views from each shadowed lamp, made
    // and drawn as Marble Studio Phong makes its point lights' (append_point_shadow_views, shadow_pass). A new set is begun
    // at first and then once the casters have stood still for 150 ms, a few pictures a frame; the lamp block keeps what it
    // was filled from until the set is whole. A direct view draws the set at once.
    void live_lamp_shadows() {
        auto& live = *live_;
        if (!panel_.full_shadows || !passes_.shadows || !live.shadowed) return;
        const std::size_t faces = 6*live.shadowed;
        if (!live.lamp_shadows) {
            gl_.GenTextures(1,&live.lamp_shadows);
            shadow_atlas(live.lamp_shadows,live_lamp_shadow_unit,mesh_shadow_size,int(faces));
            if (gl_.GetError() != GL_NO_ERROR) throw std::runtime_error("Cannot allocate the lamp block's shadow pictures");
        }
        if (live.shadow_casters != casting_seen_ &&
            (whole_at_once_ || !live.shadow_sets ||
             std::chrono::steady_clock::now()-caster_changed_ >= std::chrono::milliseconds(150))) {
            live.shadow_casters = casting_seen_;
            live.shadow_face = 0;
            live.shadows_drawing = true;
        }
        if (!live.shadows_drawing) return;
        const std::size_t end = whole_at_once_ ? faces : std::min(faces,live.shadow_face+std::size_t(live_lamp_shadow_faces_a_frame));
        std::vector<M4> views;
        for (; live.shadow_face < end; ++live.shadow_face) {
            if (live.shadow_face%6 == 0 || views.empty()) {
                views.clear();
                append_point_shadow_views(views,std::span<const StudioLight>(&scene_.lights[live.lamp_order[live.shadow_face/6]],1));
            }
            shadow_pass(views[live.shadow_face%6],int(live.shadow_face),{},live.lamp_shadows,mesh_shadow_size);
            ++lamp_shadow_passes_;
        }
        if (live.shadow_face == faces) {
            live.shadows_drawing = false;
            ++live.shadow_sets;
        }
    }
    void live_fill_lamps(bool sky_occlusion) {
        auto& live = *live_;
        live_order_lamps();
        live_lamp_shadows();
        // The shadows the block is filled with: the newest whole set while the switch is on FULL, none on FAST.
        const std::uint64_t shadows = panel_.full_shadows && passes_.shadows && live.shadowed ? live.shadow_sets : 0;
        std::vector<float> rows;
        for (std::size_t rank = 0; rank < live.lamp_order.size(); ++rank) {
            const auto& light = scene_.lights[live.lamp_order[rank]];
            const auto rgb = live_light(light);
            if (!(rgb[0] > 0. || rgb[1] > 0. || rgb[2] > 0.)) continue;
            // Marble Studio Phong divides a lamp's light by its squared distance plus its emitter's area over 4 pi.
            // The last number is the lamp's first shadow picture, or -1 when it has none.
            rows.insert(rows.end(),{float(light.position[0]),float(light.position[1]),float(light.position[2]),
                                    float(std::max(light.intensity,0.)*.0795774715),
                                    float(rgb[0]),float(rgb[1]),float(rgb[2]),
                                    shadows && rank < live.shadowed ? float(6*rank) : -1.f});
        }
        // A completed sky map has a nonzero draw count. Zero keys a box filled with open sky.
        const auto sky_draws = sky_occlusion ? sky_shadow_draws_ : 0;
        if (live.filled && rows == live.lamp_rows && live.sky_draws == sky_draws && live.filled_shadows == shadows) return;
        for (std::size_t i = 0; i < 3; ++i) {
            live.low[i] = scene_.minimum[i]-.5;
            live.size[i] = std::max(1.,scene_.maximum[i]-scene_.minimum[i]+1.);
        }
        const float none[8]{};
        gl_.BindBuffer(GL_TEXTURE_BUFFER,live.lamp_buffer);
        gl_.BufferData(GL_TEXTURE_BUFFER,GLsizeiptr(std::max<std::size_t>(rows.size(),8)*sizeof(float)),
                       rows.empty() ? none : rows.data(),GL_DYNAMIC_DRAW);
        gl_.ActiveTexture(GL_TEXTURE0+unsigned(live_lamp_table_unit));
        gl_.BindTexture(GL_TEXTURE_BUFFER,live.lamp_table);
        gl_.TexBuffer(GL_TEXTURE_BUFFER,GL_RGBA32F,live.lamp_buffer);
        gl_.ActiveTexture(GL_TEXTURE0+unsigned(live_sky_compare_unit));
        gl_.BindTexture(GL_TEXTURE_2D_ARRAY,sky_shadow_);
        gl_.BindSampler(GLuint(live_sky_compare_unit),live.compare);
        const GLenum both[2]{GL_COLOR_ATTACHMENT0,GL_COLOR_ATTACHMENT1};
        gl_.BindFramebuffer(GL_FRAMEBUFFER,live.box_target);
        gl_.Viewport(0,0,live_box_cells[0],live_box_cells[1]);
        gl_.Disable(GL_DEPTH_TEST);
        gl_.Disable(GL_BLEND);
        gl_.DepthMask(0);
        gl_.UseProgram(live.lamps.id);
        live.lamps.integer("uLamps",live_lamp_table_unit);
        live.lamps.integer("uSkyDepth",live_sky_compare_unit);
        live.lamps.integer("uSkipSkyOcclusion",!sky_occlusion);
        live.lamps.integer("uLampCount",int(rows.size()/8));
        live.lamps.integer("uLampShadows",live_lamp_shadow_unit);
        live.lamps.integer("uShadowedLamps",shadows ? 1 : 0);
        gl_.Uniform2f(live.lamps.location("uShadowPlanes"),float(point_near),float(point_shadow_far()));
        if (shadows) {
            gl_.ActiveTexture(GL_TEXTURE0+unsigned(live_lamp_shadow_unit));
            gl_.BindTexture(GL_TEXTURE_2D_ARRAY,live.lamp_shadows);
        }
        gl_.Uniform3f(live.lamps.location("uLampBoxLow"),float(live.low[0]),float(live.low[1]),float(live.low[2]));
        gl_.Uniform3f(live.lamps.location("uLampBoxSize"),float(live.size[0]),float(live.size[1]),float(live.size[2]));
        gl_.UniformMatrix4fv(live.lamps.location("uSkyView"),1,GL_FALSE,sky_matrix_.data());
        live.lamps.scalar("uSkyStep",.5f);
        for (int layer = 0; layer < live_box_cells[2]; ++layer) {
            gl_.FramebufferTextureLayer(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,live.box[0],0,layer);
            gl_.FramebufferTextureLayer(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT1,live.box[1],0,layer);
            if (!layer) gl_.DrawBuffers(2,both);
            live.lamps.scalar("uLayer",(float(layer)+.5f)/float(live_box_cells[2]));
            gl_.DrawArrays(GL_TRIANGLES,0,3);
        }
        gl_.DepthMask(GL_TRUE);
        gl_.Enable(GL_DEPTH_TEST);
        live.lamp_rows = std::move(rows);
        live.sky_draws = sky_draws;
        live.filled_shadows = shadows;
        live.filled = true;
    }
    // The cartoon's target at this size and sample count: the framebuffer to draw the scene into.
    GLuint live_cel_target(int width, int height, int requested) {
        auto& live = *live_;
        const GLenum both[2]{GL_COLOR_ATTACHMENT0,GL_COLOR_ATTACHMENT1};
        const bool resized = live.cel_width != width || live.cel_height != height;
        if (resized) {
            gl_.BindFramebuffer(GL_FRAMEBUFFER,live.cel_target);
            for (int i = 0; i < 3; ++i) {
                gl_.ActiveTexture(GL_TEXTURE0+unsigned(live_paint_unit+i));
                gl_.BindTexture(GL_TEXTURE_2D,live.cel_textures[std::size_t(i)]);
                gl_.TexImage2D(GL_TEXTURE_2D,0,GLint(i == 2 ? GL_DEPTH_COMPONENT24 : GL_RGBA8),width,height,0,
                               i == 2 ? GL_DEPTH_COMPONENT : GL_RGBA,i == 2 ? GL_UNSIGNED_INT : GL_UNSIGNED_BYTE,nullptr);
                gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
                gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
                gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
                gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
                gl_.FramebufferTexture2D(GL_FRAMEBUFFER,i == 2 ? GL_DEPTH_ATTACHMENT : GL_COLOR_ATTACHMENT0+unsigned(i),GL_TEXTURE_2D,
                                         live.cel_textures[std::size_t(i)],0);
            }
            gl_.DrawBuffers(2,both);
            if (gl_.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
                throw std::runtime_error("Cannot create the cartoon shader's target");
            live.cel_width = width;
            live.cel_height = height;
        }
        if (resized || live.cel_requested != requested) {
            GLint most{};
            gl_.GetIntegerv(GL_MAX_SAMPLES,&most);
            live.cel_requested = requested;
            live.cel_used = std::min(requested,int(most)) >= 2 ? std::min(requested,int(most)) : 0;
            if (live.cel_used) {
                gl_.BindFramebuffer(GL_FRAMEBUFFER,live.cel_samples_target);
                for (int i = 0; i < 3; ++i) {
                    gl_.BindRenderbuffer(GL_RENDERBUFFER,live.cel_samples[std::size_t(i)]);
                    gl_.RenderbufferStorageMultisample(GL_RENDERBUFFER,live.cel_used,i == 2 ? GL_DEPTH_COMPONENT24 : GL_RGBA8,width,height);
                    gl_.FramebufferRenderbuffer(GL_FRAMEBUFFER,i == 2 ? GL_DEPTH_ATTACHMENT : GL_COLOR_ATTACHMENT0+unsigned(i),GL_RENDERBUFFER,
                                                live.cel_samples[std::size_t(i)]);
                }
                gl_.DrawBuffers(2,both);
                if (gl_.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
                    throw std::runtime_error("Cannot create the cartoon shader's multisample target");
            }
        }
        return live.cel_used ? live.cel_samples_target : live.cel_target;
    }
    // One screen as its own quad, over the face its mesh already drew, with the program in use. The picture's first row
    // is at the screen's top, as Marble Studio Phong reads the drawn surfaces; `rows_up` is one held bottom row first
    // (the Lab TV's video). A screen seen from behind is not drawn: Studio Phong shows a picture on the front face only.
    void live_quad(const Prog& program, const M4& mvp, const V3& eye, const ScreenSurface& surface, bool rows_up) {
        const auto& r = surface.right;
        const auto& u = surface.up;
        const double rr = r[0]*r[0]+r[1]*r[1]+r[2]*r[2];
        const double uu = u[0]*u[0]+u[1]*u[1]+u[2]*u[2];
        if (!(rr > 0.) || !(uu > 0.)) return;
        // The side the picture reads from: right x up.
        const V3 facing{r[1]*u[2]-r[2]*u[1],r[2]*u[0]-r[0]*u[2],r[0]*u[1]-r[1]*u[0]};
        double side{};
        for (std::size_t i = 0; i < 3; ++i) side += (eye[i]-surface.center[i])*facing[i];
        if (!(side > 0.)) return;
        V3 across{}, down{}, corner{};
        for (std::size_t i = 0; i < 3; ++i) {
            across[i] = r[i]/rr;
            down[i] = -u[i]/uu;
            corner[i] = surface.center[i]-.5*across[i]-.5*down[i];
        }
        gl_.UniformMatrix4fv(program.location("uViewProj"),1,GL_FALSE,mvp.data());
        gl_.Uniform3f(program.location("uScreenCorner"),float(corner[0]),float(corner[1]),float(corner[2]));
        gl_.Uniform3f(program.location("uScreenAcross"),float(across[0]),float(across[1]),float(across[2]));
        gl_.Uniform3f(program.location("uScreenDown"),float(down[0]),float(down[1]),float(down[2]));
        gl_.Uniform4f(program.location("uPictureRect"),0.f,rows_up ? 1.f : 0.f,1.f,rows_up ? -1.f : 1.f);
        gl_.DrawArrays(GL_TRIANGLE_STRIP,0,4);
    }
    // Where a part's corners are in its picture (panel_paint), as the shader reads them.
    GLuint line_texture(std::size_t which) {
        auto& made = live_->lines;
        while (made.size() <= which) {
            const auto& corners = scene_.lines[made.size()];
            GLuint buffer{}, texture{};
            gl_.GenBuffers(1,&buffer);
            gl_.GenTextures(1,&texture);
            gl_.BindBuffer(GL_TEXTURE_BUFFER,buffer);
            gl_.BufferData(GL_TEXTURE_BUFFER,GLsizeiptr(corners.size()*sizeof(std::uint16_t)),corners.data(),GL_STATIC_DRAW);
            gl_.BindTexture(GL_TEXTURE_BUFFER,texture);
            gl_.TexBuffer(GL_TEXTURE_BUFFER,GL_RG16,buffer);
            made.push_back(texture);
        }
        return made[which];
    }
    // The monitors that show a row's own picture (panel_screen), over their glass: the light each picture gives.
    void draw_panels(const M4& mvp, const V3& eye, float exposure, bool linear) {
        if (!live_ || std::ranges::none_of(panels_,[](const auto& s) { return s.uploaded; })) return;
        gl_.Enable(GL_POLYGON_OFFSET_FILL);
        gl_.PolygonOffset(-2.f,-4.f);
        gl_.DepthFunc(GL_LEQUAL);
        gl_.DepthMask(0);
        const Prog& program = live_->screen_linear;
        gl_.UseProgram(program.id);
        gl_.ActiveTexture(GL_TEXTURE0+unsigned(live_picture_unit));
        program.integer("uPicture",live_picture_unit);
        program.scalar("uPictureGain",exposure);
        program.integer("uLinearOutput",linear);
        program.integer("uDecode",0);
        for (std::size_t i = 0; i < panels_.size(); ++i) {
            if (!panels_[i].uploaded || panel_dark(i) || std::ranges::any_of(scene_.placements,[&](const auto& p) { return p.panel == int(i); })) continue;
            gl_.BindTexture(GL_TEXTURE_2D,panels_[i].id);
            live_quad(program,mvp,eye,scene_.panels[i],false);
        }
        const Prog& over = live_->screen_surface;
        bool begun = false;
        for (const auto& p : scene_.placements) {
            if (p.panel < 0 || std::size_t(p.panel) >= std::min(panels_.size(),scene_.panels.size()) || !panels_[std::size_t(p.panel)].uploaded ||
                face_dark(p)) continue;
            if (!begun) {
                begun = true;
                gl_.BindVertexArray(vao_);
                gl_.UseProgram(over.id);
                over.integer("uPicture",live_picture_unit);
                over.scalar("uPictureGain",exposure);
                over.integer("uLinearOutput",linear);
                over.integer("uDecode",0);
                over.integer("uLines",live_lines_unit);
                gl_.UniformMatrix4fv(over.location("uViewProj"),1,GL_FALSE,mvp.data());
            }
            const auto* claim = claim_of(std::size_t(p.panel));
            over.integer("uAsDrawn",claim && claim->holds(eye) ? linear ? 2 : 1 : 0);
            const auto& region = p.panel_region;
            const auto& panel = scene_.panels[std::size_t(p.panel)];
            gl_.Uniform4f(over.location("uRegion"),region[0],region[1],region[2],region[3]);
            gl_.Uniform4f(over.location("uInside"),region[0]+.5f/float(panel.width),region[1]+.5f/float(panel.height),
                          region[0]+region[2]-.5f/float(panel.width),region[1]+region[3]-.5f/float(panel.height));
            const auto& pose = p.pose >= 0 && std::size_t(p.pose) < scene_.poses.size() ? scene_.poses[std::size_t(p.pose)] : identity_matrix;
            gl_.UniformMatrix4fv(over.location("uPlaced"),1,GL_FALSE,p.transform.data());
            gl_.UniformMatrix4fv(over.location("uPose"),1,GL_FALSE,pose.data());
            gl_.Uniform3f(over.location("uCenter"),float(p.panel_center[0]),float(p.panel_center[1]),float(p.panel_center[2]));
            gl_.Uniform3f(over.location("uRight"),float(p.panel_right[0]),float(p.panel_right[1]),float(p.panel_right[2]));
            gl_.Uniform3f(over.location("uUp"),float(p.panel_up[0]),float(p.panel_up[1]),float(p.panel_up[2]));
            over.integer("uLineFirst",p.lines < 0 ? -1 : int(p.first));
            gl_.ActiveTexture(GL_TEXTURE0+unsigned(live_lines_unit));
            gl_.BindTexture(GL_TEXTURE_BUFFER,p.lines < 0 ? live_->no_lines : line_texture(std::size_t(p.lines)));
            gl_.ActiveTexture(GL_TEXTURE0+unsigned(live_picture_unit));
            gl_.BindTexture(GL_TEXTURE_2D,panels_[std::size_t(p.panel)].id);
            gl_.DrawArrays(GL_TRIANGLES,GLint(p.first),GLsizei(p.count));
        }
        gl_.DepthMask(GL_TRUE);
        gl_.DepthFunc(GL_LESS);
        gl_.Disable(GL_POLYGON_OFFSET_FILL);
    }
    // The house's screens, after the solid surfaces. Each picture is the light its face gives off, as Marble Studio
    // Phong's emission terms read it: the Lab TV's video decoded (value ^ 2.2) and held bottom row first, the others as
    // their textures give them. The exposure is the scene's; under a lens (`linear`) the light goes out unexposed and
    // the lens pass exposes it with the rest. A screen whose picture has not arrived keeps its surface.
    void live_screens(const M4& mvp, const V3& eye, float exposure, bool linear) {
        auto& live = *live_;
        gl_.Enable(GL_POLYGON_OFFSET_FILL);
        gl_.PolygonOffset(-2.f,-4.f);
        gl_.DepthFunc(GL_LEQUAL);
        gl_.DepthMask(0);
        const auto picture = [&](const ScreenSurface& surface, Screen which, bool always = false) {
            const auto& s = screens_[std::size_t(which)];
            if (!s.id || !(s.uploaded || always)) return;
            const Prog& program = live.screen_linear;
            gl_.UseProgram(program.id);
            gl_.ActiveTexture(GL_TEXTURE0+unsigned(live_picture_unit));
            gl_.BindTexture(GL_TEXTURE_2D,s.id);
            program.integer("uPicture",live_picture_unit);
            program.scalar("uPictureGain",exposure);
            program.integer("uLinearOutput",linear);
            program.integer("uDecode",which == Screen::lab_tv);
            live_quad(program,mvp,eye,surface,which == Screen::lab_tv);
        };
        if (scene_.lab_tv) picture(*scene_.lab_tv,Screen::lab_tv);
        // The Blueprint's slide comes with the package, before any picture arrives.
        if (scene_.projection) picture(*scene_.projection,Screen::blueprint,true);
        if (scene_.light_profile) picture(*scene_.light_profile,Screen::light_profile);
        if (scene_.hdr_monitors[0]) picture(*scene_.hdr_monitors[0],Screen::hdr_linear);
        if (scene_.hdr_monitors[1]) picture(*scene_.hdr_monitors[1],Screen::hdr_display);
        if (scene_.monitor && scene_.monitor->roster) {
            // The map console: the package's map with the people over it, cropped and inset as monitorEmission does,
            // then its roster.
            const auto& monitor = *scene_.monitor;
            const Prog& program = live.screen_layers;
            gl_.UseProgram(program.id);
            gl_.ActiveTexture(GL_TEXTURE0+unsigned(live_overlay_unit));
            gl_.BindTexture(GL_TEXTURE_2D,screens_[std::size_t(Screen::console_overlay)].id);
            gl_.ActiveTexture(GL_TEXTURE0+unsigned(live_picture_unit));
            gl_.BindTexture(GL_TEXTURE_2D,map_texture_);
            program.integer("uPicture",live_picture_unit);
            program.integer("uOverlay",live_overlay_unit);
            program.scalar("uPictureGain",exposure);
            program.integer("uLinearOutput",linear);
            gl_.Uniform4f(program.location("uCrop"),float(in_.console_view[0]),float(in_.console_view[1]),
                          float(in_.console_view[2]),float(in_.console_view[3]));
            gl_.Uniform2f(program.location("uInset"),float(in_.console_inset[0]),float(in_.console_inset[1]));
            live_quad(program,mvp,eye,monitor,false);
            picture(*monitor.roster,Screen::console_roster);
        }
        gl_.DepthMask(GL_TRUE);
        gl_.DepthFunc(GL_LESS);
        gl_.Disable(GL_POLYGON_OFFSET_FILL);
        draw_panels(mvp,eye,exposure,linear);
    }
    // A frame by the base or the cartoon shader, into the feed's target. It reads the sun's depth picture and the sky's as
    // draw_frame left them, and takes the same passes (the LAYERS switch and the process's own).
    void draw_live(Target& target, int width, int height, const PhongRasterPlan& plan, const PhongView& camera, bool blur,
                   const navigation::Signs* signs, bool project_wall) {
        auto& live = *live_;
        const auto& passes = passes_;
        const bool cel = panel_.shader == phong_shader_cartoon;
        const GLenum both[2]{GL_COLOR_ATTACHMENT0,GL_COLOR_ATTACHMENT1}, paint_only[2]{GL_COLOR_ATTACHMENT0,GL_NONE};
        // Older packages always read sky depth when filling the lamps. Keep their map current.
        const bool sky_occlusion = passes.sky_occlusion || !can_skip_live_sky_occlusion();
        if (sky_occlusion && !sky_shadow_ready_) draw_sky_shadow();
        live_fill_lamps(sky_occlusion);
        // The lens pass takes the base shader's light as it takes Studio Phong's. The cartoon's picture is paint, not
        // light: the lens blurs it before the ink goes on, and when nothing is to blur it is not asked.
        const bool lens = passes.optics && lens_ && plan.has_optics;
        const bool optical = !cel && lens, cel_blur = cel && lens && blur && passes.blur;
        const CameraOptics optics{plan.optics[0],plan.optics[1],plan.optics[2],plan.optics[3],plan.optics[4],plan.optics[5],
                                  plan.optics[6],plan.optics[7]};
        const int samples = passes.msaa ? panel_.samples : 0;
        const auto view = eye_view(camera.eye,camera.direction,camera.up);
        const auto mvp = multiply(camera_projection(camera.aspect,camera.fov,.055,scene_.far_plane),view);
        const GLuint color_target = optical ? lens_->target(width,height) : target.fbo;
        gl_.BindFramebuffer(GL_FRAMEBUFFER,cel ? live_cel_target(width,height,samples)
                                               : msaa_.target(color_target,width,height,samples,optical ? GL_RGBA32F : target.format));
        gl_.Viewport(0,0,width,height);
        gl_.Enable(GL_DEPTH_TEST);
        gl_.DepthFunc(GL_LESS);
        gl_.DepthMask(GL_TRUE);
        gl_.Disable(GL_BLEND);
        // The cartoon's paint starts empty: the ink pass paints its sky where nothing was drawn.
        if (cel) gl_.ClearColor(0.f,0.f,0.f,0.f);
        else gl_.ClearColor(.035f,.075f,.12f,1.f);
        gl_.Clear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);
        if (!cel && passes.sky && passes.background) draw_sky(camera,optical);   // the cartoon's ink pass paints its own sky
        stamp(3);
        const Prog& scene = cel ? live.cel : live.base;
        const float detail = float(height)/720.f;     // pen sizes are a share of the picture's height
        const auto xyz = [&](const Prog& program, const char* name, const V3& v) {
            gl_.Uniform3f(program.location(name),float(v[0]),float(v[1]),float(v[2]));
        };
        gl_.UseProgram(scene.id);
        gl_.BindVertexArray(vao_);
        gl_.ActiveTexture(GL_TEXTURE0+11);
        gl_.BindTexture(GL_TEXTURE_BUFFER,pose_texture_);
        bind_pose_buffer();
        gl_.ActiveTexture(GL_TEXTURE0+unsigned(live_sun_compare_unit));
        gl_.BindTexture(GL_TEXTURE_2D_ARRAY,shadow_texture_);
        gl_.BindSampler(GLuint(live_sun_compare_unit),live.compare);
        scene.integer("uPoseRows",11);
        scene.integer("uSurfaces",live_surfaces_unit);
        scene.integer("uSunShadowMap",live_sun_compare_unit);
        scene.integer("uLampLight",live_lamp_light_unit);
        scene.integer("uLampAim",live_lamp_aim_unit);
        if (scene_.phong_led >= 0) {
            scene.integer("uPhongLedOn",scene_.phong_led);
            for (std::size_t i = 0; i < in_.digits.size(); ++i)
                scene.integer(("uPhongDigits["+std::to_string(i)+"]").c_str(),int(in_.digits[i]));
        }
        gl_.UniformMatrix4fv(scene.location("uViewProj"),1,GL_FALSE,mvp.data());
        gl_.UniformMatrix4fv(scene.location("uSunShadow"),1,GL_FALSE,sun_.data());
        xyz(scene,"uEye",camera.eye);
        xyz(scene,"uLampBoxLow",live.low);
        xyz(scene,"uLampBoxPerMetre",V3{1./live.size[0],1./live.size[1],1./live.size[2]});
        // A surface reads the block a little off itself: 0.2 m, or a whole cell when the block holds shadows, so the
        // cells it reads all lie on its own side of a thin wall.
        xyz(scene,"uLampReadOff",live.filled_shadows ? V3{1./live_box_cells[0],1./live_box_cells[1],1./live_box_cells[2]}
                                                     : V3{.2/live.size[0],.2/live.size[1],.2/live.size[2]});
        scene.scalar("uHazeDensity",in_.sky_texture && in_.sky ? .004f : 0.f);
        scene.scalar("uShadowNormalOffset",.03f);
        const auto travel = sun_direction();
        xyz(scene,"uSunDir",V3{-travel[0],-travel[1],-travel[2]});
        xyz(scene,"uSunColor",scene_.lights.empty() ? V3{} : live_light(scene_.lights.front()));
        // The sky's light is the heavens', as Studio Phong takes it; a house with no heavens has none. The base shader's
        // haze is that sky seen through air (its light over pi); the cartoon's is its own flat colour.
        const bool sky_light = passes.sky && passes.skylight && in_.sky_texture && in_.sky;
        const auto [sky_up,sky_down] = in_.sky_texture && in_.sky ? sky_irradiance() : std::pair<V3,V3>{};
        xyz(scene,"uSkyUp",sky_up);
        xyz(scene,"uSkyDown",sky_down);
        xyz(scene,"uHazeColor",cel ? V3{.74,.86,.97} : V3{sky_up[0]/std::numbers::pi,sky_up[1]/std::numbers::pi,
                                                          sky_up[2]/std::numbers::pi});
        scene.scalar("uExposure",float(std::exp2(camera.exposure)));
        scene.scalar("uSunShadowLayer",0.f);
        scene.scalar("uShadowBias",.0005f);
        scene.scalar("uLampBounce",float(panel_.bounce));
        scene.integer("uShadowEnabled",passes.shadows);
        scene.integer("uEnableSpecular",passes.specular);
        scene.integer("uSkyLight",sky_light);
        // The wall projector's lamp with its picture in it (the lights' second, when the house has one).
        const bool wall_on = project_wall && wall_ && scene_.lights.size() > 1 && passes.direct;
        scene.integer("uWallOn",wall_on);
        if (wall_on) {
            const auto& lamp = scene_.lights[1];
            const auto& picture = screens_[std::size_t(Screen::projector)];
            gl_.ActiveTexture(GL_TEXTURE0+unsigned(live_wall_unit));
            gl_.BindTexture(GL_TEXTURE_2D,picture.id);
            scene.integer("uWallPicture",live_wall_unit);
            scene.integer("uWallFlip",picture.live);
            gl_.UniformMatrix4fv(scene.location("uWallProj"),1,GL_FALSE,wall_->data());
            xyz(scene,"uWallLamp",lamp.position);
            xyz(scene,"uWallColor",live_light(lamp));
            scene.scalar("uWallSoft",float(std::max(lamp.intensity,0.)*.0795774715));
        }
        scene.integer("uLampsEnabled",passes.direct);
        scene.integer("uGlow",passes.emission);
        scene.integer("uStudioAlbedoOnly",!passes.lighting);
        if (cel) {
            gl_.Uniform2f(scene.location("uBands"),.2f,.62f);
            xyz(scene,"uShadeTint",V3{.42,.40,.66});
            xyz(scene,"uMidTint",V3{.80,.80,.86});
            xyz(scene,"uLitTint",V3{1.08,1.04,.94});
            scene.scalar("uPunch",1.35f);
            // The shade is drawn with marks: the MARKS switch's mix (phong_mark_mixes) of live_cel.frag.glsl's eight.
            const auto& marks = phong_mark_mixes[std::clamp(panel_.marks,0,phong_mark_count-1)];
            for (int i = 0; i < 8; ++i) scene.scalar(("uShadeMarks["+std::to_string(i)+"]").c_str(),marks.mix[i]);
            scene.integer("uMarkByCell",marks.by_part);
            scene.scalar("uHatch",marks.strength);
            scene.scalar("uHatchPitch",std::max(3.f,7.f*detail));     // seven pixels at 720 lines
            scene.scalar("uBigDots",5.f);                             // the big dots: five times that
            scene.scalar("uMarkSize",.3f);                            // an animal mark, metres
        } else scene.integer("uLinearOutput",optical);
        scene.scalar("uSolid",1.f);
        // Faces turned away are not drawn, as Marble Studio Phong discards them: a wall seen from behind shows what is
        // beyond it. Here the card culls them before any pixel is shaded.
        const auto& solids = filtered_draws(plan) ? visible_ : opaque_;
        gl_.BindBuffer(GL_DRAW_INDIRECT_BUFFER,filtered_draws(plan) ? visible_draws_ : draws_);
        gl_.Enable(GL_CULL_FACE);
        if (!solids.empty()) gl_.MultiDrawArraysIndirect(GL_TRIANGLES,nullptr,GLsizei(solids.size()),0);
        draw_subject();
        gl_.Disable(GL_CULL_FACE);
        if (cel) gl_.DrawBuffers(2,paint_only);    // what follows paints over the picture and leaves the cells alone
        // The screens, each its own quad: its picture is the light its face gives off, exposed with the scene, or
        // handed to the lens pass as light when one follows.
        live_screens(mvp,camera.eye,float(std::exp2(camera.exposure)),optical);
        if (const GLsizei glass = passes.glass ? prepare_glass(plan,camera.eye,camera.direction) : 0) {
            gl_.UseProgram(scene.id);
            scene.scalar("uSolid",0.f);
            gl_.BindBuffer(GL_DRAW_INDIRECT_BUFFER,glass_draws_);
            gl_.Enable(GL_BLEND);
            gl_.BlendFunc(GL_ONE,GL_ONE_MINUS_SRC_ALPHA);
            gl_.DepthMask(0);
            gl_.Enable(GL_CULL_FACE);
            gl_.MultiDrawArraysIndirect(GL_TRIANGLES,nullptr,glass,0);
            gl_.Disable(GL_CULL_FACE);
            gl_.DepthMask(GL_TRUE);
            gl_.Disable(GL_BLEND);
        }
        if (signs && signs->count) draw_signs(*signs,mvp,width,height);
        if (cel) gl_.DrawBuffers(2,both);
        stamp(4);
        if (cel) {
            if (live.cel_used) {
                // Paint and cells are resolved one at a time; the depth goes with the first.
                gl_.BindFramebuffer(GL_READ_FRAMEBUFFER,live.cel_samples_target);
                gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER,live.cel_target);
                for (unsigned i = 0; i < 2; ++i) {
                    const GLenum one = GL_COLOR_ATTACHMENT0+i;
                    gl_.ReadBuffer(one);
                    gl_.DrawBuffers(1,&one);
                    gl_.BlitFramebuffer(0,0,width,height,0,0,width,height,GL_COLOR_BUFFER_BIT|(i ? 0u : unsigned(GL_DEPTH_BUFFER_BIT)),
                                        GL_NEAREST);
                }
                gl_.ReadBuffer(GL_COLOR_ATTACHMENT0);
                gl_.DrawBuffers(2,both);
            }
            stamp(5);
            // The ink pass: the paint with lines on outlines, creases and part boundaries, into the feed's target. With
            // a blur, the paint and sky go to the lens first and the lines are drawn over what it gives back.
            gl_.BindFramebuffer(GL_FRAMEBUFFER,cel_blur ? lens_->target(width,height) : target.fbo);
            gl_.Viewport(0,0,width,height);
            gl_.Disable(GL_DEPTH_TEST);
            gl_.DepthMask(0);
            gl_.UseProgram(live.ink.id);
            for (int i = 0; i < 3; ++i) {
                gl_.ActiveTexture(GL_TEXTURE0+unsigned(live_paint_unit+i));
                gl_.BindTexture(GL_TEXTURE_2D,live.cel_textures[std::size_t(i)]);
            }
            live.ink.integer("uPaint",live_paint_unit);
            live.ink.integer("uCells",live_cells_unit);
            live.ink.integer("uDepth",live_depth_unit);
            gl_.Uniform2f(live.ink.location("uPixel"),1.f/float(width),1.f/float(height));
            gl_.Uniform2f(live.ink.location("uPlanes"),.055f,float(scene_.far_plane));     // camera_projection's near and far
            live.ink.scalar("uLine",std::clamp(detail,.5f,4.f));
            live.ink.scalar("uWobble",.8f*detail);
            live.ink.scalar("uBoil",0.f);
            live.ink.scalar("uInkReach",16.f);
            live.ink.scalar("uCellInk",.5f);
            xyz(live.ink,"uInk",V3{.06,.05,.10});
            xyz(live.ink,"uSkyLow",V3{.74,.88,.98});
            xyz(live.ink,"uSkyHigh",V3{.22,.52,.95});
            live.ink.integer("uPart",cel_blur ? 1 : 0);
            gl_.DrawArrays(GL_TRIANGLES,0,3);
            if (cel_blur) {
                lens_->expose(target.fbo,optics,camera.fov,0.,true,false,live.cel_textures[2]);
                gl_.UseProgram(live.ink.id);
                live.ink.integer("uPart",2);
                gl_.DepthMask(0);
                gl_.Enable(GL_BLEND);
                gl_.BlendFunc(GL_ONE,GL_ONE_MINUS_SRC_ALPHA);
                gl_.DrawArrays(GL_TRIANGLES,0,3);
                gl_.Disable(GL_BLEND);
            }
            gl_.DepthMask(GL_TRUE);
            gl_.Enable(GL_DEPTH_TEST);
        } else {
            msaa_.resolve(color_target,width,height,optical);
            stamp(5);
            if (optical) {
                lens_->expose(target.fbo,optics,camera.fov,camera.exposure,blur && passes.blur,false);
                gl_.Enable(GL_DEPTH_TEST);
            }
        }
        gl_.BindFramebuffer(GL_FRAMEBUFFER,target.fbo);
        gl_.UseProgram(phong_);
    }

    // The heavens' sky behind the scene: the atmosphere board's texture. Without one the frame keeps its clear colour.
    void draw_sky(const PhongView& camera, bool linear) {
        const auto* texture = in_.sky_texture.get();
        if (!texture || !in_.sky) return;
        const auto& sky = *in_.sky;
        if (!sky_program_) {
            // One triangle over the screen; each pixel looks up its view direction's radiance in the texture, which is in
            // the sun's frame: rows by the elevation sine (mu = sign(t) t^2), columns by the azimuth from the sun, 0 to 180
            // degrees. The display transform is the Phong shader's (exposure, ACES, sRGB).
            sky_program_ = std::make_unique<Prog>(gl_,R"(#version 430 core
out vec2 vNdc;
void main() {
    vec2 corner = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    vNdc = corner * 2.0 - 1.0;
    gl_Position = vec4(vNdc, 1.0, 1.0);
})",R"(#version 430 core
in vec2 vNdc;
out vec4 FragColor;
uniform sampler2D uSky, uClouds;
uniform vec3 uRight, uUp, uForward, uSun, uSunDisk, uCloudSun, uCloudSky;
uniform vec3 uMoon, uMoonLight, uPole, uMeridian, uWest;
uniform float uExposure, uSunCos, uMoonSin, uSidereal, uPixel;
uniform bool uLinearOutput, uHasClouds;
uint hash(uvec3 v) {
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    return v.x ^ v.y ^ v.z;
}
float unit_hash(uvec3 v, uint salt) { return float(hash(v + uvec3(salt, 2u * salt, 3u * salt)) >> 8u) / 16777216.0; }
// The stars: fixed on the celestial sphere (right ascension, declination), turned by the local sidereal angle.
// One possible star per cell of a 60-per-unit grid over the sphere (about 5400 stars), their magnitudes drawn so
// that the counts grow by about three times per magnitude down to 6.5, the eye's limit; each star's irradiance is
// the moon's light scaled by the magnitude difference (Sirius, -1.46, against the full moon's 0.25 lux, a factor
// of 4e-5), spread over the pixel by a Gaussian a pixel wide. Not a catalogue: these are not the real stars.
vec3 stars(vec3 d) {
    float dec = asin(clamp(dot(d, uPole), -1.0, 1.0));
    float hour = atan(dot(d, uWest), dot(d, uMeridian));
    float ra = uSidereal - hour;
    vec3 c = vec3(cos(dec) * cos(ra), cos(dec) * sin(ra), sin(dec));
    const float K = 60.0;
    vec3 cell = floor(c * K);
    vec3 total = vec3(0.0);
    for (int i = -1; i <= 1; ++i) for (int j = -1; j <= 1; ++j) for (int k = -1; k <= 1; ++k) {
        uvec3 id = uvec3(ivec3(cell) + ivec3(i, j, k) + ivec3(4096));
        if (unit_hash(id, 1u) > 0.12) continue;
        vec3 s = normalize((cell + vec3(i, j, k) + vec3(unit_hash(id, 2u), unit_hash(id, 3u), unit_hash(id, 4u))) / K);
        float magnitude = max(-1.46, 6.5 + log(max(unit_hash(id, 5u), 1e-6)) / (0.48 * 2.302585));
        float irradiance = 0.08 * 4e-5 * pow(10.0, -0.4 * (magnitude + 1.46));
        float t = unit_hash(id, 6u);
        vec3 tint = mix(vec3(0.75, 0.85, 1.15), vec3(1.15, 0.9, 0.7), t);
        float theta2 = dot(c - s, c - s);
        total += tint * irradiance * exp(-0.5 * theta2 / (uPixel * uPixel)) / (6.2831853 * uPixel * uPixel);
    }
    return total;
}
vec3 display(vec3 c) {
    vec3 lin = max(c, vec3(0.0)) * max(uExposure, 0.0);
    lin = clamp((lin * (2.51 * lin + 0.03)) / (lin * (2.43 * lin + 0.59) + 0.14), 0.0, 1.0);
    vec3 s1 = lin * 12.92;
    vec3 s2 = 1.055 * pow(lin, vec3(1.0 / 2.4)) - 0.055;
    return mix(s1, s2, step(vec3(0.0031308), lin));
}
void main() {
    vec3 d = normalize(uForward + vNdc.x * uRight + vNdc.y * uUp);
    float mu = clamp(d.y, -1.0, 1.0);
    float t = sign(mu) * sqrt(abs(mu));
    vec2 h = d.xz, s = uSun.xz;
    float hl = length(h), sl = length(s);
    float c = (hl > 1e-5 && sl > 1e-5) ? dot(h / hl, s / sl) : 1.0;
    vec3 radiance = texture(uSky, vec2(acos(clamp(c, -1.0, 1.0)) / 3.14159265, 0.5 * (t + 1.0))).rgb;
    radiance += uSunDisk * smoothstep(uSunCos - 2e-6, uSunCos + 2e-6, dot(d, uSun));
    if (mu > 0.0) {
        // Night: the stars (faded into the horizon's haze), and the moon's disc lit from the sun's side. The disc's
        // radiance spreads the moon's light (uMoonLight, a full moon's) over its solid angle, Lambertian: a full disc
        // averages it.
        radiance += stars(d) * smoothstep(0.0, 0.08, mu);
        vec3 off = d - uMoon * dot(d, uMoon);
        float r = length(off) / uMoonSin;
        if (dot(d, uMoon) > 0.0 && r < 1.0) {
            vec3 normal = (r > 0.0 ? off / length(off) * r : vec3(0.0)) - uMoon * sqrt(1.0 - r * r);
            radiance += uMoonLight * 1.5 * max(dot(normal, uSun), 0.0) * smoothstep(1.0, 0.97, r);
        }
    }
    if (uHasClouds && mu > 0.0) {
        // The cloud layer: rows by sqrt(mu), columns by the house-frame azimuth. It lets through its share of the
        // sky and the sun behind it, and adds the sun's and the sky's light it scatters toward the eye.
        vec3 cloud = texture(uClouds, vec2(atan(d.z, d.x) / 6.28318531, sqrt(mu))).rgb;
        radiance = radiance * cloud.b + cloud.r * uCloudSun + cloud.g * uCloudSky;
    }
    FragColor = uLinearOutput ? vec4(radiance, 1.0) : vec4(display(radiance), 1.0);
})");
            gl_.GenTextures(1,&sky_texture_);
            gl_.ActiveTexture(GL_TEXTURE0+sky_unit);
            gl_.BindTexture(GL_TEXTURE_2D,sky_texture_);
            gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
            gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
            gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
            gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
            gl_.GenTextures(1,&cloud_texture_);
            gl_.ActiveTexture(GL_TEXTURE0+cloud_unit);
            gl_.BindTexture(GL_TEXTURE_2D,cloud_texture_);
            gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
            gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
            gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_REPEAT);
            gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        }
        const auto* clouds = in_.clouds.get();
        gl_.ActiveTexture(GL_TEXTURE0+cloud_unit);
        gl_.BindTexture(GL_TEXTURE_2D,cloud_texture_);
        if (clouds && clouds->revision != cloud_revision_) {
            // Its columns run from azimuth 0 (+x) round to 360 degrees; the lookup wraps (negative azimuths repeat).
            gl_.TexImage2D(GL_TEXTURE_2D,0,GLint(GL_RGBA32F),CloudTexture::width,CloudTexture::height,0,GL_RGBA,GL_FLOAT,clouds->texel);
            cloud_revision_ = clouds->revision;
        }
        gl_.ActiveTexture(GL_TEXTURE0+sky_unit);
        gl_.BindTexture(GL_TEXTURE_2D,sky_texture_);
        if (texture->revision != sky_revision_) {
            gl_.TexImage2D(GL_TEXTURE_2D,0,GLint(GL_RGB32F),SkyTexture::width,SkyTexture::height,0,GL_RGB,GL_FLOAT,texture->rgb);
            sky_revision_ = texture->revision;
        }
        // The camera's basis, as eye_view builds it, scaled to the frustum (the field of view is vertical).
        const V3 forward = unit(camera.direction), z{-forward[0],-forward[1],-forward[2]};
        const V3 right = view_right(forward,camera.up), up = cross_of(z,right);
        const double tangent = std::tan(camera.fov*std::numbers::pi/360.);
        const auto& p = *sky_program_;
        gl_.UseProgram(p.id);
        const auto vec3 = [&](const char* name, const V3& v) { gl_.Uniform3f(p.location(name),float(v[0]),float(v[1]),float(v[2])); };
        const auto scaled = [](const V3& v, double s) { return V3{v[0]*s,v[1]*s,v[2]*s}; };
        const auto plus = [](const V3& a, const V3& b) { return V3{a[0]+b[0],a[1]+b[1],a[2]+b[2]}; };
        p.integer("uSky",sky_unit);
        p.integer("uClouds",cloud_unit);
        p.integer("uHasClouds",clouds != nullptr);
        // The clouds are lit by the sun's light after the air (zero with the sun down) and the sky's light from above.
        const double sun_up = sky.sun[1] > 0. ? 1. : 0.;
        gl_.Uniform3f(p.location("uCloudSun"),float(sky.light_color[0]*sun_up),float(sky.light_color[1]*sun_up),float(sky.light_color[2]*sun_up));
        gl_.Uniform3f(p.location("uCloudSky"),texture->irradiance_up[0],texture->irradiance_up[1],texture->irradiance_up[2]);
        // The moon: a full moon's light is the ephemeris's 0.08 (its moonlight on the ground), spread over the disc's solid
        // angle; through the air like the light when it is the lighting body (the sun down).
        constexpr double moon_radius = .259*std::numbers::pi/180.;
        const double moon_solid_angle = 2.*std::numbers::pi*(1.-std::cos(moon_radius));
        const bool moonlit = sky.sun[1] <= 0. && sky.moon[1] > 0.;
        gl_.Uniform3f(p.location("uMoon"),float(sky.moon[0]),float(sky.moon[1]),float(sky.moon[2]));
        gl_.Uniform3f(p.location("uMoonLight"),float(.08/moon_solid_angle*(moonlit ? sky.light_color[0] : 1.)),
                      float(.08/moon_solid_angle*(moonlit ? sky.light_color[1] : 1.)),float(.08/moon_solid_angle*(moonlit ? sky.light_color[2] : 1.)));
        p.scalar("uMoonSin",float(std::sin(moon_radius)));
        // The celestial frame in the house frame: north (bearing 0) is (sin h, 0, cos h) for the house's heading h; the pole
        // stands the latitude above it, the meridian's equator point 90 degrees below the pole, west to its right.
        const double h = sky.heading_deg*std::numbers::pi/180., phi = sky.latitude_deg*std::numbers::pi/180.;
        const V3 north{std::sin(h),0.,std::cos(h)}, zenith{0.,1.,0.}, west{std::cos(h),0.,-std::sin(h)};
        vec3("uPole",plus(scaled(north,std::cos(phi)),scaled(zenith,std::sin(phi))));
        vec3("uMeridian",plus(scaled(north,-std::sin(phi)),scaled(zenith,std::cos(phi))));
        vec3("uWest",west);
        p.scalar("uSidereal",float(sky.local_sidereal_deg*std::numbers::pi/180.));
        GLint viewport[4]{};
        gl_.GetIntegerv(GL_VIEWPORT,viewport);
        p.scalar("uPixel",float(2.*tangent/std::max(1,viewport[3])));
        vec3("uRight",scaled(right,tangent*camera.aspect));
        vec3("uUp",scaled(up,tangent));
        vec3("uForward",forward);
        vec3("uSun",unit(V3{sky.sun[0],sky.sun[1],sky.sun[2]}));
        gl_.Uniform3f(p.location("uSunDisk"),texture->sun_disk[0],texture->sun_disk[1],texture->sun_disk[2]);
        p.scalar("uSunCos",float(std::cos(.2667*std::numbers::pi/180.)));
        p.scalar("uExposure",float(std::exp2(camera.exposure)));
        p.integer("uLinearOutput",linear);
        gl_.Disable(GL_DEPTH_TEST);
        gl_.DepthMask(0);
        gl_.DrawArrays(GL_TRIANGLES,0,3);
        gl_.DepthMask(GL_TRUE);
        gl_.Enable(GL_DEPTH_TEST);
    }

    void upload_light_list(const M4& view, const StudioLight* lights, std::size_t count) {
        if (count > fields_.size()) throw std::runtime_error("Studio Phong light batch exceeds the shader array");
        integer(phong_,"uNumLights",int(count));
        const auto xyz = [&](GLint at, const V3& v) { gl_.Uniform3f(at,float(v[0]),float(v[1]),float(v[2])); };
        for (std::size_t i = 0; i < count; ++i) {
            const auto& light = lights[i];
            const auto& f = fields_[i];
            // No lighting state on the wire: every source at full mix and the inverse-square falloff, as a captured mix.
            xyz(f.position,point_of(view,light.position));
            xyz(f.color,light.color);
            xyz(f.axis,direction_of(view,light.axis));
            gl_.Uniform1f(f.power,float(light.intensity));
            gl_.Uniform2f(f.cone,float(light.cone[0]),float(light.cone[1]));
            xyz(f.world,light.position);
            gl_.Uniform1f(f.falloff,2.f);
        }
    }
    void build_slime(int material) {
        if (material < 0) throw std::runtime_error("The slime's Phong material is not set");
        struct Vertex { std::array<float,3> position, normal; GLint pose; };
        constexpr int slices = 24, sphere_rings = 10;
        std::vector<Vertex> points;
        const auto tube_vertex = [&](std::size_t ring, int slice) {
            const bool root_cap = ring < SlimeGeometry::cap_rings;
            const bool tip_cap = ring >= SlimeGeometry::cap_rings+SlimeGeometry::body_rings;
            const auto angle = root_cap ? -SlimeGeometry::cap_angle(ring) :
                tip_cap ? SlimeGeometry::cap_angle(SlimeGeometry::tube_rings-1-ring) : 0.;
            const auto azimuth = 2.*std::numbers::pi*slice/slices;
            const auto x = float(std::cos(angle)*std::cos(azimuth));
            const auto z = float(std::cos(angle)*std::sin(azimuth));
            points.push_back({{x,0.f,z},{x,float(std::sin(angle)),z},GLint(1+ring)});
        };
        for (std::size_t ring = 0; ring+1 < SlimeGeometry::tube_rings; ++ring)
            for (int slice = 0; slice < slices; ++slice) {
                const auto next = (slice+1)%slices;
                if (ring) { tube_vertex(ring,slice); tube_vertex(ring+1,slice); tube_vertex(ring,next); }
                if (ring+2 < SlimeGeometry::tube_rings) { tube_vertex(ring,next); tube_vertex(ring+1,slice); tube_vertex(ring+1,next); }
            }
        const auto tube_vertices = GLuint(points.size());
        const auto sphere_vertex = [&](int ring, int slice) {
            const double a = std::numbers::pi*ring/sphere_rings, b = 2.*std::numbers::pi*slice/slices;
            const std::array<float,3> p{float(std::sin(a)*std::cos(b)),float(std::cos(a)),float(std::sin(a)*std::sin(b))};
            points.push_back({p,p,0});
        };
        for (int ring = 0; ring < sphere_rings; ++ring) for (int slice = 0; slice < slices; ++slice) {
            if (ring) { sphere_vertex(ring,slice); sphere_vertex(ring,slice+1); sphere_vertex(ring+1,slice); }
            if (ring+1 < sphere_rings) { sphere_vertex(ring,slice+1); sphere_vertex(ring+1,slice+1); sphere_vertex(ring+1,slice); }
        }
        std::array<Instance,1+SlimeGeometry::drops> instances;
        instances[0] = {identity_matrix,material,0,-1,0};
        for (std::size_t i = 0; i < SlimeGeometry::drops; ++i) instances[i+1] = {identity_matrix,material,GLint(1+SlimeGeometry::tube_rings+i),-1,0};
        const std::array draws{Draw{tube_vertices,1,0,0},Draw{GLuint(points.size())-tube_vertices,GLuint(SlimeGeometry::drops),tube_vertices,1}};
        gl_.GenVertexArrays(2,slime_vaos_.data());
        gl_.GenBuffers(4,slime_buffers_.data());
        gl_.BindBuffer(GL_ARRAY_BUFFER,slime_buffers_[0]);
        gl_.BufferData(GL_ARRAY_BUFFER,GLsizeiptr(points.size()*sizeof(Vertex)),points.data(),GL_STATIC_DRAW);
        gl_.BindBuffer(GL_ARRAY_BUFFER,slime_buffers_[1]);
        gl_.BufferData(GL_ARRAY_BUFFER,GLsizeiptr(sizeof(instances)),instances.data(),GL_STATIC_DRAW);
        gl_.BindBuffer(GL_DRAW_INDIRECT_BUFFER,slime_buffers_[2]);
        gl_.BufferData(GL_DRAW_INDIRECT_BUFFER,GLsizeiptr(sizeof(draws)),draws.data(),GL_STATIC_DRAW);
        for (std::size_t mesh = 0; mesh < slime_vaos_.size(); ++mesh) {
            gl_.BindVertexArray(slime_vaos_[mesh]);
            gl_.BindBuffer(GL_ARRAY_BUFFER,slime_buffers_[0]);
            for (const auto& [slot,offset] : {std::pair{0u,offsetof(Vertex,position)},{1u,offsetof(Vertex,normal)}}) {
                gl_.EnableVertexAttribArray(slot);
                gl_.VertexAttribPointer(slot,3,GL_FLOAT,GL_FALSE,sizeof(Vertex),reinterpret_cast<const void*>(offset));
            }
            if (mesh == 0) {
                gl_.EnableVertexAttribArray(12);
                gl_.VertexAttribIPointer(12,1,GL_INT,sizeof(Vertex),reinterpret_cast<const void*>(offsetof(Vertex,pose)));
            }
            gl_.BindBuffer(GL_ARRAY_BUFFER,slime_buffers_[1]);
            for (GLuint col = 0; col < 4; ++col) {
                gl_.EnableVertexAttribArray(8+col);
                gl_.VertexAttribPointer(8+col,4,GL_FLOAT,GL_FALSE,sizeof(Instance),
                                        reinterpret_cast<const void*>(offsetof(Instance,transform)+col*4*sizeof(float)));
                gl_.VertexAttribDivisor(8+col,1);
            }
            for (const auto& [slot,offset] : {std::pair{2u,offsetof(Instance,material)},{12u,offsetof(Instance,pose)},
                                              {13u,offsetof(Instance,phong_segment)},{14u,offsetof(Instance,light_surface)}}) {
                if (mesh == 0 && slot == 12) continue;
                gl_.EnableVertexAttribArray(slot);
                gl_.VertexAttribIPointer(slot,1,GL_INT,sizeof(Instance),reinterpret_cast<const void*>(offset));
                gl_.VertexAttribDivisor(slot,1);
            }
            gl_.VertexAttribI4i(4,0,0,0,0);
            gl_.VertexAttribI4i(5,1,0,0,0);
            gl_.EnableVertexAttribArray(15);
            gl_.VertexAttribPointer(15,1,GL_FLOAT,GL_FALSE,sizeof(Instance),reinterpret_cast<const void*>(offsetof(Instance,emitter_gain)));
            gl_.VertexAttribDivisor(15,1);
        }
        gl_.GenTextures(1,&slime_poses_);
        slime_ready_ = true;
    }

    Gl& gl_;
    std::shared_ptr<StudioGeometryState> geometry_;
    StudioScene& scene_;
    Multisampling msaa_;
    std::filesystem::path folder_;
    StudioInputs in_;
    PanelSettings panel_{};
    GLuint phong_{}, shadow_{}, vao_{}, mesh_buffer_{}, instances_buffer_{}, draws_{}, visible_draws_{}, glass_draws_{}, shadow_draws_{},
           pose_buffer_{}, fbo_{}, shadow_texture_{}, bound_{}, pose_texture_{}, lamp_pbr_{}, sky_texture_{}, cloud_texture_{},
           sky_shadow_{}, live_shadow_texture_{};
    std::vector<GLuint> textures_;
    std::optional<ArchiveGlGeometryViews> bound_geometry_;
    std::span<const GeometryPose> bound_cpu_poses_;
    std::size_t mesh_buffer_offset_{};
    std::map<unsigned,unsigned> authored_mesh_counts_;
    std::vector<LightReading::Source> sources_, no_sources_;
    int last_feed_{-2};
    std::vector<Draw> opaque_, alternate_opaque_, visible_, caster_draws_;
    std::vector<double> applied_mask_;
    int masked_passes_{}, shadow_passes_{};
    PhongDiagnostics passes_=diagnostics();
    bool timed_{};
    unsigned sweep_frame_{};
    std::array<GLuint,7> queries_{};
    std::array<std::chrono::steady_clock::time_point,7> times_{};
    std::vector<std::pair<Draw,std::size_t>> opaque_instances_, alternate_opaque_instances_;
    std::vector<std::pair<Draw,StudioPlacement>> glass_, alternate_glass_;
    std::vector<LightFields> fields_;
    std::vector<Blade> throws_;
    std::vector<KeyLamp> key_lamps_;
    std::vector<EmitterSurface> emitter_surfaces_;
    std::array<float,3> lamp_radiance_{};
    std::vector<Instance> instances_;                       // the instance buffer's own copy (materials change in it)
    std::vector<std::size_t> buffer_of_source_;             // an instance line's place in the instance buffer
    std::size_t instance_room_{};                           // instances the instance buffer holds
    std::vector<Draw> subject_opaque_;                      // the photo subject's draws; its instances end instances_
    std::vector<std::pair<Draw,V3>> subject_glass_;         // and each glass one's centre
    GLuint subject_draws_{};
    std::array<GLuint,4> material_textures_{};
    std::array<std::size_t,4> material_floats_{};
    std::array<ScreenTexture,std::size_t(Screen::count)> screens_{};
    std::array<ScreenTexture,raster_panel_count> panels_{};
    std::map<int,ConfineClaim> claims_;
    struct PanelView { M4 mvp; V3 eye; float exposure; bool linear; };
    std::optional<PanelView> panel_view_;                    // where the next draw_materials shows them from
    std::map<unsigned,std::uint64_t> mesh_revisions_;
    M4 sun_{}, sky_matrix_{};
    std::optional<M4> wall_;
    V3 shadow_sun_direction_{};
    std::optional<V3> sun_base_color_;
    std::unique_ptr<CameraLensPass> lens_;
    std::unique_ptr<LiveShaders> live_;       // the base and cartoon shaders, when the package carries them
    std::uint64_t sky_shadow_draws_{};        // how many times the sky's depth picture has been drawn
    std::uint64_t casters_{1}, avatar_casters_{1};   // counts the real changes to what casts: the house's, the occupants'
    std::vector<CaptureShadows> capture_shadows_;
    Casting casting_seen_, live_casting_;     // what cast at the last frame, and in the live point lights' pictures
    std::uint64_t lamp_shadow_passes_{};      // how many shadow pictures the live lamps have had drawn
    std::chrono::steady_clock::time_point caster_changed_{};
    bool whole_at_once_{};                    // a direct view: there is no next frame to finish work in
    std::unique_ptr<Prog> sky_program_, sign_program_;
    navigation::Signs atlas_page_{};
    GLuint sign_texture_{};
    std::unique_ptr<Prog> map_program_;
    GLuint map_texture_{};
    bool map_dirty_{true};
    std::array<double,4> map_crop_{};
    std::array<double,2> map_inset_{};
    std::optional<LightSurface> light_surface_;
    std::set<unsigned> live_meshes_;
    std::uint64_t uploaded_mesh_order_{};
    std::vector<GeometryPose> uploaded_poses_;
    std::vector<StudioLight> preview_lights_;
    std::vector<std::size_t> preview_emissive_order_;
    std::vector<std::size_t> preview_passes_;
    std::set<std::size_t> live_moved_;       // point lights (places after the fixed ones) whose shadow layers are owed
    std::uint64_t preview_pose_revision_{};
    std::vector<double> preview_influence_mask_, shadow_key_, shadow_words_;
    struct Reach { std::vector<double> key,mask; std::uint64_t serial{},first{},received{}; bool pending{}; };
    std::array<Reach,3> reach_{};
    std::uint64_t light_serial_{}, shadow_serial_{}, shadow_received_{}, shadow_groups_{};
    std::uint64_t preview_mix_revision_{}, group_revision_{};
    std::size_t preview_light_limit_{};
    double filter_revision_{-1.}, sky_revision_{-1.}, cloud_revision_{-1.};
    AvatarVisibility avatar_visibility_{AvatarVisibility::all};
    Target small_;             // a level's smaller picture, before it is enlarged
    double drawn_size_{1.};    // the share of the picture's width and height this frame is drawn at
    bool dirty_{true}, mesh_changed_{}, high_detail_{}, preview_empty_{true}, live_sources_valid_{},
         sky_shadow_ready_{}, wall_shadow_ready_{}, sun_owed_{};
    bool slime_ready_{};
    std::array<GLuint,2> slime_vaos_{};
    std::array<GLuint,4> slime_buffers_{};
    GLuint slime_poses_{};
};


// The row's context and everything it draws with.
class Raster {
public:
    Raster() = default;
    Raster(const Raster&) = delete;
    Raster& operator=(const Raster&) = delete;
    ~Raster() { close(); }

    bool ready() const { return context_ != 0; }
    // Opens the hidden window's context and the programs; false (and why) when no context opens.
    bool open(const std::string& geometry,std::string& error,
              const nodus::gpu::OpenGLDeviceIdentity* expected=nullptr,
              nodus::gpu::ProtectedContextPolicy policy=nodus::gpu::ProtectedContextPolicy::RequireNvAffinity) {
        if (context_) {
            if(!expected || (assigned_identity_ && assigned_identity_->adapter==expected->adapter &&
               assigned_identity_->node_mask==expected->node_mask &&
               gp_mem_backend_get_registered_gl_context(assigned_context().context_id)==assigned_context().context_id))
                return true;
            error="Phong worker's current context belongs to a different assigned device";
            return false;
        }
        if(expected) {
            assigned_=std::make_unique<nodus::gpu::gl_context::ContextOwner>();
            if(!assigned_->open(expected->adapter,policy,error) || !assigned_->register_verified_context(*expected,error)) {
                assigned_.reset();
                return false;
            }
            context_=assigned_->id();
            assigned_identity_=*expected;
        } else {
            if (!own_.open(true,error)) { close(); return false; }
            context_=own_.id();
        }
        if (diagnostics().profile) {
            const auto get = reinterpret_cast<const unsigned char* (*)(unsigned)>(proc("glGetString"));
            if (get) if (const auto* renderer=get(0x1F01)) // GL_RENDERER
                std::fprintf(stderr,"[phong_raster] renderer %s\n",reinterpret_cast<const char*>(renderer));
            const gp_gl_compute_context native{context_,nodus::gpu::gl_context::procedure,nodus::gpu::gl_context::current_context,nullptr};
            nodus::gpu::OpenGLDeviceIdentity identity{};
            if (nodus::gpu::query_opengl_device_identity(native,identity)==nodus::gpu::OpenGLIdentityStatus::available) {
                std::fprintf(stderr,"[phong_raster] adapter-luid=");
                for (auto byte:identity.adapter) std::fprintf(stderr,"%02x",unsigned(byte));
                std::fprintf(stderr," node-mask=%u\n",identity.node_mask);
            } else std::fprintf(stderr,"[phong_raster] adapter identity unavailable\n");
        }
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
        if (context_ && current()) {
            studio_.reset();
            for (auto& feed : feeds_) for (auto& t : feed) release(t);
            release(still_);
            release(lens_);
            if (lens_map_) gl_.DeleteTextures(1,&lens_map_);
            if (lens_vao_) gl_.DeleteVertexArrays(1,&lens_vao_);
            if (lens_program_) gl_.DeleteProgram(lens_program_);
            lens_map_ = lens_vao_ = lens_program_ = 0;
            if (mesh_buffer_) gl_.DeleteBuffers(1,&mesh_buffer_);
            if (cloud_buffer_) gl_.DeleteBuffers(1,&cloud_buffer_);
            if (mesh_vao_) gl_.DeleteVertexArrays(1,&mesh_vao_);
            if (cloud_vao_) gl_.DeleteVertexArrays(1,&cloud_vao_);
            if (mesh_program_) gl_.DeleteProgram(mesh_program_);
            if (cloud_program_) gl_.DeleteProgram(cloud_program_);
            mesh_buffer_ = cloud_buffer_ = mesh_vao_ = cloud_vao_ = mesh_program_ = cloud_program_ = 0;
        }
        if(assigned_) assigned_.reset();
        else if(!borrowed_context_.context_id) own_.close();
        context_ = 0;
        assigned_identity_.reset();
        borrowed_context_={};
    }

    bool current() {
        if(borrowed_context_.context_id)return borrowed_context_.current_context(borrowed_context_.user)==borrowed_context_.context_id;
        if (!context_) return false;
        return assigned_ ? assigned_->make_current() : own_.make_current();
    }
    gp_gl_compute_context assigned_context() const {return assigned_?assigned_->callbacks():borrowed_context_;}
    // The table's next run may be on another thread (its run mode can change at any tick), and a context current on one
    // thread cannot be made current on another: every run lets go of it.
    void release_current() const {
        if(assigned_)assigned_->release_current();
        else if(!borrowed_context_.context_id)own_.release_current();
    }

    // Adopt the native library's current manager context for archive drawing.
    // It remains owned, registered and closed by the bound native job.
    bool borrow_context(const gp_gl_compute_context& context,const nodus::gpu::OpenGLDeviceIdentity& expected,std::string& error) {
        if(context_) {error="The raster already owns a context";return false;}
        nodus::gpu::OpenGLDeviceIdentity actual{};
        if(!context.context_id || !context.current_context || context.current_context(context.user)!=context.context_id ||
           gp_mem_backend_get_registered_gl_context(context.context_id)!=context.context_id ||
           nodus::gpu::query_opengl_device_identity(context,actual)!=nodus::gpu::OpenGLIdentityStatus::available ||
           actual.adapter!=expected.adapter || actual.node_mask!=expected.node_mask) {
            error="Archive raster cannot borrow an unverified assigned context";
            return false;
        }
        if(!gl_.load()){error="The assigned OpenGL entry points did not load";return false;}
        borrowed_context_=context;
        context_=context.context_id;
        assigned_identity_=expected;
        return true;
    }

    // The Studio program and scene from the shaders' folder and what the scene ports brought; replaces the last.
    void load_studio(const std::string& shaders,const PhongRasterScene& scene,std::shared_ptr<StudioGeometryState> geometry={}) {
        const auto read_text = [&](const char* name) {
            std::ifstream in(std::filesystem::path(shaders)/name,std::ios::binary);
            if (!in) throw std::runtime_error(std::string("Missing Studio shader ")+name+" in "+shaders);
            return std::string(std::istreambuf_iterator<char>(in),{});
        };
        const auto vertex = read_text("studio.vert.glsl"), fragment = read_text("studio.frag.glsl");
        if(!geometry)geometry=std::make_shared<StudioGeometryState>(parse_scene(scene.property,shaders));
        studio_.reset();
        studio_ = std::make_unique<Studio>(gl_,vertex,fragment,std::move(geometry),scene.mesh,scene.materials,std::filesystem::path(shaders));
    }
    void load_bound_studio(const std::string& shaders,const std::string& property,
                           const std::map<std::string,std::vector<std::uint8_t>>& materials,
                           std::span<const std::uint8_t> mesh_for_bounds,const ArchiveGlGeometryViews& views) {
        auto parsed=parse_scene(property,shaders,false);
        if(!checked_archive_geometry_views(views,assigned_context(),parsed.vertices,parsed.poses.size()))
            throw std::runtime_error("Archive Studio geometry does not belong to its assigned current library context");
        const auto read_text=[&](const char* name) {
            std::ifstream in(std::filesystem::path(shaders)/name,std::ios::binary);
            if(!in)throw std::runtime_error(std::string("Missing Studio shader ")+name+" in "+shaders);
            return std::string(std::istreambuf_iterator<char>(in),{});
        };
        const auto vertex=read_text("studio.vert.glsl"),fragment=read_text("studio.frag.glsl");
        studio_.reset();
        studio_=std::make_unique<Studio>(gl_,vertex,fragment,std::make_shared<StudioGeometryState>(std::move(parsed)),mesh_for_bounds,materials,std::filesystem::path(shaders),&views);
    }
    Studio* studio() { return studio_.get(); }
    // The straight picture seen through a lens: every output pixel reads the place the map names, between its four
    // neighbours. The map goes to the card once per lens (its revision); outside the lens is black.
    Target& bend(const Target& source,const std::vector<std::array<float,2>>& map,std::uint64_t revision) {
        if(map.size()!=std::size_t(source.width)*source.height)throw std::runtime_error("The lens map is not the picture's size");
        if(!lens_program_) {
            lens_program_=program(R"(#version 430 core
void main() {
    vec2 corner = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(corner*2.-1.,0.,1.);
})",R"(#version 430 core
uniform sampler2D uPicture;
uniform sampler2D uMap;
out vec4 color;
void main() {
    ivec2 size = textureSize(uPicture,0), at = ivec2(gl_FragCoord.xy);
    vec2 place = texelFetch(uMap,ivec2(at.x,size.y-1-at.y),0).xy;
    color = vec4(0.,0.,0.,1.);
    if (place.x < -.5 || place.y < -.5) return;
    place = clamp(place,vec2(0.),vec2(size-1));
    ivec2 low = ivec2(place), high = min(low+1,size-1);
    vec2 part = place-vec2(low);
    int upper = size.y-1-low.y, lower = size.y-1-high.y;   // the map counts rows from the top
    vec3 a = mix(texelFetch(uPicture,ivec2(low.x,upper),0).rgb,texelFetch(uPicture,ivec2(high.x,upper),0).rgb,part.x);
    vec3 b = mix(texelFetch(uPicture,ivec2(low.x,lower),0).rgb,texelFetch(uPicture,ivec2(high.x,lower),0).rgb,part.x);
    color.rgb = mix(a,b,part.y);
})");
            gl_.GenVertexArrays(1,&lens_vao_);
            gl_.GenTextures(1,&lens_map_);
            lens_revision_=0;
        }
        ensure(lens_,source.width,source.height,GL_RGBA8);
        gl_.ActiveTexture(GL_TEXTURE0+22);
        gl_.BindTexture(GL_TEXTURE_2D,lens_map_);
        if(lens_revision_!=revision) {
            gl_.TexImage2D(GL_TEXTURE_2D,0,GLint(GL_RG32F),source.width,source.height,0,GL_RG,GL_FLOAT,map.data());
            gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
            gl_.TexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
            lens_revision_=revision;
        }
        gl_.ActiveTexture(GL_TEXTURE0+21);
        gl_.BindTexture(GL_TEXTURE_2D,source.color);
        gl_.BindFramebuffer(GL_FRAMEBUFFER,lens_.fbo);
        gl_.Viewport(0,0,source.width,source.height);
        gl_.Disable(GL_DEPTH_TEST);
        gl_.Disable(GL_BLEND);
        gl_.DepthMask(0);
        gl_.UseProgram(lens_program_);
        gl_.Uniform1i(gl_.GetUniformLocation(lens_program_,"uPicture"),21);
        gl_.Uniform1i(gl_.GetUniformLocation(lens_program_,"uMap"),22);
        gl_.BindVertexArray(lens_vao_);
        gl_.DrawArrays(GL_TRIANGLES,0,3);
        gl_.DepthMask(GL_TRUE);
        return lens_;
    }
    Target& prepare(Target& target, int width, int height, GLenum format) { ensure(target,width,height,format); return target; }
    // The target's pixels as 8-bit RGBA, top row first.
    std::vector<std::uint8_t> read8(const Target& target) {
        std::vector<std::uint8_t> bottom_up(std::size_t(target.width)*std::size_t(target.height)*4), top_down(bottom_up.size());
        gl_.BindFramebuffer(GL_FRAMEBUFFER,target.fbo);
        gl_.ReadPixels(0,0,target.width,target.height,GL_RGBA,GL_UNSIGNED_BYTE,bottom_up.data());
        const auto pitch = std::size_t(target.width)*4;
        for (int y = 0; y < target.height; ++y)
            std::memcpy(top_down.data()+std::size_t(y)*pitch,bottom_up.data()+std::size_t(target.height-1-y)*pitch,pitch);
        return top_down;
    }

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
    void release(Target& t) { release_target(gl_,t); }
    void ensure(Target& t, int width, int height, GLenum format) { ensure_target(gl_,t,width,height,format); }

    Gl gl_;
    std::uintptr_t context_{};
    nodus::gpu::gl_context::Offscreen own_;
    std::unique_ptr<nodus::gpu::gl_context::ContextOwner> assigned_;
    gp_gl_compute_context borrowed_context_{};
    std::optional<nodus::gpu::OpenGLDeviceIdentity> assigned_identity_;
    GLuint mesh_program_{}, cloud_program_{}, mesh_vao_{}, mesh_buffer_{}, cloud_vao_{}, cloud_buffer_{};
    GLsizei vertices_{};
    std::array<std::array<Target,2>,phong_bake_feed+1> feeds_{};
    Target still_{}, lens_{};
    GLuint lens_program_{}, lens_vao_{}, lens_map_{};
    std::uint64_t lens_revision_{};
    std::unique_ptr<Studio> studio_;
};

std::uint64_t make_u8(const std::vector<std::uint8_t>& bytes) {
    const std::uint64_t shape[1]{bytes.size()};
    const auto h = nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
    if (h && nodus_tensor_write(h,0,bytes.data(),bytes.size()) != std::int64_t(bytes.size())) {
        nodus_tensor_destroy(h);
        return 0;
    }
    return h;
}
// A video frame as a tensor: U8 [height, width, 4].
std::uint64_t make_frame(std::span<const std::uint8_t> pixels, int width, int height) {
    const std::uint64_t shape[3]{std::uint64_t(height),std::uint64_t(width),4};
    const auto h = nodus_tensor_create(NODUS_DTYPE_U8,3,shape);
    if (h && nodus_tensor_write(h,0,pixels.data(),pixels.size()) != std::int64_t(pixels.size())) {
        nodus_tensor_destroy(h);
        return 0;
    }
    return h;
}
// The bytes of a U8 tensor handle the row was sent; empty when it is not one. The handle is destroyed when `own`.
std::vector<std::uint8_t> bytes_of(std::uint64_t handle, bool own, std::size_t limit = std::size_t(1)<<30) {
    std::vector<std::uint8_t> bytes;
    NodusTensorDesc desc{};
    if (handle && nodus_tensor_describe(handle,&desc) == NODUS_OK && desc.dtype == NODUS_DTYPE_U8 && desc.total_bytes <= limit) {
        bytes.resize(std::size_t(desc.total_bytes));
        if (!bytes.empty() && nodus_tensor_read(handle,0,bytes.data(),bytes.size()) != std::int64_t(bytes.size())) bytes.clear();
    }
    if (own && handle) nodus_tensor_destroy(handle);
    return bytes;
}

// A 24-bit BMP of linear RGBA float pixels (bottom row first, as OpenGL reads them): gamma 2.2.
std::vector<std::uint8_t> bmp_of(const std::vector<float>& rgba, int width, int height) {
    const std::size_t pitch = (std::size_t(width)*3+3)&~std::size_t(3), image = pitch*std::size_t(height);
    std::vector<std::uint8_t> file(54+image,0);
    const auto u32 = [&](std::size_t at, std::uint32_t v) { std::memcpy(file.data()+at,&v,4); };
    file[0] = 'B'; file[1] = 'M';
    u32(2,std::uint32_t(file.size())); u32(10,54); u32(14,40); u32(18,std::uint32_t(width)); u32(22,std::uint32_t(height));
    file[26] = 1; file[28] = 24; u32(34,std::uint32_t(image));
    std::vector<float> shown(std::size_t(width)*std::size_t(height)*3);
    for (std::size_t i = 0; i < shown.size(); ++i) shown[i] = std::clamp(rgba[i/3*4+i%3],0.f,1.f);
    hdr_display::raise(shown,1./2.2);
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
        const float* p = &shown[(std::size_t(y)*std::size_t(width)+std::size_t(x))*3];
        auto* out = &file[54+std::size_t(y)*pitch+std::size_t(x)*3];
        for (int c = 0; c < 3; ++c) out[2-c] = hdr_display::byte_of(p[c]);
    }
    return file;
}
// The screen bytes of a scene-linear RGBA picture (bottom row first, as OpenGL reads it): RGB, top row first.
std::vector<std::uint8_t> screen_bytes(std::span<const float> rgba, int width, int height, double scale) {
    std::vector<float> scene(std::size_t(width)*height*3);
    for (int y=0;y<height;++y) for (int x=0;x<width;++x) for (int c=0;c<3;++c)
        scene[(std::size_t(y)*width+x)*3+c]=rgba[(std::size_t(height-1-y)*width+x)*4+c];
    std::vector<std::uint8_t> out(scene.size());
    hdr_display::sample_all(scene,scale,out);
    return out;
}
// A 24-bit BMP of display-referred 8-bit RGBA pixels, top row first.
std::vector<std::uint8_t> bmp_of8(const std::vector<std::uint8_t>& rgba, int width, int height) {
    const std::size_t pitch = (std::size_t(width)*3+3)&~std::size_t(3), image = pitch*std::size_t(height);
    std::vector<std::uint8_t> file(54+image,0);
    const auto u32 = [&](std::size_t at, std::uint32_t v) { std::memcpy(file.data()+at,&v,4); };
    file[0] = 'B'; file[1] = 'M';
    u32(2,std::uint32_t(file.size())); u32(10,54); u32(14,40); u32(18,std::uint32_t(width)); u32(22,std::uint32_t(height));
    file[26] = 1; file[28] = 24; u32(34,std::uint32_t(image));
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
        const auto* p = &rgba[(std::size_t(height-1-y)*std::size_t(width)+std::size_t(x))*4];
        auto* out = &file[54+std::size_t(y)*pitch+std::size_t(x)*3];
        for (int c = 0; c < 3; ++c) out[2-c] = p[c];
    }
    return file;
}
std::map<std::string,int> read_catalogue(const std::vector<std::uint8_t>& text) {
    std::map<std::string,int> catalogue;
    std::istringstream in(std::string(text.begin(),text.end()));
    std::string name;
    int material{};
    while (in >> std::quoted(name) >> material) catalogue[name] = material;
    return catalogue;
}

// Scene-linear RGBA with its bottom row first, to sRGB bytes with the top row first, channels 3 or 4 (alpha 255).
std::vector<std::uint8_t> exposed_bytes(std::span<const float> linear,int width,int height,double exposure,int channels) {
    // Marble Studio's automatic white (marble_photo.py) is the 99th
    // percentile of positive linear luminance. Rack-face photos additionally
    // use a fresh viewer eye and -0.5 stops (blueprint_reference.py).
    // Establish that one exposure before encoding the entire surround.
    std::vector<float> luminance;
    luminance.reserve(linear.size()/4);
    for(std::size_t i=0;i<linear.size();i+=4){
        const float y=.2126f*linear[i]+.7152f*linear[i+1]+.0722f*linear[i+2];
        if(std::isfinite(y) && y>0.f)luminance.push_back(y);
    }
    double white=1.e-6;
    if(!luminance.empty()){
        const double position=.99*double(luminance.size()-1);
        const auto lower=std::size_t(position);
        std::nth_element(luminance.begin(),luminance.begin()+lower,luminance.end());
        const auto upper=lower+1<luminance.size()?*std::min_element(luminance.begin()+lower+1,luminance.end()):luminance[lower];
        white=std::max(white,std::lerp(double(luminance[lower]),double(upper),position-lower));
    }
    const double scale=std::exp2(exposure-.5)/white;
    std::vector<std::uint8_t> pixels(std::size_t(width)*height*channels,255);
    const std::vector<std::uint8_t> shown=screen_bytes(linear,width,height,scale);
    for (std::size_t i=0;i<std::size_t(width)*height;++i) for (int c=0;c<3;++c) pixels[i*channels+c]=shown[i*3+c];
    return pixels;
}

std::vector<std::uint8_t> capture_panorama(Raster& raster,const V3& eye,int width,int height,double exposure,
                                           bool preview=false,const DrawRequest* live=nullptr) {
    if (!raster.studio() || width<2 || width>8192 || height<1 || width!=2*height ||
        !std::ranges::all_of(eye,[](double x){return std::isfinite(x);}))
        throw std::runtime_error("Invalid panorama capture");
    DrawRequest view = live ? *live : DrawRequest{};
    view.eye=eye;
    view.fov=panorama::field_of_view;
    view.ev=exposure;
    view.linear=!live;
    view.panorama=true;
    view.static_background=!live;
    view.panorama_preview=preview && !live;
    if (live) {
        // The forward camera's visibility mask and light list only cover its own field.
        std::ranges::fill(view.plan.visible,1.);
        view.plan.passes.clear();
        view.plan.filtered=view.plan.sampled=false;
    } else view.blur=false;
    const int side=std::max(1,width/4);
    auto& target=raster.prepare(raster.still_target(),side,side,live ? GL_RGBA8 : GL_RGBA32F);
    view.target=&target;
    view.width=view.height=side;
    std::array<DrawRequest,6> views;
    for (std::size_t face=0;face<views.size();++face) {
        view.direction=panorama::faces[face].forward;
        view.up=panorama::faces[face].up;
        view.changed=face==0 && (!live || live->changed);
        views[face]=view;
    }
    std::array<std::vector<float>,6> faces;
    if(live || preview) {
        // The coarse sphere uses the existing direct Phong draw and common
        // scene-linear eye/stitch path. The high-quality path still stacks
        // every individual light exposure with its shadows.
        for(std::size_t face=0;face<views.size();++face) {
            raster.studio()->draw(views[face]);
            faces[face]=raster.read(target);
        }
    } else {
        auto captures=raster.studio()->capture_hdr(views);
        std::move(captures.begin(),captures.end(),faces.begin());
    }
    const auto surround=panorama::stitch(faces,side,width,height);
    if (!live) return exposed_bytes(surround,width,height,exposure,4);
    // The live draw has already applied the player's exposure and display transform.
    std::vector<std::uint8_t> pixels(surround.size(),255);
    for (int y=0;y<height;++y) for (int x=0;x<width;++x) {
        const auto from=(std::size_t(height-1-y)*width+x)*4;
        const auto to=(std::size_t(y)*width+x)*4;
        for (int c=0;c<3;++c) pixels[to+c]=hdr_display::byte_of(surround[from+c]);
    }
    return pixels;
}

// A photo order on its way: its picture so far, and the window of the sensor that is being exposed. A player's own camera has its
// lens and its whole sensor at once; every other picture is made a window at a time.
struct Photographing {
    PhotoOrder order;
    int reply_pin{raster_photo_pin};
    std::vector<PhotoWindow> windows;
    std::size_t window{};
    Studio::Exposing exposing;
    std::vector<float> linear;
};
constexpr int photo_window = 1024;

// Goes on with a photo order's picture until `until` has passed: one view, square on, no people, no lens blur. RGB, top row first,
// when it is whole, else nothing.
std::vector<std::uint8_t> capture_photo(Raster& raster,Photographing& work,std::chrono::steady_clock::time_point until) {
    const auto& order=work.order;
    DrawRequest view;
    view.eye=order.eye;
    view.direction=order.direction;
    view.up=order.up;
    const auto side=cross_of(view.up,view.direction);
    if (!raster.studio() || order.width<1 || order.height<1 || !(side[0]*side[0]+side[1]*side[1]+side[2]*side[2]>1.e-12))
        throw std::runtime_error("Invalid photo view");
    view.fov=order.vertical_fov;    // DrawRequest::fov is the vertical field, degrees (camera_projection)
    view.ev=order.ev;
    view.linear=true;
    view.static_background=true;
    view.blur=false;
    view.changed=true;
    if (const auto& s=order.studio; s!=std::array<double,6>{}) view.lamp_room={V3{s[0],s[1],s[2]},V3{s[3],s[4],s[5]}};
    view.width=order.width;
    view.height=order.height;
    const int tile_size=order.player_view ? 0 : 2048;
    const auto crop=order.window.value_or(PhotoWindow{0,0,order.width,order.height});
    if (work.windows.empty()) {
        if (order.player_view) work.windows={crop};
        else for (int y=0;y<crop.height;y+=photo_window) for (int x=0;x<crop.width;x+=photo_window)
            work.windows.push_back({crop.x+x,crop.y+y,std::min(photo_window,crop.width-x),std::min(photo_window,crop.height-y)});
        work.linear.assign(std::size_t(crop.width)*crop.height*4,0.f);
    }
    do {
        const auto part=work.windows[work.window];
        view.target=&raster.prepare(raster.still_target(),part.width,part.height,GL_RGBA32F);
        raster.studio()->capture_hdr(std::span<const DrawRequest>(&view,1),tile_size,part,&work.exposing,until);
        if (!work.exposing.done) return {};
        // The sensor's rows run upwards.
        const int left=part.x-crop.x, bottom=crop.y+crop.height-part.y-part.height;
        for (int row=0;row<part.height;++row)
            std::copy_n(work.exposing.linear.front().data()+std::size_t(row)*part.width*4,std::size_t(part.width)*4,
                        work.linear.data()+(std::size_t(bottom+row)*crop.width+left)*4);
        work.exposing={};
        if (++work.window==work.windows.size()) return exposed_bytes(work.linear,crop.width,crop.height,order.ev,3);
    } while (std::chrono::steady_clock::now()<until);
    return {};
}

// The base shader's sphere: six direct views, already displayed at the exposure the live base view has, so the faces are
// only stitched. No people, as in the still panorama above.
std::vector<std::uint8_t> capture_base_panorama(Raster& raster,const V3& eye,int width,int height,double exposure) {
    if (!raster.studio() || width<4 || width>8192 || height<2 || width!=2*height ||
        !std::ranges::all_of(eye,[](double x){return std::isfinite(x);}))
        throw std::runtime_error("Invalid base panorama capture");
    const int side=width/4;
    auto& target=raster.prepare(raster.still_target(),side,side,GL_RGBA32F);
    DrawRequest view;
    view.target=&target;
    view.width=view.height=side;
    view.eye=eye;
    view.fov=panorama::field_of_view;
    view.ev=exposure;
    view.shader=int(phong_shader_base);
    view.static_background=true;
    view.blur=false;
    view.fallback_samples=4;
    std::array<std::vector<float>,6> faces;
    for (std::size_t face=0;face<faces.size();++face) {
        view.direction=panorama::faces[face].forward;
        view.up=panorama::faces[face].up;
        view.changed=face==0;
        raster.studio()->draw(view);
        faces[face]=raster.read(target);
    }
    const auto sphere=panorama::stitch(faces,side,width,height);
    std::vector<std::uint8_t> pixels(sphere.size());
    for (int y=0;y<height;++y) for (int x=0;x<width;++x) {
        const auto source=(std::size_t(height-1-y)*width+x)*4, target_at=(std::size_t(y)*width+x)*4;
        for (int c=0;c<3;++c) pixels[target_at+c]=std::uint8_t(std::clamp(sphere[source+c],0.f,1.f)*255.f+.5f);
        pixels[target_at+3]=255;
    }
    return pixels;
}

#if defined(STUDIO_ARCHIVE_PHONG_BOUND)
class BoundArchivePhong final : public ArchivePhongRenderer {
public:
    BoundArchivePhong(std::filesystem::path archive,const gp_gl_compute_context& context,
                      const nodus::gpu::OpenGLDeviceIdentity& identity):archive_(std::move(archive)) {
        std::string error;
        if(!raster_.borrow_context(context,identity,error))throw std::runtime_error(error);
    }

    PanoramaVariantFrame draw(ArchiveGlReplayOwner& owner,const ArchiveGlReplayResult& replay,
                              std::uint64_t generation) override {
        const auto& source=replay.terminal.receipt.order.target;
        const auto& request=source.request;
        const auto log=archive_.parent_path()/"geometry-log";
        const auto trusted=archive_refinement_source(archive_,request);
        const auto selected=archived_refinement_exposure(archive_,request);
        if(!generation || !replay.geometry || replay.terminal.receipt.status!=ArchiveReplayStatus::complete ||
           !trusted || !selected || trusted->geometry.source_stream!=source.geometry.source_stream ||
           trusted->geometry.sequence!=source.geometry.sequence || trusted->package!=source.package ||
           trusted->eye!=source.eye || trusted->room!=source.room ||
           std::memcmp(&trusted->environment,&source.environment,sizeof(RecordedSky)))
            throw std::runtime_error("Archive Phong source has no exact matched native exposure");

        const auto refresh=[&](std::uint64_t channel) {
            const auto size=owner.input_extent(replay.terminal,channel);
            if(!size || *size>SIZE_MAX)throw std::runtime_error("Archive Phong input directory unavailable");
            auto& bytes=inputs_[channel];
            if(!*size) {
                const bool changed=!bytes.empty();bytes.clear();return changed;
            }
            const auto loan=owner.host_input(replay.terminal,channel);
            if(!loan || loan.bytes()!=*size)throw std::runtime_error("Archive Phong input range unavailable");
            const auto* start=static_cast<const std::uint8_t*>(loan.data());
            if(bytes.size()==*size && std::equal(bytes.begin(),bytes.end(),start))return false;
            bytes.assign(start,start+std::size_t(*size));
            return true;
        };
        const auto object=[&]<class T>(std::uint64_t channel) {
            T value{};
            const auto& bytes=inputs_.at(channel);
            if(bytes.size()!=sizeof(T))throw std::runtime_error("Archive Phong input has the wrong native type");
            std::memcpy(&value,bytes.data(),sizeof(T));
            return value;
        };
        refresh(render_selected_exposure_channel);
        const auto exposure=object.operator()<ArchivedRenderExposure>(render_selected_exposure_channel);
        if(std::memcmp(&exposure,&*selected,sizeof(exposure)))throw std::runtime_error("Replay exposure differs from the recorded draw");
        const std::string package(source.package.begin(),source.package.end());
        const bool package_changed=package_id_!=package;
        if(package_changed) {
            const auto verified=verify_render_package(log,package);
            if(!verified)throw std::runtime_error("Archive native render package is unavailable");
            package_path_=verified->directory;
            std::ifstream property(package_path_/"studio-property.sdl.txt",std::ios::binary);
            if(!property)throw std::runtime_error("Archive Studio property unavailable");
            property_.assign(std::istreambuf_iterator<char>(property),{});
        }
        static constexpr const char* names[]{"pbr","phong","enamel","texstack","inventory-materials"};
        bool recreate=package_changed || source.geometry.source_stream!=source_stream_ || !raster_.studio() || !same_views(*replay.geometry);
        std::map<std::string,std::vector<std::uint8_t>> changed;
        for(std::size_t k=0;k<5;++k) {
            const bool updated=refresh(8+k);
            const auto& bytes=inputs_[8+k];
            if(k<4 && bytes.empty())throw std::runtime_error("Archive material table missing");
            if(updated || package_changed) {
                if(k==4 || materials_[names[k]].size()!=bytes.size())recreate=true;
                materials_[names[k]]=bytes;
                if(k<4)changed[names[k]]=bytes;
            }
        }
        if(refresh(40))recreate=true;
        // The source-list's presence distinguishes an explicitly empty list
        // from the authored defaults. The existing length directory carries
        // contents; the source packet records whether a list was ever given.
        const bool sources_given=bool(geometry_archive_latest_input(log,source.geometry,34));
        if(sources_given!=sources_given_)recreate=true;
        std::array<bool,std::size_t(Screen::count)> changed_screens{};
        for(std::size_t k=0;k<changed_screens.size();++k) {
            const bool dimensions=refresh(render_screen_size_channel+k);
            const bool pixels=refresh(render_screen_pixels_channel+k);
            changed_screens[k]=dimensions||pixels;
            if(changed_screens[k] && inputs_[render_screen_pixels_channel+k].empty())recreate=true;
        }
        if(!recreate && !changed.empty() && !raster_.studio()->set_material_tables(changed))recreate=true;
        if(recreate) {
            const auto mesh=owner.host_mesh(replay.terminal);
            if(!mesh)throw std::runtime_error("Archive mesh bounds range unavailable");
            raster_.load_bound_studio(package_path_.string(),property_,materials_,
                {static_cast<const std::uint8_t*>(mesh.data()),mesh.bytes()},*replay.geometry);
            const auto& assignment=inputs_[40];
            if(assignment.size()%8)throw std::runtime_error("Archive material assignments malformed");
            std::vector<std::uint32_t> pairs(assignment.size()/4);
            if(!pairs.empty()) {
                std::memcpy(pairs.data(),assignment.data(),assignment.size());
                raster_.studio()->set_instance_materials(pairs.data(),pairs.size()/2);
            }
            views_=*replay.geometry;
            package_id_=package;
            source_stream_=source.geometry.source_stream;
            sources_given_=sources_given;
        }
        auto& studio=*raster_.studio();
        auto& in=studio.inputs();
        in=StudioInputs{};
        for(auto channel:{13ull,14ull,15ull,20ull,21ull,26ull,27ull,32ull,33ull,34ull})refresh(channel);
        in.sky=object.operator()<SkyState>(15);
        if(std::memcmp(&*in.sky,&source.environment.sky,sizeof(SkyState)))throw std::runtime_error("Archive sky source mismatch");
        if(!inputs_[13].empty())in.sky_texture=std::make_shared<SkyTexture>(object.operator()<SkyTexture>(13));
        if(!inputs_[14].empty())in.clouds=std::make_shared<CloudTexture>(object.operator()<CloudTexture>(14));
        if((in.sky_texture?in.sky_texture->revision:0.)!=source.environment.sky_texture_revision ||
           (in.clouds?in.clouds->revision:0.)!=source.environment.cloud_texture_revision)
            throw std::runtime_error("Archive sky texture source mismatch");
        if(!inputs_[20].empty()) {
            const auto console=object.operator()<std::array<double,6>>(20);
            std::copy_n(console.begin(),4,in.console_view.begin());
            std::copy_n(console.begin()+4,2,in.console_inset.begin());
        }
        if(!inputs_[21].empty())in.player_pixel=object.operator()<std::array<double,2>>(21);
        const auto lines=[&](std::uint64_t channel) {
            const auto& bytes=inputs_.at(channel);
            return std::istringstream(std::string(bytes.begin(),bytes.end()));
        };
        {
            auto lamps=lines(26),supply=lines(27),groups=lines(32),levels=lines(33),sources=lines(34);
            std::string name,group;
            std::array<double,4> lamp{};
            while(lamps>>std::quoted(name)>>lamp[0]>>lamp[1]>>lamp[2]>>lamp[3])in.lamps[name]=lamp;
            int position{};
            while(supply>>std::quoted(name)>>position)in.supply[name]=position;
            while(groups>>std::quoted(name))in.group_names.push_back(name);
            double level{};
            while(levels>>std::quoted(name)>>level)in.light_levels[name]=level;
            while(sources>>std::quoted(name)>>std::quoted(group))in.light_sources.emplace_back(name,group);
            std::sort(in.light_sources.begin(),in.light_sources.end());
            in.light_sources.erase(std::unique(in.light_sources.begin(),in.light_sources.end()),in.light_sources.end());
            in.light_sources_given=sources_given;
        }
        const auto panel=render_mirror_channel+phong_state_panel;
        refresh(panel);
        if(!inputs_[panel].empty()) {
            const auto state=object.operator()<PhongPanelState>(panel);
            for(int lane=0;lane<phong_lanes;++lane)in.lanes[std::size_t(lane)]=lane_settings(state,lane);
            for(std::size_t i=0;i<in.digits.size();++i)in.digits[i]=state.powered?int(state.digits[i]):0;
            in.have_lanes=true;
        }
        const auto lighting=render_mirror_channel+phong_state_lighting;
        refresh(lighting);
        if(!inputs_[lighting].empty() && !studio.set_lighting(inputs_[lighting]))
            throw std::runtime_error("Archive light source record malformed");
        const auto camera=render_mirror_channel+phong_state_camera;
        refresh(camera);
        if(!inputs_[camera].empty()) {
            const auto& bytes=inputs_[camera];
            if(bytes.size()%sizeof(double) || bytes.size()<15*sizeof(double))throw std::runtime_error("Archive camera state malformed");
            std::vector<double> status(bytes.size()/sizeof(double));
            std::memcpy(status.data(),bytes.data(),bytes.size());
            if(!std::isfinite(status[14]) || status[14]<0. || status[14]>double(status.size()-15) ||
               std::floor(status[14])!=status[14])throw std::runtime_error("Archive camera mask malformed");
            in.camera.present=true;in.camera.request=std::uint64_t(status[0]);in.camera.group_revision=std::uint64_t(status[4]);
            in.camera.high_detail=status[5]!=0.;in.camera.sampled=status[6]!=0.;
            in.camera.group_mask.assign(status.begin()+15,status.begin()+15+std::size_t(status[14]));
        }
        for(std::size_t k=0;k<changed_screens.size();++k) {
            const auto& rgba=inputs_[render_screen_pixels_channel+k];
            if(rgba.empty() || (!recreate && !changed_screens[k]))continue;
            const auto dimensions=object.operator()<std::array<int,2>>(render_screen_size_channel+k);
            if(dimensions[0]<=0 || dimensions[1]<=0 || std::uint64_t(dimensions[0])*std::uint64_t(dimensions[1])*4!=rgba.size())
                throw std::runtime_error("Archive screen input dimensions mismatch");
            studio.set_screen(Screen(k),rgba.data(),dimensions[0],dimensions[1]);
        }
        const auto headers=geometry_archive_mesh_headers(log,source.geometry);
        const auto poses=owner.host_poses(replay.terminal);
        if(!headers || !poses || poses.bytes()%sizeof(GeometryPose))throw std::runtime_error("Archive draw geometry metadata unavailable");
        auto metadata=studio.bind_geometry_metadata(
            {static_cast<const GeometryPose*>(poses.data()),poses.bytes()/sizeof(GeometryPose)},*headers);
        // The exact existing native high-quality path uses all lighting and
        // shadow exposures, plus its common panorama stitch and automatic eye.
        const auto rgba=capture_panorama(raster_,source.eye,int(request.width),int(request.height),exposure.ev,false);
        const auto pixels=make_frame(rgba,int(request.width),int(request.height));
        if(!pixels)throw std::runtime_error("Archive Phong could not allocate the VCR frame");
        PanoramaVariantFrame result{};
        result.variant=request.variant;
        result.exposure.frame={{request.variant.node.take_ticket,source.eye,source.room,request.width,request.height},pixels,generation};
        result.exposure.environment=source.environment;
        result.exposure.geometry=source.geometry;
        return result;
    }
private:
    bool same_views(const ArchiveGlGeometryViews& next) const {
        if(!views_ || views_->context_id!=next.context_id)return false;
        const auto equal=[](const auto& a,const auto& b){return a.buffer==b.buffer && a.offset==b.offset && a.bytes==b.bytes;};
        return equal(views_->mesh,next.mesh) && equal(views_->poses,next.poses);
    }
    std::filesystem::path archive_,package_path_;
    std::string package_id_,property_;
    Raster raster_;
    std::optional<ArchiveGlGeometryViews> views_;
    std::map<std::uint64_t,std::vector<std::uint8_t>> inputs_;
    std::map<std::string,std::vector<std::uint8_t>> materials_;
    std::uint64_t source_stream_{};
    bool sources_given_{};
};
#endif

// The live forward camera already reads a native RGBA8 frame. Reuse its exact pixels for any
// projection contained by one rectilinear view; the mapping changes only with the lens and gate.
struct PlayerLensMap {
    std::array<double,5> key{};
    std::vector<std::array<float,2>> map;   // per output pixel, top row first: where the straight picture has it, or -1
    std::uint64_t revision{};               // counts the lenses, so the card takes the map again only for a new one
    void update(const DrawRequest& draw) {
        const int width=draw.width,height=draw.height;
        const double aspect=double(width)/height,half=panorama::player_gate_mm*.5;
        const std::array<double,5> next{double(width),double(height),draw.player_focal_mm,double(draw.player_projection),draw.fov};
        if(key==next)return;
        key=next;++revision;map.resize(std::size_t(width)*height);
        const auto tangent=std::tan(draw.fov*std::numbers::pi/360.);
        for(int y=0;y<height;++y)for(int x=0;x<width;++x) {
            const auto ray=panorama::film_ray(draw.player_projection,draw.player_focal_mm,
                (2.*(x+.5)/width-1.)*half*aspect,(1.-2.*(y+.5)/height)*half);
            auto& target=map[std::size_t(y)*width+x];
            if(!ray||(*ray)[2]<=0.)target={-1.f,-1.f};
            else target={float(((*ray)[0]/(*ray)[2]/tangent/aspect+1.)*.5*width-.5),
                         float((1.-(*ray)[1]/(*ray)[2]/tangent)*.5*height-.5)};
        }
    }
    static void sample(std::span<const std::uint8_t> source,int width,int height,double x,double y,
                       std::uint8_t* out,bool wrap=false) {
        if(wrap)x=x-std::floor(x/width)*width;
        else x=std::clamp(x,0.,double(width-1));
        y=std::clamp(y,0.,double(height-1));
        const int x0=int(x),y0=int(y),x1=wrap?(x0+1)%width:std::min(x0+1,width-1),y1=std::min(y0+1,height-1);
        for(int c=0;c<3;++c) {
            const auto a=std::lerp(double(source[(std::size_t(y0)*width+x0)*4+c]),double(source[(std::size_t(y0)*width+x1)*4+c]),x-x0);
            const auto b=std::lerp(double(source[(std::size_t(y1)*width+x0)*4+c]),double(source[(std::size_t(y1)*width+x1)*4+c]),x-x0);
            out[c]=std::uint8_t(std::lround(std::lerp(a,b,y-y0)));
        }
        out[3]=255;
    }
    std::vector<std::uint8_t> project_sphere(std::span<const std::uint8_t> source,const DrawRequest& draw,int source_width,int source_height) {
        const int width=draw.width,height=draw.height;
        const double aspect=double(width)/height,half=panorama::player_gate_mm*.5;
        std::vector<std::uint8_t> result(std::size_t(width)*height*4);
        const auto f=unit(draw.direction);
        const auto right=std::abs(f[1])>.9999?V3{1.,0.,0.}:unit({-f[2],0.,f[0]});
        const V3 up{right[1]*f[2]-right[2]*f[1],right[2]*f[0]-right[0]*f[2],right[0]*f[1]-right[1]*f[0]};
        for(int y=0;y<height;++y)for(int x=0;x<width;++x) {
            auto* pixel=result.data()+(std::size_t(y)*width+x)*4;
            pixel[3]=255;
            const auto ray=panorama::film_ray(draw.player_projection,draw.player_focal_mm,
                (2.*(x+.5)/width-1.)*half*aspect,(1.-2.*(y+.5)/height)*half);
            if(!ray)continue;
            V3 direction{};
            for(int k=0;k<3;++k)direction[k]=right[k]*(*ray)[0]+up[k]*(*ray)[1]+f[k]*(*ray)[2];
            const auto longitude=-std::atan2(direction[0],direction[2]);
            const auto latitude=std::asin(std::clamp(direction[1],-1.,1.));
            sample(source,source_width,source_height,(longitude/(2.*std::numbers::pi)+.5)*source_width-.5,
                   (.5-latitude/std::numbers::pi)*source_height-.5,pixel,true);
        }
        return result;
    }
};

class PhongRasterRowImpl final : public ITool {
public:
    ~PhongRasterRowImpl() override { shutdown(); }
    const char* id_cstr() const noexcept override { return "phong_raster"; }
    const char* name_cstr() const noexcept override { return "Phong raster"; }
    ToolCaps caps() const override { return ToolCaps::GpuWork; }
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        PhongRasterSettings next;
        if (!next.deserialize(in)) return false;
        if (next.geometry != s_.geometry || next.shaders != s_.shaders) { raster_.close(); scene_dirty_ = true; geometry_source_dirty_=true; }
        s_ = std::move(next);
        render_package_valid_=!s_.render_package_identity.empty();
        if(render_package_valid_)mark_render_input(render_package_identity_channel);
        return true;
    }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {
        for(auto& id:glass_frames_) {
            if(id) nodus_tensor_destroy(id);
            id=0;
        }
        for (auto& pixels:pending_pixels_) {
            if (pixels) nodus_tensor_destroy(pixels);
            pixels=0;
        }
        raster_.close();
    }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t port_count() const override { return 2; }
    ToolPortSpec port_spec(int32_t index) const override {
        if (index == 0) return {ToolPortKind::Argument,1};
        if (index == 1) return {ToolPortKind::Return,1};
        return {};
    }
    // 0..3 video out (pixels), 4 still preview out, 5 inputs mirror in, 6 scene in, 7 mesh in, 8..12 the material tables in,
    // 13 sky texture, 14 cloud texture, 15 sky state (the heavens' pins 'to Phong'), 16 projector frame, 17 Lab TV frame,
    // 18 console overlay, 19 console roster, 20 console view, 21 map player, 22 blueprint, 23 light profile, 24 linear
    // monitor, 25 HDR monitor, 26 key lamps, 27 transfer throws, 28 mesh updates, 29 curtain samples, ... 40 instance
    // materials (the material library's).
    static_assert(raster_profile_pin == raster_bake_video_pin+1 && raster_photo_order_pin == raster_profile_pin+1 &&
                  raster_photo_pin == raster_photo_order_pin+1 && raster_panel_pin == raster_photo_pin+1);
    int32_t row_port_count() const override { return raster_terminal_frame+1; }
    ToolRowPort row_port(int32_t i) const override {
        static constexpr const char* names[]{"player video","studio video","map video","slime video"};
        static constexpr const char* tables[]{"pbr","phong","enamel","texstack","inventory materials"};
        static constexpr const char* extras[]{"sky texture","cloud texture","sky state","projector frame","lab tv frame",
            "console overlay","console roster","console view","map player","blueprint frame","light profile frame",
            "linear monitor frame","hdr monitor frame","key lamps","transfer throws","mesh updates","curtain samples","shadow caster masks","light influence mask","geometry group names","light levels","light sources"};
        const std::uint32_t frame = 8;   // one token: the frame tensor's handle
        if (i >= 0 && i < 4) return {ToolPortKind::Return,1.f,.1f+.15f*float(i),names[i],frame};
        if (i == 4) return {ToolPortKind::Return,1.f,.75f,"still preview",sizeof(std::uint64_t)+2*sizeof(double)};
        if (i == 5) return {ToolPortKind::Argument,0.f,.1f,"inputs mirror",8};
        if (i == 6) return {ToolPortKind::Argument,0.f,.14f,"scene",8};
        if (i == 7) return {ToolPortKind::Argument,0.f,.18f,"mesh",8};
        if (i >= 8 && i < 13) return {ToolPortKind::Argument,0.f,.22f+.04f*float(i-8),tables[i-8],8};
        if (i >= 13 && i < 35) return {ToolPortKind::Argument,0.f,.42f+.033f*float(i-13),extras[i-13],8};
        if (i == 35) return {ToolPortKind::Return,1.f,.9f,"camera orders",8};
        if (i == raster_claim_pin) return {ToolPortKind::Argument,0.f,.955f,"confine claim",8};
        if (i == raster_cable_meter_pin) return {ToolPortKind::Argument,0.f,.95f,"cable load LED poses",8};
        if (i >= 36 && i < 40) {
            static constexpr const char* poses[]{"inventory part poses","tone glyph poses","monitor knob pose","light panel knob poses"};
            return {ToolPortKind::Argument,0.f,.42f+.033f*float(i-13),poses[i-36],8};
        }
        if (i == navigation::raster_signs) return {ToolPortKind::Argument,0.f,.97f,"door signs",sizeof(navigation::Signs)};
        if (i == navigation::raster_signs+1) return {ToolPortKind::Return,1.f,.98f,"panorama image",
            std::uint32_t(s_.record_environment==2?sizeof(PanoramaGeometryFrame):s_.record_environment?sizeof(PanoramaExposureFrame):sizeof(PanoramaFrame))};
        if (i == raster_data_geometry_pin) return {ToolPortKind::Return,1.f,.96f,"geometry feed",8};
        if (i == raster_data_bake_camera_pin) return {ToolPortKind::Return,1.f,.97f,"bake camera feed",sizeof(RecordedCameraPose)};
        if (i == raster_bake_video_pin) return {ToolPortKind::Return,1.f,.94f,"bake video",8};
        if (i == raster_recorded_pose_pin) return {ToolPortKind::Return,1.f,.95f,"recorded camera pose",
            std::uint32_t(s_.record_environment==2?sizeof(RecordedGeometryExposure):s_.record_environment?sizeof(RecordedExposure):sizeof(RecordedCameraPose))};
        if (i == raster_sent_pin) return {ToolPortKind::Return,1.f,.99f,"camera sent",sizeof(CameraFrames)};
        if (i == raster_profile_pin) return {ToolPortKind::Return,1.f,.93f,"profile",sizeof(PhongProfile)};
        if (i == raster_studio_order_pin) return {ToolPortKind::Argument,0.f,.96f,"studio order",sizeof(std::uint64_t)};
        if (i == raster_terminal_frame) return {ToolPortKind::Return,1.f,.98f,"glass frames",sizeof(TerminalGlass)};
        if (i == raster_studio_image_pin) return {ToolPortKind::Return,1.f,.96f,"studio image",sizeof(PhotoTaken)};
        if (i == raster_photo_order_pin) return {ToolPortKind::Argument,0.f,.95f,"photo order",sizeof(std::uint64_t)};
        if (i == raster_photo_pin) return {ToolPortKind::Return,1.f,.95f,"photo",sizeof(PhotoTaken)};
        if (i >= raster_panel_pin && i < raster_panel_pin+raster_panel_count) {
            static constexpr const char* panels[raster_panel_count]{"panel 1","panel 2","panel 3","panel 4","panel 5","panel 6","panel 7","panel 8"};
            return {ToolPortKind::Argument,0.f,.96f+.004f*float(i-raster_panel_pin),panels[i-raster_panel_pin],8};
        }
        if (i == 40) return {ToolPortKind::Argument,0.f,.42f+.033f*float(i-13),"instance materials",8};
        return {};
    }

    void execute_stack(ToolStackContext& context) override {
        context.succeeded = false;
        if (!context.stack.raw) return;
        struct ContextRelease { Raster& raster;~ContextRelease(){raster.release_current();} } release{raster_};
        if (diagnostics().profile) row_start_=std::chrono::steady_clock::now();
        nodus::tensors::AbstractTensorHandle assigned_work{};
        const bool assigned=raw_stack_peek_abstract_tensor(*context.stack.raw,assigned_work)!=0;
        // An empty pass must leave native geometry inputs in their FIFOs when
        // the lossless source cannot accept a new packet.
        if(!assigned&&context.row_ports&&context.row_ports->connected&&context.row_ports->connected(context.row_ports->host,raster_data_geometry_pin)&&
           !context.row_ports->can_publish(context.row_ports->host,raster_data_geometry_pin,1)) {context.succeeded=true;return;}
        take_inputs(context);
        update_geometry_owner();
        struct OrdersOut { PhongRasterRowImpl* self; ToolStackContext& context; ~OrdersOut() { self->send_orders(context); } } orders_out{this,context};
        nodus::tensors::AbstractTensorHandle input{};
        if (!raw_stack_pop_abstract_tensor(*context.stack.raw,input)) {
            // A work row runs this pass at every run of its table, so a photo needs no ticket.
            take_photo(context);
            send_geometry(context);context.succeeded=true;return;
        }
        NodusTensorDesc desc{};
        if (nodus_tensor_describe(input.id,&desc) != NODUS_OK) { nodus_tensor_destroy(input.id); return; }
        if (desc.dtype == NODUS_DTYPE_U8) {
            const bool done = still(context,input.id,desc);
            nodus_tensor_destroy(input.id);
            context.succeeded = done;
            return;
        }
        // The ticket is the work row's: it reads the ticket back and destroys it after this pass (as the shader job's).
        // Destroying it here too freed its id for the camera order sent below, which the work row then destroyed in its
        // FIFO, and the id came back as a work batch on the camera's order pin.
        if (const auto job = next_photo(); job && share(*job).priority < share(RenderJob::live).priority) take_photo(context);
        context.succeeded = ticket(context,input.id,desc);
    }

private:
    // ---- the row's own input ports: the mirror of the render job's inputs, then the scene.
    void take_inputs(ToolStackContext& context) {
        const auto* port = context.row_ports;
        if (!port || !port->consume) return;
        std::size_t bytes{};
        for (navigation::Signs next{};port->consume(port->host,navigation::raster_signs,&next,sizeof(next),&bytes);)
            if (bytes==sizeof(next) && next.count>=0 && next.count<=int(next.panels.size()) &&
               std::memcmp(&signs_,&next,sizeof(next))) {
                signs_=next;
                mark_render_input(navigation::raster_signs);
            }
        // Of each job's photographs only the newest waits; one it replaces is answered with no picture.
        for (const auto pin : {raster_photo_order_pin, raster_studio_order_pin})
        drain(port,pin,[&](std::uint64_t handle) {
            const auto b = any_bytes(handle);    // an F64 tensor; bytes_of reads byte tensors
            std::vector<double> words(b.size()%sizeof(double) ? 0 : b.size()/sizeof(double));
            if (!words.empty()) std::memcpy(words.data(),b.data(),b.size());
            if (words.size()==1 && words[0]==photo_held) return;
            auto order = decode_photo_order(words);
            if (!order) {
                std::fprintf(stderr,"[phong_raster] a photo order did not decode (%zu bytes)\n",b.size());
                return;
            }
            auto& place = photos_[std::size_t(order->job)];
            if (place) photo_answers_.push_back({place->reply_pin, {place->order.ticket,0}});
            place.emplace().order = std::move(*order);
            place->reply_pin = pin == raster_studio_order_pin ? raster_studio_image_pin : raster_photo_pin;
        });
        const auto& a = s_.phong.addresses;
        for (std::uint64_t handle{}; port->consume(port->host,5,&handle,sizeof(handle),&bytes);) {
            if (bytes != sizeof(handle)) continue;
            const auto packet = bytes_of(handle,true,std::size_t(1)<<28);
            constexpr std::size_t header = 12*sizeof(std::uint64_t);
            if (packet.size() < header) continue;
            std::array<std::uint64_t,12> request{};
            std::memcpy(request.data(),packet.data(),header);
            if (request[0] != 8 || request[1] != a.card) continue;
            auto& mirror=inputs_[request[3]];
            const auto payload=std::span(packet).subspan(header);
            if(!std::equal(mirror.begin(),mirror.end(),payload.begin(),payload.end())) {
                mirror.assign(payload.begin(),payload.end());
                if(s_.record_environment==2) {
                    // State and view addresses are native library addresses. Their
                    // exact mirrored bytes, including the exposure plan, are retained.
                    if(request[3]>=a.state && request[3]<a.state+phong_state_inputs && request[3]!=a.state+phong_state_poses)
                        mark_render_input(render_mirror_channel+(request[3]-a.state));
                    if(request[3]>=a.view && request[3]<=a.view+phong_bake_feed+1)
                        mark_render_input(render_view_channel+(request[3]-a.view));
                }
            }
            if (request[3] == a.state+phong_state_poses) poses_dirty_ = true;
        }
        for (std::uint64_t handle{}; port->consume(port->host,6,&handle,sizeof(handle),&bytes);) {
            if (bytes != sizeof(handle)) continue;
            const auto text = bytes_of(handle,true,std::size_t(1)<<28);
            if (text.empty()) continue;
            if(!scene_.property.empty() && (scene_.property.size()!=text.size() || std::memcmp(scene_.property.data(),text.data(),text.size()))) {
                render_package_valid_=false;
                mark_render_input(render_package_identity_channel);
            }
            if(scene_.property.size()!=text.size()||std::memcmp(scene_.property.data(),text.data(),text.size()))geometry_source_dirty_=true;
            scene_.property.assign(text.begin(),text.end());
            scene_dirty_ = true;
        }
        for (std::uint64_t handle{}; port->consume(port->host,7,&handle,sizeof(handle),&bytes);) {
            if (bytes != sizeof(handle)) continue;
            auto mesh = bytes_of(handle,true);
            if (mesh.empty()) continue;
            if(!scene_.mesh.empty() && scene_.mesh!=mesh) {
                render_package_valid_=false;
                mark_render_input(render_package_identity_channel);
            }
            if(scene_.mesh!=mesh)geometry_source_dirty_=true;
            scene_.mesh = std::move(mesh);
            scene_dirty_ = true;
        }
        // The material tables, one port each (pbr, phong, enamel, texstack: float32 rows; inventory-materials: the catalogue).
        // A loaded scene takes a changed table in place (materials_dirty_); a changed catalogue loads the scene again.
        static constexpr const char* tables[]{"pbr","phong","enamel","texstack","inventory-materials"};
        for (int k = 0; k < 5; ++k)
            for (std::uint64_t handle{}; port->consume(port->host,8+k,&handle,sizeof(handle),&bytes);) {
                if (bytes != sizeof(handle)) continue;
                auto blob = bytes_of(handle,true);
                if (blob.empty()) continue;
                auto& held = scene_.materials[tables[k]];
                if (held == blob) continue;
                const bool in_place = k < 4 && !held.empty() && held.size() == blob.size() && raster_.studio();
                held = std::move(blob);
                mark_render_input(8+k);
                if (in_place) materials_dirty_ = true;
                else scene_dirty_ = true;
            }
        // What each instance is made of (the material library: pairs of u32 instance, render record), newest kept.
        drain(port,40,[&](std::uint64_t handle) {
            auto b = bytes_of(handle,true);
            if (b.size()%8 == 0) {
                auto next=std::span<const std::uint8_t>(b);
                const auto held=render_bytes(instance_materials_);
                if(!std::equal(held.begin(),held.end(),next.begin(),next.end())) {
                    instance_materials_.resize(b.size()/4);
                    if(!b.empty())std::memcpy(instance_materials_.data(),b.data(),b.size());
                    instance_materials_dirty_ = true;
                    mark_render_input(40);
                }
            }
        });
        // The heavens' records (U8 tensors of the board's own structs), newest kept.
        drain(port,13,[&](std::uint64_t handle) {
            const auto b = bytes_of(handle,true);
            if (b.size() != sizeof(SkyTexture)) return;
            auto next = std::make_shared<SkyTexture>();
            std::memcpy(next.get(),b.data(),sizeof(SkyTexture));
            if (next->revision != 0. && (!sky_texture_ || std::memcmp(next.get(),sky_texture_.get(),sizeof(SkyTexture)))) {
                sky_texture_ = std::move(next); mark_render_input(13);
            }
        });
        drain(port,14,[&](std::uint64_t handle) {
            const auto b = bytes_of(handle,true);
            if (b.size() != sizeof(CloudTexture)) return;
            auto next = std::make_shared<CloudTexture>();
            std::memcpy(next.get(),b.data(),sizeof(CloudTexture));
            if (next->revision != 0. && (!clouds_ || std::memcmp(next.get(),clouds_.get(),sizeof(CloudTexture)))) {
                clouds_ = std::move(next); mark_render_input(14);
            }
        });
        drain(port,15,[&](std::uint64_t handle) {
            const auto b = bytes_of(handle,true);
            if (b.size() != sizeof(SkyState)) return;
            SkyState sky{};
            std::memcpy(&sky,b.data(),sizeof(sky));
            if (sky.revision != 0. && (!sky_ || std::memcmp(&sky,&*sky_,sizeof(SkyState)))) {
                sky_ = sky; mark_render_input(15);
            }
        });
        // The screens' pictures: U8 [height, width, 4] frames on cables, top row first.
        const bool mirror=port->connected && port->connected(port->host,raster_terminal_frame);
        static constexpr Screen screens[]{Screen::projector,Screen::lab_tv,Screen::console_overlay,Screen::console_roster};
        for (int k = 0; k < 4; ++k) drain(port,16+k,[&](std::uint64_t handle) { take_picture(handle,screens[k],mirror && k ? 16+k : -1); });
        drain(port,20,[&](std::uint64_t handle) {
            const auto b = any_bytes(handle);
            if (b.size() == 6*sizeof(double) && std::memcmp(console_view_.data(),b.data(),b.size())) { std::memcpy(console_view_.data(),b.data(),b.size()); mark_render_input(20); }
        });
        drain(port,21,[&](std::uint64_t handle) {
            const auto b = any_bytes(handle);
            if (b.size() == 2*sizeof(double) && std::memcmp(player_pixel_.data(),b.data(),b.size())) { std::memcpy(player_pixel_.data(),b.data(),b.size()); mark_render_input(21); }
        });
        static constexpr Screen later[]{Screen::blueprint,Screen::light_profile,Screen::hdr_linear,Screen::hdr_display};
        for (int k = 0; k < 4; ++k) drain(port,22+k,[&](std::uint64_t handle) { take_picture(handle,later[k],mirror ? 22+k : -1); });
        drain(port,raster_claim_pin,[&](std::uint64_t handle) {
            if (const auto claim = ConfineClaim::of(claim_numbers(handle))) { claims_[claim->machine] = *claim; claims_changed_ = true; }
        });
        for (int k = 0; k < raster_panel_count; ++k)
            drain(port,raster_panel_pin+k,[&](std::uint64_t handle) { take_picture(handle,panel_pictures_[std::size_t(k)],mirror ? raster_panel_pin+k : -1); });
        // The GPU has already read these tensors. Forward the original only
        // when the picture changes, keeping at most one per glass on a busy wire.
        if (mirror && port->can_publish && port->publish)
            for(int feed=0;feed<int(glass_frames_.size());++feed) if(auto& id=glass_frames_[feed]) {
                const TerminalGlass frame{id,feed};
                if(!port->can_publish(port->host,raster_terminal_frame,1) ||
                   !port->publish(port->host,raster_terminal_frame,&frame,sizeof(frame))) break;
                id=0;
            }
        drain(port,26,[&](std::uint64_t handle) {
            const auto b = bytes_of(handle,true);
            std::istringstream lines(std::string(b.begin(),b.end()));
            lamps_.clear();
            std::string key;
            std::array<double,4> value{};
            while (lines >> std::quoted(key) >> value[0] >> value[1] >> value[2] >> value[3]) lamps_[key] = value;
            remember_render_input(26,b);
        });
        drain(port,27,[&](std::uint64_t handle) {
            const auto b = bytes_of(handle,true);
            std::istringstream lines(std::string(b.begin(),b.end()));
            supply_.clear();
            std::string panel;
            int position{};
            while (lines >> std::quoted(panel) >> position) supply_[panel] = position;
            remember_render_input(27,b);
        });
        drain(port,28,[&](std::uint64_t handle) {
            const auto b = bytes_of(handle,true,std::size_t(1)<<28);
            if (b.size() < 16) return;
            MeshUpdate update;
            std::memcpy(&update.first,b.data(),4);
            std::memcpy(&update.vertices,b.data()+4,4);
            std::memcpy(&update.revision,b.data()+8,8);
            if (b.size() != 16+std::size_t(update.vertices)*6*sizeof(float)) return;
            update.data.resize(std::size_t(update.vertices)*6);
            std::memcpy(update.data.data(),b.data()+16,update.data.size()*sizeof(float));
            mesh_updates_.push_back(std::move(update));
        });
        // The Camera board's answers (each the newest): F64 words or mask values then the order's serial, and the group names.
        const auto doubles = [&](std::uint64_t handle, std::vector<double>& into,std::uint64_t channel) {
            const auto b = any_bytes(handle);
            if (b.size() < sizeof(double) || b.size()%sizeof(double)) return;
            if(into.size()*sizeof(double)==b.size() && !std::memcmp(into.data(),b.data(),b.size()))return;
            into.resize(b.size()/sizeof(double));
            std::memcpy(into.data(),b.data(),b.size());
            mark_render_input(channel);
        };
        drain(port,30,[&](std::uint64_t handle) { doubles(handle,shadow_reply_,30); });
        drain(port,31,[&](std::uint64_t handle) { doubles(handle,light_reply_,31); });
        drain(port,32,[&](std::uint64_t handle) {
            const auto b = any_bytes(handle);
            std::istringstream lines(std::string(b.begin(),b.end()));
            group_names_.clear();
            for (std::string name; lines >> std::quoted(name);) group_names_.push_back(name);
            group_names_dirty_ = true;
            remember_render_input(32,b);
        });
        drain(port,33,[&](std::uint64_t handle) {
            const auto b = any_bytes(handle);
            std::istringstream lines(std::string(b.begin(),b.end()));
            std::string group;
            double level{};
            bool changed=false;
            while (lines >> std::quoted(group) >> level) {
                auto held=light_levels_.find(group);
                if(held==light_levels_.end() || held->second!=level) {
                    light_levels_[group]=level;
                    changed=true;
                }
            }
            if(changed) {
                // The source sends patches to this map. Archive the accumulated
                // accepted levels rather than retaining only the last patch.
                std::ostringstream state;
                state<<std::setprecision(17);
                for(const auto& [name,value]:light_levels_)state<<std::quoted(name)<<' '<<value<<'\n';
                const auto text=state.str();
                remember_render_input(33,{reinterpret_cast<const std::uint8_t*>(text.data()),text.size()});
            }
        });
        drain(port,34,[&](std::uint64_t handle) {
            const auto b = any_bytes(handle);
            std::istringstream lines(std::string(b.begin(),b.end()));
            std::string profile, group;
            light_sources_.clear();
            while (lines >> std::quoted(profile) >> std::quoted(group)) light_sources_.emplace_back(profile,group);
            std::sort(light_sources_.begin(),light_sources_.end());
            light_sources_.erase(std::unique(light_sources_.begin(),light_sources_.end()),light_sources_.end());
            sources_fixed_ = true;
            remember_render_input(34,b);
        });
        // The pose extras (ports 36..39): a set of PoseChange records each, the newest replacing the port's last.
        for (int k = 0; k < 5; ++k)
            drain(port,k == 4 ? raster_cable_meter_pin : 36+k,[&](std::uint64_t handle) {
                const auto b = any_bytes(handle);
                if (b.empty() || b.size()%sizeof(PoseChange)) return;
                std::vector<PoseChange> changes(b.size()/sizeof(PoseChange));
                std::memcpy(changes.data(),b.data(),b.size());
                pose_changes_[std::size_t(k)] = std::move(changes);
                pose_changes_dirty_[std::size_t(k)] = true;
            });
        drain(port,29,[&](std::uint64_t handle) {
            const auto b = any_bytes(handle);
            const auto count=b.size()/sizeof(double);
            if(count!=curtains_.size() || (count && std::memcmp(curtains_.data(),b.data(),count*sizeof(double)))) {
                curtains_.resize(count);
                if(count)std::memcpy(curtains_.data(),b.data(),count*sizeof(double));
                curtains_dirty_ = true;
                mark_render_input(29);
            }
        });
    }
    // The orders the draw asked the Camera board for (shadow casters, light influence), newest of each, on port 35. Nothing
    // waits on the answer: it arrives on ports 30 and 31 on later turns, and until it does the draw keeps every caster and light.
    void send_orders(ToolStackContext& context) {
        const auto* port = context.row_ports;
        if (!port || !port->can_publish || !port->publish || !raster_.studio()) return;
        auto& in = raster_.studio()->inputs();
        for (auto* order : {&in.shadow_order,&in.light_order}) {
            if (order->empty() || !port->can_publish(port->host,35,1)) continue;
            const std::uint64_t shape[1]{order->size()};
            const auto tensor = nodus_tensor_create(NODUS_DTYPE_F64,1,shape);
            const auto size = std::int64_t(order->size()*sizeof(double));
            if (tensor && nodus_tensor_write(tensor,0,order->data(),size) == size && port->publish(port->host,35,&tensor,sizeof(tensor)))
                order->clear();
            else if (tensor) nodus_tensor_destroy(tensor);
        }
    }
    template<class F> static void drain(const ToolRowPortAccess* port, int index, F&& take) {
        std::size_t bytes{};
        for (std::uint64_t handle{}; port->consume(port->host,index,&handle,sizeof(handle),&bytes);)
            if (bytes == sizeof(handle)) take(handle);
    }
    // Every byte of a tensor of any dtype; the handle is destroyed.
    static std::vector<std::uint8_t> any_bytes(std::uint64_t handle) {
        std::vector<std::uint8_t> bytes;
        NodusTensorDesc desc{};
        if (handle && nodus_tensor_describe(handle,&desc) == NODUS_OK && desc.total_bytes <= (std::uint64_t(1)<<20)) {
            bytes.resize(std::size_t(desc.total_bytes));
            if (!bytes.empty() && nodus_tensor_read(handle,0,bytes.data(),bytes.size()) != std::int64_t(bytes.size())) bytes.clear();
        }
        if (handle) nodus_tensor_destroy(handle);
        return bytes;
    }
    // A frame: U8 [height, width, 4] (RGBA) or [height, width, 3] (RGB, as the exposure rack's monitors carry it).
    void take_picture(std::uint64_t handle, Screen which,int feed) {
        const auto [dimensions_changed,pixels_changed] = take_picture(handle,pictures_[std::size_t(which)],feed);
        if(dimensions_changed)mark_render_input(render_screen_size_channel+std::size_t(which));
        if(pixels_changed)mark_render_input(render_screen_pixels_channel+std::size_t(which));
    }
    // Whether its size and its pixels are new. A panel's picture is not in the archive's recordings.
    struct Picture;
    std::pair<bool,bool> take_picture(std::uint64_t handle, Picture& picture,int feed) {
        NodusTensorDesc desc{};
        if (!handle || nodus_tensor_describe(handle,&desc) != NODUS_OK || desc.dtype != NODUS_DTYPE_U8 || desc.rank != 3 ||
            (desc.shape[2] != 4 && desc.shape[2] != 3) || desc.shape[0] < 1 || desc.shape[1] < 1 ||
            desc.total_bytes > (std::uint64_t(1)<<28)) {
            if (handle) nodus_tensor_destroy(handle);
            return {};
        }
        const auto channels = std::size_t(desc.shape[2]);
        std::vector<std::uint8_t> raw(std::size_t(desc.total_bytes));
        const bool read = nodus_tensor_read(handle,0,raw.data(),raw.size()) == std::int64_t(raw.size());
        if (!read) { nodus_tensor_destroy(handle); return {}; }
        const int width=int(desc.shape[1]),height=int(desc.shape[0]);
        if(channels==3) {
            std::vector<std::uint8_t> rgba(std::size_t(width)*height*4,255);
            for(std::size_t i=0;i<std::size_t(width)*height;++i)
                std::memcpy(&rgba[i*4],&raw[i*3],3);
            raw=std::move(rgba);
        }
        const bool dimensions_changed=picture.width!=width || picture.height!=height;
        const bool pixels_changed=picture.rgba!=raw;
        if(!dimensions_changed && !pixels_changed) { nodus_tensor_destroy(handle); return {}; }
        if(feed<0) nodus_tensor_destroy(handle);
        else {
            auto& previous=glass_frames_[feed];
            if(previous) nodus_tensor_destroy(previous);
            previous=handle;
        }
        picture.width=width;
        picture.height=height;
        picture.rgba=std::move(raw);
        picture.dirty=true;
        picture.archive_size={width,height};
        return {dimensions_changed,pixels_changed};
    }
    RecordedSky recorded_environment() const {
        return {sky_.value_or(SkyState{}),sky_texture_?sky_texture_->revision:0.,clouds_?clouds_->revision:0.};
    }
    // What the ports brought, put on the Studio (before each draw): the heavens, the panel, the lighting, the camera's status,
    // the screens' pictures, the lamps, the throws, the mesh updates and the curtains.
    void apply_inputs(Studio& studio) {
        const auto& a = s_.phong.addresses;
        auto& in = studio.inputs();
        in.sky_texture = sky_texture_;
        in.clouds = clouds_;
        in.sky = sky_;
        in.lamps = lamps_;
        in.supply = supply_;
        std::copy_n(console_view_.begin(),4,in.console_view.begin());
        std::copy_n(console_view_.begin()+4,2,in.console_inset.begin());
        in.player_pixel = player_pixel_;
        in.light_levels = light_levels_;
        in.light_sources = light_sources_;
        in.light_sources_given = sources_fixed_;
        if (const auto* held = input(a.state+phong_state_panel); held && held->size() == sizeof(PhongPanelState)) {
            PhongPanelState panel{};
            std::memcpy(&panel,held->data(),sizeof(panel));
            for (int lane = 0; lane < phong_lanes; ++lane) in.lanes[std::size_t(lane)] = lane_settings(panel,lane);
            for (std::size_t i = 0; i < in.digits.size(); ++i) in.digits[i] = panel.powered ? int(panel.digits[i]) : 0;
            in.have_lanes = true;
        }
        if (const auto* held = input(a.state+phong_state_lighting); held && !held->empty()) studio.set_lighting(*held);
        if (const auto* held = input(a.state+phong_state_importance); held && held->size()%sizeof(double) == 0 && !held->empty()) {
            std::vector<double> groups(held->size()/sizeof(double));
            std::memcpy(groups.data(),held->data(),held->size());
            std::vector<std::size_t> order;
            for (const auto g : groups) if (g >= 0.) order.push_back(std::size_t(g));
            in.importance = std::move(order);
        }
        if (const auto* held = input(a.state+phong_state_camera); held && held->size() >= sizeof(double) &&
                                                                 held->size()%sizeof(double) == 0) {
            std::vector<double> status(held->size()/sizeof(double));
            std::memcpy(status.data(),held->data(),held->size());
            // camera_status (camera_rack.h): request, filter_revision, rendered_revision, from_filter, group_revision, detail,
            // sampled, selected_head, mounted, detents (5), instances, header; then the group mask.
            constexpr std::size_t request = 0, group_revision = 4, detail = 5, sampled = 6, instances = 14, header = 15;
            const auto count = status.size() > instances ? std::size_t(status[instances]) : 0;
            if (status.size() >= header+count) {
                in.camera.present = true;
                in.camera.request = std::uint64_t(status[request]);
                in.camera.group_revision = std::uint64_t(status[group_revision]);
                in.camera.high_detail = status[detail] != 0.;
                in.camera.sampled = status[sampled] != 0.;
                in.camera.group_mask.assign(status.begin()+std::ptrdiff_t(header),status.begin()+std::ptrdiff_t(header+count));
            }
        }
        for (std::size_t k = 0; k < pictures_.size(); ++k) {
            auto& picture = pictures_[k];
            if (!picture.dirty) continue;
            studio.set_screen(Screen(k),picture.rgba.data(),picture.width,picture.height);
            picture.dirty = false;
        }
        for (std::size_t k = 0; k < panel_pictures_.size(); ++k) {
            auto& picture = panel_pictures_[k];
            if (claims_changed_ && !k) studio.set_claims(claims_);
            if (picture.dirty) studio.set_panel(k,picture.rgba.data(),picture.width,picture.height);
            picture.dirty = false;
        }
        if (!shadow_reply_.empty()) in.shadow_reply = std::move(shadow_reply_);
        if (!light_reply_.empty()) in.light_reply = std::move(light_reply_);
        shadow_reply_.clear();
        light_reply_.clear();
        if (group_names_dirty_) in.group_names = group_names_;
        group_names_dirty_ = false;
        studio.sync_geometry();
    }
    bool scene_complete() const {
        if (scene_.property.empty() || scene_.mesh.empty() || s_.shaders.empty()) return false;
        for (const char* name : {"pbr","phong","enamel","texstack"})
            if (!scene_.materials.count(name)) return false;
        return true;
    }
    void update_geometry_owner() {
        if(geometry_source_dirty_&&scene_complete()) {
            geometry_owner_=std::make_shared<StudioGeometryState>(parse_scene(scene_.property,s_.shaders));
            geometry_source_dirty_=false;geometry_reset_=true;poses_dirty_=curtains_dirty_=true;
            for(std::size_t k=0;k<pose_changes_.size();++k)pose_changes_dirty_[k]=!pose_changes_[k].empty();
        }
        if(!geometry_owner_)return;
        if(poses_dirty_) {
            const auto found=inputs_.find(s_.phong.addresses.state+phong_state_poses);
            if(found!=inputs_.end()&&found->second.size()>=64&&found->second.size()%64==0)
                geometry_owner_->set_poses(reinterpret_cast<const float*>(found->second.data()),found->second.size()/64);
            poses_dirty_=false;
        }
        for(std::size_t k=0;k<pose_changes_.size();++k)if(pose_changes_dirty_[k]) {
            geometry_owner_->set_pose_changes(k,pose_changes_[k]);pose_changes_dirty_[k]=false;
        }
        for(const auto& update:mesh_updates_)geometry_owner_->update_mesh(update.first,update.vertices,update.revision,update.data.data());
        mesh_updates_.clear();
        if(curtains_dirty_&&!curtains_.empty())geometry_owner_->set_curtain_samples(curtains_.data(),curtains_.size());
        curtains_dirty_=false;
    }
    std::string open(const nodus::gpu::OpenGLDeviceIdentity* assigned=nullptr,
                     nodus::gpu::ProtectedContextPolicy policy=nodus::gpu::ProtectedContextPolicy::RequireNvAffinity) {
        std::string error;
        if (!raster_.open(s_.geometry,error,assigned,policy)) return error.empty() ? "no context" : error;
        if (!raster_.current()) return "The Phong raster context is not current";
        // The scene, once it is all in, or a new one: loaded onto the context; until then the last good state shows.
        if (scene_dirty_ && scene_complete()) {
            scene_dirty_ = false;
            raster_.load_studio(s_.shaders,scene_,geometry_owner_);
            subject_scene_ = nullptr;
            instance_materials_dirty_ = !instance_materials_.empty();
            for (auto& picture : pictures_) picture.dirty = !picture.rgba.empty();
            for (auto& picture : panel_pictures_) picture.dirty = !picture.rgba.empty();

        }
        if (scene_dirty_) materials_dirty_ = false;
        if (materials_dirty_ && raster_.studio()) {
            materials_dirty_ = false;
            if (!raster_.studio()->set_material_tables(scene_.materials) && scene_complete()) {
                raster_.load_studio(s_.shaders,scene_,geometry_owner_);
                subject_scene_ = nullptr;
                instance_materials_dirty_ = !instance_materials_.empty();
            }
        }
        if (instance_materials_dirty_ && raster_.studio()) {
            instance_materials_dirty_ = false;
            raster_.studio()->set_instance_materials(instance_materials_.data(),instance_materials_.size()/2);
        }
        if (raster_.studio()) apply_inputs(*raster_.studio());
        // A scene loaded again takes the subject again, once its poses are in.
        if (raster_.studio() && subject_ && subject_scene_ != raster_.studio()) raster_.studio()->set_subject(*subject_);
        subject_scene_ = raster_.studio();
        return {};
    }
    template<class T> static std::span<const std::uint8_t> render_object(const T& value) {
        return {reinterpret_cast<const std::uint8_t*>(&value),sizeof(value)};
    }
    template<class T> static std::span<const std::uint8_t> render_bytes(const T& values) {
        return {reinterpret_cast<const std::uint8_t*>(values.data()),values.size()*sizeof(*values.data())};
    }
    void mark_render_input(std::uint64_t channel) {
        if(s_.record_environment!=2)return;
        render_input_channels_.insert(channel);
        render_input_changed_.insert(channel);
    }
    void remember_render_input(std::uint64_t channel,std::span<const std::uint8_t> bytes) {
        if(s_.record_environment!=2)return;
        auto& held=render_input_text_[channel];
        if(render_input_channels_.contains(channel) &&
           std::equal(held.begin(),held.end(),bytes.begin(),bytes.end()))return;
        held.assign(bytes.begin(),bytes.end());
        mark_render_input(channel);
    }
    std::span<const std::uint8_t> render_input(std::uint64_t channel) const {
        const auto& a=s_.phong.addresses;
        if(channel==render_package_identity_channel) {
            if(render_package_valid_)return render_bytes(s_.render_package_identity);
        } else if(channel>=render_view_channel) {
            if(const auto* bytes=input(a.view+channel-render_view_channel))return *bytes;
        } else if(channel>=render_screen_pixels_channel) {
            return pictures_[channel-render_screen_pixels_channel].rgba;
        } else if(channel>=render_screen_size_channel) {
            return render_object(pictures_[channel-render_screen_size_channel].archive_size);
        } else if(channel>=render_mirror_channel) {
            if(const auto* bytes=input(a.state+channel-render_mirror_channel))return *bytes;
        } else if(channel>=8 && channel<=12) {
            static constexpr const char* names[]{"pbr","phong","enamel","texstack","inventory-materials"};
            return scene_.materials.at(names[channel-8]);
        } else if(channel==13 && sky_texture_)return render_object(*sky_texture_);
        else if(channel==14 && clouds_)return render_object(*clouds_);
        else if(channel==15 && sky_)return render_object(*sky_);
        else if(channel==20)return render_bytes(console_view_);
        else if(channel==21)return render_bytes(player_pixel_);
        else if(channel==29)return render_bytes(curtains_);
        else if(channel==30)return render_bytes(shadow_reply_);
        else if(channel==31)return render_bytes(light_reply_);
        else if(channel==40)return render_bytes(instance_materials_);
        else if(channel==navigation::raster_signs)return render_object(signs_);
        else if(auto found=render_input_text_.find(channel);found!=render_input_text_.end())return found->second;
        return {};
    }
    void send_geometry(ToolStackContext& context,bool recorded_exposure=false) {
        current_geometry_={};
        const auto* port=context.row_ports;
        if(!geometry_owner_||!port||!port->connected||!port->connected(port->host,raster_data_geometry_pin))return;
        if(s_.record_environment!=2 && !port->can_publish(port->host,raster_data_geometry_pin,1))return;
        const auto& scene=geometry_owner_->scene;
        const bool key=geometry_reset_ || geometry_poses_.size()!=scene.poses.size() ||
            render_input_changed_.contains(render_package_identity_channel);
        std::vector<PoseChange> changes;
        for (std::uint32_t i=0;i<scene.poses.size();++i)
            if (key || scene.poses[i]!=geometry_poses_[i]) changes.push_back({i,pose_replace,scene.poses[i]});
        const auto ordered=ordered_meshes(geometry_owner_->meshes);
        std::vector<const GeometrySlice*> meshes;
        for (const auto* mesh:ordered)
            if (key || mesh->order>geometry_mesh_order_) meshes.push_back(mesh);
        // Display surfaces can change every monitor tick. The geometry source
        // carries physical state on an empty pass; retain the existing dirty
        // screen channels until a recorded exposure actually needs them.
        std::vector<GeometryRenderInput> state;
        if(s_.record_environment==2) {
            const auto& channels=key?render_input_channels_:render_input_changed_;
            state.reserve(channels.size());
            for(auto channel:channels) {
                const bool screen=channel>=render_screen_size_channel&&channel<render_view_channel;
                if(!key&&!recorded_exposure&&screen)continue;
                state.push_back({channel,render_input(channel)});
            }
        }
        if (!key && changes.empty() && meshes.empty() && state.empty()) {
            if(s_.record_environment==2)current_geometry_={geometry_stream_,geometry_sequence_};
            return;
        }
        // When the exact change cannot leave, this draw has no archived
        // geometry reference. Its predecessor is not its state.
        if(!port->can_publish(port->host,raster_data_geometry_pin,1))return;
        GeometryHeader h;
        h.sequence=geometry_sequence_+1;
        if(!geometry_sequence_ && s_.record_environment==2) {
            std::random_device entropy;
            h.sequence=std::uniform_int_distribution<std::uint64_t>(1,UINT64_MAX/2)(entropy);
        }
        h.base_sequence=key?0:geometry_sequence_;
        h.flags=key?geometry_keyframe:0;h.pose_count=static_cast<std::uint32_t>(scene.poses.size());
        h.vertex_count=scene.vertices;
        if(s_.record_environment==2)h.version=2;
        const auto token=geometry_tensor(h,changes,meshes,state);
        if(!token)return;
        if(!port->publish(port->host,raster_data_geometry_pin,&token,sizeof(token))){
            nodus_tensor_destroy(token);return;
        }
        geometry_sequence_=h.sequence;
        if(!geometry_stream_)geometry_stream_=h.sequence;
        if(s_.record_environment==2)current_geometry_={geometry_stream_,geometry_sequence_};
        geometry_poses_=scene.poses;
        geometry_mesh_order_=ordered.empty()?0:ordered.back()->order;
        geometry_reset_=false;
        for(const auto& input:state)render_input_changed_.erase(input.channel);
    }
    const std::vector<std::uint8_t>* input(std::uint64_t address) const {
        const auto found = inputs_.find(address);
        return found == inputs_.end() ? nullptr : &found->second;
    }

    // ---- a work ticket: the draw the Phong board ordered, its inputs the ones its mirror carried.
    bool ticket(ToolStackContext& context, std::uint64_t handle, const NodusTensorDesc& desc) {
        // Four words, seven with the assigned device's identity, or eight with a level (gpu_work_row_tool.h).
        std::array<std::uint64_t,8> t{};
        if (desc.dtype != NODUS_DTYPE_U64 || desc.rank != 1 || (desc.shape[0]!=4 && desc.shape[0]!=7 && desc.shape[0]!=8)) return false;
        const auto bytes=desc.shape[0]*sizeof(std::uint64_t);
        if(nodus_tensor_read(handle,0,t.data(),bytes)!=bytes)return false;
        const bool assigned=desc.shape[0]==7 || (desc.shape[0]==8 && t[4]);
        level_=t[1]==s_.phong.addresses.frame ? std::min(t[7],phong_levels) : 0;
        ran_level_=level_;
        const auto started = std::chrono::steady_clock::now();
        generation_=t[3]; // ticket words are card, address, count, generation
        if (diagnostics().profile) {
            nodus::video_profile::mark("ticket",generation_,t[0]);
            std::fprintf(stderr,"[video path] %lld worker %llu %llu\n",
                (long long)std::chrono::duration_cast<std::chrono::microseconds>(row_start_.time_since_epoch()).count(),
                (unsigned long long)generation_,(unsigned long long)t[0]);
        }
        std::uint64_t status = 0;
        bool completed=true;
        try {
            if (t[0] != s_.phong.addresses.card) throw std::runtime_error("The Phong raster was ordered by another card");
            nodus::gpu::OpenGLDeviceIdentity identity{};
            auto policy=nodus::gpu::ProtectedContextPolicy::RequireNvAffinity;
            if(assigned) {
                const auto& devices=s_.phong.addresses.devices;
                if(!t[4] || !t[5] || !t[6] || t[6]>UINT32_MAX ||
                   std::ranges::none_of(devices,[&](const auto& device){return device.first==t[4];}))
                    throw std::runtime_error("Phong ticket lacks an identity for its assigned GPU");
                std::memcpy(identity.adapter.data(),&t[5],identity.adapter.size());
                identity.node_mask=static_cast<std::uint32_t>(t[6]);
                // The first placed raster uses the explicit verified default-DC
                // policy. Other targets require an exact affinity context.
                if(t[4]==devices.front().first)policy=nodus::gpu::ProtectedContextPolicy::VerifiedDefaultDc;
            }
            const auto fail = open(assigned?&identity:nullptr,policy);
            if (!fail.empty()) throw std::runtime_error(fail);
            const auto& a = s_.phong.addresses;
            // A retained capture publishes the selected exposure with its
            // source geometry immediately before drawing it. Other tickets
            // continue to publish their ordinary geometry changes.
            const bool deferred_geometry=s_.record_environment==2 &&
                (t[1]==a.frame || (a.panorama && t[1]==a.panorama));
            if(deferred_geometry)current_geometry_={};
            else send_geometry(context);
            if (t[1] == a.frame) completed=frame(context);
            else if (t[1] == a.slime) slime(context);
            else if (t[1] == a.image) image(context);
            else if (a.panorama && t[1] == a.panorama) completed=panorama_job(context);
            else throw std::runtime_error("The Phong raster row does not draw this order");
            if(deferred_geometry && !current_geometry_.sequence)send_geometry(context);
        } catch (const std::exception& e) {
            std::fprintf(stderr,"[phong_raster] %s\n",e.what());
            status = kTerminalWorkFailure;
        }
        // A frame order is one FIFO item. Retain it while a ticket waits,
        // and consume it on settlement so a later ticket cannot reuse it.
        if (t[1]==s_.phong.addresses.frame && (completed || status))
            inputs_.erase(t[1]);
        const auto elapsed = std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now()-started).count());
        const std::uint64_t device = assigned&&t[4] ? t[4]-1 :
            s_.phong.addresses.devices.empty() ? 0ull : s_.phong.addresses.devices.front().first-1;
        // The tenth word, the level it was drawn at, goes only to a work row that asked for one.
        const std::array<std::uint64_t,10> receipt{status,device,t[2],elapsed,t[3],t[1],0,elapsed,status || !completed ? 0ull : 1ull,ran_level_};
        const std::uint64_t shape[1]{desc.shape[0]==8 ? 10ull : 9ull};
        const auto receipt_bytes = std::int64_t(shape[0]*sizeof(std::uint64_t));
        const auto out = nodus_tensor_create(NODUS_DTYPE_U64,1,shape);
        if (!out || nodus_tensor_write(out,0,receipt.data(),std::uint64_t(receipt_bytes)) != receipt_bytes ||
            !raw_stack_push_abstract_tensor(*context.stack.raw,{out})) {
            if (out) nodus_tensor_destroy(out);
            return false;
        }
        nodus::video_profile::mark("receipt",generation_,t[0]);
        return true;
    }
    // A paired frame stays in the worker until the output accepts it.
    // Optional live feeds retain their original best-effort behavior.
    bool publish_frame(ToolStackContext& context, int feed, Target& target, bool paired=false,
                       std::span<const std::uint8_t> captured={}) {
        auto tensor = paired ? pending_pixels_[feed] : 0ull;
        if (!tensor) {
            const auto pixels = captured.empty() ? raster_.read8(target) : std::vector<std::uint8_t>{};
            if (!feed) nodus::video_profile::mark("readback",generation_);
            const auto pixels_to_send = captured.empty() ? std::span<const std::uint8_t>(pixels) : captured;
            if (!feed && nodus::video_profile::enabled())
                nodus::video_profile::mark("player_frame",generation_,
                    nodus::video_profile::frame_key(pixels_to_send,target.width,target.height));
            tensor = make_frame(pixels_to_send,target.width,target.height);
            if (paired) pending_pixels_[feed]=tensor;
        }
        if (!tensor) throw std::runtime_error("Cannot make a video frame tensor");
        const auto* port = context.row_ports;
        const bool camera_pose=paired && (feed==phong_bake_feed || (feed==0 && port && port->connected && !port->connected(port->host,raster_bake_video_pin))) && port && port->connected && port->connected(port->host,raster_recorded_pose_pin);
        if (camera_pose && !pending_pose_sent_) {
            const RecordedGeometryExposure exposure{pending_camera_pose_,pending_environment_,pending_geometry_};
            const auto bytes=s_.record_environment==2?sizeof(exposure):s_.record_environment?sizeof(RecordedExposure):sizeof(pending_camera_pose_);
            if (!port->can_publish(port->host,raster_recorded_pose_pin,1) ||
                !port->publish(port->host,raster_recorded_pose_pin,&exposure,bytes)) return false;
            pending_pose_sent_=true;
        }
        // This is the camera baked into a recorded frame, not a presented
        // player's acknowledgement or a movement command.
        if (camera_pose && pending_camera_pose_.frame_order!=bake_camera_sent_ &&
            port->connected(port->host,raster_data_bake_camera_pin) &&
            port->can_publish(port->host,raster_data_bake_camera_pin,1) &&
            port->publish(port->host,raster_data_bake_camera_pin,&pending_camera_pose_,sizeof(pending_camera_pose_)))
            bake_camera_sent_=pending_camera_pose_.frame_order;
        const int output=feed==phong_bake_feed ? raster_bake_video_pin : feed;
        if (!port || !port->can_publish || !port->publish || !port->can_publish(port->host,output,1) ||
            !port->publish(port->host,output,&tensor,sizeof(tensor))) {
            if (!paired) {
                say_once("feed " + std::to_string(feed) + "'s frame was dropped: its port took nothing");
                nodus_tensor_destroy(tensor);
            }
            return false;
        }
        if (paired) pending_pixels_[feed]=0;
        if (camera_pose) pending_pose_sent_=false;
        if (feed<2 && port->connected && port->connected(port->host,raster_sent_pin)) {
            ++sent_[feed];
            if (!port->publish(port->host,raster_sent_pin,&sent_,sizeof(sent_)))
                throw std::runtime_error("Cannot report camera frame publication");
        }
        if (!feed) nodus::video_profile::mark("pixels",generation_,tensor);
        say_once("feed " + std::to_string(feed) + " sent its first frame");
        return true;
    }
    // The plan a view packet carries (phong_view_packet.h): the placements the Geometry Filter lets through, the detail,
    // the exposure and the lens. A mismatched scene must keep its last image until a matching view arrives.
    std::optional<DrawRequest> read_view(std::uint64_t slot_address, std::size_t placements) const {
        const auto* slot = input(slot_address);
        if (!slot || slot->size() < sizeof(double)*2) return std::nullopt;
        const auto* words = reinterpret_cast<const double*>(slot->data());
        if (!(words[0] >= 1. && words[0] <= double(slot->size()/sizeof(double)-1)) ||
            words[0] != std::floor(words[0])) return std::nullopt;
        const auto count = std::size_t(words[0]);
        const std::span<const double> packet(words+1,count);
        if (!phong_view_valid(packet)) return std::nullopt;
        DrawRequest r;
        std::copy_n(packet.begin()+phong_view_eye,3,r.eye.begin());
        std::copy_n(packet.begin()+phong_view_direction,3,r.direction.begin());
        r.fov = packet[phong_view_fov];
        r.feed = int(packet[phong_view_feed]);
        if(phong_view_has_player_lens(packet)) {
            r.player_focal_mm=packet[packet.size()-3];
            r.player_projection=static_cast<panorama::Projection>(int(packet[packet.size()-2]));
        }
        if (packet.back()<0.) r.frame_order=static_cast<std::uint64_t>(-packet.back());
        auto& plan = r.plan;
        plan.present = true;
        plan.exposure = packet[phong_view_exposure];
        plan.high_detail = packet[10] != 0.;
        plan.filtered = packet[11] != 0.;
        plan.sampled = packet[22] != 0.;
        plan.has_optics = packet[13] != 0.;
        std::copy_n(packet.begin()+14,8,plan.optics.begin());
        plan.revision = packet[23];
        if (packet[phong_view_visible] != double(placements)) {
            if (diagnostics().profile) std::fprintf(stderr,"[geometry profile] rejected feed=%d mask=%.0f scene=%zu\n",
                                                   r.feed,packet[phong_view_visible],placements);
            return std::nullopt;
        }
        plan.visible.assign(packet.begin()+phong_view_header,packet.begin()+phong_view_header+std::ptrdiff_t(placements));
        if (plan.filtered && r.feed>=0) {
            for (auto it=packet.begin()+phong_view_header+std::ptrdiff_t(placements);it!=packet.begin()+std::ptrdiff_t(phong_view_base_size(packet)-1);++it) {
                if (*it<0. || *it>=4096. || *it!=std::floor(*it)) return std::nullopt;
                plan.passes.push_back(std::size_t(*it));
            }
            if (!std::ranges::is_sorted(plan.passes)) std::ranges::sort(plan.passes);
        }
        r.ev = plan.exposure;
        return r;
    }
    bool frame(ToolStackContext& context) {
        const auto& a = s_.phong.addresses;
        PhongRequest request{};
        const auto* held = input(a.frame);
        // The mirror and work ticket are separate native cables. Until the
        // actual order arrives, preserve the existing incomplete receipt.
        if (!held) return false;
        if (held->size() != sizeof(request) && held->size()!=4*sizeof(double))
            throw std::runtime_error("Invalid Phong work context");
        std::memcpy(request.data(),held->data(),held->size());
        const bool paired=request[3]<0.;
        const auto mask=paired ? unsigned(-request[3]) : 0u;
        const auto frame_order=static_cast<std::uint64_t>(request[4]);
        if (paired && (!mask || (mask&~(3u|(1u<<phong_bake_feed))) || double(mask)!=-request[3] || !frame_order))
            throw std::runtime_error("Invalid paired Phong frame request");
        // The feeds render at the request's size.
        if (!(request[0] >= 1.) || !(request[1] >= 1.) || request[0] > 8192. || request[1] > 8192.)
            throw std::runtime_error("Invalid Phong frame size");
        const int width = int(request[0]), height = int(request[1]);
        auto* studio = raster_.studio();
        if (!studio) {
            // Waiting is normal at startup. Record changing missing inputs in
            // the profile so an actual stall identifies the undelivered wire.
            if (diagnostics().profile) {
                std::string missing="waiting for";
                if (scene_.property.empty()) missing+=" property";
                if (scene_.mesh.empty()) missing+=" mesh";
                if (s_.shaders.empty()) missing+=" shaders";
                for (const char* table:{"pbr","phong","enamel","texstack"})
                    if (!scene_.materials.count(table)) missing+=" "+std::string(table);
                say_once(missing);
            }
            // A legacy board can race its scene. Receipt word 8 clear
            // keeps the same work outstanding under the library's retry rule.
            return false;
        }
        PhongRouting routing{};
        bool routed = false;
        if (const auto* r = input(a.state+phong_state_routing); r && r->size() == sizeof(routing)) {
            std::memcpy(&routing,r->data(),sizeof(routing));
            routed = routing.present != 0;
        }
        // One draw for each camera feed whose view the board put in and an output takes: view slot k+1 is feed k (slot 0
        // is the direct view).
        const std::size_t placements = studio->scene().placements.size();
        const auto ready = [&](int feed) {
            const auto* port = context.row_ports;
            return port && port->can_publish && port->can_publish(port->host,feed==phong_bake_feed ? raster_bake_video_pin : feed,1);
        };
        if (paired && paired_generation_!=generation_) {
            if (std::ranges::any_of(pending_pixels_,[](auto pixel){return pixel!=0;}))
                throw std::runtime_error("A new Phong order arrived before its previous pixels were published");
            paired_generation_=generation_;
            paired_sent_=0;
            paired_required_=mask;
            if (routed)
                for (int feed=0;feed<2;++feed)
                    if (!routing.needs[std::size_t(feed)]) paired_required_&=~(1u<<feed);
        }
        // A transiently full DVI port or a missing view is backpressure,
        // not a completed work ticket. Preflight every required feed.
        if (paired)
            for (int feed : {0,1,phong_bake_feed}) {
                const auto bit=1u<<feed;
                if (!(paired_required_&bit) || (paired_sent_&bit)) continue;
                if (!ready(feed)) return false;
                if (!pending_pixels_[feed]) {
                    const auto view=read_view(a.view+std::uint64_t(feed)+1,placements);
                    if (!view || view->feed!=feed || view->frame_order!=frame_order) return false;
                }
            }
        int drawn = 0;
        for (int feed : {0,1,phong_bake_feed}) {
            const auto bit=1u<<feed;
            if (paired ? (!(paired_required_&bit) || (paired_sent_&bit)) :
                         (feed==phong_bake_feed || (routed && !routing.needs[std::size_t(feed)]))) continue;
            if (!ready(feed)) continue;
            if (paired && pending_pixels_[feed]) {
                auto& target=raster_.feed_target(feed,sequence_);
                if (!publish_frame(context,feed,target,true)) return false;
                paired_sent_|=bit;
                continue;
            }
            auto draw = read_view(a.view+std::uint64_t(feed)+1,placements);
            if (!draw || draw->feed != feed) { say_once("feed " + std::to_string(feed) + " has no matching view"); continue; }
            ++drawn;
            if (feed==0 && (draw->eye!=last_eye_ || draw->direction!=last_direction_)) {
                last_eye_=draw->eye;
                last_direction_=draw->direction;
                view_moved_=std::chrono::steady_clock::now();
            }
            // The ordered player DVI is the recording path. Use the same
            // complete light catalogue and stacked exposures as the panorama.
            const bool recorded=paired && (feed==phong_bake_feed || (feed==0 && context.row_ports && context.row_ports->connected && !context.row_ports->connected(context.row_ports->host,raster_bake_video_pin)));
            const bool spherical=recorded && context.row_ports && context.row_ports->connected &&
                context.row_ports->connected(context.row_ports->host,raster_recorded_pose_pin);
            if(recorded&&s_.record_environment==2) {
                const ArchivedRenderExposure exposure{draw->frame_order,std::uint32_t(feed+1),
                    ArchivedExposureKind::traversal,draw->ev,std::uint32_t(spherical&&s_.preview_panorama),0};
                remember_render_input(render_selected_exposure_channel,render_object(exposure));
                send_geometry(context,true);
                if(!current_geometry_.sequence)return false;
            }
            auto& target=raster_.feed_target(feed,sequence_+1);
            if (!spherical) raster_.prepare(target,width,height,recorded ? GL_RGBA32F : GL_RGBA8);
            draw->target = &target;
            draw->width = width;
            draw->height = height;
            draw->feed = feed;
            draw->changed = request[2] != 0.;
            draw->fallback_samples = int(s_.samples);
            draw->level = level_;
            // Capture jobs draw at full quality. The live frame uses its ordered level across lens projections.
            const auto own_draw = [&] {
                studio->draw(*draw);
                return Studio::strips(*draw);
            };
            bool stripped = false;
            if (spherical) ran_level_ = 0;
            using Clock = std::chrono::steady_clock;
            const auto before = Clock::now();
            if (!feed) nodus::video_profile::mark("draw",generation_);
            if (!feed) draw->signs=&signs_;
            std::vector<std::uint8_t> captured;
            Target* shown=&target;   // what goes out: the draw, or the draw seen through the player's lens
            if (spherical) {
                // DVI carries the whole sphere. Playback uses the same lens
                // and adaptive eye as a stationary node.
                const int travel_height=std::min(width,s_.preview_panorama?320:2048);
                const int travel_width=2*travel_height;

                captured=capture_panorama(raster_,draw->eye,travel_width,travel_height,draw->ev,s_.preview_panorama);
                pending_camera_pose_={frame_order,draw->eye,unit(draw->direction),1,0};
                pending_environment_=recorded_environment();
                pending_geometry_=current_geometry_;
                Target descriptor{};
                descriptor.width=travel_width;
                descriptor.height=travel_height;
                ++sequence_;
                if (!publish_frame(context,feed,descriptor,paired,captured)) return false;
                paired_sent_|=bit;
                continue;
            } else if (recorded) {
                const auto linear=studio->capture_hdr(std::span<const DrawRequest>(&*draw,1));
                const auto& radiance=linear.front();
                const double scale=std::exp2(draw->ev);
                captured.resize(radiance.size());
                const std::vector<std::uint8_t> shown=screen_bytes(radiance,width,height,scale);
                for (std::size_t i=0;i<std::size_t(width)*height;++i) {
                    for (int c=0;c<3;++c) captured[i*4+c]=shown[i*3+c];
                    captured[i*4+3]=255;
                }
            } else if(draw->player_focal_mm>0. && draw->player_projection!=panorama::Projection::rectilinear) {
                const bool sphere=!panorama::perspective_field(draw->player_projection,draw->player_focal_mm,double(width)/height);
                if(sphere) {
                    const auto surround_height=std::clamp(height,320,1024),surround_width=2*surround_height;
                    const auto surround=capture_panorama(raster_,draw->eye,surround_width,surround_height,draw->ev,false,&*draw);
                    captured=player_lens_map_.project_sphere(surround,*draw,surround_width,surround_height);
                    stripped=Studio::strips(*draw);
                } else {
                    stripped = own_draw();
                    player_lens_map_.update(*draw);
                    shown=&raster_.bend(target,player_lens_map_.map,player_lens_map_.revision);
                }
            } else stripped = own_draw();
            if (!stripped) ran_level_ = 0;
            if (!feed) nodus::video_profile::mark("rendered",generation_);
            const auto rendered = Clock::now();
            ++sequence_;
            const bool sent = publish_frame(context,feed,*shown,paired,captured);
            // The feed's frame time, for the Phong board's panel chip (its display and the SHADER switch's AUTO). The
            // draw ends by waiting for the graphics card, so this is not submission time.
            if (feed < phong_lanes && sent && !recorded && context.row_ports && context.row_ports->connected &&
                context.row_ports->connected(context.row_ports->host,raster_profile_pin)) {
                const auto ms = [](auto d) { return std::chrono::duration<double,std::milli>(d).count(); };
                const PhongProfile sample{ms(Clock::now()-before),ms(rendered-before),-1.,-1.,-1.,double(feed)};
                context.row_ports->publish(context.row_ports->host,raster_profile_pin,sample.data(),sizeof(sample));
            }
            if (paired) {
                if (!sent) return false;
                paired_sent_|=bit;
            }
            if (diagnostics().profile) {
                const auto after = Clock::now();
                const auto ms = [](auto d) { return std::chrono::duration<double,std::milli>(d).count(); };
                // Measure from the previous camera, whichever feed it served.
                // Summing both feeds must not count the other draw as idle.
                auto& previous = last_feed_time_;
                std::fprintf(stderr,"[video profile] feed=%d draw_ms=%.3f output_ms=%.3f gap_ms=%.3f sent=%d\n",
                             feed,ms(rendered-before),ms(after-rendered),previous == Clock::time_point{} ? 0. : ms(before-previous),int(sent));
                previous = after;
            }
        }
        if (const auto& monitor = studio->scene().monitor; monitor && monitor->roster &&
            (!routed || (routing.sources > 2 && routing.map_dvi && routing.needs[2]))) {
            if (studio->map_due() && ready(2)) {
                auto& target = raster_.prepare(raster_.feed_target(2,sequence_+1),monitor->width,monitor->height,GL_RGBA8);
                studio->draw_map(target);
                ++sequence_;
                if (publish_frame(context,2,target)) studio->map_sent();
            }
            return !paired || (paired_sent_&paired_required_)==paired_required_;
        }
        if (!drawn && diagnostics().profile) say_once(routed ? "no feed requested or ready" : "waiting for routing and views");
        return !paired || (paired_sent_&paired_required_)==paired_required_;
    }
    // Why a frame order drew nothing, said once per reason on stderr (the scheduler's row-fault report does the same).
    void say_once(const std::string& why) {
        if (said_.insert(why).second) std::fprintf(stderr,"[phong_raster] %s\n",why.c_str());
    }
    void slime(ToolStackContext& context) {
        const auto* held = input(s_.phong.addresses.slime);
        if (!held || held->size() != sizeof(SlimeGeometry)) throw std::runtime_error("Invalid Phong slime frame");
        auto geometry = std::make_unique<SlimeGeometry>();
        std::memcpy(geometry.get(),held->data(),sizeof(SlimeGeometry));
        if (!geometry->revision) return;
        auto& target = raster_.prepare(raster_.feed_target(3,sequence_+1),SlimeGeometry::width,SlimeGeometry::height,GL_RGBA16F);
        if (geometry->cloud.count) raster_.draw_cloud(target,*geometry);
        else {
            if (!raster_.studio()) return;
            raster_.studio()->draw_slime(target,*geometry,s_.slime_material);
        }
        ++sequence_;
        publish_frame(context,3,target);
    }
    // An inventory image: the mesh file's bytes are the tensor whose handle the order carried; the image leaves on the
    // stack as BMP file bytes, like the still's.
    void image(ToolStackContext& context) {
        const auto* held = input(s_.phong.addresses.image);
        std::uint64_t handle{};
        if (!held || held->size() != sizeof(handle)) throw std::runtime_error("Invalid Phong image order");
        std::memcpy(&handle,held->data(),sizeof(handle));
        const auto mesh = bytes_of(handle,false,std::size_t(1)<<28);
        if (mesh.empty()) throw std::runtime_error("The Phong image order's mesh is not readable");
        if (!raster_.studio()) throw std::runtime_error("The Phong image order came before the scene");
        const auto found = scene_.materials.find("inventory-materials");
        const auto catalogue = found == scene_.materials.end() ? std::map<std::string,int>{} : read_catalogue(found->second);
        auto& target = raster_.prepare(raster_.still_target(),144,96,GL_RGBA8);
        raster_.studio()->draw_image(target,mesh,catalogue);
        const auto file = make_u8(bmp_of8(raster_.read8(target),144,96));
        if (!file) throw std::runtime_error("Cannot make the inventory image");
        if (!raw_stack_push_abstract_tensor(*context.stack.raw,{file})) { nodus_tensor_destroy(file); throw std::runtime_error("Cannot push the inventory image"); }
    }

    // Take every perspective from the same live raster and scene snapshot.
    // The linear faces use one exposure calculation after stitching.
    const RenderShare& share(RenderJob job) const { return s_.mixer[std::size_t(job)]; }
    // The job whose photograph is next: the first in the mixer's order of those that wait and whose view has stood still long enough.
    std::optional<RenderJob> next_photo() const {
        const double still = std::chrono::duration<double>(std::chrono::steady_clock::now()-view_moved_).count();
        std::optional<RenderJob> best;
        for (std::size_t k = 0; k < photos_.size(); ++k)
            if (const auto job = RenderJob(k); photos_[k] && still >= share(job).still_s &&
                (!best || share(job).priority < share(*best).priority)) best = job;
        return best;
    }
    // The shutter, for one part of a photograph.
    // The order waits, without blocking, for the scene and for room on the photo port.
    void take_photo(ToolStackContext& context) {
        send_photo_answers(context);
        const auto* port = context.row_ports;
        const auto now = std::chrono::steady_clock::now();
        const auto job = next_photo();
        if (!job || !port || !port->can_publish || !port->publish) return;
        auto& place = photos_[std::size_t(*job)];
        if (place->order.width && !port->can_publish(port->host,place->reply_pin,1)) return;
        if (!raster_.studio() && !scene_complete()) return;
        PhotoTaken taken{place->order.ticket,0};
        try {
            const auto fail = open();
            if (!fail.empty()) throw std::runtime_error(fail);
            auto* studio = raster_.studio();
            if (!studio) return;
            const auto& order = place->order;
            // A face exposure borrows the set for this part only. Keep the
            // photo desk's staged machine intact between scheduled parts.
            const bool rack = order.job == RenderJob::rack_photograph;
            if (!rack) {
                studio->set_subject(order);
                subject_ = order;
            }
            if (order.width) {
                struct Stands {
                    StudioGeometryState& state; Studio& studio;
                    const std::optional<PhotoOrder>* restore;
                    ~Stands() {
                        state.set_pose_changes(StudioGeometryState::photo_stands,{});
                        studio.sync_geometry();
                        if (restore) {
                            if (*restore) studio.set_subject(**restore);
                            else studio.set_subject(PhotoOrder{});
                        }
                    }
                } stands{*geometry_owner_, *studio, rack && (!order.parts.empty() || subject_) ? &subject_ : nullptr};
                geometry_owner_->set_pose_changes(StudioGeometryState::photo_stands,photo_stands(studio->pose_table(),order));
                studio->sync_geometry();
                // A copy takes its poses at set_subject, including the
                // pointers just set by the face camera. Restore after the
                // stand overrides are gone, even on a split exposure.
                if (stands.restore) studio->set_subject(order);
                const auto pixels = capture_photo(raster_,*place,now+std::chrono::microseconds(std::llround(1e3*share(*job).part_ms)));
                if (pixels.empty()) return;            // the rest of it later
                const auto crop=order.window.value_or(PhotoWindow{0,0,order.width,order.height});
                const std::uint64_t shape[3]{std::uint64_t(crop.height),std::uint64_t(crop.width),3};
                const auto image = nodus_tensor_create(NODUS_DTYPE_U8,3,shape);
                if (!image || nodus_tensor_write(image,0,pixels.data(),pixels.size()) != std::int64_t(pixels.size())) {
                    if (image) nodus_tensor_destroy(image);
                    throw std::runtime_error("Cannot make the photo's tensor");
                }
                taken.image = image;
            }
        } catch (const std::exception& error) {
            std::fprintf(stderr,"[phong_raster] photo %llu: %s\n",static_cast<unsigned long long>(taken.ticket),error.what());
        }
        photo_answers_.push_back({place->reply_pin, taken});
        place.reset();
        send_photo_answers(context);
    }
    // An answer the port does not take loses its picture and goes again, with image 0, on a later run.
    void send_photo_answers(ToolStackContext& context) {
        const auto* port = context.row_ports;
        while (!photo_answers_.empty()) {
            auto& [pin, taken] = photo_answers_.front();
            if (port && port->can_publish && port->publish && port->can_publish(port->host,pin,1) &&
                port->publish(port->host,pin,&taken,sizeof(taken))) {
                photo_answers_.pop_front();
                continue;
            }
            if (taken.image) { nodus_tensor_destroy(taken.image); taken.image = 0; }
            return;
        }
    }

    bool panorama_job(ToolStackContext& context) {
        const auto* held=input(s_.phong.addresses.panorama);
        const auto* ports=context.row_ports;
        constexpr int output=navigation::raster_signs+1;
        if (!held || held->size()!=sizeof(PanoramaRequest) || !ports ||
            !ports->can_publish(ports->host,output,1) || !raster_.studio()) return false;
        PanoramaFrame result{};
        std::memcpy(&result.request,held->data(),sizeof(result.request));
        result.render_generation=generation_;
        try {
            const std::uint32_t slot=ports->connected && ports->connected(ports->host,raster_bake_video_pin) ? phong_bake_feed+1 : 1;
            const auto view=read_view(s_.phong.addresses.view+slot,raster_.studio()->scene().placements.size());
            const auto exposure=view?view->plan.exposure:0.;
            const bool place=is_panorama_place(result.request);
            const bool timed=is_timed_panorama(result.request);
            const bool base=place && !(timed && (panorama_bake(result.request)&panorama_bake_full_quality));
            const bool preview=!place && s_.preview_panorama && result.request.width<=1024;
            // A place is only a picture, never drawn again from the archive, so it needs no keyframe of the geometry.
            if(!place && s_.record_environment==2) {
                const ArchivedRenderExposure selected{view?view->frame_order:0,view?slot:0,
                    ArchivedExposureKind::arrival,exposure,std::uint32_t(preview),0};
                remember_render_input(render_selected_exposure_channel,render_object(selected));
                send_geometry(context,true);
                if(!current_geometry_.sequence)return false;
            }
            // Before the heavens arrive a place goes back without a picture, and its row asks again after the others.
            const auto sky=recorded_environment().sky;
            if(timed?panorama_bake_matches(result.request,sky):(!place || !s_.record_environment || sky.revision>0.)) {
                const int width=int(result.request.width),height=int(result.request.height);
                const auto pixels=base?capture_base_panorama(raster_,result.request.eye,width,height,exposure):
                    capture_panorama(raster_,result.request.eye,width,height,exposure,preview);
                result.pixels=make_frame(pixels,result.request.width,result.request.height);
            }
        } catch (const std::exception& error) {
            std::fprintf(stderr,"[phong_raster] panorama %llu: %s\n",static_cast<unsigned long long>(result.request.ticket),error.what());
        }
        const auto geometry=is_timed_panorama(result.request)?RecordedGeometryReference{}:current_geometry_;
        const PanoramaGeometryFrame exposure{result,recorded_environment(),geometry};
        if (ports->publish(ports->host,output,&exposure,s_.record_environment==2?sizeof(exposure):s_.record_environment?sizeof(PanoramaExposureFrame):sizeof(result))) return true;
        if (result.pixels) nodus_tensor_destroy(result.pixels);
        return false;
    }

    // ---- an HDR still order: width, height, exposure as "key value" lines.
    bool still(ToolStackContext& context, std::uint64_t handle, const NodusTensorDesc& desc) {
        if (desc.rank != 1 || desc.shape[0] == 0 || desc.shape[0] > 4096) return false;
        std::string text(std::size_t(desc.shape[0]),'\0');
        if (nodus_tensor_read(handle,0,text.data(),text.size()) != std::int64_t(text.size())) return false;
        int width = int(s_.still_width), height = int(s_.still_height);
        double exposure = 0.;
        bool surround=false;
        std::optional<V3> panorama_eye;
        std::istringstream lines(text);
        for (std::string key; lines >> key;) {
            if (key == "width") lines >> width;
            else if (key == "height") lines >> height;
            else if (key == "exposure") lines >> exposure;
            else if (key == "projection") {
                std::string value;
                lines >> value;
                if (value != "perspective" && value != "panorama") return false;
                surround=value=="panorama";
            }
            else if (key == "eye") {
                V3 eye{};
                if (!(lines>>eye[0]>>eye[1]>>eye[2]) || !std::ranges::all_of(eye,[](double x){return std::isfinite(x);})) return false;
                panorama_eye=eye;
            }
            else lines.ignore(1<<12,'\n');
        }
        if (width < 1 || height < 1 || width > 8192 || height > 8192) return false;
        if (surround && (width!=2*height || !panorama_eye)) return false;
        try {
            const auto fail = open();
            if (!fail.empty()) throw std::runtime_error(fail);
            // The still sees from the first view the board put in (the direct view's slot), else from the room's default eye.
            DrawRequest view;
            if (raster_.studio())
                if (auto held = read_view(s_.phong.addresses.view,raster_.studio()->scene().placements.size())) view = std::move(*held);
            view.ev = exposure;
            view.plan.exposure = exposure;
            view.linear = true;
            view.feed = -1;
            view.changed = true;
            view.fallback_samples = 0;
            if (surround) {
                if (!raster_.studio()) return false;
                view.eye=*panorama_eye;
                view.plan={};  // all directions use the same scene and lights, never the previous view's mask
                view.fov=panorama::field_of_view;
                view.direction=panorama::faces[0].forward;
                view.up=panorama::faces[0].up;
                view.panorama=true;
                view.blur=false;
                view.fallback_samples=4;
            }
            const auto draw = [&](int w, int h) -> const Target& {
                auto& target = raster_.prepare(raster_.still_target(),w,h,GL_RGBA32F);
                view.target = &target;
                view.width = w;
                view.height = h;
                if (auto* studio = raster_.studio()) studio->draw(view);
                else {
                    PhongRasterView old;
                    std::copy(view.eye.begin(),view.eye.end(),old.eye);
                    std::copy(view.direction.begin(),view.direction.end(),old.direction);
                    old.fov = view.fov;
                    old.exposure = std::pow(2.,exposure);
                    raster_.draw_scene(target,w,h,GL_RGBA32F,old);
                }
                return target;
            };
            // The scene-linear preview the HDR board normalizes: F32 [360,640,3].
            const auto preview = raster_.read(draw(640,360));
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
            std::vector<std::uint8_t> bytes;
            if (surround) {
                bytes=bmp_of8(capture_panorama(raster_,*panorama_eye,width,height,exposure),width,height);
            } else bytes=bmp_of(raster_.read(draw(width,height)),width,height);
            const auto file = make_u8(bytes);
            if (!file) return false;
            if (!raw_stack_push_abstract_tensor(*context.stack.raw,{file})) { nodus_tensor_destroy(file); return false; }
            return true;
        } catch (const std::exception& e) {
            std::fprintf(stderr,"[phong_raster] still: %s\n",e.what());
            return false;
        }
    }

    static constexpr std::uint64_t kTerminalWorkFailure = 5;   // the library's terminal work failure status
    struct HdrStillPreviewWire { std::uint64_t image; double peak, exposure; };   // hdr_board.h's HdrStillPreview
    PhongRasterSettings s_;
    Raster raster_;
    PhongRasterScene scene_;
    std::shared_ptr<StudioGeometryState> geometry_owner_;
    bool geometry_source_dirty_{true};
    std::array<std::optional<Photographing>,render_jobs.size()> photos_;   // each job's photograph that waits for the shutter or is being taken
    std::chrono::steady_clock::time_point view_moved_{};
    V3 last_eye_{}, last_direction_{};
    std::optional<PhotoOrder> subject_;        // the last one taken: what a scene loaded again shows
    const Studio* subject_scene_{};
    std::deque<std::pair<int, PhotoTaken>> photo_answers_;
    std::map<std::uint64_t,std::vector<std::uint8_t>> inputs_;
    struct Picture { std::vector<std::uint8_t> rgba; int width{}, height{}; bool dirty{}; std::array<int,2> archive_size{}; };
    struct MeshUpdate { std::uint32_t first{}, vertices{}; std::uint64_t revision{}; std::vector<float> data; };
    std::shared_ptr<SkyTexture> sky_texture_;
    std::shared_ptr<CloudTexture> clouds_;
    std::optional<SkyState> sky_;
    std::array<Picture,std::size_t(Screen::count)> pictures_{};
    std::array<Picture,raster_panel_count> panel_pictures_{};
    std::array<std::uint64_t,raster_panel_pin+raster_panel_count> glass_frames_{};
    std::map<int,ConfineClaim> claims_;
    bool claims_changed_{};
    std::array<double,6> console_view_{0.,0.,1.,1.,1.,1.};
    std::array<double,2> player_pixel_{};
    std::map<std::string,std::array<double,4>> lamps_;
    std::map<std::string,int> supply_;
    std::vector<MeshUpdate> mesh_updates_;
    std::vector<double> curtains_;
    std::vector<double> shadow_reply_, light_reply_;   // the camera board's filtered answers (ports 30, 31), until the draw reads them
    std::vector<std::string> group_names_;             // the geometry groups' identities (port 32)
    bool group_names_dirty_{};
    std::array<std::vector<PoseChange>,5> pose_changes_;   // each pose-extras port's newest set, until the draw takes it
    std::array<bool,5> pose_changes_dirty_{};
    std::map<std::string,double> light_levels_;   // house power's branch level of each light group (port 33), scaling its gain
    std::vector<std::pair<std::string,std::string>> light_sources_;
    bool sources_fixed_{};   // Light's own source list (port 34) is held
    bool curtains_dirty_{};
    bool scene_dirty_{}, poses_dirty_{}, materials_dirty_{}, instance_materials_dirty_{};
    std::vector<std::uint32_t> instance_materials_;
    std::uint64_t sequence_{};
    std::chrono::steady_clock::time_point last_feed_time_{},row_start_{};
    PlayerLensMap player_lens_map_;
    CameraFrames sent_{};
    navigation::Signs signs_{};
    std::uint64_t generation_{};
    std::uint64_t level_{}, ran_level_{};   // the frame order's level, and the one all its feeds were drawn at
    std::uint64_t paired_generation_{};
    unsigned paired_required_{}, paired_sent_{};
    std::array<std::uint64_t,phong_bake_feed+1> pending_pixels_{};
    std::vector<GeometryPose> geometry_poses_;
    std::set<std::uint64_t> render_input_channels_,render_input_changed_;
    std::map<std::uint64_t,std::vector<std::uint8_t>> render_input_text_;
    std::uint64_t geometry_stream_{},geometry_sequence_{},geometry_mesh_order_{},bake_camera_sent_{};
    bool geometry_reset_=true;
    bool render_package_valid_{};
    RecordedCameraPose pending_camera_pose_{};
    RecordedSky pending_environment_{};
    RecordedGeometryReference current_geometry_{},pending_geometry_{};
    bool pending_pose_sent_{};
    std::set<std::string> said_;                 // the reasons already said (say_once)
};

} // namespace

std::vector<float> phong_raster_draw_one(const PhongRasterSettings& settings, int width, int height, const PhongRasterView& view,
                                         std::string* error, const PhongRasterScene* scene) {
    Raster raster;
    std::string why;
    if (!raster.open(settings.geometry,why)) {
        if (error) *error = why;
        return {};
    }
    try {
        if (scene) raster.load_studio(settings.shaders,*scene);
        auto& target = raster.prepare(raster.still_target(),width,height,GL_RGBA32F);
        if (auto* studio = raster.studio()) {
            DrawRequest r;
            r.target = &target;
            r.width = width;
            r.height = height;
            std::copy(view.eye,view.eye+3,r.eye.begin());
            std::copy(view.direction,view.direction+3,r.direction.begin());
            r.fov = view.fov;
            r.ev = std::log2(std::max(view.exposure,1e-6));
            r.shader = view.shader;
            r.marks = view.marks;
            r.full_shadows = view.full_shadows;
            r.linear = view.shader == int(phong_shader_studio);
            r.changed = true;
            r.fallback_samples = 0;
            studio->draw(r);
        } else raster.draw_scene(target,width,height,GL_RGBA32F,view);
        return raster.read(target);
    } catch (const std::exception& e) {
        if (error) *error = e.what();
        return {};
    }
}

#if defined(STUDIO_ARCHIVE_PHONG_BOUND)
std::unique_ptr<ArchivePhongRenderer> make_archive_phong_renderer(
    const std::filesystem::path& archive,const gp_gl_compute_context& context,
    const nodus::gpu::OpenGLDeviceIdentity& identity) {
    return std::make_unique<BoundArchivePhong>(archive,context,identity);
}
#endif
ITool* make_phong_raster() { return new PhongRasterRowImpl; }
} // namespace studio::machines
