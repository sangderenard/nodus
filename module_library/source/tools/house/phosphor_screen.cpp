// The phosphor screen (phosphor_screen.h). Machine code: no shell header opens here.
#include "phosphor_screen.h"
#include "pixel_frame.h"
#include "opengl_context_owner.h"
#include "scope_tensor_screen.h"
#include "tool_api.h"

#include <GL/gl.h>
#ifndef APIENTRY
#define APIENTRY
#endif

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <stdexcept>

namespace studio::machines {
namespace phosphor {
#define PHOSPHOR_GL(X) \
    X(GLuint, CreateShader, (GLenum)) X(void, ShaderSource, (GLuint, GLsizei, const char* const*, const GLint*)) \
    X(void, CompileShader, (GLuint)) X(void, GetShaderiv, (GLuint, GLenum, GLint*)) X(void, GetShaderInfoLog, (GLuint, GLsizei, GLsizei*, char*)) \
    X(GLuint, CreateProgram, ()) X(void, AttachShader, (GLuint, GLuint)) X(void, LinkProgram, (GLuint)) \
    X(void, GetProgramiv, (GLuint, GLenum, GLint*)) X(void, GetProgramInfoLog, (GLuint, GLsizei, GLsizei*, char*)) X(void, UseProgram, (GLuint)) \
    X(void, DeleteShader, (GLuint)) X(GLint, GetUniformLocation, (GLuint, const char*)) X(void, Uniform1f, (GLint, GLfloat)) \
    X(void, Uniform1i, (GLint, GLint)) X(void, GenBuffers, (GLsizei, GLuint*)) X(void, BindBuffer, (GLenum, GLuint)) \
    X(void, BufferData, (GLenum, std::ptrdiff_t, const void*, GLenum)) X(void, BindBufferBase, (GLenum, GLuint, GLuint)) \
    X(void, GetBufferSubData, (GLenum, std::ptrdiff_t, std::ptrdiff_t, void*)) X(void, GenVertexArrays, (GLsizei, GLuint*)) \
    X(void, BindVertexArray, (GLuint)) X(void, EnableVertexAttribArray, (GLuint)) \
    X(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*)) X(void, VertexAttribDivisor, (GLuint, GLuint)) \
    X(void, DrawArraysInstanced, (GLenum, GLint, GLsizei, GLsizei)) X(void, GenFramebuffers, (GLsizei, GLuint*)) \
    X(void, BindFramebuffer, (GLenum, GLuint)) X(void, FramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint)) \
    X(GLenum, CheckFramebufferStatus, (GLenum)) X(void, ActiveTexture, (GLenum)) X(void, DispatchCompute, (GLuint, GLuint, GLuint)) \
    X(void, MemoryBarrier, (GLbitfield)) X(void, GenTextures, (GLsizei, GLuint*)) X(void, BindTexture, (GLenum, GLuint)) \
    X(void, TexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*)) X(void, TexParameteri, (GLenum, GLenum, GLint)) \
    X(void, Viewport, (GLint, GLint, GLsizei, GLsizei)) X(void, Clear, (GLbitfield)) X(void, ClearColor, (GLfloat, GLfloat, GLfloat, GLfloat)) \
    X(void, Enable, (GLenum)) X(void, Disable, (GLenum)) X(void, BlendFunc, (GLenum, GLenum)) X(void, DrawArrays, (GLenum, GLint, GLsizei)) \
    X(void, PixelStorei, (GLenum, GLint)) X(void, ReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*))

// Windows spells one of these as a macro.
#undef MemoryBarrier

constexpr int bins = 512;                      // half octaves of light, from 2^-128
struct Landing { float to[2], from[2], sigma[2], stretch[2], cosine, energy, when, reach; };

class Screen {
    static constexpr GLenum array_buffer = 0x8892, storage_buffer = 0x90D2, stream_draw = 0x88E0, framebuffer = 0x8D40, colour_0 = 0x8CE0,
                            texture_0 = 0x84C0, rgba32f = 0x8814, rg32f = 0x8230, rg = 0x8227, clamp = 0x812F;
public:
    explicit Screen(const PhosphorScreenSettings& s) : s_(s) {
        if (!s.tensor_shader.empty()) tensor_ = std::make_unique<ScopeTensorScreen>(s);
        open();
    }
    Screen(const Screen&) = delete;
    bool make_current() { return context_.make_current(); }
    void release() { context_.release_current(); }

    // One packet: what landed, then the phosphor over the time the packet spans.
    void take(const std::vector<Landing>& landings, double seconds) {
        BindFramebuffer(framebuffer, frame_[2]);
        Viewport(0, 0, s_.texels, s_.texels);
        ClearColor(0, 0, 0, 0);
        Clear(GL_COLOR_BUFFER_BIT);
        BindVertexArray(sweeps_);
        BindBuffer(array_buffer, landings_);
        BufferData(array_buffer, std::ptrdiff_t(landings.size() * sizeof(Landing)), landings.data(), stream_draw);
        Enable(GL_BLEND);
        BlendFunc(GL_ONE, GL_ONE);
        UseProgram(deposit_);
        if (!landings.empty()) DrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, GLsizei(landings.size()));
        Disable(GL_BLEND);
        if (tensor_) {
            deposits_.resize(std::size_t(s_.texels) * s_.texels * 2);
            ReadPixels(0, 0, s_.texels, s_.texels, rg, GL_FLOAT, deposits_.data());
            tensor_->take(deposits_, seconds);
            return;
        }

        BindVertexArray(empty_);
        BindFramebuffer(framebuffer, frame_[1 - now_]);
        UseProgram(phosphor_);
        Uniform1f(GetUniformLocation(phosphor_, "frame_interval"), float(seconds));
        bind(0, state_[now_]);
        bind(1, fallen_);
        DrawArrays(GL_TRIANGLES, 0, 3);
        now_ = 1 - now_;
    }

    // The light as RGBA8, top row first.
    void picture(std::vector<std::uint8_t>& out) {
        if (tensor_) { tensor_->picture(out); return; }
        // How bright its brightest thousandth is: the scale the eye settles on, falling away slowly.
        const std::vector<std::uint32_t> none(bins, 0u);
        BindBuffer(storage_buffer, counts_);
        BufferData(storage_buffer, bins * 4, none.data(), 0x88E8 /* dynamic draw */);
        BindBufferBase(storage_buffer, 0, counts_);
        UseProgram(count_);
        bind(0, state_[now_]);
        DispatchCompute(GLuint((s_.texels + 7) / 8), GLuint((s_.texels + 7) / 8), 1);
        MemoryBarrier_(0x2200);
        std::array<std::uint32_t, bins> seen{};
        GetBufferSubData(storage_buffer, 0, bins * 4, seen.data());
        std::uint64_t left = std::uint64_t(s_.texels) * std::uint64_t(s_.texels) / 1000, above = 0;
        double peak = 0;
        for (int k = bins; k-- > 1;) if ((above += seen[std::size_t(k)]) > left) { peak = std::exp2((k + .5) / 2. - 128.); break; }
        peak_ = std::max({peak_ * .97, peak, 1e-30});

        BindFramebuffer(framebuffer, frame_[3]);
        UseProgram(paint_);
        Uniform1f(GetUniformLocation(paint_, "scale"), float(s_.exposure / peak_));
        bind(0, state_[now_]);
        BindVertexArray(empty_);
        DrawArrays(GL_TRIANGLES, 0, 3);
        out.resize(std::size_t(s_.texels) * std::size_t(s_.texels) * 4);
        PixelStorei(GL_PACK_ALIGNMENT, 1);
        ReadPixels(0, 0, s_.texels, s_.texels, GL_RGBA, GL_UNSIGNED_BYTE, out.data());
    }

private:
#define X(R, N, A) R(APIENTRY* N) A = nullptr;
#define MemoryBarrier MemoryBarrier_
    PHOSPHOR_GL(X)
#undef MemoryBarrier
#undef X

    void open() {
        std::string why;
        if (!context_.open(true, why)) throw std::runtime_error("no OpenGL context: " + why);
#define X(R, N, A) N = reinterpret_cast<R(APIENTRY*) A>(nodus::gpu::gl_context::procedure(name_of(#N), nullptr)); if (!N) throw std::runtime_error(std::string("no ") + name_of(#N));
#define MemoryBarrier MemoryBarrier_
        PHOSPHOR_GL(X)
#undef MemoryBarrier
#undef X
        std::string tube;
        for (const auto& [name, value] : s_.parameters) tube += "uniform float " + name + ";\n";
        const std::string whole = "#version 430 core\nvoid main(){ vec2 at=vec2((gl_VertexID<<1)&2,gl_VertexID&2); gl_Position=vec4(at*2.-1.,0.,1.); }\n";
        deposit_ = program({{0x8B31, R"(#version 430 core
layout(location=0) in vec4 path; layout(location=1) in vec4 spot; layout(location=2) in vec4 hit;
uniform float span;
flat out vec4 vPath, vSpot, vHit;
void main(){
    vPath=path; vSpot=spot; vHit=hit;
    // The square round the sweep: its length and, all round, as far as the spot reaches.
    vec2 along=path.xy-path.zw; float length_=length(along);
    vec2 u=length_>0.?along/length_:vec2(1.,0.), v=vec2(-u.y,u.x);
    vec2 corner=vec2(gl_VertexID&1,gl_VertexID>>1);
    vec2 at=path.zw+u*mix(-hit.w,length_+hit.w,corner.x)+v*mix(-hit.w,hit.w,corner.y);
    gl_Position=vec4(at/span*2.,0.,1.);
}
)"},
                            {0x8B30, "#version 430 core\n" + tube + "uniform float span; uniform float texels;\n" + s_.functions + R"(
flat in vec4 vPath, vSpot, vHit;
layout(location=0) out vec2 fallen;
void main(){
    float texel_x=(gl_FragCoord.x/texels-.5)*span, texel_y=(gl_FragCoord.y/texels-.5)*span, texel_area=(span/texels)*(span/texels);
    float screen_x=vPath.x, screen_y=vPath.y, screen_previous_x=vPath.z, screen_previous_y=vPath.w;
    float sigma_x=vSpot.x, sigma_y=vSpot.y, stretch_x=vSpot.z, stretch_y=vSpot.w, cos_incidence=vHit.x, deposited_energy=vHit.y, texel_energy;
    )" + s_.texel_call + R"(
    if(!(texel_energy>0.)) discard;
    fallen=vec2(texel_energy,texel_energy*vHit.z);
}
)"}});
        phosphor_ = program({{0x8B31, whole}, {0x8B30, "#version 430 core\n" + tube + "uniform float frame_interval; uniform int round_face;\nuniform sampler2D was, fell;\n" + s_.functions + R"(
layout(location=0) out vec4 state;
void main(){
    ivec2 at=ivec2(gl_FragCoord.xy);
    vec2 from=(gl_FragCoord.xy/vec2(textureSize(was,0))-.5)*2.;
    if(round_face!=0 && dot(from,from)>1.){ state=vec4(0.); return; }      // no coat here
    vec4 held=texelFetch(was,at,0); vec2 landed=texelFetch(fell,at,0).xy;
    float fast_population=held.x, slow_population=held.y, dose=held.z, texel_energy=landed.x;
    float hit_time=landed.x>0.?min(landed.y/landed.x,frame_interval):0.;
    float fast_population_next, slow_population_next, dose_next, luminance;
    )" + s_.phosphor_call + R"(
    state=vec4(fast_population_next,slow_population_next,dose_next,luminance);
}
)"}});
        count_ = program({{0x91B9, R"(#version 430 core
layout(local_size_x=8,local_size_y=8) in;
layout(std430,binding=0) buffer Counts { uint seen[]; };
uniform sampler2D was;
void main(){
    ivec2 at=ivec2(gl_GlobalInvocationID.xy);
    if(any(greaterThanEqual(at,textureSize(was,0)))) return;
    float light=texelFetch(was,at,0).w;
    if(light>0.) atomicAdd(seen[clamp(int(floor((log2(light)+128.)*2.)),1,)" + std::to_string(bins - 1) + R"()],1u);
}
)"}});
        paint_ = program({{0x8B31, whole}, {0x8B30, R"(#version 430 core
uniform sampler2D was; uniform float scale; uniform int graticule, round_face;
layout(location=0) out vec4 ink;
float ruled(float at,float every,float wide){ float d=abs(fract(at/every+.5)-.5)*every; return 1.-smoothstep(wide*.5,wide*1.5,d); }
void main(){
    ivec2 size=textureSize(was,0), at=ivec2(gl_FragCoord.x,float(size.y)-gl_FragCoord.y);     // the top row first
    vec2 from=(vec2(at)+.5)/vec2(size)*2.-1.;
    float light=clamp(texelFetch(was,at,0).w*scale,0.,1.), v=pow(light,.55), core=v*v*v*(150./255.);
    vec3 seen=vec3(core,v,core);
    // Ten divisions by eight, ruled in the glass; the middle lines carry their fifths.
    if(graticule!=0){
        vec2 d=from/.17; float w=2./float(size.x)/.17, line=0.;
        if(abs(d.x)<=5.+w && abs(d.y)<=4.+w) line=max(ruled(d.x,1.,w),ruled(d.y,1.,w))*.75;
        if(abs(d.y)<.09 && abs(d.x)<=5.) line=max(line,ruled(d.x,.2,w));
        if(abs(d.x)<.09 && abs(d.y)<=4.) line=max(line,ruled(d.y,.2,w));
        seen+=line*vec3(.05,.085,.06);
    }
    float edge=length(from), coat=round_face!=0?1.-smoothstep(.985,1.,edge):1.;
    ink=vec4(seen+vec3(.010,.022,.014),coat);
}
)"}});
        for (const auto p : {deposit_, phosphor_}) {
            UseProgram(p);
            for (const auto& [name, value] : s_.parameters) if (const auto at = GetUniformLocation(p, name.c_str()); at >= 0) Uniform1f(at, float(value));
        }
        UseProgram(deposit_);
        Uniform1f(GetUniformLocation(deposit_, "span"), float(s_.span));
        Uniform1f(GetUniformLocation(deposit_, "texels"), float(s_.texels));
        for (const auto p : {phosphor_, paint_}) { UseProgram(p); Uniform1i(GetUniformLocation(p, "was"), 0); Uniform1i(GetUniformLocation(p, "round_face"), s_.round); }
        Uniform1i(GetUniformLocation(paint_, "graticule"), s_.graticule);
        UseProgram(phosphor_);
        Uniform1i(GetUniformLocation(phosphor_, "fell"), 1);
        UseProgram(count_);
        Uniform1i(GetUniformLocation(count_, "was"), 0);

        GenVertexArrays(1, &empty_);
        GenVertexArrays(1, &sweeps_);
        GenBuffers(1, &landings_);
        GenBuffers(1, &counts_);
        BindVertexArray(sweeps_);
        BindBuffer(array_buffer, landings_);
        for (GLuint k = 0; k < 3; ++k) {
            EnableVertexAttribArray(k);
            VertexAttribPointer(k, 4, GL_FLOAT, GL_FALSE, sizeof(Landing), reinterpret_cast<const void*>(std::uintptr_t(k * 16)));
            VertexAttribDivisor(k, 1);
        }
        GenFramebuffers(4, frame_);
        for (int k = 0; k < 2; ++k) state_[k] = texture(frame_[k], rgba32f, GL_RGBA, GL_FLOAT);
        fallen_ = texture(frame_[2], rg32f, rg, GL_FLOAT);
        texture(frame_[3], GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
    }
    static const char* name_of(const char* name) {
        static thread_local std::string whole;
        whole = std::string("gl") + name;
        if (whole.back() == '_') whole.pop_back();
        return whole.c_str();
    }
    void bind(GLenum unit, GLuint texture) { ActiveTexture(texture_0 + unit); BindTexture(GL_TEXTURE_2D, texture); }
    GLuint texture(GLuint frame, GLint kind, GLenum layout, GLenum type) {
        GLuint t = 0;
        GenTextures(1, &t);
        bind(0, t);
        TexImage2D(GL_TEXTURE_2D, 0, kind, s_.texels, s_.texels, 0, layout, type, nullptr);
        TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, clamp);
        TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, clamp);
        BindFramebuffer(framebuffer, frame);
        FramebufferTexture2D(framebuffer, colour_0, GL_TEXTURE_2D, t, 0);
        if (CheckFramebufferStatus(framebuffer) != 0x8CD5) throw std::runtime_error("the GPU cannot draw into the phosphor's texture");
        Viewport(0, 0, s_.texels, s_.texels);
        ClearColor(0, 0, 0, 0);
        Clear(GL_COLOR_BUFFER_BIT);
        return t;
    }
    GLuint program(const std::vector<std::pair<GLenum, std::string>>& stages) {
        const GLuint p = CreateProgram();
        char why[2048]{};
        GLint good = 0;
        for (const auto& [stage, text] : stages) {
            const GLuint shader = CreateShader(stage);
            const char* source = text.c_str();
            ShaderSource(shader, 1, &source, nullptr);
            CompileShader(shader);
            GetShaderiv(shader, 0x8B81, &good);
            if (!good) { GetShaderInfoLog(shader, sizeof(why), nullptr, why); throw std::runtime_error(std::string("a shader was refused: ") + why); }
            AttachShader(p, shader);
            DeleteShader(shader);
        }
        LinkProgram(p);
        GetProgramiv(p, 0x8B82, &good);
        if (!good) { GetProgramInfoLog(p, sizeof(why), nullptr, why); throw std::runtime_error(std::string("a shader was not linked: ") + why); }
        return p;
    }

    PhosphorScreenSettings s_;
    nodus::gpu::gl_context::Offscreen context_;
    GLuint deposit_{}, phosphor_{}, count_{}, paint_{}, empty_{}, sweeps_{}, landings_{}, counts_{}, frame_[4]{}, state_[2]{}, fallen_{};
    int now_{};
    double peak_ = 1e-30;
    std::unique_ptr<ScopeTensorScreen> tensor_;
    std::vector<float> deposits_;
};
}  // namespace phosphor

class PhosphorScreen final : public ITool {
    using S = PhosphorScreenSettings;
public:
    ~PhosphorScreen() override { for (auto h : held_) if (h) nodus_tensor_destroy(h); if (waiting_) nodus_tensor_destroy(waiting_); }
    const char* id_cstr() const noexcept override { return "phosphor_screen"; }
    const char* name_cstr() const noexcept override { return "Phosphor screen"; }
    ToolCaps caps() const override { return ToolCaps::GpuWork; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        S s;
        if (!s.deserialize(in)) return false;
        s_ = std::move(s);
        screen_.reset();
        refused_ = false;
        return true;
    }
    int32_t row_port_count() const override { return S::landings + 1; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == S::picture_pin) return {ToolPortKind::Return, 1.f, .5f, "picture", std::uint32_t(sizeof(std::uint64_t))};
        if (pin < 0 || pin > S::picture_pin) return {};
        return {ToolPortKind::Argument, 0.f, float(pin + 1) / float(S::landings + 1), S::landing[pin], std::uint32_t(sizeof(std::uint64_t))};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports || refused_ || !s_.valid()) return;
        const auto& ports = *context.row_ports;
        if (waiting_ && ports.publish(ports.host, S::picture_pin, &waiting_, sizeof(waiting_))) waiting_ = 0;
        bool current = false;
        try {
            while (gather(ports)) {
                if (!current) {
                    if (!screen_) screen_ = std::make_unique<phosphor::Screen>(s_);
                    else if (!screen_->make_current()) throw std::runtime_error("its OpenGL context cannot be used here");
                    current = true;
                }
                const auto samples = landed();
                screen_->take(landings_, double(samples) * s_.sample_s);
                ++since_;
            }
            if (since_ >= s_.frames && !waiting_ && ports.can_publish(ports.host, S::picture_pin, 1)) {
                if (!current) { if (!screen_->make_current()) throw std::runtime_error("its OpenGL context cannot be used here"); current = true; }
                screen_->picture(pixels_);
                const std::uint64_t shape[3]{std::uint64_t(s_.texels), std::uint64_t(s_.texels), 4};
                if (const auto handle = nodus_tensor_create(NODUS_DTYPE_U8, 3, shape)) {
                    if (nodus_tensor_write(handle, 0, pixels_.data(), pixels_.size()) != std::int64_t(pixels_.size())) nodus_tensor_destroy(handle);
                    else if (!ports.publish(ports.host, S::picture_pin, &handle, sizeof(handle))) waiting_ = handle;
                }
                since_ = 0;
            }
        } catch (const std::exception& e) {
            std::fprintf(stderr, "[phosphor_screen] %s\n", e.what());
            refused_ = true;
        }
        if (current && screen_) screen_->release();
    }

private:
    // One packet of each landing: true when all eight are in hand.
    bool gather(const ToolRowPortAccess& ports) {
        bool all = true;
        for (int k = 0; k < S::landings; ++k) {
            std::size_t used{};
            if (!held_[std::size_t(k)] && (!ports.consume(ports.host, k, &held_[std::size_t(k)], sizeof(std::uint64_t), &used) || used != sizeof(std::uint64_t))) held_[std::size_t(k)] = 0;
            all &= held_[std::size_t(k)] != 0;
        }
        return all;
    }
    // Reads the packet in hand into the sweeps that carry energy; gives how many samples it held.
    std::size_t landed() {
        std::size_t samples = 0;
        for (int k = 0; k < S::landings; ++k) {
            auto& handle = held_[std::size_t(k)];
            auto& column = column_[std::size_t(k)];
            NodusTensorDesc d{};
            column.clear();
            if (nodus_tensor_describe(handle, &d) == NODUS_OK && d.dtype == NODUS_DTYPE_F64) {
                column.resize(d.total_bytes / sizeof(double));
                if (nodus_tensor_read(handle, 0, column.data(), d.total_bytes) != std::int64_t(d.total_bytes)) column.clear();
            }
            nodus_tensor_destroy(handle);
            handle = 0;
            samples = k ? std::min(samples, column.size()) : column.size();
        }
        landings_.clear();
        const auto& [x, y, sx, sy, tx, ty, cosine, energy] = column_;
        for (std::size_t i = 0; i < samples; ++i) {
            const double all = x[i] + y[i] + sx[i] + sy[i] + tx[i] + ty[i] + cosine[i] + energy[i];
            if (!std::isfinite(all) || !(energy[i] > 0.) || !(cosine[i] > 0.)) { joined_ = false; continue; }
            const bool swept = joined_ && std::hypot(x[i] - x_, y[i] - y_) <= s_.sweep_limit;
            const double fx = swept ? x_ : x[i], fy = swept ? y_ : y[i];
            // Four widths of the spot, drawn out as it is by the slant; never less than the texel it falls in.
            const double reach = std::max(4. * std::max(sx[i], sy[i]) / std::min(1., cosine[i]), 1.5 * s_.span / s_.texels);
            landings_.push_back({{float(x[i]), float(y[i])}, {float(fx), float(fy)}, {float(sx[i]), float(sy[i])}, {float(tx[i]), float(ty[i])},
                                 float(cosine[i]), float(energy[i]), float(double(i) * s_.sample_s), float(std::min(reach, s_.span))});
            x_ = x[i]; y_ = y[i];
            joined_ = true;
        }
        return samples;
    }

    S s_;
    std::unique_ptr<phosphor::Screen> screen_;
    std::array<std::uint64_t, S::landings> held_{};
    std::array<std::vector<double>, S::landings> column_;
    std::vector<phosphor::Landing> landings_;
    std::vector<std::uint8_t> pixels_;
    std::uint64_t waiting_{};
    double x_{}, y_{};
    bool joined_{}, refused_{};
    int since_{};
};

ITool* make_phosphor_screen() { return new PhosphorScreen(); }
}  // namespace studio::machines
