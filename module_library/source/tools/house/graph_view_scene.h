#pragma once
// The graph view's offscreen picture (graph_view.cpp): the curves drawn by the page's own shaders, with flat shapes and
// lettering under and over them, on an OpenGL context of its own, read back as the display's U8 [h, w, 4] tensor.
#include "graph_view_buds.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include "opengl_context_owner.h"
#include <GL/gl.h>
#if !defined(_WIN32)
#include "stb_easy_font.h"
#ifndef APIENTRY
#define APIENTRY
#endif
#endif

#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <stdexcept>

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
    X(void, BlitFramebuffer, (GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum)) \
    X(void, BindTexture, (GLenum, GLuint)) X(void, BlendFunc, (GLenum, GLenum)) X(void, Clear, (GLbitfield)) \
    X(void, ClearColor, (GLfloat, GLfloat, GLfloat, GLfloat)) X(void, DrawArrays, (GLenum, GLint, GLsizei)) \
    X(void, DrawElements, (GLenum, GLsizei, GLenum, const void*)) X(void, Enable, (GLenum)) X(void, GenTextures, (GLsizei, GLuint*)) \
    X(void, PixelStorei, (GLenum, GLint)) X(void, ReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*)) \
    X(void, TexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*)) \
    X(void, TexParameteri, (GLenum, GLenum, GLint)) X(void, Viewport, (GLint, GLint, GLsizei, GLsizei))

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
    // Leaves the context current.
    void open() {
        std::string why;
        if (!context_.open(false, why)) throw std::runtime_error("The graph view has no OpenGL context: " + why);
#define X(R, N, A) N = reinterpret_cast<R(APIENTRY*) A>(nodus::gpu::gl_context::procedure("gl" #N, nullptr)); if (!N) throw std::runtime_error("The graph view has no gl" #N);
        GV_GL(X)
#undef X
        static constexpr const char* curve_vertex =
#include "nodus_graph_edges_vs.inc"
            ;
        static constexpr const char* curve_fragment =
#include "nodus_graph_edges_fs.inc"
            ;
        curves_ = program(curve_vertex, curve_fragment, {"p", "t", "way", "look0", "look1", "beat", "flag", "lit"});
        static constexpr const char* glass_vertex =
#include "nodus_graph_node_glass_vs.inc"
            ;
        static constexpr const char* glass_fragment =
#include "nodus_graph_node_glass_fs.inc"
            ;
        glass_ = program(glass_vertex, glass_fragment, {"position", "local", "strength", "rainbow"});
        flat_ = program("attribute vec2 at,uv; attribute vec4 ink; uniform vec2 size; varying vec2 vUv; varying vec4 vInk;"
                        "void main(){ vUv=uv; vInk=ink; gl_Position=vec4(at.x/size.x*2.-1.,1.-at.y/size.y*2.,0.,1.); }",
                        "uniform sampler2D letters; varying vec2 vUv; varying vec4 vInk;"
                        "void main(){ float a=vInk.a*(vUv.x<0.?1.:texture2D(letters,vUv).a); gl_FragColor=vec4(vInk.rgb*a,a); }", {"at", "uv", "ink"});
        static constexpr const char* bud_vertex =
#include "nodus_graph_buds_vs.inc"
            ;
        static constexpr const char* bud_fragment =
#include "nodus_graph_buds_fs.inc"
            ;
        buds_ = program(bud_vertex, bud_fragment, {"p", "t", "way", "ink"});
        GenBuffers(7, buffers_); GenFramebuffers(2, frames_); GenRenderbuffers(2, stores_);
        letter();
    }
    bool current() { return context_.make_current(); }
    void leave() const { context_.release_current(); }

    // The curves, which change only when the graph does; what each vertex carries; and how lit it is.
    // The buds' strips (graph_view_buds.h); `stages` is how far each has grown, shrunk to a unit, and how lit it is.
    std::vector<std::array<float, 3>> stages;
    std::vector<float> rises;                      // how much further each unit's stem has grown since it stood
    std::vector<std::array<float, 4>> flows;       // where what crosses a handed-over bud's roots stands on it, out and back, and whether any goes
    void buds(const std::vector<Bud>& all) {
        std::vector<float> v;
        std::vector<std::uint32_t> index;
        runs_.clear();
        for (const auto& b : all) {
            const auto from = index.size();
            for (const auto& s : b.strips) {
                const int m = int(s.pts.size()) - 1;
                const auto base = std::uint32_t(v.size() / 12);
                for (int i = 0; i <= m; ++i) {
                    const V c = s.pts[std::size_t(i)], d = unit_of(s.pts[std::size_t(std::min(m, i + 1))] - s.pts[std::size_t(std::max(0, i - 1))]);
                    const float f = float(i) / float(m);
                    for (float side : {-1.f, 1.f}) v.insert(v.end(), {c[0], c[1], c[2], d[0], d[1], d[2], side, s.b0 + (s.b1 - s.b0) * f, s.ink[0], s.ink[1], s.ink[2], s.w0 + (s.w1 - s.w0) * f});
                    if (i < m) { const auto k = base + std::uint32_t(i) * 2; index.insert(index.end(), {k, k + 1, k + 2, k + 2, k + 1, k + 3}); }
                }
            }
            runs_.push_back({from, index.size() - from, b.mid, b.seat, b.base, b.pack});
        }
        fill(5, v, static_draw);
        BindBuffer(index_buffer, buffers_[6]);
        BufferData(index_buffer, std::ptrdiff_t(index.size() * 4), index.data(), static_draw);
    }
    // `bands`: for each path, 1 when a unit stands for a table at its end; 2, 3, 4 when it is asleep inside one (nodus_graph_edges_vs.inc).
    void shape(const Shape& s, const std::vector<char>& bands) {
        std::vector<float> v;
        std::vector<std::uint32_t> index;
        v.reserve(s.curves.size() * (steps + 1) * 18);
        index.reserve(s.curves.size() * steps * 6);
        for (std::size_t i = 0; i < s.curves.size(); ++i) {
            const auto& c = s.curves[i];
            float along = 0;
            for (int k = 0; k <= steps; ++k) {
                const V at = c[std::size_t(k)], d = c[std::size_t(std::min(steps, k + 1))] - c[std::size_t(std::max(0, k - 1))];
                const float l = length(d);
                if (k) { const V e = at - c[std::size_t(k - 1)]; along += std::sqrt(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]); }
                for (float side : {-1.f, 1.f}) v.insert(v.end(), {at[0], at[1], at[2], d[0] / l, d[1] / l, d[2] / l, side, along, i < bands.size() ? float(bands[i]) : 0.f});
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
    std::vector<float> glass_markers;
    void glass_ball(float x, float y, float radius, float opacity, bool rainbow) {
        static constexpr float corners[][2]{{-1,-1},{1,-1},{-1,1},{-1,1},{1,-1},{1,1}};
        for (const auto& uv : corners)
            glass_markers.insert(glass_markers.end(), {x + radius * uv[0], y + radius * uv[1], uv[0], uv[1], opacity, rainbow ? 1.f : 0.f});
    }
    static void quad(std::vector<Ink>& to, const std::array<float, 8>& p, Color c, std::array<float, 4> uv = {-1, -1, -1, -1}) {
        const Ink q[4]{{p[0], p[1], uv[0], uv[1], c}, {p[2], p[3], uv[2], uv[1], c}, {p[4], p[5], uv[2], uv[3], c}, {p[6], p[7], uv[0], uv[3], c}};
        to.insert(to.end(), {q[0], q[1], q[2], q[0], q[2], q[3]});
    }
    void box(float x, float y, float w, float h, Color c) { quad(front, {x, y, x + w, y, x + w, y + h, x, y + h}, c); }
    static void line(std::vector<Ink>& to, float ax, float ay, float bx, float by, float wide, Color c) {
        const float l = std::max(1e-3f, std::hypot(bx - ax, by - ay)), nx = -(by - ay) / l * wide / 2, ny = (bx - ax) / l * wide / 2;
        quad(to, {ax + nx, ay + ny, bx + nx, by + ny, bx - nx, by - ny, ax - nx, ay - ny}, c);
    }
    // A clear ball under the curves, more solid toward its rim (the page's coresOf).
    void ball(float x, float y, float r, Color c) {
        constexpr int n = 40;
        static constexpr float ring[][2]{{0, .2f}, {.55f, .26f}, {.82f, .5f}, {.95f, 1}, {1, 0}};
        const auto at = [&](int i, int k) {
            const float a = 6.2831853f * float(i) / n, d = ring[k][0], off = .12f * (1 - d);
            Color ink = c;
            ink[3] *= ring[k][1];
            return Ink{x + r * (d * std::cos(a) - off), y + r * (d * std::sin(a) - off * 1.15f), -1, -1, ink};
        };
        for (int k = 0; k + 1 < int(std::size(ring)); ++k) for (int i = 0; i < n; ++i) {
            const Ink a = at(i, k), b = at(i + 1, k), e = at(i + 1, k + 1), f = at(i, k + 1);
            back.insert(back.end(), {a, b, e, a, e, f});
        }
    }
    // Part of a ring, in turns from its top.
    void arc(float x, float y, float r, float wide, float from, float to, Color c) {
        const int n = std::max(1, int(std::ceil((to - from) * 72)));
        const auto at = [&](float turn, float rr) { const float a = 6.2831853f * (turn - .25f); return std::array<float, 2>{x + rr * std::cos(a), y + rr * std::sin(a)}; };
        if (to > from) for (int i = 0; i < n; ++i) {
            const float s = from + (to - from) * float(i) / float(n), e = from + (to - from) * float(i + 1) / float(n);
            const auto a = at(s, r - wide / 2), b = at(e, r - wide / 2), f = at(e, r + wide / 2), g = at(s, r + wide / 2);
            quad(back, {a[0], a[1], b[0], b[1], f[0], f[1], g[0], g[1]}, c);
        }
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
    std::uint64_t draw(int w, int h, const std::array<float, 9>& turn, float cx, float cy, float radius, float zoom, const std::array<float, 3>& tween, const std::array<float, 4>& rest, float phase) {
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
        Viewport(0, 0, w, h);
        ClearColor(11 / 255.f, 11 / 255.f, 16 / 255.f, 1.f);
        Clear(GL_COLOR_BUFFER_BIT);
        Enable(GL_BLEND);
        BlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        flat(back, w, h);
        if (count_) {
            UseProgram(curves_);
            UniformMatrix3fv(GetUniformLocation(curves_, "turn"), 1, 0, turn.data());
            Uniform4f(GetUniformLocation(curves_, "view"), cx, cy, radius, zoom);
            Uniform2f(GetUniformLocation(curves_, "size"), float(w), float(h));
            Uniform3f(GetUniformLocation(curves_, "tween"), tween[0], tween[1], tween[2]);
            Uniform4f(GetUniformLocation(curves_, "rest"), rest[0], rest[1], rest[2], rest[3]);
            Uniform2f(GetUniformLocation(curves_, "motion"), phase, 0);
            point(0, {{0, 3, 0}, {1, 3, 3}, {2, 3, 6}}, 9);
            point(1, {{3, 4, 0}, {4, 4, 4}, {5, 3, 8}, {6, 4, 11}}, flow_size);
            point(2, {{7, 1, 0}}, 1);
            BindBuffer(index_buffer, buffers_[3]);
            DrawElements(GL_TRIANGLES, count_, GL_UNSIGNED_INT, nullptr);
            for (GLuint i = 0; i < 8; ++i) DisableVertexAttribArray(i);
        }
        if (!runs_.empty() && stages.size() == runs_.size()) {
            UseProgram(buds_);
            UniformMatrix3fv(GetUniformLocation(buds_, "turn"), 1, 0, turn.data());
            Uniform4f(GetUniformLocation(buds_, "view"), cx, cy, radius, zoom);
            Uniform2f(GetUniformLocation(buds_, "size"), float(w), float(h));
            point(5, {{0, 3, 0}, {1, 3, 3}, {2, 2, 6}, {3, 4, 8}}, 12);
            BindBuffer(index_buffer, buffers_[6]);
            for (std::size_t i = 0; i < runs_.size(); ++i) {
                const auto& r = runs_[i];
                Uniform3f(GetUniformLocation(buds_, "stage"), stages[i][0], stages[i][1], stages[i][2]);
                { const std::array<float, 4> f = i < flows.size() ? flows[i] : std::array<float, 4>{}; Uniform4f(GetUniformLocation(buds_, "flow"), f[0], f[1], f[2], f[3]); }
                Uniform4f(GetUniformLocation(buds_, "base"), r.base[0], r.base[1], r.base[2], r.base[3]);
                Uniform2f(GetUniformLocation(buds_, "rise"), i < rises.size() ? rises[i] : 0.f, r.pack);
                Uniform3f(GetUniformLocation(buds_, "mid"), r.mid[0], r.mid[1], r.mid[2]);
                Uniform3f(GetUniformLocation(buds_, "seat"), r.seat[0], r.seat[1], r.seat[2]);
                DrawElements(GL_TRIANGLES, GLsizei(r.count), GL_UNSIGNED_INT, reinterpret_cast<const void*>(std::uintptr_t(r.from * 4)));
            }
            for (GLuint i = 0; i < 4; ++i) DisableVertexAttribArray(i);
        }
        if (!glass_markers.empty()) {
            UseProgram(glass_);
            Uniform2f(GetUniformLocation(glass_, "size"), float(w), float(h));
            Uniform2f(GetUniformLocation(glass_, "motion"), phase, 0);
            fill(4, glass_markers, dynamic_draw);
            point(4, {{0, 2, 0}, {1, 2, 2}, {2, 1, 4}, {3, 1, 5}}, 6);
            DrawArrays(GL_TRIANGLES, 0, GLsizei(glass_markers.size() / 6));
            for (GLuint i = 0; i < 4; ++i) DisableVertexAttribArray(i);
            glass_markers.clear();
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
        PixelStorei(GL_PACK_ALIGNMENT, 4);
        ReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels_.data());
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
    nodus::gpu::gl_context::Offscreen context_;   // its objects go with it
    GLuint curves_{}, flat_{}, buds_{}, glass_{}, letters_{}, buffers_[7]{}, frames_[2]{}, stores_[2]{};
    struct Run { std::size_t from, count; V mid, seat; std::array<float, 4> base; float pack; };
    std::vector<Run> runs_;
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
        BindTexture(GL_TEXTURE_2D, letters_);
        BindBuffer(array_buffer, buffers_[4]);
        BufferData(array_buffer, std::ptrdiff_t(ink.size() * sizeof(Ink)), ink.data(), dynamic_draw);
        point(4, {{0, 2, 0}, {1, 2, 2}, {2, 4, 4}}, 8);
        DrawArrays(GL_TRIANGLES, 0, GLsizei(ink.size()));
        for (GLuint i = 0; i < 4; ++i) DisableVertexAttribArray(i);
    }
    // The letters, 32 pixels a cell, 16 cells a row: how much each pixel is covered.
    void letter() {
        std::vector<std::uint8_t> rgba(512 * 256 * 4);
        draw_letters(rgba.data());
        GenTextures(1, &letters_);
        BindTexture(GL_TEXTURE_2D, letters_);
        TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 512, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    }
    // ===== PLATFORM REGION: letters. Fills each cell's coverage (the fourth byte of a pixel) and advance_. =====
#if defined(_WIN32)
    // The system's own font.
    void draw_letters(std::uint8_t* rgba) {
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
        for (std::size_t i = 0; i < 512 * 256; ++i) rgba[i * 4 + 3] = static_cast<const std::uint8_t*>(bits)[i * 4 + 1];
        SelectObject(dc, old_sheet); SelectObject(dc, old_font);
        DeleteObject(font); DeleteObject(sheet); DeleteDC(dc);
    }
#else
    // No system font to count on: the built-in one, whose strokes are whole pixels.
    void draw_letters(std::uint8_t* rgba) {
        struct Corner { float x, y, z; unsigned char ink[4]; } corners[256];
        for (int k = 0; k < 95; ++k) {
            char text[2]{char(32 + k), 0};
            advance_[k] = float(stb_easy_font_width(text));
            const int quads = stb_easy_font_print(0, 0, text, nullptr, corners, sizeof corners);
            for (int q = 0; q < quads; ++q) {
                const auto& a = corners[q * 4]; const auto& b = corners[q * 4 + 2];
                for (int y = int(a.y); y < int(b.y); ++y)
                    for (int x = int(a.x); x < int(b.x); ++x)
                        rgba[((k / 16 * 32 + y + 3) * 512 + k % 16 * 32 + inset + x) * 4 + 3] = 255;
            }
        }
    }
#endif
    // ===== END PLATFORM REGION =====
};
#undef GV_GL
}  // namespace studio::graph_view
