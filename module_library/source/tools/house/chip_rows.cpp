// The rows that put a chip's program on cables (house/chip_rows.h). Machine code.
#include "chip_rows.h"

#include "row_settings.h"
#include "tool_api.h"
#include "walk_signals.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <string_view>

namespace studio::machines {
namespace {
struct Doubles { double* data{}; std::size_t count{}; };
Doubles doubles_of(const ToolStackContext& context,const std::string& name) {
    std::uint64_t count{};
    const char* storage{};
    if (!context.object || !context.object->field) return {};
    auto* data=static_cast<double*>(context.object->field(context.object->host,name.c_str(),&count,&storage));
    return data && storage && std::string_view(storage)=="float64" ? Doubles{data,std::size_t(count)} : Doubles{};
}
// The numbers of an F64 tensor, whatever its shape, or where `whole` those of an I64 one too. The handle is used up.
std::optional<std::vector<double>> take(std::uint64_t handle,bool whole=false) {
    NodusTensorDesc desc{};
    std::optional<std::vector<double>> out;
    if (nodus_tensor_describe(handle,&desc)==NODUS_OK && desc.dtype==NODUS_DTYPE_F64) {
        std::uint64_t count=1;
        for (std::uint32_t k=0;k<std::uint32_t(desc.rank);++k) count*=std::uint64_t(desc.shape[k]);
        out.emplace(std::size_t(count));
        const auto bytes=std::int64_t(count*sizeof(double));
        if (nodus_tensor_read(handle,0,out->data(),bytes)!=bytes) out.reset();
    } else if (whole && desc.dtype==NODUS_DTYPE_I64 && desc.rank==1) {
        std::vector<std::int64_t> numbers(std::size_t(desc.shape[0]));
        const auto bytes=std::int64_t(numbers.size()*sizeof(std::int64_t));
        if (nodus_tensor_read(handle,0,numbers.data(),bytes)==bytes) out.emplace(numbers.begin(),numbers.end());
    }
    nodus_tensor_destroy(handle);
    return out;
}
std::optional<std::vector<double>> newest(const ToolRowPortAccess& port,std::int32_t pin,bool whole=false) {
    std::uint64_t last{};
    std::size_t bytes{};
    for (std::uint64_t handle{};port.consume(port.host,pin,&handle,sizeof(handle),&bytes);) {
        if (bytes!=sizeof(handle) || !handle) continue;
        if (last) nodus_tensor_destroy(last);
        last=handle;
    }
    return last ? take(last,whole) : std::nullopt;
}
template <class T> void send(const ToolRowPortAccess& port,std::int32_t pin,int dtype,const std::vector<T>& values) {
    if (!port.can_publish(port.host,pin,1)) return;
    const std::uint64_t shape[1]{values.size()};
    const auto bytes=std::int64_t(values.size()*sizeof(T));
    auto handle=nodus_tensor_create(dtype,1,shape);
    if (!handle) return;
    if (nodus_tensor_write(handle,0,values.data(),bytes)!=bytes || !port.publish(port.host,pin,&handle,sizeof(handle)))
        nodus_tensor_destroy(handle);
}

template <class Settings> class ChipRow : public ITool {
public:
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override { return s_.deserialize(in); }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
protected:
    Settings s_;
};

class FieldTensors final : public ChipRow<FieldTensorsSettings> {
public:
    const char* id_cstr() const noexcept override { return "field_tensors"; }
    const char* name_cstr() const noexcept override { return "Field tensors"; }
    std::int32_t row_port_count() const override { return std::int32_t(s_.fields.size()); }
    ToolRowPort row_port(std::int32_t pin) const override {
        if (pin<0 || pin>=row_port_count()) return {};
        return {s_.out?ToolPortKind::Return:ToolPortKind::Argument,s_.out?1.f:0.f,(pin+1.f)/(row_port_count()+1.f),
                s_.fields[std::size_t(pin)].c_str(),s_.packet?s_.packet:8};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if (!s_.clock.empty()) if (const auto clock=doubles_of(context,s_.clock);clock.count) clock.data[0]=context.dt;
        if (!context.row_ports) return;
        const auto& port=*context.row_ports;
        for (std::int32_t pin=0;pin<row_port_count();++pin) {
            const auto field=doubles_of(context,s_.fields[std::size_t(pin)]);
            if (!field.count) continue;
            if (s_.packet && !s_.out) {
                const auto told=doubles_of(context,s_.fields[0]+"_came");
                if (told.count) told.data[0]=0.;
                std::vector<double> message(s_.packet/sizeof(double));
                if (message.size()!=s_.skip+field.count) continue;
                for (std::size_t used{};port.consume(port.host,pin,message.data(),s_.packet,&used);) {
                    if (used!=s_.packet) continue;
                    std::copy_n(message.begin()+s_.skip,field.count,field.data);
                    if (told.count) told.data[0]=1.;
                }
            } else if (s_.packet) {
                std::vector<std::uint8_t> message(s_.packet);
                if (field.count==s_.packet) for (std::size_t k=0;k<message.size();++k) message[k]=field.data[k]!=0.;
                else if (field.count*sizeof(double)==s_.packet) std::memcpy(message.data(),field.data,message.size());
                else if (field.count*sizeof(std::int32_t)==s_.packet) for (std::size_t k=0;k<field.count;++k) {
                    const auto whole=std::int32_t(field.data[k]);
                    std::memcpy(message.data()+k*sizeof(whole),&whole,sizeof(whole));
                }
                else continue;
                if (port.can_publish(port.host,pin,1)) port.publish(port.host,pin,message.data(),message.size());
            } else if (s_.out) send(port,pin,NODUS_DTYPE_F64,std::vector<double>(field.data,field.data+field.count));
            else {
                const auto values=newest(port,pin,s_.skip!=0);
                const bool came=values && (s_.skip ? values->size()>=s_.skip+field.count : values->size()==field.count);
                if (came) std::copy_n(values->begin()+s_.skip,field.count,field.data);
                if (const auto told=doubles_of(context,s_.fields[std::size_t(pin)]+"_came");told.count) told.data[0]=came;
            }
        }
    }
};

class FieldPoses final : public ChipRow<FieldPosesSettings> {
public:
    const char* id_cstr() const noexcept override { return "field_poses"; }
    const char* name_cstr() const noexcept override { return "Field poses"; }
    std::int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(std::int32_t pin) const override {
        return pin ? ToolRowPort{} : ToolRowPort{ToolPortKind::Return,1.f,.5f,"poses",sizeof(WalkEdit)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        const auto field=doubles_of(context,s_.field);
        if (!context.row_ports || field.count!=s_.poses.size()*16) return;
        const auto& port=*context.row_ports;
        sent_.resize(field.count);
        for (std::size_t k=0;k<s_.poses.size();++k) {
            const auto* from=field.data+16*k;
            // A pose nobody has written yet (its last number is 1 in every rigid pose) leaves the part where it stands.
            if (from[15]!=1. || std::equal(from,from+16,sent_.begin()+std::ptrdiff_t(16*k)) || !port.can_publish(port.host,0,1)) continue;
            WalkEdit edit{WalkEdit::pose,s_.poses[k],0,{}};
            std::copy_n(from,16,edit.values.begin());
            if (port.publish(port.host,0,&edit,sizeof(edit))) std::copy_n(from,16,sent_.begin()+std::ptrdiff_t(16*k));
        }
    }
private:
    std::vector<double> sent_;
};

// What the Phong raster's mesh port takes: which vertices, a revision nobody else counts, then six floats a vertex.
std::vector<std::uint8_t> mesh_message(std::uint32_t first,std::uint32_t vertices,std::uint64_t revision,const std::vector<float>& data) {
    revision|=std::uint64_t{1}<<63;
    std::vector<std::uint8_t> out(16+data.size()*sizeof(float));
    std::memcpy(out.data(),&first,4);
    std::memcpy(out.data()+4,&vertices,4);
    std::memcpy(out.data()+8,&revision,8);
    std::memcpy(out.data()+16,data.data(),data.size()*sizeof(float));
    return out;
}

class FieldMesh final : public ChipRow<FieldMeshSettings> {
public:
    const char* id_cstr() const noexcept override { return "field_mesh"; }
    const char* name_cstr() const noexcept override { return "Field mesh"; }
    std::int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(std::int32_t pin) const override {
        return pin ? ToolRowPort{} : ToolRowPort{ToolPortKind::Return,1.f,.5f,"mesh update",8};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        const auto field=doubles_of(context,s_.field);
        if (!context.row_ports || !field.count || field.count!=std::size_t(s_.vertices)*6) return;
        const auto& port=*context.row_ports;
        std::vector<float> now(field.data,field.data+field.count);
        if (now==sent_ || !std::ranges::all_of(now,[](float v){return std::isfinite(v);}) || !port.can_publish(port.host,0,1)) return;
        // A field nobody has written yet is no mesh: every normal has a length.
        if (now[3]==0.f && now[4]==0.f && now[5]==0.f) return;
        send(port,0,NODUS_DTYPE_U8,mesh_message(s_.first,s_.vertices,++revision_,now));
        sent_=std::move(now);
    }
private:
    std::vector<float> sent_;
    std::uint64_t revision_{};
};

class LatticeSurface final : public ChipRow<LatticeSurfaceSettings> {
public:
    const char* id_cstr() const noexcept override { return "lattice_surface"; }
    const char* name_cstr() const noexcept override { return "Lattice surface"; }
    std::int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(std::int32_t pin) const override {
        if (pin==0) return {ToolPortKind::Return,1.f,.3f,"mesh update",8};
        if (pin==1) return {ToolPortKind::Return,1.f,.7f,"even grid",8};
        return {};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if (!context.row_ports || !s_.valid()) return;
        const std::size_t n=s_.lines;
        bool news=false;
        for (std::size_t k=0;k<in_.size();++k) {
            const auto field=doubles_of(context,s_.fields[k]);
            if (field.count!=(k==3||k==4?n:n*n) || !std::all_of(field.data,field.data+field.count,[](double v){return std::isfinite(v);})) return;
            if (in_[k].size()==field.count && std::equal(in_[k].begin(),in_[k].end(),field.data)) continue;
            in_[k].assign(field.data,field.data+field.count);
            news=true;
        }
        const auto& port=*context.row_ports;
        if (!news) return;
        if (port.can_publish(port.host,0,1)) send(port,0,NODUS_DTYPE_U8,mesh());
        if (port.can_publish(port.host,1,1)) send(port,1,NODUS_DTYPE_F64,even());
    }
private:
    using V3=std::array<double,3>;
    // Where a line drawn at `at` takes its numbers from: between two of the lines the law gave.
    struct Between { double at{}; std::size_t a{}, b{}; double t{}; };
    static Between between(const std::vector<double>& lines,double at) {
        const auto b=std::clamp<std::size_t>(std::size_t(std::ranges::lower_bound(lines,at)-lines.begin()),1,lines.size()-1);
        const double width=lines[b]-lines[b-1];
        return {at,b-1,b,width>0. ? std::clamp((at-lines[b-1])/width,0.,1.) : 1.};
    }
    std::vector<Between> drawn(int axis) const {
        const auto& lines=in_[std::size_t(3+axis)];
        std::vector<Between> out;
        for (std::size_t k=0;k<lines.size();++k)
            if (lines[k]>=s_.low[std::size_t(axis)] && lines[k]<=s_.high[std::size_t(axis)]) out.push_back({lines[k],k,k,0.});
            else out.push_back(between(lines,std::clamp(lines[k],s_.low[std::size_t(axis)],s_.high[std::size_t(axis)])));
        return out;
    }
    double value(std::size_t field,const Between& x,const Between& z) const {
        const auto& f=in_[field];
        const auto n=std::size_t(s_.lines);
        return std::lerp(std::lerp(f[x.a*n+z.a],f[x.a*n+z.b],z.t),std::lerp(f[x.b*n+z.a],f[x.b*n+z.b],z.t),x.t);
    }
    std::vector<double> even() const {
        std::vector<Between> x,z;
        for (std::uint32_t k=0;k<s_.even;++k) {
            const double t=double(k)/(s_.even-1);
            x.push_back(between(in_[3],std::lerp(s_.low[0],s_.high[0],t)));
            z.push_back(between(in_[4],std::lerp(s_.low[1],s_.high[1],t)));
        }
        std::vector<double> out;
        for (const auto& i:x) for (const auto& j:z) {
            const double sx=value(1,i,j),sz=value(2,i,j);
            out.insert(out.end(),{value(0,i,j),std::sqrt(1.+sx*sx+sz*sz),0.,value(5,i,j)});
        }
        return out;
    }
    std::vector<std::uint8_t> mesh() {
        const auto x=drawn(0),z=drawn(1);
        const std::size_t rows=x.size(),columns=z.size();
        std::vector<V3> at(rows*columns),normal(at.size());
        for (std::size_t i=0;i<rows;++i) for (std::size_t j=0;j<columns;++j) {
            const double sx=value(1,x[i],z[j]),sz=value(2,x[i],z[j]),length=std::sqrt(1.+sx*sx+sz*sz);
            at[i*columns+j]={x[i].at,s_.base+value(0,x[i],z[j]),z[j].at};
            normal[i*columns+j]={-sx/length,1./length,-sz/length};
        }
        std::vector<float> data;
        data.reserve(std::size_t(s_.capacity)*6);
        const auto vertex=[&](const V3& p,const V3& n) {
            for (int k=0;k<3;++k) data.push_back(float(p[std::size_t(k)]-s_.origin[std::size_t(k)]));
            for (int k=0;k<3;++k) data.push_back(float(n[std::size_t(k)]));
        };
        // Every face turns counterclockwise seen from outside.
        for (std::size_t i=0;i+1<rows;++i) for (std::size_t j=0;j+1<columns;++j) {
            const auto a=i*columns+j,b=a+columns;
            for (const auto v:{a,a+1,b,b,a+1,b+1}) vertex(at[v],normal[v]);
        }
        const auto wall=[&](std::size_t a,std::size_t b,const V3& n) {
            auto c=at[a],d=at[b];
            c[1]=d[1]=s_.bottom;
            for (const auto& p:{at[a],c,at[b],at[b],c,d}) vertex(p,n);
        };
        const auto last=(rows-1)*columns;
        for (std::size_t i=0;i+1<rows;++i) {
            const auto a=i*columns,b=a+columns;
            wall(b,a,{0.,0.,-1.});
            wall(a+columns-1,b+columns-1,{0.,0.,1.});
        }
        for (std::size_t j=0;j+1<columns;++j) {
            wall(j,j+1,{-1.,0.,0.});
            wall(last+j+1,last+j,{1.,0.,0.});
        }
        return mesh_message(s_.first,s_.capacity,++revision_,data);
    }
    std::array<std::vector<double>,6> in_;
    std::uint64_t revision_{};
};
} // namespace
ITool* make_field_tensors() { return new FieldTensors; }
ITool* make_field_poses() { return new FieldPoses; }
ITool* make_field_mesh() { return new FieldMesh; }
ITool* make_lattice_surface() { return new LatticeSurface; }
} // namespace studio::machines
