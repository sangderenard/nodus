// The off-axis room projector (house/room_projector.h). Machine code.
#include "room_projector.h"

#include "confine_claim.h"
#include "opengl_context_owner.h"
#include "row_settings.h"
#include "tool_api.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <stdexcept>

namespace studio::machines {
namespace {
using GLenum=unsigned; using GLuint=unsigned; using GLint=int; using GLsizei=int; using GLfloat=float; using GLboolean=unsigned char;
using GLsizeiptr=std::ptrdiff_t; using GLchar=char;
#define RP_GL(X) \
    X(GLuint,CreateShader,(GLenum)) X(void,ShaderSource,(GLuint,GLsizei,const GLchar* const*,const GLint*)) X(void,CompileShader,(GLuint)) \
    X(void,GetShaderiv,(GLuint,GLenum,GLint*)) X(void,GetShaderInfoLog,(GLuint,GLsizei,GLsizei*,GLchar*)) X(void,DeleteShader,(GLuint)) \
    X(GLuint,CreateProgram,()) X(void,AttachShader,(GLuint,GLuint)) X(void,LinkProgram,(GLuint)) X(void,GetProgramiv,(GLuint,GLenum,GLint*)) \
    X(void,GetProgramInfoLog,(GLuint,GLsizei,GLsizei*,GLchar*)) X(void,UseProgram,(GLuint)) X(GLint,GetUniformLocation,(GLuint,const GLchar*)) \
    X(void,Uniform1i,(GLint,GLint)) X(void,Uniform1f,(GLint,GLfloat)) X(void,Uniform2f,(GLint,GLfloat,GLfloat)) \
    X(void,Uniform3f,(GLint,GLfloat,GLfloat,GLfloat)) X(void,UniformMatrix4fv,(GLint,GLsizei,GLboolean,const GLfloat*)) \
    X(void,GenVertexArrays,(GLsizei,GLuint*)) X(void,BindVertexArray,(GLuint)) X(void,GenBuffers,(GLsizei,GLuint*)) \
    X(void,BindBuffer,(GLenum,GLuint)) X(void,BufferData,(GLenum,GLsizeiptr,const void*,GLenum)) X(void,EnableVertexAttribArray,(GLuint)) \
    X(void,VertexAttribPointer,(GLuint,GLint,GLenum,GLboolean,GLsizei,const void*)) X(void,GenTextures,(GLsizei,GLuint*)) \
    X(void,BindTexture,(GLenum,GLuint)) X(void,ActiveTexture,(GLenum)) X(void,TexParameteri,(GLenum,GLenum,GLint)) \
    X(void,TexImage2D,(GLenum,GLint,GLint,GLsizei,GLsizei,GLint,GLenum,GLenum,const void*)) \
    X(void,TexSubImage2D,(GLenum,GLint,GLint,GLint,GLsizei,GLsizei,GLenum,GLenum,const void*)) \
    X(void,GenFramebuffers,(GLsizei,GLuint*)) X(void,BindFramebuffer,(GLenum,GLuint)) \
    X(void,FramebufferTexture2D,(GLenum,GLenum,GLenum,GLuint,GLint)) X(GLenum,CheckFramebufferStatus,(GLenum)) \
    X(void,Viewport,(GLint,GLint,GLsizei,GLsizei)) X(void,ClearColor,(GLfloat,GLfloat,GLfloat,GLfloat)) X(void,Clear,(unsigned)) \
    X(void,Enable,(GLenum)) X(void,Disable,(GLenum)) X(void,DrawArrays,(GLenum,GLint,GLsizei)) X(void,DrawArraysInstanced,(GLenum,GLint,GLsizei,GLsizei)) \
    X(void,Uniform4fv,(GLint,GLsizei,const GLfloat*)) X(void,Uniform3fv,(GLint,GLsizei,const GLfloat*)) \
    X(void,Uniform2iv,(GLint,GLsizei,const GLint*)) X(void,PixelStorei,(GLenum,GLint)) \
    X(void,ReadPixels,(GLint,GLint,GLsizei,GLsizei,GLenum,GLenum,void*))
struct RoomGl {
#define RP_DECLARE(R,N,A) R (*N) A=nullptr;
    RP_GL(RP_DECLARE)
#undef RP_DECLARE
    bool load() {
        bool ok=true;
#define RP_LOAD(R,N,A) N=reinterpret_cast<R(*)A>(nodus::gpu::gl_context::procedure("gl" #N,nullptr)); ok=ok&&N;
        RP_GL(RP_LOAD)
#undef RP_LOAD
        return ok;
    }
};
#undef RP_GL
enum : GLenum { rp_vertex=0x8B31,rp_fragment=0x8B30,rp_compiled=0x8B81,rp_linked=0x8B82,rp_array=0x8892,rp_static=0x88E4,rp_float=0x1406,
    rp_2d=0x0DE1,rp_cube=0x8513,rp_cube_side=0x8515,rp_unit=0x84C0,rp_min=0x2801,rp_mag=0x2800,rp_linear=0x2601,rp_nearest=0x2600,rp_repeat=0x2901,rp_wrap_s=0x2802,
    rp_wrap_t=0x2803,rp_wrap_r=0x8072,rp_clamp=0x812F,rp_rgba=0x1908,rp_rgba8=0x8058,rp_rgba16f=0x881A,rp_rgba32f=0x8814,rp_byte=0x1401,
    rp_half=0x140B,rp_frame=0x8D40,rp_color=0x8CE0,rp_depth_at=0x8D00,rp_depth24=0x81A6,rp_depth=0x1902,rp_uint=0x1405,rp_complete=0x8CD5,
    rp_depth_test=0x0B71,rp_triangles=4,rp_strip=5,rp_pack=0x0D05,rp_seamless=0x884F };

// One instance a region: its place in the picture and what it shows.
constexpr const char* region_vertex=R"(#version 430 core
uniform vec2 uPictureSize;
uniform vec4 uRect[16];
uniform ivec2 uShows[16];
uniform vec3 uCorner[16];
uniform vec3 uAcross[16];
uniform vec3 uDown[16];
uniform vec3 uToward[16];
uniform vec4 uSkins[16];
out vec2 vUV;
flat out int vMode;
flat out int vSurface;
flat out vec2 vResolution;
flat out vec3 vCorner;
flat out vec3 vAcross;
flat out vec3 vDown;
flat out vec3 vInto;
flat out vec4 vSkin;
void main() {
    int k=gl_InstanceID;
    vec2 at=vec2(float(gl_VertexID&1),float(gl_VertexID>>1));
    vUV=vec2(at.x,1.0-at.y);        // the first row read back is the picture's top row
    vMode=uShows[k].x; vSurface=uShows[k].y; vResolution=uRect[k].zw;
    vCorner=uCorner[k]; vAcross=uAcross[k]; vDown=uDown[k]; vInto=uToward[k]; vSkin=uSkins[k];
    gl_Position=vec4((uRect[k].xy+at*uRect[k].zw)/uPictureSize*2.0-1.0,0.0,1.0);
})";

class RoomProjector final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "room_projector"; }
    const char* name_cstr() const noexcept override { return "Room projector"; }
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override { return s_.deserialize(in); }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override { context_.close(); ready_=false; }
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    std::int32_t row_port_count() const override { return room_projector_inputs+1; }
    ToolRowPort row_port(std::int32_t pin) const override {
        static constexpr const char* names[]{"occupant","world","floor","levels","geometry","sheet"};
        if (pin<0 || pin>=row_port_count()) return {};
        const float along=(pin+1.f)/(row_port_count()+1.f);
        if (pin<room_projector_inputs) return {ToolPortKind::Argument,0.f,along,names[pin],8};
        return {ToolPortKind::Return,1.f,along,"picture",8};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if (!context.row_ports || failed_ || !s_.valid()) return;
        const auto& port=*context.row_ports;
        bool news=false;
        for (std::int32_t pin=0;pin<room_projector_inputs;++pin) {
            if (pin==geometry_pin || pin==sheet_pin) continue;
            std::uint64_t last{};
            std::size_t bytes{};
            for (std::uint64_t handle{};port.consume(port.host,pin,&handle,sizeof(handle),&bytes);) {
                if (bytes!=sizeof(handle) || !handle) continue;
                if (last) nodus_tensor_destroy(last);
                last=handle;
            }
            if (!last) continue;
            auto numbers=claim_numbers(last);
            if (numbers.size()!=wanted(pin) || !std::ranges::all_of(numbers,[](double v){return std::isfinite(v);})) continue;
            if (numbers==in_[std::size_t(pin)]) continue;
            in_[std::size_t(pin)]=std::move(numbers);
            news=true;
        }
        // Every slice counts, and one already held changes nothing.
        std::size_t bytes{};
        for (std::uint64_t handle{};port.consume(port.host,geometry_pin,&handle,sizeof(handle),&bytes);)
            if (bytes==sizeof(handle) && handle && hold(claim_numbers(handle))) news=true;
        std::uint64_t sheet{};
        for (std::uint64_t handle{};port.consume(port.host,sheet_pin,&handle,sizeof(handle),&bytes);) {
            if (bytes!=sizeof(handle) || !handle) continue;
            if (sheet) nodus_tensor_destroy(sheet);
            sheet=handle;
        }
        if (sheet && take_sheet(sheet)) news=true;
        if (context.object && context.object->field) for (std::size_t k=0;k<look_.size();++k) {
            std::uint64_t count{};
            const char* storage{};
            const auto* value=static_cast<const double*>(context.object->field(context.object->host,look_names[k],&count,&storage));
            if (value && count && storage && std::string_view(storage)=="float64" && std::isfinite(*value) && look_[k]!=std::clamp(*value,0.,look_most[k])) { look_[k]=std::clamp(*value,0.,look_most[k]); news=true; }
        }
        if (!news || !place_.held || in_[0].empty() || in_[1].empty() || in_[2].empty()) return;
        const nodus::gpu::gl_context::Current before;
        try {
            if (!ready_) prepare();
            else if (!context_.make_current()) throw std::runtime_error("its OpenGL context is gone");
            draw(port);
        } catch (const std::exception& error) {
            failed_=true;
            std::fprintf(stderr,"[room projector] stopped: %s\n",error.what());
        }
        context_.release_current();
        before.restore();
    }
private:
    std::size_t wanted(std::int32_t pin) const {
        return pin==0 ? 5 : pin==1 ? 5 : pin==2 ? std::size_t(s_.rows)*s_.columns*4 : s_.pictures.size()*4;
    }
    // The place in slices, as it comes and as it is drawn. Slices of another whole are another place, and nothing of the last is kept.
    struct Place {
        std::vector<std::vector<double>> slices;
        double whole{};
        std::vector<float> vertices;
        std::size_t held{};
        bool changed{};
        GLuint buffer{},mesh{};
    };
    // One slice into a place as it is drawn: ten numbers a vertex, its place, normal, colour and shine.
    bool hold(const std::vector<double>& in) {
        auto& to=place_;
        constexpr std::size_t row=13;
        if (in.size()!=row*(std::size_t(s_.slice)+1)) return false;
        const auto number=std::size_t(std::max(0.,in[0])),of=std::size_t(std::max(0.,in[1]));
        if (number>=of || of>s_.slices) return false;
        if (to.slices.size()!=of || to.whole!=in[2]) { to.slices.assign(of,{}); to.vertices.assign(of*s_.slice*30,0.f); to.held=0; to.whole=in[2]; }
        if (to.slices[number]==in) return false;
        if (to.slices[number].empty()) ++to.held;
        to.slices[number]=in;
        auto* out=to.vertices.data()+number*s_.slice*30;
        for (std::size_t t=0;t<s_.slice;++t) {
            const double* p=in.data()+row*(t+1);
            const double u[3]{p[3]-p[0],p[4]-p[1],p[5]-p[2]},v[3]{p[6]-p[0],p[7]-p[1],p[8]-p[2]};
            const double n[3]{u[1]*v[2]-u[2]*v[1],u[2]*v[0]-u[0]*v[2],u[0]*v[1]-u[1]*v[0]};
            const double length=std::max(1e-12,std::hypot(n[0],n[1],n[2]));
            for (int c=0;c<3;++c) {
                for (int k=0;k<3;++k) *out++=float(p[3*c+k]);
                for (const double k:n) *out++=float(k/length);
                for (int k=9;k<13;++k) *out++=float(p[k]);
            }
        }
        to.changed=true;
        return true;
    }
    // The walls' picture, as bytes. A tensor that is no picture is let go.
    bool take_sheet(std::uint64_t handle) {
        NodusTensorDesc d{};
        std::vector<std::uint8_t> points;
        std::uint64_t width{},height{};
        if (nodus_tensor_describe(handle,&d)==NODUS_OK && d.dtype==NODUS_DTYPE_U8) {
            if (d.rank==3 && d.shape[2]==4 && d.shape[0]>0 && d.shape[1]>0 && d.shape[0]<=sheet_most && d.shape[1]<=sheet_most) {
                height=d.shape[0]; width=d.shape[1];
                points.resize(std::size_t(width*height*4));
                if (nodus_tensor_read(handle,0,points.data(),points.size())!=std::int64_t(points.size())) points.clear();
            }
            nodus_tensor_destroy(handle);
        } else {
            const auto numbers=claim_numbers(handle);
            if (numbers.size()>4 && numbers[0]>=1. && numbers[1]>=1. && numbers[0]<=double(sheet_most) && numbers[1]<=double(sheet_most)) {
                width=std::uint64_t(numbers[0]); height=std::uint64_t(numbers[1]);
                if (numbers.size()==4+width*height*4) {
                    points.resize(numbers.size()-4);
                    for (std::size_t k=0;k<points.size();++k) points[k]=std::uint8_t(std::isfinite(numbers[4+k]) ? std::lround(255.*std::clamp(numbers[4+k],0.,1.)) : 0);
                }
            }
        }
        if (points.empty() || (width==sheet_width_ && height==sheet_height_ && points==sheet_points_)) return false;
        sheet_points_=std::move(points);
        sheet_width_=width; sheet_height_=height;
        sheet_changed_=true;
        return true;
    }
    GLuint program(const char* vertex,const char* fragment) {
        const auto compile=[&](GLenum kind,const char* text) {
            const auto shader=gl_.CreateShader(kind);
            gl_.ShaderSource(shader,1,&text,nullptr);
            gl_.CompileShader(shader);
            GLint ok{};
            gl_.GetShaderiv(shader,rp_compiled,&ok);
            if (!ok) { char log[2048]{}; gl_.GetShaderInfoLog(shader,sizeof(log)-1,nullptr,log); throw std::runtime_error(log); }
            return shader;
        };
        const auto id=gl_.CreateProgram(),v=compile(rp_vertex,vertex),f=compile(rp_fragment,fragment);
        gl_.AttachShader(id,v); gl_.AttachShader(id,f); gl_.LinkProgram(id);
        gl_.DeleteShader(v); gl_.DeleteShader(f);
        GLint ok{};
        gl_.GetProgramiv(id,rp_linked,&ok);
        if (!ok) { char log[2048]{}; gl_.GetProgramInfoLog(id,sizeof(log)-1,nullptr,log); throw std::runtime_error(log); }
        return id;
    }
    GLuint texture(GLenum kind) {
        GLuint id{};
        gl_.GenTextures(1,&id);
        gl_.BindTexture(kind,id);
        for (const GLenum f:{rp_min,rp_mag}) gl_.TexParameteri(kind,f,GLint(rp_linear));
        for (const GLenum w:{rp_wrap_s,rp_wrap_t,rp_wrap_r}) if (kind==rp_cube || w!=rp_wrap_r) gl_.TexParameteri(kind,w,GLint(rp_clamp));
        return id;
    }
    void prepare() {
        std::string error;
        if (!context_.open(true,error)) throw std::runtime_error(error);
        if (!gl_.load()) throw std::runtime_error("OpenGL 4.3 lacks a call it needs");
        world_=program(s_.world_vertex.c_str(),s_.world_fragment.c_str());
        screen_=program(region_vertex,s_.screen_fragment.c_str());
        gl_.GenVertexArrays(1,&none_);
        gl_.GenVertexArrays(1,&place_.mesh);
        gl_.BindVertexArray(place_.mesh);
        gl_.GenBuffers(1,&place_.buffer);
        gl_.BindBuffer(rp_array,place_.buffer);
        for (GLuint slot=0;slot<4;++slot) {
            gl_.EnableVertexAttribArray(slot);
            gl_.VertexAttribPointer(slot,slot==3?1:3,rp_float,0,10*sizeof(float),reinterpret_cast<const void*>(slot*3*sizeof(float)));
        }
        const auto side=GLsizei(s_.face);
        cube_=texture(rp_cube);
        for (GLenum k=0;k<6;++k) gl_.TexImage2D(rp_cube_side+k,0,GLint(rp_rgba16f),side,side,0,rp_rgba,rp_half,nullptr);
        depth_=texture(rp_2d);
        gl_.TexImage2D(rp_2d,0,GLint(rp_depth24),side,side,0,rp_depth,rp_uint,nullptr);
        ground_=texture(rp_2d);
        gl_.TexImage2D(rp_2d,0,GLint(rp_rgba16f),side,side,0,rp_rgba,rp_half,nullptr);
        floor_=texture(rp_2d);
        gl_.TexImage2D(rp_2d,0,GLint(rp_rgba32f),GLsizei(s_.rows),GLsizei(s_.columns),0,rp_rgba,rp_float,nullptr);
        sheet_=texture(rp_2d);
        gl_.TexParameteri(rp_2d,rp_mag,GLint(rp_nearest));
        gl_.TexParameteri(rp_2d,rp_wrap_s,GLint(rp_repeat));
        const std::uint8_t clear[4]{};
        gl_.TexImage2D(rp_2d,0,GLint(rp_rgba8),1,1,0,rp_rgba,rp_byte,clear);
        target_=texture(rp_2d);
        gl_.TexImage2D(rp_2d,0,GLint(rp_rgba8),GLsizei(s_.width),GLsizei(s_.height_pixels),0,rp_rgba,rp_byte,nullptr);
        gl_.GenFramebuffers(1,&cube_frame_);
        gl_.GenFramebuffers(1,&frame_);
        gl_.BindFramebuffer(rp_frame,frame_);
        gl_.FramebufferTexture2D(rp_frame,rp_color,rp_2d,target_,0);
        if (gl_.CheckFramebufferStatus(rp_frame)!=rp_complete) throw std::runtime_error("the picture cannot be drawn into");
        // Where the regions are and what they show does not change.
        std::vector<float> rect,corner,across,down,into;
        std::vector<GLint> shows;
        for (const auto& p:s_.pictures) {
            for (const auto v:{p.x,p.y,p.width,p.height}) rect.push_back(float(v));
            shows.insert(shows.end(),{p.mode,p.surface});
            for (std::size_t c=0;c<3;++c) {
                corner.push_back(float(p.corner[c])); across.push_back(float(p.across[c]));
                down.push_back(float(p.down[c])); into.push_back(float(p.into[c]));
            }
        }
        const auto count=GLsizei(s_.pictures.size());
        const auto where=[&](const char* name){return gl_.GetUniformLocation(screen_,name);};
        gl_.UseProgram(screen_);
        gl_.Uniform2f(where("uPictureSize"),float(s_.width),float(s_.height_pixels));
        gl_.Uniform4fv(where("uRect"),count,rect.data());
        gl_.Uniform2iv(where("uShows"),count,shows.data());
        gl_.Uniform3fv(where("uCorner"),count,corner.data());
        gl_.Uniform3fv(where("uAcross"),count,across.data());
        gl_.Uniform3fv(where("uDown"),count,down.data());
        gl_.Uniform3fv(where("uToward"),count,into.data());
        gl_.Enable(rp_seamless);
        gl_.PixelStorei(rp_pack,1);
        ready_=true;
        std::fprintf(stderr,"[room projector] %zu pictures\n",s_.pictures.size());
    }
    void at(GLuint program,const char* name,const std::array<double,3>& v) {
        gl_.Uniform3f(gl_.GetUniformLocation(program,name),float(v[0]),float(v[1]),float(v[2]));
    }
    void one(const char* name,double v) { gl_.Uniform1f(gl_.GetUniformLocation(screen_,name),float(v)); }
    // The world around the eye, as a cube of six pictures, and the ground the room stands over, seen straight down: the
    // floor wears that one. It is real ground, and its picture must not turn with the eye.
    void draw_world() {
        const auto& eye=in_[0];
        const double pit=in_[1][4];
        const std::array<double,3> from{eye[0]+in_[1][0],eye[1]+pit,eye[2]+in_[1][1]};
        if (place_.changed) {
            gl_.BindBuffer(rp_array,place_.buffer);
            gl_.BufferData(rp_array,GLsizeiptr(place_.vertices.size()*sizeof(float)),place_.vertices.data(),rp_static);
            place_.changed=false;
        }
        gl_.UseProgram(world_);
        at(world_,"uEyeWorld",from);
        gl_.BindVertexArray(place_.mesh);
        gl_.BindFramebuffer(rp_frame,cube_frame_);
        gl_.FramebufferTexture2D(rp_frame,rp_depth_at,rp_2d,depth_,0);
        gl_.Viewport(0,0,GLsizei(s_.face),GLsizei(s_.face));
        gl_.Enable(rp_depth_test);
        gl_.ClearColor(.06f,.08f,.10f,1.f);
        // Each face's right, up and forward, as OpenGL lays a cube's sides.
        static constexpr double axes[6][3][3]{
            {{0,0,-1},{0,-1,0},{1,0,0}},{{0,0,1},{0,-1,0},{-1,0,0}},{{1,0,0},{0,0,1},{0,1,0}},
            {{1,0,0},{0,0,-1},{0,-1,0}},{{1,0,0},{0,-1,0},{0,0,1}},{{-1,0,0},{0,-1,0},{0,0,-1}}};
        constexpr double near_plane=.02,far_plane=80.;
        for (GLenum k=0;k<6;++k) {
            gl_.FramebufferTexture2D(rp_frame,rp_color,rp_cube_side+k,cube_,0);
            if (!k && gl_.CheckFramebufferStatus(rp_frame)!=rp_complete) throw std::runtime_error("the world's cube cannot be drawn into");
            std::array<float,16> m{};
            const auto row=[&](int r,const double* axis,double gain,double shift) {
                double offset=shift;
                for (int c=0;c<3;++c) { m[std::size_t(4*c+r)]=float(gain*axis[c]); offset-=gain*axis[c]*from[std::size_t(c)]; }
                m[std::size_t(12+r)]=float(offset);
            };
            const auto* a=axes[k];
            row(0,a[0],1.,0.);
            row(1,a[1],1.,0.);
            row(2,a[2],(far_plane+near_plane)/(far_plane-near_plane),-2.*far_plane*near_plane/(far_plane-near_plane));
            row(3,a[2],1.,0.);
            gl_.UniformMatrix4fv(gl_.GetUniformLocation(world_,"uFace"),1,0,m.data());
            gl_.Clear(0x4100);                                  // colour and depth
            gl_.DrawArrays(rp_triangles,0,GLsizei(place_.vertices.size()/10));
        }
        gl_.FramebufferTexture2D(rp_frame,rp_color,rp_2d,ground_,0);
        const double top=pit+s_.height,deep=pit-ground_depth,x=in_[1][0],z=in_[1][1];
        const std::array<float,16> down{float(2./s_.size),0.f,0.f,0.f, 0.f,0.f,float(-2./(top-deep)),0.f,
            0.f,float(2./s_.size),0.f,0.f, float(-2.*x/s_.size),float(-2.*z/s_.size),float(1.+2.*deep/(top-deep)),1.f};
        at(world_,"uEyeWorld",{x,pit+1.6,z});
        gl_.UniformMatrix4fv(gl_.GetUniformLocation(world_,"uFace"),1,0,down.data());
        gl_.Clear(0x4100);
        gl_.DrawArrays(rp_triangles,0,GLsizei(place_.vertices.size()/10));
        gl_.Disable(rp_depth_test);
    }
    void draw(const ToolRowPortAccess& port) {
        if (!port.can_publish(port.host,room_projector_inputs,1)) return;
        const auto start=std::chrono::steady_clock::now();
        draw_world();
        // The floor's texture runs along +x in u and +z in v; the samples come row by row along +x.
        const auto rows=std::size_t(s_.rows),columns=std::size_t(s_.columns);
        cells_.resize(rows*columns*4);
        for (std::size_t i=0;i<rows;++i) for (std::size_t j=0;j<columns;++j) for (std::size_t c=0;c<4;++c)
            cells_[(j*rows+i)*4+c]=float(in_[2][(i*columns+j)*4+c]);
        gl_.ActiveTexture(rp_unit);
        gl_.BindTexture(rp_2d,floor_);
        gl_.TexSubImage2D(rp_2d,0,0,0,GLsizei(rows),GLsizei(columns),rp_rgba,rp_float,cells_.data());
        gl_.ActiveTexture(rp_unit+1);
        gl_.BindTexture(rp_cube,cube_);
        gl_.ActiveTexture(rp_unit+2);
        gl_.BindTexture(rp_2d,ground_);
        gl_.ActiveTexture(rp_unit+3);
        gl_.BindTexture(rp_2d,sheet_);
        if (sheet_changed_) gl_.TexImage2D(rp_2d,0,GLint(rp_rgba8),GLsizei(sheet_width_),GLsizei(sheet_height_),0,rp_rgba,rp_byte,sheet_points_.data());
        sheet_changed_=false;
        gl_.UseProgram(screen_);
        gl_.Uniform1i(gl_.GetUniformLocation(screen_,"uSheet"),3);
        gl_.Uniform1i(gl_.GetUniformLocation(screen_,"uFloorStateTex"),0);
        gl_.Uniform1i(gl_.GetUniformLocation(screen_,"uGround"),2);
        gl_.Uniform1i(gl_.GetUniformLocation(screen_,"uWorld"),1);
        at(screen_,"uEyeRoom",{in_[0][0],in_[0][1],in_[0][2]});
        one("uYaw",in_[0][3]); one("uPitch",in_[0][4]);
        gl_.Uniform2f(gl_.GetUniformLocation(screen_,"uBeltVel"),float(in_[1][2]),float(in_[1][3]));
        one("uRoomSize",s_.size); one("uRoomHeight",s_.height); one("uZMax",s_.reach);
        one("uBackfaceAlpha",look_[0]); one("uFresnelScale",look_[1]); one("uCornerSeamGain",look_[2]); one("uShadowGain",look_[3]);
        gl_.BindVertexArray(none_);
        gl_.BindFramebuffer(rp_frame,frame_);
        const auto count=GLsizei(s_.pictures.size());
        std::vector<float> skins(s_.pictures.size()*4,0.f);
        for (std::size_t k=0;k<in_[3].size();++k) skins[k]=float(std::clamp(in_[3][k],0.,8.));
        gl_.Uniform4fv(gl_.GetUniformLocation(screen_,"uSkins"),count,skins.data());
        gl_.Viewport(0,0,GLsizei(s_.width),GLsizei(s_.height_pixels));
        gl_.DrawArraysInstanced(rp_strip,0,4,count);
        const std::uint64_t shape[3]{s_.height_pixels,s_.width,4};
        if (auto handle=nodus_tensor_create(NODUS_DTYPE_U8,3,shape)) {
            void* data{};
            std::uint64_t bytes{};
            const bool mapped=nodus_tensor_map(handle,&data,&bytes)==NODUS_OK && bytes>=std::uint64_t(s_.width)*s_.height_pixels*4;
            if (mapped) {
                gl_.ReadPixels(0,0,GLsizei(s_.width),GLsizei(s_.height_pixels),rp_rgba,rp_byte,data);
                nodus_tensor_unmap(handle);
            }
            if (!mapped || !port.publish(port.host,room_projector_inputs,&handle,sizeof(handle))) nodus_tensor_destroy(handle);
        }
        static const bool tell=std::getenv("ROOM_PROJECTOR_PROFILE")!=nullptr;
        if (tell && ++passes_%60==0) std::fprintf(stderr,"[room projector] %.2f ms\n",
            std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count());
    }
    static constexpr std::int32_t geometry_pin=4,sheet_pin=5;
    static constexpr std::uint64_t sheet_most=4096;
    std::vector<std::uint8_t> sheet_points_;
    std::uint64_t sheet_width_{},sheet_height_{};
    bool sheet_changed_{};
    GLuint sheet_{};
    static constexpr double ground_depth=5.;   // how far under the room its ground is still seen
    static constexpr std::array<const char*,4> look_names{"backface","fresnel","seam","shadow"};
    static constexpr std::array<double,4> look_most{1.,1.,2.,2.};      // a knob turns on without end; the picture does not
    std::array<double,4> look_{.22,.56,1.,1.};
    RoomProjectorSettings s_;
    std::array<std::vector<double>,room_projector_inputs> in_;
    nodus::gpu::gl_context::Offscreen context_;
    RoomGl gl_;
    GLuint world_{},screen_{},none_{},cube_{},depth_{},floor_{},ground_{},cube_frame_{},frame_{},target_{};
    std::vector<float> cells_;
    Place place_;
    std::uint64_t passes_{};
    bool ready_{},failed_{};
};
} // namespace
ITool* make_room_projector() { return new RoomProjector; }
} // namespace studio::machines
