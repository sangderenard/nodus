#pragma once
// The graph view's offscreen picture (graph_view.cpp): the curves drawn by the page's own shaders, with flat shapes and
// lettering under and over them, on an OpenGL context of its own, read back as the display's U8 [h, w, 4] tensor.
#include "graph_view_model.h"
#include "common/tensors/abstraction/tensor_abi.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <GL/gl.h>

#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <stdexcept>
#pragma comment(lib, "opengl32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

namespace studio::graph_view {
using Color = std::array<float, 4>;

#define GV_GL(X) \
    X(GLuint, CreateShader, (GLenum)) X(void, ShaderSource, (GLuint, GLsizei, const char* const*, const GLint*)) \
    X(void, CompileShader, (GLuint)) X(void, GetShaderiv, (GLuint, GLenum, GLint*)) X(void, GetShaderInfoLog, (GLuint, GLsizei, GLsizei*, char*)) \
    X(GLuint, CreateProgram, ()) X(void, AttachShader, (GLuint, GLuint)) X(void, BindAttribLocation, (GLuint, GLuint, const char*)) \
    X(void, LinkProgram, (GLuint)) X(void, GetProgramiv, (GLuint, GLenum, GLint*)) X(void, UseProgram, (GLuint)) \
    X(GLint, GetUniformLocation, (GLuint, const char*)) X(void, UniformMatrix3fv, (GLint, GLsizei, GLboolean, const GLfloat*)) \
    X(void, Uniform4f, (GLint, GLfloat, GLfloat, GLfloat, GLfloat)) X(void, Uniform2f, (GLint, GLfloat, GLfloat)) \
    X(void, Uniform3f, (GLint, GLfloat, GLfloat, GLfloat)) X(void, GenBuffers, (GLsizei, GLuint*)) X(void, BindBuffer, (GLenum, GLuint)) \
    X(void, BufferData, (GLenum, std::ptrdiff_t, const void*, GLenum)) X(void, EnableVertexAttribArray, (GLuint)) \
    X(void, DisableVertexAttribArray, (GLuint)) X(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*)) \
    X(void, GenFramebuffers, (GLsizei, GLuint*)) X(void, BindFramebuffer, (GLenum, GLuint)) X(void, GenRenderbuffers, (GLsizei, GLuint*)) \
    X(void, BindRenderbuffer, (GLenum, GLuint)) X(void, RenderbufferStorageMultisample, (GLenum, GLsizei, GLenum, GLsizei, GLsizei)) \
    X(void, FramebufferRenderbuffer, (GLenum, GLenum, GLenum, GLuint)) X(GLenum, CheckFramebufferStatus, (GLenum)) \
    X(void, BlitFramebuffer, (GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum))

// What a path carries, as the shader has it: its look before and after the last change (colour, width), its beat, its flags.
constexpr int flow_size = 15;
using Flow = std::array<float, flow_size>;

class Scene {
    static constexpr GLenum array_buffer = 0x8892, index_buffer = 0x8893, static_draw = 0x88E4, dynamic_draw = 0x88E8,
                            framebuffer = 0x8D40, read_frame = 0x8CA8, draw_frame = 0x8CA9, renderbuffer = 0x8D41, colour_0 = 0x8CE0;
public:
    Scene() = default;
    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;
    ~Scene() {
        if (context_) { wglMakeCurrent(nullptr, nullptr); wglDeleteContext(context_); }   // its objects go with it
        if (window_ && dc_) ReleaseDC(window_, dc_);
        if (window_) DestroyWindow(window_);
    }
    // Leaves the context current.
    void open() {
        WNDCLASSW cls{};
        cls.style = CS_OWNDC; cls.lpfnWndProc = DefWindowProcW; cls.hInstance = GetModuleHandleW(nullptr); cls.lpszClassName = L"nodus_graph_view";
        RegisterClassW(&cls);
        window_ = CreateWindowExW(0, cls.lpszClassName, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, cls.hInstance, nullptr);
        dc_ = window_ ? GetDC(window_) : nullptr;
        PIXELFORMATDESCRIPTOR pixel{};
        pixel.nSize = sizeof(pixel); pixel.nVersion = 1; pixel.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL; pixel.cColorBits = 32;
        const int format = dc_ ? ChoosePixelFormat(dc_, &pixel) : 0;
        if (!format || !SetPixelFormat(dc_, format, &pixel) || !(context_ = wglCreateContext(dc_)) || !wglMakeCurrent(dc_, context_))
            throw std::runtime_error("The graph view has no OpenGL context");
#define X(R, N, A) N = reinterpret_cast<R(APIENTRY*) A>(wglGetProcAddress("gl" #N)); if (!N) throw std::runtime_error("The graph view has no gl" #N);
        GV_GL(X)
#undef X
        static constexpr const char* curve_vertex =
#include "nodus_graph_edges_vs.inc"
            ;
        static constexpr const char* curve_fragment =
#include "nodus_graph_edges_fs.inc"
            ;
        curves_ = program(curve_vertex, curve_fragment, {"p", "t", "way", "look0", "look1", "beat", "flag", "lit"});
        flat_ = program("attribute vec2 at,uv; attribute vec4 ink; uniform vec2 size; varying vec2 vUv; varying vec4 vInk;"
                        "void main(){ vUv=uv; vInk=ink; gl_Position=vec4(at.x/size.x*2.-1.,1.-at.y/size.y*2.,0.,1.); }",
                        "uniform sampler2D letters; varying vec2 vUv; varying vec4 vInk;"
                        "void main(){ float a=vInk.a*(vUv.x<0.?1.:texture2D(letters,vUv).a); gl_FragColor=vec4(vInk.rgb*a,a); }", {"at", "uv", "ink"});
        GenBuffers(5, buffers_); GenFramebuffers(2, frames_); GenRenderbuffers(2, stores_);
        letter();
    }
    bool current() const { return wglMakeCurrent(dc_, context_) != 0; }
    void leave() const { wglMakeCurrent(nullptr, nullptr); }

    // The curves, which change only when the graph does; what each vertex carries; and how lit it is.
    void shape(const Shape& s) {
        std::vector<float> v;
        std::vector<std::uint32_t> index;
        v.reserve(s.curves.size() * (steps + 1) * 16);
        index.reserve(s.curves.size() * steps * 6);
        for (std::size_t i = 0; i < s.curves.size(); ++i) {
            const auto& c = s.curves[i];
            float along = 0;
            for (int k = 0; k <= steps; ++k) {
                const V at = c[std::size_t(k)], d = c[std::size_t(std::min(steps, k + 1))] - c[std::size_t(std::max(0, k - 1))];
                const float l = length(d);
                if (k) { const V e = at - c[std::size_t(k - 1)]; along += std::sqrt(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]); }
                for (float side : {-1.f, 1.f}) v.insert(v.end(), {at[0], at[1], at[2], d[0] / l, d[1] / l, d[2] / l, side, along});
                if (k < steps) {
                    const auto b = std::uint32_t((i * (steps + 1) + std::size_t(k)) * 2);
                    index.insert(index.end(), {b, b + 1, b + 2, b + 2, b + 1, b + 3});
                }
            }
        }
        fill(0, v, static_draw);
        BindBuffer(index_buffer, buffers_[3]);
        BufferData(index_buffer, std::ptrdiff_t(index.size() * 4), index.data(), static_draw);
        count_ = GLsizei(index.size());
    }
    void carried(const std::vector<float>& v) { fill(1, v, dynamic_draw); }
    void lit(const std::vector<float>& v) { fill(2, v, dynamic_draw); }

    // ---- flat things, in pixels: `back` under the curves, `front` over them ------------------------------------------
    struct Ink { float x, y, u, v; Color c; };
    std::vector<Ink> back, front;
    static void quad(std::vector<Ink>& to, const std::array<float, 8>& p, Color c, std::array<float, 4> uv = {-1, -1, -1, -1}) {
        const Ink q[4]{{p[0], p[1], uv[0], uv[1], c}, {p[2], p[3], uv[2], uv[1], c}, {p[4], p[5], uv[2], uv[3], c}, {p[6], p[7], uv[0], uv[3], c}};
        to.insert(to.end(), {q[0], q[1], q[2], q[0], q[2], q[3]});
    }
    void box(float x, float y, float w, float h, Color c) { quad(front, {x, y, x + w, y, x + w, y + h, x, y + h}, c); }
    static void line(std::vector<Ink>& to, float ax, float ay, float bx, float by, float wide, Color c) {
        const float l = std::max(1e-3f, std::hypot(bx - ax, by - ay)), nx = -(by - ay) / l * wide / 2, ny = (bx - ax) / l * wide / 2;
        quad(to, {ax + nx, ay + ny, bx + nx, by + ny, bx - nx, by - ny, ax - nx, ay - ny}, c);
    }
    void disc(float x, float y, float r, Color c) {
        constexpr int n = 12;
        for (int i = 0; i < n; ++i) {
            const float a = 6.2831853f * float(i) / n, b = 6.2831853f * float(i + 1) / n;
            front.push_back({x, y, -1, -1, c});
            front.push_back({x + r * std::cos(a), y + r * std::sin(a), -1, -1, c});
            front.push_back({x + r * std::cos(b), y + r * std::sin(b), -1, -1, c});
        }
    }
    static constexpr int inset = 6;   // room in a cell for what a letter hangs over its left edge
    static int cell(unsigned char c) { return c >= 32 && c < 127 ? c - 32 : 0; }
    float width(const std::string& t) const { float w = 0; for (unsigned char c : t) w += advance_[cell(c)]; return w; }
    void text(float x, float y, const std::string& t, Color c) {   // from its top left
        x = std::floor(x); y = std::floor(y);
        for (unsigned char ch : t) {
            const int k = cell(ch);
            const float u = float(k % 16) / 16, v = float(k / 16) / 8;
            if (const float l = x - inset; k) quad(front, {l, y, l + 32, y, l + 32, y + 32, l, y + 32}, c, {u, v, u + 1.f / 16, v + 1.f / 8});
            x += advance_[k];
        }
    }
    std::string fit(std::string t, float w) const {
        if (width(t) <= w) return t;
        while (!t.empty() && width(t + "...") > w) t.pop_back();
        return t + "...";
    }

    // The whole picture, as the display's tensor; 0 when it could not be made. Takes what was put in `back` and `front`.
    std::uint64_t draw(int w, int h, const std::array<float, 9>& turn, float cx, float cy, float radius, float zoom, const std::array<float, 3>& tween) {
        if (w != wide_ || h != high_) {
            for (int i = 0; i < 2; ++i) {
                BindRenderbuffer(renderbuffer, stores_[i]);
                RenderbufferStorageMultisample(renderbuffer, i ? 0 : 4, GL_RGBA8, w, h);
                BindFramebuffer(framebuffer, frames_[i]);
                FramebufferRenderbuffer(framebuffer, colour_0, renderbuffer, stores_[i]);
                if (CheckFramebufferStatus(framebuffer) != 0x8CD5) throw std::runtime_error("The graph view has no frame of this size");
            }
            wide_ = w; high_ = h;
        }
        BindFramebuffer(framebuffer, frames_[0]);
        glViewport(0, 0, w, h);
        glClearColor(11 / 255.f, 11 / 255.f, 16 / 255.f, 1.f);
        glClear(GL_COLOR_BUFFER_BIT);
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        flat(back, w, h);
        if (count_) {
            UseProgram(curves_);
            UniformMatrix3fv(GetUniformLocation(curves_, "turn"), 1, 0, turn.data());
            Uniform4f(GetUniformLocation(curves_, "view"), cx, cy, radius, zoom);
            Uniform2f(GetUniformLocation(curves_, "size"), float(w), float(h));
            Uniform3f(GetUniformLocation(curves_, "tween"), tween[0], tween[1], tween[2]);
            point(0, {{0, 3, 0}, {1, 3, 3}, {2, 2, 6}}, 8);
            point(1, {{3, 4, 0}, {4, 4, 4}, {5, 3, 8}, {6, 4, 11}}, flow_size);
            point(2, {{7, 1, 0}}, 1);
            BindBuffer(index_buffer, buffers_[3]);
            glDrawElements(GL_TRIANGLES, count_, GL_UNSIGNED_INT, nullptr);
            for (GLuint i = 0; i < 8; ++i) DisableVertexAttribArray(i);
        }
        flat(front, w, h);
        back.clear(); front.clear();
        BindFramebuffer(read_frame, frames_[0]);
        BindFramebuffer(draw_frame, frames_[1]);
        BlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        BindFramebuffer(read_frame, frames_[1]);
        // OpenGL's first row is the lowest; the display's is the top one.
        const std::size_t row = std::size_t(w) * 4, size = row * std::size_t(h);
        pixels_.resize(size * 2);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels_.data());
        auto* upright = pixels_.data() + size;
        for (std::size_t y = 0; y < std::size_t(h); ++y) std::memcpy(upright + row * y, pixels_.data() + row * (std::size_t(h) - 1 - y), row);
        const std::uint64_t dims[3]{std::uint64_t(h), std::uint64_t(w), 4};
        const auto made = nodus_tensor_create(NODUS_DTYPE_U8, 3, dims);
        if (made && nodus_tensor_write(made, 0, upright, size) != std::int64_t(size)) { nodus_tensor_destroy(made); return 0; }
        return made;
    }

private:
#define X(R, N, A) R(APIENTRY* N) A = nullptr;
    GV_GL(X)
#undef X
    HWND window_{};
    HDC dc_{};
    HGLRC context_{};
    GLuint curves_{}, flat_{}, letters_{}, buffers_[5]{}, frames_[2]{}, stores_[2]{};
    GLsizei count_{};
    int wide_{}, high_{};
    float advance_[95]{};
    std::vector<std::uint8_t> pixels_;

    GLuint program(const char* vertex, const char* fragment, std::initializer_list<const char*> names) {
        const auto made = CreateProgram();
        const std::pair<GLenum, const char*> stages[]{{0x8B31, vertex}, {0x8B30, fragment}};
        for (const auto& [kind, body] : stages) {
            const auto s = CreateShader(kind);
            const char* parts[2]{"#version 120\n", body};
            ShaderSource(s, 2, parts, nullptr);
            CompileShader(s);
            GLint good = 0;
            GetShaderiv(s, 0x8B81, &good);
            if (!good) {
                char log[1024]{};
                GetShaderInfoLog(s, sizeof log, nullptr, log);
                throw std::runtime_error(std::string("The graph view's shader: ") + log);
            }
            AttachShader(made, s);
        }
        GLuint at = 0;
        for (const char* n : names) BindAttribLocation(made, at++, n);
        LinkProgram(made);
        GLint good = 0;
        GetProgramiv(made, 0x8B82, &good);
        if (!good) throw std::runtime_error("The graph view's shaders do not link");
        return made;
    }
    void fill(int b, const std::vector<float>& v, GLenum use) {
        BindBuffer(array_buffer, buffers_[b]);
        BufferData(array_buffer, std::ptrdiff_t(v.size() * 4), v.data(), use);
    }
    struct Part { GLuint slot; GLint n; int offset; };
    void point(int b, std::initializer_list<Part> parts, int stride) {
        BindBuffer(array_buffer, buffers_[b]);
        for (const auto& p : parts) {
            EnableVertexAttribArray(p.slot);
            VertexAttribPointer(p.slot, p.n, GL_FLOAT, 0, stride * 4, reinterpret_cast<const void*>(std::uintptr_t(p.offset * 4)));
        }
    }
    void flat(const std::vector<Ink>& ink, int w, int h) {
        if (ink.empty()) return;
        UseProgram(flat_);
        Uniform2f(GetUniformLocation(flat_, "size"), float(w), float(h));
        glBindTexture(GL_TEXTURE_2D, letters_);
        BindBuffer(array_buffer, buffers_[4]);
        BufferData(array_buffer, std::ptrdiff_t(ink.size() * sizeof(Ink)), ink.data(), dynamic_draw);
        point(4, {{0, 2, 0}, {1, 2, 2}, {2, 4, 4}}, 8);
        glDrawArrays(GL_TRIANGLES, 0, GLsizei(ink.size()));
        for (GLuint i = 0; i < 3; ++i) DisableVertexAttribArray(i);
    }
    // The letters from the system's own font, 32 pixels a cell, 16 cells a row.
    void letter() {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = 512; info.bmiHeader.biHeight = -256;
        info.bmiHeader.biPlanes = 1; info.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        const HDC dc = CreateCompatibleDC(nullptr);
        const HBITMAP sheet = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        const HFONT font = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
        if (!dc || !sheet || !font) throw std::runtime_error("The graph view has no letters");
        const auto old_sheet = SelectObject(dc, sheet), old_font = SelectObject(dc, font);
        SetTextColor(dc, RGB(255, 255, 255));
        SetBkMode(dc, TRANSPARENT);
        for (int k = 0; k < 95; ++k) {
            const wchar_t c = wchar_t(32 + k);
            SIZE size{};
            GetTextExtentPoint32W(dc, &c, 1, &size);
            advance_[k] = float(size.cx);
            TextOutW(dc, k % 16 * 32 + inset, k / 16 * 32, &c, 1);
        }
        GdiFlush();
        std::vector<std::uint8_t> rgba(512 * 256 * 4);
        for (std::size_t i = 0; i < 512 * 256; ++i) rgba[i * 4 + 3] = static_cast<const std::uint8_t*>(bits)[i * 4 + 1];
        glGenTextures(1, &letters_);
        glBindTexture(GL_TEXTURE_2D, letters_);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 512, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
        SelectObject(dc, old_sheet); SelectObject(dc, old_font);
        DeleteObject(font); DeleteObject(sheet); DeleteDC(dc);
    }
};
#undef GV_GL
}  // namespace studio::graph_view
