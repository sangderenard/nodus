// creature_boxes: the newest tries, each in a treadmill box of its own (house/creature_boxes.h). Drawn with OpenGL, off any screen.
#include "house/creature_boxes.h"
#include "opengl_context_owner.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <deque>
#include <memory>
#include <random>

namespace studio::machines {
namespace {
using Enum = unsigned; using Name = unsigned; using Size = int; using Bytes = std::ptrdiff_t;
#define CREATURE_GL(X) \
    X(Name, CreateShader, (Enum)) X(void, ShaderSource, (Name, Size, const char* const*, const int*)) X(void, CompileShader, (Name)) X(void, GetShaderiv, (Name, Enum, int*)) \
    X(void, GetShaderInfoLog, (Name, Size, Size*, char*)) X(Name, CreateProgram, ()) X(void, AttachShader, (Name, Name)) X(void, BindAttribLocation, (Name, Name, const char*)) X(void, LinkProgram, (Name)) \
    X(void, GetProgramiv, (Name, Enum, int*)) X(void, UseProgram, (Name)) X(int, GetUniformLocation, (Name, const char*)) X(void, Uniform1f, (int, float)) X(void, Uniform3f, (int, float, float, float)) \
    X(void, Uniform4fv, (int, Size, const float*)) X(void, UniformMatrix4fv, (int, Size, unsigned char, const float*)) X(void, GenVertexArrays, (Size, Name*)) X(void, BindVertexArray, (Name)) \
    X(void, GenBuffers, (Size, Name*)) X(void, BindBuffer, (Enum, Name)) X(void, BufferData, (Enum, Bytes, const void*, Enum)) X(void, EnableVertexAttribArray, (Name)) X(void, DisableVertexAttribArray, (Name)) \
    X(void, VertexAttribPointer, (Name, int, Enum, unsigned char, Size, const void*)) X(void, VertexAttrib3f, (Name, float, float, float)) X(void, GenRenderbuffers, (Size, Name*)) X(void, BindRenderbuffer, (Enum, Name)) \
    X(void, RenderbufferStorageMultisample, (Enum, Size, Enum, Size, Size)) X(void, GenFramebuffers, (Size, Name*)) X(void, BindFramebuffer, (Enum, Name)) X(void, FramebufferRenderbuffer, (Enum, Enum, Enum, Name)) \
    X(Enum, CheckFramebufferStatus, (Enum)) X(void, BlitFramebuffer, (int, int, int, int, int, int, int, int, unsigned, Enum)) X(void, Viewport, (int, int, Size, Size)) X(void, ClearColor, (float, float, float, float)) \
    X(void, Clear, (unsigned)) X(void, Enable, (Enum)) X(void, DrawElements, (Enum, Size, Enum, const void*)) X(void, DrawArrays, (Enum, int, Size)) X(void, PixelStorei, (Enum, int)) \
    X(void, ReadPixels, (int, int, Size, Size, Enum, Enum, void*))
struct Gl {
#define X(R, N, A) R (*N) A = nullptr;
    CREATURE_GL(X)
#undef X
    bool load() {
        bool all = true;
#define X(R, N, A) N = reinterpret_cast<R (*) A>(nodus::gpu::gl_context::procedure("gl" #N, nullptr)); all = all && N;
        CREATURE_GL(X)
#undef X
        return all;
    }
};
enum : Enum { gl_vertex = 0x8B31, gl_fragment = 0x8B30, gl_compiled = 0x8B81, gl_linked = 0x8B82, gl_points = 0x8892, gl_corners = 0x8893, gl_static = 0x88E4, gl_stream = 0x88E0, gl_float = 0x1406, gl_uint = 0x1405,
    gl_byte = 0x1401, gl_rgba = 0x1908, gl_rgba8 = 0x8058, gl_depth24 = 0x81A6, gl_store = 0x8D41, gl_frame = 0x8D40, gl_read = 0x8CA8, gl_draw = 0x8CA9, gl_color_at = 0x8CE0, gl_depth_at = 0x8D00, gl_complete = 0x8CD5,
    gl_depth_test = 0x0B71, gl_multisample = 0x809D, gl_nearest = 0x2600, gl_pack = 0x0D05, gl_lines = 1, gl_triangles = 4, gl_strip = 5 };

// engine_toy/creature/window.py's own body shaders.
constexpr const char* body_vertex = R"(#version 330
in vec3 at; in vec3 normal; in vec3 ink; in vec4 bones; in vec4 shares;
uniform vec4 rig[120]; uniform mat4 view; uniform vec3 stand; uniform float flat_;
out vec3 n_; out vec3 w_; out vec3 ink_;
void main() {
    vec3 p = vec3(0.), n = vec3(0.);
    for (int k = 0; k < 4; k++) {
        int i = 3*int(bones[k]+.5); vec4 x = rig[i], y = rig[i+1], z = rig[i+2];
        p += shares[k]*vec3(dot(x, vec4(at, 1.)), dot(y, vec4(at, 1.)), dot(z, vec4(at, 1.)));
        n += shares[k]*vec3(dot(x.xyz, normal), dot(y.xyz, normal), dot(z.xyz, normal));
    }
    if (flat_ > 0.) { p.x += .35*p.y; p.z -= .22*p.y; p.y = .002; }
    p += stand; n_ = n; w_ = p; ink_ = ink; gl_Position = view*vec4(p, 1.);
})";
constexpr const char* body_fragment = R"(#version 330
in vec3 n_; in vec3 w_; in vec3 ink_; uniform vec3 eye; uniform float flat_; out vec4 colour;
void main() {
    if (flat_ > 0.) { colour = vec4(.05, .10, .10, 1.); return; }
    vec3 n = normalize(n_), v = normalize(eye-w_);
    float l = max(dot(n, normalize(vec3(-.35, .85, .45))), 0.), b = .5+.5*n.y, r = pow(1.-max(dot(n, v), 0.), 3.);
    colour = vec4(ink_*(vec3(.30, .36, .38)*b+.14+vec3(.80, .74, .64)*l)+r*vec3(.30, .42, .40)*b, 1.);
})";
constexpr const char* ground_vertex = "#version 330\nin vec3 at; uniform mat4 view; void main() { gl_Position = view*vec4(at, 1.); }";
constexpr const char* ground_fragment = "#version 330\nuniform vec3 ink; out vec4 colour; void main() { colour = vec4(ink, 1.); }";

// A try as it came, a frame after another.
struct Clip { std::size_t who{}; double goal{}, turn{}, loss{}, mark{}, identity{}, seconds{}; bool ran{}; std::size_t frames{}; std::vector<float> film; int seen{}; };
struct Box { std::shared_ptr<Clip> clip; double at{}, eye{}; };

class CreatureBoxes final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "creature_boxes"; }
    const char* name_cstr() const noexcept override { return "Creature treadmill boxes"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override { context_.close(); ready_ = false; }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        CreatureScreenSettings next;
        if (!next.deserialize(in)) return false;
        try { all_ = CreatureBodies::read(next.bodies, true); }
        catch (const std::exception& e) { std::fprintf(stderr, "[creature boxes] %s\n", e.what()); return false; }
        s_ = std::move(next);
        boxes_.assign(std::size_t(s_.panes()), {});
        latest_.clear();
        context_.close();
        ready_ = failed_ = false;
        return true;
    }
    int32_t row_port_count() const override { return 5; }
    ToolRowPort row_port(int32_t pin) const override {
        constexpr const char* names[] = {"film", "told", "boxes", "panes", "turned"};
        if (pin < 0 || pin > 4) return {};
        if (pin == 4) return {ToolPortKind::Argument, 0.f, .9f, names[4], sizeof(std::uint64_t)};
        return {pin < 2 ? ToolPortKind::Argument : ToolPortKind::Return, pin < 2 ? 0.f : 1.f, pin % 2 ? .66f : .33f, names[pin], sizeof(std::uint64_t)};
    }
    void execute_stack(ToolStackContext& ctx) override {
        if (!ctx.row_ports || !s_.valid()) { ctx.succeeded = false; return; }
        const auto& ports = *ctx.row_ports;
        take(ports);
        owed_ += std::clamp(ctx.dt, 0., .1);
        if (failed_ || owed_ < 1. / s_.rate || !ports.can_publish(ports.host, 2, 1) || !ports.can_publish(ports.host, 3, 1)) return;
        play(owed_);
        owed_ = 0.;
        const nodus::gpu::gl_context::Current before;
        std::string error;
        try {
            if (!(ready_ ? context_.make_current() : context_.open(true, error))) throw std::runtime_error(error.empty() ? "the OpenGL context cannot be made current" : error);
            if (!ready_) make();
            draw(ports);
        } catch (const std::exception& e) { std::fprintf(stderr, "[creature boxes] %s\n", e.what()); failed_ = true; }
        context_.release_current();
        before.restore();
    }

private:
    double seat_{-1.};
    // A film and what is told of it come in pairs, each on its own cable.
    void take(const ToolRowPortAccess& ports) {
        // Another network card is turned to: what the last one's animals did is taken out of the boxes.
        while (const auto t = creature_next(ports, 4)) if (const auto v = creature_numbers(t, 49); !v.empty() && v[0] != seat_) {
            if (seat_ >= 0.) { latest_.clear(); films_.clear(); lines_.clear(); for (auto& box : boxes_) box = {}; }
            seat_ = v[0];
        }
        while (films_.size() < 4) { const auto t = creature_next(ports, 0); if (!t) break; films_.push_back(creature_numbers(t, s_.frames * s_.wide)); }
        while (lines_.size() < 4) { const auto t = creature_next(ports, 1); if (!t) break; lines_.push_back(creature_numbers(t, s_.told)); }
        for (; !films_.empty() && !lines_.empty(); films_.pop_front(), lines_.pop_front()) {
            const auto& film = films_.front(); const auto& line = lines_.front();
            if (film.empty() || line.empty()) continue;
            const double* told = line.data() + creature_told::first;             // the order creature_trainer.h's creature_try names
            auto c = std::make_shared<Clip>();
            if (!(line[creature_told::who] >= 0. && line[creature_told::who] < double(all_.bodies.size()))) continue;
            c->who = std::size_t(line[creature_told::who]); c->goal = line[creature_told::goal]; c->turn = line[creature_told::turn];
            c->ran = told[1] > .5; c->loss = told[2]; c->mark = told[3]; c->seconds = told[12]; c->identity = told[13];
            c->frames = std::size_t(std::clamp(told[14], 0., double(s_.frames)));
            if (c->frames < 2 || !(c->seconds > 0.)) continue;                   // it flew apart, and left no film
            c->film.assign(film.begin(), film.begin() + std::ptrdiff_t(c->frames * s_.wide));
            latest_.push_back(std::move(c));
            if (latest_.size() > 2 * boxes_.size() + 12) latest_.pop_front();
        }
    }
    // A box shows its try to the end and then another: the one least shown, and not an animal that is up already unless nothing else is left.
    void play(double dt) {
        for (auto& box : boxes_) {
            if (box.clip) box.at += dt / std::max(1., .5 / std::sqrt(all_.bodies[box.clip->who].tall));      // a small body is quick: it is shown slowed
            if (box.clip && box.at <= box.clip->seconds + .6) continue;
            std::vector<std::shared_ptr<Clip>> least;
            for (int strict = 1; strict >= 0 && least.empty(); --strict)
                for (const auto& c : latest_) {
                    if (std::ranges::any_of(boxes_, [&](const Box& o) { return &o != &box && o.clip && (o.clip == c || (strict && o.clip->who == c->who)); })) continue;
                    if (!least.empty() && c->seen < least[0]->seen) least.clear();
                    if (least.empty() || c->seen == least[0]->seen) least.push_back(c);
                }
            box.at = 0.;
            if (least.empty()) continue;
            box.clip = least[dice_() % least.size()];
            ++box.clip->seen;
            box.eye = box.clip->film[creature_film::along];
        }
    }
    Name shader(Enum kind, const char* text) {
        const auto s = gl_.CreateShader(kind);
        gl_.ShaderSource(s, 1, &text, nullptr);
        gl_.CompileShader(s);
        int ok{};
        gl_.GetShaderiv(s, gl_compiled, &ok);
        if (!ok) { char why[1024]{}; gl_.GetShaderInfoLog(s, sizeof(why), nullptr, why); throw std::runtime_error(why); }
        return s;
    }
    Name program(const char* vertex, const char* fragment, std::initializer_list<const char*> takes) {
        const auto p = gl_.CreateProgram();
        gl_.AttachShader(p, shader(gl_vertex, vertex));
        gl_.AttachShader(p, shader(gl_fragment, fragment));
        Name at = 0;
        for (const auto* name : takes) gl_.BindAttribLocation(p, at++, name);
        gl_.LinkProgram(p);
        int ok{};
        gl_.GetProgramiv(p, gl_linked, &ok);
        if (!ok) throw std::runtime_error("a shader program does not link");
        return p;
    }
    void make() {
        if (!gl_.load()) throw std::runtime_error("this OpenGL lacks a call the boxes need");
        body_ = program(body_vertex, body_fragment, {"at", "normal", "ink", "bones", "shares"});
        ground_ = program(ground_vertex, ground_fragment, {"at"});
        meshes_.assign(all_.bodies.size(), {});
        constexpr int parts[] = {3, 3, 3, 4, 4};
        for (std::size_t i = 0; i < meshes_.size(); ++i) {
            const auto& b = all_.bodies[i]; auto& m = meshes_[i];
            gl_.GenVertexArrays(1, &m.array);
            gl_.BindVertexArray(m.array);
            Name buffers[2]{};
            gl_.GenBuffers(2, buffers);
            gl_.BindBuffer(gl_points, buffers[0]);
            gl_.BufferData(gl_points, Bytes(b.points.size() * 4), b.points.data(), gl_static);
            gl_.BindBuffer(gl_corners, buffers[1]);
            gl_.BufferData(gl_corners, Bytes(b.corners.size() * 4), b.corners.data(), gl_static);
            std::size_t off = 0;
            for (Name k = 0; k < 5; ++k) { gl_.EnableVertexAttribArray(k); gl_.VertexAttribPointer(k, parts[k], gl_float, 0, 17 * 4, reinterpret_cast<const void*>(off * 4)); off += std::size_t(parts[k]); }
            m.corners = Size(b.corners.size());
        }
        gl_.GenVertexArrays(1, &floor_);
        gl_.BindVertexArray(floor_);
        gl_.GenBuffers(1, &floor_points_);
        gl_.BindBuffer(gl_points, floor_points_);
        gl_.EnableVertexAttribArray(0);
        gl_.VertexAttribPointer(0, 3, gl_float, 0, 12, nullptr);
        // Drawn with four samples a point, and brought down to one before it is read.
        const auto w = Size(s_.boxes_width()), h = Size(s_.boxes_height());
        const auto store = [&](Enum format, int samples, Enum at) { Name r{}; gl_.GenRenderbuffers(1, &r); gl_.BindRenderbuffer(gl_store, r); gl_.RenderbufferStorageMultisample(gl_store, samples, format, w, h); gl_.FramebufferRenderbuffer(gl_frame, at, gl_store, r); };
        gl_.GenFramebuffers(1, &many_);
        gl_.BindFramebuffer(gl_frame, many_);
        store(gl_rgba8, 4, gl_color_at);
        store(gl_depth24, 4, gl_depth_at);
        if (gl_.CheckFramebufferStatus(gl_frame) != gl_complete) throw std::runtime_error("the boxes' picture cannot be drawn into");
        gl_.GenFramebuffers(1, &one_);
        gl_.BindFramebuffer(gl_frame, one_);
        store(gl_rgba8, 0, gl_color_at);
        if (gl_.CheckFramebufferStatus(gl_frame) != gl_complete) throw std::runtime_error("the boxes' picture cannot be read");
        gl_.PixelStorei(gl_pack, 1);
        ready_ = true;
    }
    void floor(const float* view, const std::vector<float>& points, Enum kind, std::array<float, 3> ink) {
        gl_.UseProgram(ground_);
        gl_.UniformMatrix4fv(gl_.GetUniformLocation(ground_, "view"), 1, 1, view);
        gl_.Uniform3f(gl_.GetUniformLocation(ground_, "ink"), ink[0], ink[1], ink[2]);
        gl_.BindVertexArray(floor_);
        gl_.BindBuffer(gl_points, floor_points_);
        gl_.BufferData(gl_points, Bytes(points.size() * 4), points.data(), gl_stream);
        gl_.DrawArrays(kind, 0, Size(points.size() / 3));
    }
    void creature(std::size_t who, const float* rig, const float* view, const float* from, double aside, double back, bool dark) {
        gl_.UseProgram(body_);
        gl_.BindVertexArray(meshes_[who].array);
        if (dark) { gl_.DisableVertexAttribArray(2); gl_.VertexAttrib3f(2, .10f, .20f, .22f); } else gl_.EnableVertexAttribArray(2);
        gl_.Uniform4fv(gl_.GetUniformLocation(body_, "rig"), 120, rig);
        gl_.UniformMatrix4fv(gl_.GetUniformLocation(body_, "view"), 1, 1, view);
        gl_.Uniform3f(gl_.GetUniformLocation(body_, "eye"), from[0], from[1], from[2]);
        gl_.Uniform3f(gl_.GetUniformLocation(body_, "stand"), float(aside), 0.f, float(back));
        for (const float shadow : {1.f, 0.f}) { gl_.Uniform1f(gl_.GetUniformLocation(body_, "flat_"), shadow); gl_.DrawElements(gl_triangles, meshes_[who].corners, gl_uint, nullptr); }
    }
    void draw(const ToolRowPortAccess& ports) {
        const auto w = Size(s_.boxes_width()), h = Size(s_.boxes_height());
        gl_.BindFramebuffer(gl_frame, many_);
        gl_.Viewport(0, 0, w, h);
        gl_.Enable(gl_multisample);
        gl_.Enable(gl_depth_test);
        gl_.ClearColor(.055f, .13f, .14f, 1.f);
        gl_.Clear(0x4100);
        const double wide = double(w) / s_.columns, tall = double(h) / s_.rows;
        std::vector<double> panes(std::size_t(s_.panes() * s_.pane()), 0.);
        for (std::size_t k = 0; k < boxes_.size(); ++k) {
            auto& box = boxes_[k];
            double* says = &panes[k * std::size_t(s_.pane())];
            says[creature_pane::who] = -1.;
            if (!box.clip) continue;
            const auto& c = *box.clip;
            const auto& b = all_.bodies[c.who];
            const auto frame = std::min(c.frames - 1, std::size_t(box.at / c.seconds * double(c.frames - 1) + .5));
            const float* now = &c.film[frame * std::size_t(s_.wide)];
            box.eye += (double(now[creature_film::along]) - box.eye) * std::min(1., 6. / s_.rate);
            says[creature_pane::who] = double(c.who); says[creature_pane::goal] = c.goal; says[creature_pane::turn] = c.turn; says[creature_pane::loss] = c.loss; says[creature_pane::mark] = c.mark;
            says[creature_pane::identity] = c.identity; says[creature_pane::ran] = c.ran; says[creature_pane::example] = now[creature_film::shown];
            for (std::size_t g = 0; g < s_.gates(); ++g) says[creature_pane::said + g] = now[creature_film::gates + g];
            // The box goes with its body: everything is set off by where the body is, so the ground can run on for ever and lose no digits.
            const double high = std::max(b.high, 1.3 * b.tall), tilt = .20, ct = std::cos(tilt), st = std::sin(tilt), hw = std::max(.80 * high * wide / tall, .60 * b.length), hh = hw * tall / wide, mid = box.eye + b.middle, cy = .62 * hh;
            const float view[16] = {0.f, 0.f, float(1 / hw), 0.f, float(-st / hh), float(-ct / hh), 0.f, float(cy / hh), float(ct / 60), float(-st / 60), 0.f, 0.f, 0.f, 0.f, 0.f, 1.f};      // top row first
            const float from[3] = {float(-1000 * ct), float(1000 * st), float(-b.middle)};
            const int left = int(double(k % s_.columns) * wide), top = int(double(k / s_.columns) * tall);
            gl_.Viewport(left, top, Size(wide), Size(tall));
            const float near_ = float(-.9 * high), far_ = float(1.5 * high), edge = float(hw), low = float(-.002 * high), line = float(-.0007 * high);
            floor(view, {near_, low, -edge, near_, low, edge, far_, low, -edge, far_, low, edge}, gl_strip, {.075f, .172f, .176f});
            const double size = std::log10(high * .9), every = std::pow(10., std::floor(size)) * (size - std::floor(size) > .5 ? .5 : .2);
            std::vector<float> lines;
            for (double z = std::ceil((mid - hw) / every) * every; z < mid + hw; z += every) { const auto at = float(z - mid); lines.insert(lines.end(), {near_, line, at, far_, line, at}); }
            floor(view, lines, gl_lines, {.13f, .25f, .26f});
            if (now[creature_film::shown] > .5f) creature(c.who, now + creature_film::example, view, from, .75 * high, -mid, true);
            creature(c.who, now + creature_film::rig, view, from, 0., -mid, false);
        }
        gl_.BindFramebuffer(gl_read, many_);
        gl_.BindFramebuffer(gl_draw, one_);
        gl_.BlitFramebuffer(0, 0, w, h, 0, 0, w, h, 0x4000, gl_nearest);
        gl_.BindFramebuffer(gl_read, one_);
        const std::uint64_t shape[3] = {std::uint64_t(h), std::uint64_t(w), 4};
        const auto picture = nodus_tensor_create(NODUS_DTYPE_U8, 3, shape);
        void* to{}; std::uint64_t bytes{};
        if (!picture) return;
        if (nodus_tensor_map(picture, &to, &bytes) != NODUS_OK || bytes < std::uint64_t(w) * std::uint64_t(h) * 4) { nodus_tensor_destroy(picture); return; }
        gl_.ReadPixels(0, 0, w, h, gl_rgba, gl_byte, to);
        nodus_tensor_unmap(picture);
        const std::uint64_t lines[2] = {s_.panes(), s_.pane()};
        const auto said = nodus_tensor_create(NODUS_DTYPE_F64, 2, lines);
        if (!said || nodus_tensor_write(said, 0, panes.data(), std::int64_t(panes.size() * 8)) != std::int64_t(panes.size() * 8)) { nodus_tensor_destroy(picture); if (said) nodus_tensor_destroy(said); return; }
        if (creature_send(ports, 2, picture)) creature_send(ports, 3, said); else nodus_tensor_destroy(said);
    }

    struct Mesh { Name array{}; Size corners{}; };
    CreatureScreenSettings s_;
    CreatureBodies all_;
    std::deque<std::vector<double>> films_, lines_;
    std::deque<std::shared_ptr<Clip>> latest_;
    std::vector<Box> boxes_;
    std::mt19937 dice_{20270101};
    nodus::gpu::gl_context::Offscreen context_;
    Gl gl_;
    std::vector<Mesh> meshes_;
    Name body_{}, ground_{}, floor_{}, floor_points_{}, many_{}, one_{};
    double owed_{};
    bool ready_{}, failed_{};
};
}  // namespace
}  // namespace studio::machines

HOUSE_ROW_PLUGIN(new studio::machines::CreatureBoxes())
