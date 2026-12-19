// The Phong raster row (phong_raster.h): the PHONG_GL draw, as Nodus code. Machine code like the Phong board's chips.
// Drawing code that used to run on the shell's OpenGL worker threads lives here; the shell keeps no part of it.
#include "phong_raster.h"
#include "phong_view_packet.h"
#include "row_settings.h"
#include "tool_api.h"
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
#include <filesystem>
#include <fstream>
#include <map>
#include <numbers>
#include <iomanip>
#include <iterator>
#include <memory>
#include <optional>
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
using GLfloat = float; using GLbitfield = unsigned; using GLsizeiptr = std::ptrdiff_t; using GLchar = char;
enum : unsigned {
    GL_ARRAY_BUFFER = 0x8892, GL_STATIC_DRAW = 0x88E4, GL_STREAM_DRAW = 0x88E0, GL_FLOAT = 0x1406, GL_TRIANGLES = 4, GL_POINTS = 0,
    GL_VERTEX_SHADER = 0x8B31, GL_FRAGMENT_SHADER = 0x8B30, GL_COMPILE_STATUS = 0x8B81, GL_LINK_STATUS = 0x8B82,
    GL_FRAMEBUFFER = 0x8D40, GL_COLOR_ATTACHMENT0 = 0x8CE0, GL_DEPTH_ATTACHMENT = 0x8D00,
    GL_FRAMEBUFFER_COMPLETE = 0x8CD5, GL_TEXTURE_2D = 0x0DE1, GL_RGBA = 0x1908, GL_RGBA16F = 0x881A, GL_RGBA32F = 0x8814,
    GL_DEPTH_COMPONENT24 = 0x81A6, GL_DEPTH_COMPONENT = 0x1902, GL_UNSIGNED_INT = 0x1405, GL_TEXTURE_MIN_FILTER = 0x2801,
    GL_TEXTURE_MAG_FILTER = 0x2800, GL_NEAREST = 0x2600, GL_LINEAR = 0x2601, GL_DEPTH_TEST = 0x0B71,
    GL_COLOR_BUFFER_BIT = 0x4000, GL_DEPTH_BUFFER_BIT = 0x100, GL_NO_ERROR = 0, GL_TRUE = 1, GL_BLEND = 0x0BE2, GL_ONE = 1,
    GL_PROGRAM_POINT_SIZE = 0x8642, GL_LESS = 0x0201,
    GL_TEXTURE0 = 0x84C0, GL_TEXTURE_2D_ARRAY = 0x8C1A, GL_TEXTURE_BUFFER = 0x8C2A, GL_TEXTURE_3D = 0x806F, GL_R32F = 0x822E,
    GL_RED = 0x1903, GL_RGBA8 = 0x8058, GL_INT = 0x1404, GL_DRAW_INDIRECT_BUFFER = 0x8F3F, GL_DYNAMIC_DRAW = 0x88E8,
    GL_CLAMP_TO_EDGE = 0x812F, GL_TEXTURE_WRAP_S = 0x2802, GL_TEXTURE_WRAP_T = 0x2803, GL_UNSIGNED_BYTE = 0x1401, GL_NONE = 0,
    GL_POLYGON_OFFSET_FILL = 0x8037, GL_ONE_MINUS_SRC_ALPHA = 0x0303, GL_READ_FRAMEBUFFER = 0x8CA8, GL_DRAW_FRAMEBUFFER = 0x8CA9,
    GL_RENDERBUFFER = 0x8D41, GL_NUM_SAMPLE_COUNTS = 0x9380, GL_SAMPLES = 0x80A9, GL_CULL_FACE = 0x0B44, GL_FALSE = 0,
    GL_VIEWPORT = 0x0BA2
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
    X(void,PolygonOffset,(GLfloat,GLfloat)) X(void,GetIntegerv,(GLenum,GLint*))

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
// The Studio's matrices, as the old view built them (eye_view, camera_projection, orthographic_light).
M4 eye_view(const V3& eye, const V3& forward, const V3& up = {0.,1.,0.}) {
    const V3 z{-forward[0],-forward[1],-forward[2]};
    const V3 x = unit(cross_of(up,z)), y = cross_of(z,x);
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
struct Instance { M4 transform; GLint material, pose, phong_segment, light_surface; };
static_assert(sizeof(Draw) == 4*sizeof(GLuint));
constexpr int fixed_shadow_size = 2048, studio_light_slots = 100;
constexpr const char* shadow_fragment = "#version 430 core\nvoid main() {}";
constexpr M4 identity_matrix{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};

struct StudioLight { V3 position{}, color{}, axis{}; double intensity{}; double cone[2]{}; };
struct StudioPlacement {
    unsigned first{}, count{}, detail_first{}, detail_count{};
    std::size_t source{};
    int material{}, pose{}, phong_segment{-1}, light_surface{};
    bool opaque{};
    V3 center{};
    M4 transform{identity_matrix};
};
// What the property text declares that the draw takes (the old Scene's lines of the same keys).
struct StudioScene {
    std::map<std::string,std::size_t> materials;
    std::size_t vertices{};
    std::vector<StudioPlacement> placements;
    V3 sun_direction{0.,-1.,0.};
    std::vector<StudioLight> lights;     // the sun first, then the emissive lamps
    std::vector<std::array<float,16>> poses;
};
V3 read_v3(std::istream& in) { V3 v{}; in >> v[0] >> v[1] >> v[2]; return v; }
StudioScene parse_scene(const std::string& text) {
    StudioScene scene;
    std::istringstream file(text);
    std::string line;
    if (!std::getline(file,line) || line.substr(0,line.find_last_not_of("\r\n")+1) != "nodus.machine-studio-property.v1")
        throw std::runtime_error("Invalid Studio property text");
    std::vector<StudioLight> lamps;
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
            has_sun = true;
        } else if (key == "emissive_light") {
            StudioLight light;
            light.position = read_v3(row);
            light.color = read_v3(row);
            row >> light.intensity;
            lamps.push_back(light);
        } else if (key == "material") {
            std::size_t count{};
            row >> name >> count;
            scene.materials[name] = count;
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
        } else if (key == "mesh_detail" && !scene.placements.empty()) {
            auto& p = scene.placements.back();
            row >> p.detail_first >> p.detail_count;
        }
    }
    if (!has_sun) throw std::runtime_error("The Studio property has no sun");
    scene.lights.push_back(sun);
    scene.lights.insert(scene.lights.end(),lamps.begin(),lamps.end());
    int poses = 1;
    for (const auto& p : scene.placements) {
        if (p.first+std::size_t(p.count) > scene.vertices || p.detail_first+std::size_t(p.detail_count) > scene.vertices || p.pose < 0)
            throw std::runtime_error("Invalid Studio instance range");
        poses = std::max(poses,p.pose+1);
    }
    scene.poses.assign(std::size_t(poses),std::array<float,16>{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1});
    return scene;
}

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
    void resolve(GLuint output, int width, int height) const {
        if (!samples_) return;
        gl_.BindFramebuffer(GL_READ_FRAMEBUFFER,framebuffer_);
        gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER,output);
        gl_.BlitFramebuffer(0,0,width,height,0,0,width,height,GL_COLOR_BUFFER_BIT,GL_NEAREST);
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

// The Studio program and its scene: the old Renderer's constructor and draw_frame.
class Studio {
public:
    Studio(Gl& gl, const std::string& vertex, const std::string& fragment, const StudioScene& scene,
           const std::vector<std::uint8_t>& mesh, const std::map<std::string,std::vector<std::uint8_t>>& blobs)
        : gl_(gl), scene_(scene), msaa_(gl) {
        phong_ = link_program(gl_,vertex.c_str(),fragment.c_str());
        shadow_ = link_program(gl_,vertex.c_str(),shadow_fragment);
        if (mesh.size() < scene.vertices*6*sizeof(float))
            throw std::runtime_error("The Studio mesh is shorter than the property's vertices");
        gl_.GenVertexArrays(1,&vao_);
        gl_.BindVertexArray(vao_);
        gl_.GenBuffers(1,&mesh_buffer_);
        gl_.BindBuffer(GL_ARRAY_BUFFER,mesh_buffer_);
        gl_.BufferData(GL_ARRAY_BUFFER,GLsizeiptr(scene.vertices*6*sizeof(float)),mesh.data(),GL_STATIC_DRAW);
        for (GLuint slot : {0u,1u}) {
            gl_.EnableVertexAttribArray(slot);
            gl_.VertexAttribPointer(slot,3,GL_FLOAT,GL_FALSE,6*sizeof(float),reinterpret_cast<const void*>(slot*3*sizeof(float)));
        }
        // Bounds of the property, for the sun's shadow map.
        V3 low{1e30,1e30,1e30}, high{-1e30,-1e30,-1e30};
        const auto* vertices = reinterpret_cast<const float*>(mesh.data());
        std::vector<StudioPlacement> sorted = scene.placements;
        std::stable_sort(sorted.begin(),sorted.end(),[](const auto& a, const auto& b) { return a.first < b.first; });
        std::vector<Instance> instances;
        instances.reserve(sorted.size());
        for (const bool solid : {true,false}) for (const auto& p : sorted) {
            if (p.opaque != solid) continue;
            // The high-detail mesh where the placement has one (the old draw's default detail).
            const bool dense = p.detail_count != 0;
            const Draw command{dense ? p.detail_count : p.count,1,dense ? p.detail_first : p.first,GLuint(instances.size())};
            if (!solid) glass_.push_back({command,p});
            else if (!opaque_.empty() && opaque_.back().first == command.first) ++opaque_.back().instances;
            else opaque_.push_back(command);
            instances.push_back({p.transform,p.material,p.pose,p.phong_segment,p.light_surface});
            for (unsigned v = 0; v < p.count; ++v) {
                const float* at = vertices+(std::size_t(p.first)+v)*6;
                const auto world = point_of(p.transform,{at[0],at[1],at[2]});
                for (std::size_t i = 0; i < 3; ++i) { low[i] = std::min(low[i],world[i]); high[i] = std::max(high[i],world[i]); }
            }
        }
        if (low[0] > high[0]) { low = {-1,-1,-1}; high = {1,1,1}; }
        sun_ = orthographic_light(low,high,scene.sun_direction);
        gl_.GenBuffers(1,&instances_buffer_);
        gl_.BindBuffer(GL_ARRAY_BUFFER,instances_buffer_);
        gl_.BufferData(GL_ARRAY_BUFFER,GLsizeiptr(instances.size()*sizeof(Instance)),instances.data(),GL_STATIC_DRAW);
        instance_attributes();
        gl_.GenBuffers(1,&draws_);
        gl_.BindBuffer(GL_DRAW_INDIRECT_BUFFER,draws_);
        gl_.BufferData(GL_DRAW_INDIRECT_BUFFER,GLsizeiptr(opaque_.size()*sizeof(Draw)),opaque_.data(),GL_STATIC_DRAW);
        gl_.GenBuffers(1,&glass_draws_);
        gl_.GenBuffers(1,&pose_buffer_);
        upload_poses(scene.poses);
        texture(11,GL_TEXTURE_BUFFER);
        pose_texture_ = bound_;
        gl_.TexBuffer(GL_TEXTURE_BUFFER,GL_RGBA32F,pose_buffer_);

        gl_.UseProgram(phong_);
        integer(phong_,"uPoseRows",11);
        // The material tables: one float a texel, rows of 256 (turing_ssbo_*), and the thermal table (zero rows).
        constexpr int width = 256;
        for (const auto& [name,unit] : {std::pair{"pbr",0},{"phong",1},{"enamel",2},{"texstack",3},{"thermal_k",10}}) {
            const std::size_t count = unit == 10 ? 0 : scene.materials.at(name);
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
            integer(phong_,(std::string("turing_ssbo_")+name).c_str(),unit);
        }
        for (const auto& [name,unit,texel] : {std::tuple{"uEmitUv",4,std::array<std::uint8_t,4>{0,255,128,255}},
                {"uColorUv",5,{255,255,255,255}},{"uDepthUv",6,{128,255,255,255}},{"uRemitUv",7,{0,0,0,0}}}) {
            texture(unit,GL_TEXTURE_2D_ARRAY);
            const std::array layers{texel,texel};
            gl_.TexImage3D(GL_TEXTURE_2D_ARRAY,0,GLint(GL_RGBA8),1,1,2,0,GL_RGBA,GL_UNSIGNED_BYTE,layers.data());
            integer(phong_,name,unit);
        }
        texture(8,GL_TEXTURE_3D);
        const float zero = 0;
        gl_.TexImage3D(GL_TEXTURE_3D,0,GLint(GL_R32F),1,1,1,0,GL_RED,GL_FLOAT,&zero);
        integer(phong_,"uFieldVolume",8);
        texture(9,GL_TEXTURE_2D_ARRAY);
        shadow_texture_ = bound_;
        gl_.TexImage3D(GL_TEXTURE_2D_ARRAY,0,GLint(GL_DEPTH_COMPONENT24),fixed_shadow_size,fixed_shadow_size,1,0,GL_DEPTH_COMPONENT,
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
        integer(phong_,"uLivePointShadowMaps",18);
        integer(phong_,"uShadowEnabled",1);
        integer(phong_,"uShadowLightCount",1);
        gl_.UniformMatrix4fv(loc(phong_,"uShadowMatrices[0]"),1,GL_FALSE,sun_.data());
        gl_.Uniform2f(loc(phong_,"uShadowTexelSize"),1.f/fixed_shadow_size,1.f/fixed_shadow_size);
        scalar(phong_,"uShadowBias",.0015f);
        scalar(phong_,"uLightCalibration",1.f);
        scalar(phong_,"uAmbientFloorGain",0.f);
        scalar(phong_,"uThermalGain",.025f);
        scalar(phong_,"uThermalRefK",1000.f);
        scalar(phong_,"uThermalFloorK",720.f);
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
        if (const auto error = gl_.GetError(); error != GL_NO_ERROR)
            throw std::runtime_error("Studio OpenGL setup error "+std::to_string(error));
    }
    ~Studio() {
        gl_.DeleteBuffers(1,&mesh_buffer_);
        gl_.DeleteBuffers(1,&instances_buffer_);
        gl_.DeleteBuffers(1,&draws_);
        gl_.DeleteBuffers(1,&glass_draws_);
        gl_.DeleteBuffers(1,&pose_buffer_);
        gl_.DeleteVertexArrays(1,&vao_);
        gl_.DeleteFramebuffers(1,&fbo_);
        if (!textures_.empty()) gl_.DeleteTextures(GLsizei(textures_.size()),textures_.data());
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

    // The walker's poses (the library's poses input: 16 floats each); fewer than the scene's keeps the scene's own.
    void set_poses(const float* data, std::size_t count) {
        if (count < scene_.poses.size()) return;
        std::vector<std::array<float,16>> poses(count);
        std::memcpy(poses.data(),data,count*sizeof(poses[0]));
        if (poses != scene_.poses) {
            scene_.poses = std::move(poses);
            upload_poses(scene_.poses);
            dirty_ = true;
        }
    }

    // draw_frame: the sun's shadow (when the scene or the sun changed), the clear, the opaque draws and the glass over
    // them; into `target` (a colour texture the row made), multisampled when asked. The sky, the lens, the live point
    // shadows and the projector are not drawn (see the row's report).
    void draw(Target& target, int width, int height, const PhongRasterView& view, bool linear, int samples) {
        gl_.BindVertexArray(vao_);
        gl_.Enable(GL_DEPTH_TEST);
        gl_.DepthFunc(GL_LESS);
        gl_.DepthMask(GL_TRUE);
        if (dirty_ || !shadowed_) {
            shadow_pass();
            shadowed_ = true;
            dirty_ = false;
        }
        const auto color_target = target.fbo;
        gl_.BindFramebuffer(GL_FRAMEBUFFER,msaa_.target(color_target,width,height,linear ? 0 : samples,target.format));
        gl_.Viewport(0,0,width,height);
        gl_.ClearColor(.035f,.075f,.12f,1.f);
        gl_.Clear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);
        gl_.UseProgram(phong_);
        integer(phong_,"uLinearOutput",linear);
        scalar(phong_,"uExposure",float(std::max(view.exposure,1e-6)));
        scalar(phong_,"uPanelShadowRadius",1.f);
        const V3 eye{view.eye[0],view.eye[1],view.eye[2]}, forward{unit({view.direction[0],view.direction[1],view.direction[2]})};
        const auto mv = eye_view(eye,forward);
        gl_.UniformMatrix4fv(loc(phong_,"uMV"),1,GL_FALSE,mv.data());
        const auto mvp = multiply(camera_projection(double(width)/std::max(1,height),view.fov),mv);
        gl_.UniformMatrix4fv(loc(phong_,"uMVP"),1,GL_FALSE,mvp.data());
        upload_lights(mv);
        gl_.ActiveTexture(GL_TEXTURE0+11);
        gl_.BindTexture(GL_TEXTURE_BUFFER,pose_texture_);
        gl_.TexBuffer(GL_TEXTURE_BUFFER,GL_RGBA32F,pose_buffer_);
        // The opaque instances, then the glass behind them, far to near.
        gl_.BindBuffer(GL_DRAW_INDIRECT_BUFFER,draws_);
        integer(phong_,"uEnableEmissionDirect",1);
        if (!opaque_.empty()) gl_.MultiDrawArraysIndirect(GL_TRIANGLES,nullptr,GLsizei(opaque_.size()),0);
        integer(phong_,"uEnableEmissionDirect",0);
        std::vector<std::pair<double,Draw>> keyed;
        for (const auto& [command,p] : glass_) {
            const auto center = point_of(scene_.poses[std::size_t(p.pose)],point_of(p.transform,p.center));
            keyed.emplace_back((center[0]-eye[0])*forward[0]+(center[1]-eye[1])*forward[1]+(center[2]-eye[2])*forward[2],command);
        }
        std::stable_sort(keyed.begin(),keyed.end(),[](const auto& a, const auto& b) { return a.first > b.first; });
        std::vector<Draw> sorted;
        for (const auto& key : keyed) sorted.push_back(key.second);
        if (!sorted.empty()) {
            gl_.BindBuffer(GL_DRAW_INDIRECT_BUFFER,glass_draws_);
            gl_.BufferData(GL_DRAW_INDIRECT_BUFFER,GLsizeiptr(sorted.size()*sizeof(Draw)),sorted.data(),GL_STREAM_DRAW);
            gl_.Enable(GL_BLEND);
            gl_.BlendFunc(GL_ONE,GL_ONE_MINUS_SRC_ALPHA);
            gl_.DepthMask(0);
            gl_.MultiDrawArraysIndirect(GL_TRIANGLES,nullptr,GLsizei(sorted.size()),0);
            gl_.DepthMask(GL_TRUE);
            gl_.Disable(GL_BLEND);
        }
        msaa_.resolve(color_target,width,height);
        gl_.Finish();
        if (const auto error = gl_.GetError(); error != GL_NO_ERROR)
            throw std::runtime_error("Studio draw OpenGL error "+std::to_string(error));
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
            gl_.VertexAttribPointer(slot,3,GL_FLOAT,GL_FALSE,6*sizeof(float),reinterpret_cast<const void*>(slot*3*sizeof(float)));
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
    void upload_poses(const std::vector<std::array<float,16>>& poses) {
        gl_.BindBuffer(GL_TEXTURE_BUFFER,pose_buffer_);
        gl_.BufferData(GL_TEXTURE_BUFFER,GLsizeiptr(poses.size()*sizeof(poses[0])),poses.data(),GL_DYNAMIC_DRAW);
    }
    void shadow_pass() {
        gl_.BindVertexArray(vao_);
        gl_.BindBuffer(GL_DRAW_INDIRECT_BUFFER,draws_);
        gl_.BindFramebuffer(GL_FRAMEBUFFER,fbo_);
        gl_.FramebufferTextureLayer(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,shadow_texture_,0,0);
        gl_.Viewport(0,0,fixed_shadow_size,fixed_shadow_size);
        gl_.Clear(GL_DEPTH_BUFFER_BIT);
        gl_.UseProgram(shadow_);
        gl_.UniformMatrix4fv(loc(shadow_,"uMVP"),1,GL_FALSE,sun_.data());
        gl_.ActiveTexture(GL_TEXTURE0+11);
        gl_.BindTexture(GL_TEXTURE_BUFFER,pose_texture_);
        gl_.TexBuffer(GL_TEXTURE_BUFFER,GL_RGBA32F,pose_buffer_);
        gl_.Enable(GL_POLYGON_OFFSET_FILL);
        gl_.PolygonOffset(2.f,4.f);
        if (!opaque_.empty()) gl_.MultiDrawArraysIndirect(GL_TRIANGLES,nullptr,GLsizei(opaque_.size()),0);
        gl_.Disable(GL_POLYGON_OFFSET_FILL);
    }
    // upload_lights: the sun's direction in view space, then each source's position, colour, power, axis and cone.
    void upload_lights(const M4& view) {
        const auto& s = scene_.lights;
        upload_light_list(view,s.data(),std::min<std::size_t>(s.size(),studio_light_slots));
        const auto sun = direction_of(view,{-scene_.sun_direction[0],-scene_.sun_direction[1],-scene_.sun_direction[2]});
        gl_.Uniform3f(loc(phong_,"uStudioSunDirection"),float(sun[0]),float(sun[1]),float(sun[2]));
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
        }
        gl_.GenTextures(1,&slime_poses_);
        slime_ready_ = true;
    }

    Gl& gl_;
    StudioScene scene_;
    Multisampling msaa_;
    GLuint phong_{}, shadow_{}, vao_{}, mesh_buffer_{}, instances_buffer_{}, draws_{}, glass_draws_{}, pose_buffer_{}, fbo_{},
           shadow_texture_{}, bound_{}, pose_texture_{};
    std::vector<GLuint> textures_;
    std::vector<Draw> opaque_;
    std::vector<std::pair<Draw,StudioPlacement>> glass_;
    std::vector<LightFields> fields_;
    M4 sun_{};
    bool dirty_{true}, shadowed_{};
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
            studio_.reset();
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

    // The Studio program and scene from the shaders' folder and what the scene ports brought; replaces the last.
    void load_studio(const std::string& shaders, const PhongRasterScene& scene) {
        const auto read_text = [&](const char* name) {
            std::ifstream in(std::filesystem::path(shaders)/name,std::ios::binary);
            if (!in) throw std::runtime_error(std::string("Missing Studio shader ")+name+" in "+shaders);
            return std::string(std::istreambuf_iterator<char>(in),{});
        };
        const auto vertex = read_text("studio.vert.glsl"), fragment = read_text("studio.frag.glsl");
        auto parsed = parse_scene(scene.property);
        studio_.reset();
        studio_ = std::make_unique<Studio>(gl_,vertex,fragment,parsed,scene.mesh,scene.materials);
    }
    Studio* studio() { return studio_.get(); }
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
std::uint64_t make_frame(const std::vector<std::uint8_t>& pixels, int width, int height) {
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
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
        const float* p = &rgba[(std::size_t(y)*std::size_t(width)+std::size_t(x))*4];
        auto* out = &file[54+std::size_t(y)*pitch+std::size_t(x)*3];
        for (int c = 0; c < 3; ++c)
            out[2-c] = std::uint8_t(std::lround(255.*std::pow(std::clamp(double(p[c]),0.,1.),1./2.2)));
    }
    return file;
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

class PhongRasterRowImpl final : public ITool {
public:
    ~PhongRasterRowImpl() override { shutdown(); }
    const char* id_cstr() const noexcept override { return "phong_raster"; }
    const char* name_cstr() const noexcept override { return "Phong raster"; }
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        PhongRasterSettings next;
        if (!next.deserialize(in)) return false;
        if (next.geometry != s_.geometry || next.shaders != s_.shaders) { raster_.close(); scene_dirty_ = true; }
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
    // 0..3 video out (pixels), 4 still preview out, 5 inputs mirror in, 6 scene in, 7 mesh in, 8..12 the material tables in.
    int32_t row_port_count() const override { return 13; }
    ToolRowPort row_port(int32_t i) const override {
        static constexpr const char* names[]{"player video","studio video","map video","slime video"};
        const std::uint32_t frame = 8;   // one token: the frame tensor's handle
        if (i >= 0 && i < 4) return {ToolPortKind::Return,1.f,.1f+.15f*float(i),names[i],frame};
        if (i == 4) return {ToolPortKind::Return,1.f,.75f,"still preview",sizeof(std::uint64_t)+2*sizeof(double)};
        if (i == 5) return {ToolPortKind::Argument,0.f,.2f,"inputs mirror",8};
        if (i == 6) return {ToolPortKind::Argument,0.f,.4f,"scene",8};
        if (i == 7) return {ToolPortKind::Argument,0.f,.6f,"mesh",8};
        static constexpr const char* tables[]{"pbr","phong","enamel","texstack","inventory materials"};
        return {ToolPortKind::Argument,0.f,.5f+.1f*float(i-7),tables[std::clamp(i-8,0,4)],8};
    }

    void execute_stack(ToolStackContext& context) override {
        context.succeeded = false;
        if (!context.stack.raw) return;
        take_inputs(context);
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
    // ---- the row's own input ports: the mirror of the render job's inputs, then the scene.
    void take_inputs(ToolStackContext& context) {
        const auto* port = context.row_ports;
        if (!port || !port->consume) return;
        std::size_t bytes{};
        const auto& a = s_.phong.addresses;
        for (std::uint64_t handle{}; port->consume(port->host,5,&handle,sizeof(handle),&bytes);) {
            if (bytes != sizeof(handle)) continue;
            const auto packet = bytes_of(handle,true,std::size_t(1)<<28);
            constexpr std::size_t header = 12*sizeof(std::uint64_t);
            if (packet.size() < header) continue;
            std::array<std::uint64_t,12> request{};
            std::memcpy(request.data(),packet.data(),header);
            if (request[0] != 8 || request[1] != a.card) continue;
            inputs_[request[3]].assign(packet.begin()+std::ptrdiff_t(header),packet.end());
            if (request[3] == a.state+phong_state_poses) poses_dirty_ = true;
        }
        for (std::uint64_t handle{}; port->consume(port->host,6,&handle,sizeof(handle),&bytes);) {
            if (bytes != sizeof(handle)) continue;
            const auto text = bytes_of(handle,true,std::size_t(1)<<28);
            if (text.empty()) continue;
            scene_.property.assign(text.begin(),text.end());
            scene_dirty_ = true;
        }
        for (std::uint64_t handle{}; port->consume(port->host,7,&handle,sizeof(handle),&bytes);) {
            if (bytes != sizeof(handle)) continue;
            auto mesh = bytes_of(handle,true);
            if (mesh.empty()) continue;
            scene_.mesh = std::move(mesh);
            scene_dirty_ = true;
        }
        // The material tables, one port each (pbr, phong, enamel, texstack: float32 rows; inventory-materials: the catalogue).
        static constexpr const char* tables[]{"pbr","phong","enamel","texstack","inventory-materials"};
        for (int k = 0; k < 5; ++k)
            for (std::uint64_t handle{}; port->consume(port->host,8+k,&handle,sizeof(handle),&bytes);) {
                if (bytes != sizeof(handle)) continue;
                auto blob = bytes_of(handle,true);
                if (blob.empty()) continue;
                scene_.materials[tables[k]] = std::move(blob);
                scene_dirty_ = true;
            }
    }
    bool scene_complete() const {
        if (scene_.property.empty() || scene_.mesh.empty() || s_.shaders.empty()) return false;
        for (const char* name : {"pbr","phong","enamel","texstack"})
            if (!scene_.materials.count(name)) return false;
        return true;
    }
    std::string open() {
        std::string error;
        if (!raster_.ready() && !raster_.open(s_.geometry,error)) return error.empty() ? "no context" : error;
        if (!raster_.current()) return "The Phong raster context is not current";
        // The scene, once it is all in, or a new one: loaded onto the context; until then the last good state shows.
        if (scene_dirty_ && scene_complete()) {
            scene_dirty_ = false;
            raster_.load_studio(s_.shaders,scene_);
            poses_dirty_ = true;
        }
        if (poses_dirty_ && raster_.studio()) {
            const auto found = inputs_.find(s_.phong.addresses.state+phong_state_poses);
            if (found != inputs_.end() && found->second.size() >= 64 && found->second.size()%64 == 0)
                raster_.studio()->set_poses(reinterpret_cast<const float*>(found->second.data()),found->second.size()/64);
            poses_dirty_ = false;
        }
        return {};
    }
    const std::vector<std::uint8_t>* input(std::uint64_t address) const {
        const auto found = inputs_.find(address);
        return found == inputs_.end() ? nullptr : &found->second;
    }

    // ---- a work ticket: the draw the Phong board ordered, its inputs the ones its mirror carried.
    bool ticket(ToolStackContext& context, std::uint64_t handle, const NodusTensorDesc& desc) {
        std::array<std::uint64_t,4> t{};
        if (desc.dtype != NODUS_DTYPE_U64 || desc.rank != 1 || desc.shape[0] != 4 ||
            nodus_tensor_read(handle,0,t.data(),sizeof(t)) != sizeof(t)) return false;
        const auto started = std::chrono::steady_clock::now();
        std::uint64_t status = 0;
        try {
            if (t[0] != s_.phong.addresses.card) throw std::runtime_error("The Phong raster was ordered by another card");
            const auto fail = open();
            if (!fail.empty()) throw std::runtime_error(fail);
            const auto& a = s_.phong.addresses;
            if (t[1] == a.frame) frame(context);
            else if (t[1] == a.slime) slime(context);
            else if (t[1] == a.image) image(context);
            else throw std::runtime_error("The Phong raster row does not draw this order");
        } catch (const std::exception& e) {
            std::fprintf(stderr,"[phong_raster] %s\n",e.what());
            status = kTerminalWorkFailure;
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
    // One finished frame leaves as pixels: read back into a tensor and put on the feed's port. A port nobody takes (no
    // edge, or full) drops the frame; the next one is newer.
    void publish_frame(ToolStackContext& context, int feed, Target& target) {
        const auto pixels = raster_.read8(target);
        const auto tensor = make_frame(pixels,target.width,target.height);
        if (!tensor) throw std::runtime_error("Cannot make a video frame tensor");
        const auto* port = context.row_ports;
        if (!port || !port->can_publish || !port->publish || !port->can_publish(port->host,feed,1) ||
            !port->publish(port->host,feed,&tensor,sizeof(tensor)))
            nodus_tensor_destroy(tensor);
    }
    void frame(ToolStackContext& context) {
        const auto& a = s_.phong.addresses;
        std::array<double,4> request{};
        const auto* held = input(a.frame);
        if (!held || held->size() != sizeof(request)) throw std::runtime_error("Invalid Phong work context");
        std::memcpy(request.data(),held->data(),sizeof(request));
        const int width = int(s_.video_width), height = int(s_.video_height);
        auto* studio = raster_.studio();
        if (!studio) return;     // no scene in yet: the last good frame stays on the feeds
        // One draw for each camera feed whose view the board put in: the three view slots are feeds 0..2.
        for (int feed = 0; feed < 3; ++feed) {
            const auto* slot = input(a.view+std::uint64_t(feed));
            if (!slot || slot->size() < sizeof(double)*2) continue;
            const auto* words = reinterpret_cast<const double*>(slot->data());
            const auto count = std::size_t(words[0]);
            if (count == 0 || (count+1)*sizeof(double) > slot->size()) continue;
            const std::span<const double> packet(words+1,count);
            if (!phong_view_valid(packet)) continue;
            PhongRasterView view;
            std::copy_n(packet.begin()+phong_view_eye,3,view.eye);
            std::copy_n(packet.begin()+phong_view_direction,3,view.direction);
            view.fov = packet[phong_view_fov];
            view.exposure = std::pow(2.,request[3]);
            auto& target = raster_.prepare(raster_.feed_target(feed,sequence_+1),width,height,GL_RGBA8);
            studio->draw(target,width,height,view,false,int(s_.samples));
            ++sequence_;
            publish_frame(context,feed,target);
        }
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
            // The still sees from the first view the board put in (the player's), else from the room's default eye.
            if (const auto* slot = input(s_.phong.addresses.view); slot && slot->size() >= 2*sizeof(double)) {
                const auto* words = reinterpret_cast<const double*>(slot->data());
                const auto count = std::size_t(words[0]);
                if (count && (count+1)*sizeof(double) <= slot->size()) {
                    const std::span<const double> packet(words+1,count);
                    if (phong_view_valid(packet)) {
                        std::copy_n(packet.begin()+phong_view_eye,3,view.eye);
                        std::copy_n(packet.begin()+phong_view_direction,3,view.direction);
                        view.fov = packet[phong_view_fov];
                    }
                }
            }
            const auto draw = [&](int w, int h) -> const Target& {
                auto& target = raster_.prepare(raster_.still_target(),w,h,GL_RGBA32F);
                if (auto* studio = raster_.studio()) studio->draw(target,w,h,view,true,0);
                else raster_.draw_scene(target,w,h,GL_RGBA32F,view);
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
            const auto bytes = bmp_of(raster_.read(draw(width,height)),width,height);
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
    std::map<std::uint64_t,std::vector<std::uint8_t>> inputs_;
    bool scene_dirty_{}, poses_dirty_{};
    std::uint64_t sequence_{};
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
        if (auto* studio = raster.studio()) studio->draw(target,width,height,view,true,0);
        else raster.draw_scene(target,width,height,GL_RGBA32F,view);
        return raster.read(target);
    } catch (const std::exception& e) {
        if (error) *error = e.what();
        return {};
    }
}

ITool* make_phong_raster() { return new PhongRasterRowImpl; }
} // namespace studio::machines
