// cpu_fabric_dispatch: the CPU law row over the tensor state library (include/cpu_fabric_dispatch_tool.h): a Turing
// LLVM law product run over library feeds, the spring fabric being one layout of it (CpuLawLayout::spring()).
// The row tool's source, in the module library: the Menu lists it, the canvas compiler inlines it, it builds as its own
// plugin DLL, and the image registers it from it (src/cpu_fabric_dispatch_tool.cpp).
// Its settings are its saved state (serialize/deserialize); a row with no library refuses.
#include "cpu_fabric_dispatch_tool.h"
#include "mint_blank.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <type_traits>
#include <vector>
// ---- platform region: run-time library loading (the only OS calls in this file) ----
#if defined(_WIN32)
#include <windows.h>
namespace {
void* platform_library_open(const char* path){
    return LoadLibraryExA(path,nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
}
void* platform_library_symbol(void* module,const char* name){
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(module),name));
}
void platform_library_close(void* module){
    if(module)FreeLibrary(static_cast<HMODULE>(module));
}
}
#else
#include <dlfcn.h>
namespace {
void* platform_library_open(const char* path){return dlopen(path,RTLD_NOW|RTLD_LOCAL);}
void* platform_library_symbol(void* module,const char* name){return dlsym(module,name);}
void platform_library_close(void* module){if(module)dlclose(module);}
}
#endif
// ---- end platform region ----

namespace nodus::gpu {
namespace {
constexpr std::uint32_t kSpringControlFeed=26;
constexpr std::uint32_t kLayoutFeedLimit=1u<<20;
constexpr std::size_t kLayoutListLimit=4096;
bool contains(const std::vector<std::uint32_t>& list,std::uint32_t feed){
    return std::find(list.begin(),list.end(),feed)!=list.end();
}
}
CpuLawLayout CpuLawLayout::spring(){
    CpuLawLayout layout;
    layout.kind=Kind::Spring;
    for(std::uint32_t i=0;i<24;i++)layout.inputs.push_back(i);
    layout.outputs={24,25};
    layout.state={{24,17},{25,23}};
    return layout;
}
bool CpuLawLayout::valid() const{
    if(kind==Kind::Spring){
        const auto s=spring();
        return inputs==s.inputs&&outputs==s.outputs&&state==s.state&&per_sample.empty();
    }
    if((kind!=Kind::Law&&kind!=Kind::Arrays)||inputs.empty()||outputs.empty()||inputs.size()>kLayoutListLimit||
       outputs.size()>kLayoutListLimit||per_sample.size()>kLayoutListLimit||state.size()>kLayoutListLimit)return false;
    std::vector<std::uint32_t> all(inputs);
    all.insert(all.end(),outputs.begin(),outputs.end());
    std::vector<std::uint32_t> sorted(all);
    std::sort(sorted.begin(),sorted.end());
    if(std::adjacent_find(sorted.begin(),sorted.end())!=sorted.end()||sorted.back()>=kLayoutFeedLimit)return false;
    for(const auto feed:per_sample)if(!contains(all,feed))return false;
    std::vector<std::uint32_t> targets;
    for(const auto& [out,in]:state){
        if(!contains(outputs,out)||!contains(inputs,in)||contains(per_sample,in)||contains(targets,in))return false;
        targets.push_back(in);
    }
    return true;
}

CpuFabricDispatchTool::CpuFabricDispatchTool(
    TensorStateLibraryTool& library,std::string dll,std::string entry,
    std::uint64_t batch,std::uint32_t steps_per_loadout,
    std::uint64_t program_id):library_(&library){
    configure(std::move(dll),std::move(entry),batch,steps_per_loadout,program_id);
}
CpuFabricDispatchTool::CpuFabricDispatchTool(TensorStateLibraryTool& library,CpuLawSettings settings)
    :library_(&library){configure(std::move(settings));}
CpuFabricDispatchTool::CpuFabricDispatchTool()=default;
void CpuFabricDispatchTool::configure(std::string dll,std::string entry,
    std::uint64_t batch,std::uint32_t steps_per_loadout,std::uint64_t program_id){
    settings_.dll=std::move(dll);settings_.entry=std::move(entry);settings_.batch=batch;
    settings_.steps=steps_per_loadout;settings_.program_id=program_id;
    settings_.layout=CpuLawLayout::spring();
}
bool CpuFabricDispatchTool::configure(CpuLawSettings settings){
    if(settings.id.empty()||!settings.layout.valid())return false;
    if(settings.object_mode()&&(settings.layout.kind==CpuLawLayout::Kind::Spring||
       settings.columns.size()!=settings.layout.inputs.size()+settings.layout.outputs.size()))return false;
    for(const auto& l:settings.lookups){
        const bool image=l.kind==CpuLawLookup::Kind::Image;
        if(!settings.object_mode()||l.target.empty()||l.medium.empty()||l.at.size()!=(image?2u:1u)||
           l.grid.size()!=(image?2u:0u)||(!image&&l.rate.empty()))return false;
    }
    settings_=std::move(settings);
    return true;
}
// Saved state: the row's settings. Version 1 (magic "CFD1"): DLL path, entry name, batch, steps per loadout, program
// ID, the spring layout. Version 2 adds the row id and the layout: kind, inputs, outputs, per-sample feeds, state pairs.
// Version 3 adds the table object's field for each buffer (object mode; none otherwise). Version 4 adds the lookups:
// kind, target, medium, rate, the position fields, the grid fields, the channel.
namespace {
constexpr std::uint32_t kCpuFabricSettingsMagic=0x31444643,kCpuFabricSettingsVersion=4;
}
bool CpuFabricDispatchTool::serialize(OutputArchive& out) const{return settings_.serialize(out);}
bool CpuFabricDispatchTool::deserialize(InputArchive& in){
    auto u32=[&](std::uint32_t& v){return in.read(&v,sizeof(v));};
    auto u64=[&](std::uint64_t& v){return in.read(&v,sizeof(v));};
    auto str=[&](std::string& v,std::uint32_t limit){
        std::uint32_t n=0;
        if(!u32(n)||n>limit)return false;
        v.resize(n);
        return n==0||in.read(v.data(),n);
    };
    auto vec=[&](auto& v,std::uint64_t limit){
        std::uint64_t n=0;
        if(!u64(n)||n>limit)return false;
        v.resize(static_cast<std::size_t>(n));
        for(auto& x:v){
            std::uint64_t raw=0;
            using Element=std::decay_t<decltype(x)>;
            if(!u64(raw)||raw>(std::numeric_limits<Element>::max)())return false;
            x=static_cast<Element>(raw);
        }
        return true;
    };
    std::uint32_t magic=0,version=0;
    CpuLawSettings s;
    std::uint64_t steps=0;
    if(!u32(magic)||!u32(version)||magic!=kCpuFabricSettingsMagic||version<1||version>5)return false;
    if(version>=2&&!str(s.id,4096))return false;
    if(!str(s.dll,4096)||!str(s.entry,4096)||!u64(s.batch)||!u64(steps)||steps>(1u<<20)||!u64(s.program_id))return false;
    s.steps=static_cast<std::uint32_t>(steps);
    if(version>=2){
        std::uint32_t kind=0;std::uint64_t pairs=0;
        if(!u32(kind)||!vec(s.layout.inputs,kLayoutListLimit)||!vec(s.layout.outputs,kLayoutListLimit)||
           !vec(s.layout.per_sample,kLayoutListLimit)||!u64(pairs)||pairs>kLayoutListLimit)return false;
        s.layout.kind=static_cast<CpuLawLayout::Kind>(kind);
        s.layout.state.resize(static_cast<std::size_t>(pairs));
        for(auto& [from,to]:s.layout.state){
            std::uint64_t a=0,b=0;
            if(!u64(a)||!u64(b)||a>=kLayoutFeedLimit||b>=kLayoutFeedLimit)return false;
            from=static_cast<std::uint32_t>(a);to=static_cast<std::uint32_t>(b);
        }
    }
    if(version>=3){
        std::uint64_t n=0;
        if(!u64(n)||n>2*kLayoutListLimit)return false;
        s.columns.resize(static_cast<std::size_t>(n));
        for(auto& c:s.columns)if(!str(c,4096)||c.empty())return false;
    }
    if(version>=4){
        std::uint64_t n=0;
        if(!u64(n)||n>kLayoutListLimit)return false;
        s.lookups.resize(static_cast<std::size_t>(n));
        for(auto& l:s.lookups){
            std::uint32_t kind=0;std::uint64_t count=0;
            if(!u32(kind)||kind>1||!str(l.target,4096)||!str(l.medium,4096)||!str(l.rate,4096)||!u64(count)||count>2)
                return false;
            l.kind=static_cast<CpuLawLookup::Kind>(kind);
            l.at.resize(static_cast<std::size_t>(count));
            for(auto& c:l.at)if(!str(c,4096))return false;
            if(!u64(count)||count>2)return false;
            l.grid.resize(static_cast<std::size_t>(count));
            for(auto& c:l.grid)if(!str(c,4096))return false;
            if(!u32(l.channel))return false;
        }
    }
    if(version>=5){
        std::uint64_t n=0;
        if(!u64(n)||n>kLayoutListLimit)return false;
        s.passthrough.resize(static_cast<std::size_t>(n));
        for(auto& [output,input]:s.passthrough)if(!str(output,4096)||output.empty()||!str(input,4096)||input.empty())return false;
    }
    // A row configured from saved state (a canvas file's ROW_STATE, nodus_headless_set_row_state) runs the program it
    // names: a different program than the one loaded replaces it.
    const std::string loaded=settings_.dll+"|"+settings_.entry;
    if(!configure(std::move(s)))return false;
    if(module_&&loaded!=settings_.dll+"|"+settings_.entry)shutdown();
    open_program();
    return true;
}
void CpuFabricDispatchTool::initialize(const ToolInitContext& ctx){
    if(ctx.serialized_path&&ctx.serialized_path[0]!='\0'){
        FileInputArchive in(ctx.serialized_path);
        if(in.ok())deserialize(in);
    }
    open_program();
}
void CpuFabricDispatchTool::open_program(){
    if(module_||settings_.dll.empty()||settings_.entry.empty())return;
    module_=platform_library_open(settings_.dll.c_str());
    if(!module_)return;
    entry_=reinterpret_cast<void (*)(void**,int32_t*)>(
        platform_library_symbol(module_,settings_.entry.c_str()));
    reset_=reinterpret_cast<void (*)()>(platform_library_symbol(module_,"turing_validation_error_reset"));
    take_=reinterpret_cast<std::uint32_t (*)()>(
        platform_library_symbol(module_,"turing_validation_error_take"));
    if(!entry_||((reset_==nullptr)!=(take_==nullptr)))shutdown();
}
void CpuFabricDispatchTool::shutdown(){
    platform_library_close(module_);
    module_=nullptr;entry_=nullptr;reset_=nullptr;take_=nullptr;
}
// Object mode: buffer i is the table object's field columns[i]; `steps` serial steps, step k reading and writing
// element k of each per-sample field, each state pair carried after every step. Nothing on the stack changes.
bool CpuFabricDispatchTool::run_on_object(ToolStackContext& context){
    if(!entry_||!context.object)return false;
    const auto& object=*context.object;
    const auto& layout=settings_.layout;
    const auto batch=settings_.batch;
    const auto steps=settings_.steps;
    std::vector<std::uint32_t> slots(layout.inputs);
    slots.insert(slots.end(),layout.outputs.begin(),layout.outputs.end());
    std::vector<double*> base(slots.size());
    std::vector<std::uint8_t> sampled(slots.size());
    auto slot_of=[&](std::uint32_t feed){
        return static_cast<std::size_t>(std::find(slots.begin(),slots.end(),feed)-slots.begin());
    };
    for(std::size_t s=0;s<slots.size();s++){
        sampled[s]=contains(layout.per_sample,slots[s]);
        uint64_t count=0;
        const char* storage=nullptr;
        base[s]=static_cast<double*>(object.field(object.host,settings_.columns[s].c_str(),&count,&storage));
        const std::uint64_t want=sampled[s]?std::uint64_t(steps)*batch:batch;
        // A field may hold more than this law reads (a parameter a frame stage also reads holds a frame of copies;
        // a previous-sample column its carry after the frame): the law reads its leading values.
        if(!base[s]||!storage||std::strcmp(storage,"float64")!=0||count<want){
            std::fprintf(stderr,"CPU law %s: table field %s is not float64[>= %llu]\n",settings_.id.c_str(),
                settings_.columns[s].c_str(),static_cast<unsigned long long>(want));
            return false;
        }
    }
    // The lookups: each field resolved once, each medium mapped for the frame.
    struct Read{const double* p=nullptr;std::uint64_t count=0;};
    struct Lookup{
        const CpuLawLookup* spec=nullptr;double* target=nullptr;std::uint64_t target_count=0;
        Read at[2],grid[2],rate;
        std::uint64_t handle=0;const void* data=nullptr;bool f32=false;std::uint64_t rows=0,cols=0;
        std::uint64_t plane=0;   // an image's first element of the lookup's channel
    };
    std::vector<Lookup> lookups;
    auto field=[&](const std::string& name,Read& out){
        uint64_t count=0;const char* storage=nullptr;
        out.p=static_cast<const double*>(object.field(object.host,name.c_str(),&count,&storage));
        out.count=count;
        if(!out.p||!storage||std::strcmp(storage,"float64")!=0){
            std::fprintf(stderr,"CPU law %s: lookup field %s is not float64\n",settings_.id.c_str(),name.c_str());
            return false;
        }
        return true;
    };
    bool ok=true;
    for(const auto& l:settings_.lookups){
        Lookup k;k.spec=&l;
        Read t;
        if(!field(l.target,t)||t.count<std::uint64_t(steps)*batch){ok=false;break;}
        k.target=const_cast<double*>(t.p);k.target_count=t.count;
        for(std::size_t i=0;i<l.at.size();i++)if(!field(l.at[i],k.at[i]))ok=false;
        for(std::size_t i=0;i<l.grid.size();i++)if(!field(l.grid[i],k.grid[i]))ok=false;
        if(!l.rate.empty()&&!field(l.rate,k.rate))ok=false;
        uint64_t count=0;const char* storage=nullptr;
        const auto* h=static_cast<const std::uint64_t*>(object.field(object.host,l.medium.c_str(),&count,&storage));
        if(!h||!storage||std::strcmp(storage,"uint64")!=0){
            std::fprintf(stderr,"CPU law %s: medium field %s is not uint64\n",settings_.id.c_str(),l.medium.c_str());
            ok=false;break;
        }
        k.handle=*h;
        if(k.handle){
            NodusTensorDesc d{};
            void* data=nullptr;std::uint64_t bytes=0;
            // audio [channels, samples]; an image [channels, height, width] (its channels R, G, B, alpha) or,
            // with one channel, [height, width]
            const bool image=l.kind==CpuLawLookup::Kind::Image;
            if(nodus_tensor_describe(k.handle,&d)!=NODUS_OK||!(d.rank==2||(image&&d.rank==3))||
               (d.dtype!=NODUS_DTYPE_F32&&d.dtype!=NODUS_DTYPE_F64)||
               nodus_tensor_map(k.handle,&data,&bytes)!=NODUS_OK){
                std::fprintf(stderr,"CPU law %s: medium %s is not a rank-%s F32/F64 tensor\n",settings_.id.c_str(),
                    l.medium.c_str(),image?"2 or 3":"2");
                ok=false;break;
            }
            k.data=data;k.f32=d.dtype==NODUS_DTYPE_F32;
            k.rows=d.shape[d.rank-2];k.cols=d.shape[d.rank-1];
            if(d.rank==3)k.plane=(std::min<std::uint64_t>)(l.channel,d.shape[0]-1)*k.rows*k.cols;
        }
        if(!ok)break;
        lookups.push_back(k);
    }
    auto unmap=[&]{for(const auto& k:lookups)if(k.data)nodus_tensor_unmap(k.handle);};
    if(!ok){unmap();return false;}
    auto value=[](const Read& r,std::uint64_t element){return r.p[r.count>element?element:0];};
    auto texel=[](const Lookup& k,std::uint64_t i){
        return k.f32?double(static_cast<const float*>(k.data)[i]):static_cast<const double*>(k.data)[i];
    };
    std::vector<void*> buffers(slots.size());
    for(std::uint32_t step=0;step<steps;step++){
        const std::uint64_t element=std::uint64_t(step)*batch;
        for(const auto& k:lookups){
            double v=0;
            if(k.data&&k.spec->kind==CpuLawLookup::Kind::Image){
                const double gw=value(k.grid[0],element),gh=value(k.grid[1],element);
                const double px=std::floor(value(k.at[0],element)),ln=std::floor(value(k.at[1],element));
                if(px>=0&&ln>=0&&px<gw&&ln<gh){
                    const double W=double(k.cols),H=double(k.rows);
                    const auto x=static_cast<std::uint64_t>((std::min)(W-1,std::floor(((px+0.5)/gw)*W)));
                    const auto y=static_cast<std::uint64_t>((std::min)(H-1,std::floor(((ln+0.5)/gh)*H)));
                    v=texel(k,k.plane+y*k.cols+x);
                }
            }else if(k.data){
                const auto channel=(std::min<std::uint64_t>)(k.spec->channel,k.rows-1);
                const double i=std::floor(value(k.at[0],element)*value(k.rate,element));
                if(i>=0&&i<double(k.cols))v=texel(k,channel*k.cols+static_cast<std::uint64_t>(i));
            }
            k.target[k.target_count>element?element:0]=v;
        }
        for(std::size_t s=0;s<slots.size();s++)buffers[s]=sampled[s]?base[s]+element:base[s];
        if(reset_)reset_();
        if(layout.kind==CpuLawLayout::Kind::Arrays){
            // One batch element at a time: its inputs packed in the layout's order, its outputs back to their fields.
            const std::size_t n_in=layout.inputs.size(),n_out=layout.outputs.size();
            std::vector<double> in(n_in),out(n_out);
            for(std::uint64_t b=0;b<batch;b++){
                for(std::size_t i=0;i<n_in;i++)in[i]=static_cast<double*>(buffers[i])[b];
                reinterpret_cast<void(*)(const double*,double*)>(entry_)(in.data(),out.data());
                for(std::size_t o=0;o<n_out;o++)static_cast<double*>(buffers[n_in+o])[b]=out[o];
            }
        }else entry_(buffers.data(),nullptr);
        if(take_&&take_()){unmap();return false;}
        for(const auto& [from,to]:layout.state){
            const std::size_t f=slot_of(from);
            const double* next=base[f]+(sampled[f]?element:0);
            std::memcpy(base[slot_of(to)],next,batch*sizeof(double));
        }
    }
    unmap();
    // The outputs that are inputs unchanged: each output field takes its input field's values.
    for(const auto& [output,input]:settings_.passthrough){
        uint64_t from_count=0,to_count=0;
        const char* from_storage=nullptr;const char* to_storage=nullptr;
        const auto* from=static_cast<const double*>(object.field(object.host,input.c_str(),&from_count,&from_storage));
        auto* to=static_cast<double*>(object.field(object.host,output.c_str(),&to_count,&to_storage));
        if(!from||!to||!from_storage||!to_storage||std::strcmp(from_storage,"float64")!=0||
           std::strcmp(to_storage,"float64")!=0){
            std::fprintf(stderr,"CPU law %s: passthrough %s <- %s needs two float64 fields\n",settings_.id.c_str(),
                output.c_str(),input.c_str());
            return false;
        }
        std::memcpy(to,from,(std::min)(from_count,to_count)*sizeof(double));
    }
    return true;
}
void CpuFabricDispatchTool::execute_stack(ToolStackContext& context){
    context.succeeded=false;
    if(settings_.object_mode()){
        context.succeeded=run_on_object(context);
        return;
    }
    if(!context.stack.raw||!library_)return;
    auto& stack=*context.stack.raw;
    nodus::tensors::AbstractTensorHandle input{};
    if(!raw_stack_pop_abstract_tensor(stack,input))return;
    const auto total_started=std::chrono::steady_clock::now();
    const auto& layout=settings_.layout;
    const auto batch=settings_.batch;
    const auto steps=settings_.steps;
    const bool spring=layout.kind==CpuLawLayout::Kind::Spring;
    // A law carries its state after every step; the spring only between its own loadout steps (steps > 1), its
    // single step's feedback being the fabric's feedback stage.
    const bool carry=!spring||steps>1;
    // The leased feeds, ascending: every input and output feed, and the spring's control word.
    std::vector<std::uint32_t> feeds(layout.inputs);
    feeds.insert(feeds.end(),layout.outputs.begin(),layout.outputs.end());
    std::sort(feeds.begin(),feeds.end());
    if(spring)feeds.push_back(kSpringControlFeed);
    std::array<std::uint64_t,4> request{};
    NodusTensorDesc desc{};
    std::uint64_t status=1,elapsed_ns=0,lease_ns=0;
    if(entry_&&!feeds.empty()&&nodus_tensor_describe(input.id,&desc)==NODUS_OK&&
       desc.dtype==NODUS_DTYPE_U64&&desc.rank==1&&desc.shape[0]==request.size()&&
       nodus_tensor_read(input.id,0,request.data(),sizeof(request))==sizeof(request)&&
       request[0]&&request[1]&&request[2]==batch&&request[1]<=UINT64_MAX-feeds.back()){
        const auto lease_started=std::chrono::steady_clock::now();
        std::vector<TensorStateLibraryTool::CpuLoan> leases;
        leases.reserve(feeds.size());
        std::vector<double*> feed_data(feeds.size(),nullptr);
        std::uint32_t row_stride=0;
        bool admitted=true;
        for(std::size_t j=0;j<feeds.size();j++){
            const auto i=feeds[j];
            const bool control=spring&&i==kSpringControlFeed;
            const bool sampled=contains(layout.per_sample,i);
            bool writable=contains(layout.outputs,i);
            if(carry)for(const auto& pair:layout.state)if(pair.second==i)writable=true;
            auto lease=library_->borrow_cpu(request[0],request[1]+i,writable);
            const auto expected=control?sizeof(std::uint32_t):(sampled?std::uint64_t(steps):1)*batch*sizeof(double);
            if(!lease||lease.bytes()<expected){
                std::fprintf(stderr,"CPU fabric lease refused base=%llu feed=%llu bytes=%zu expected=%llu\n",
                    static_cast<unsigned long long>(request[1]),
                    static_cast<unsigned long long>(i),lease.bytes(),
                    static_cast<unsigned long long>(expected));
                admitted=false;break;
            }
            if(control){
                if(steps>1){
                    if(lease.bytes()<2*sizeof(std::uint32_t)){
                        admitted=false;break;
                    }
                    row_stride=static_cast<const std::uint32_t*>(lease.data())[1];
                    if(row_stride<3||row_stride>batch){admitted=false;break;}
                }
            }else feed_data[j]=static_cast<double*>(lease.data());
            leases.push_back(std::move(lease));
        }
        lease_ns=static_cast<std::uint64_t>(std::chrono::duration_cast<
            std::chrono::nanoseconds>(std::chrono::steady_clock::now()-lease_started).count());
        auto feed=[&](std::uint32_t i){
            return feed_data[static_cast<std::size_t>(std::lower_bound(feeds.begin(),feeds.end(),i)-feeds.begin())];
        };
        if(admitted){
            // Buffers in the law's order: its inputs, then its outputs.
            std::vector<std::uint32_t> slots(layout.inputs);
            slots.insert(slots.end(),layout.outputs.begin(),layout.outputs.end());
            std::vector<double*> base(slots.size());
            std::vector<std::uint8_t> sampled(slots.size());
            for(std::size_t s=0;s<slots.size();s++){
                base[s]=feed(slots[s]);sampled[s]=contains(layout.per_sample,slots[s]);
            }
            std::vector<void*> buffers(slots.size());
            const auto started=std::chrono::steady_clock::now();
            std::uint32_t validation=0;
            for(std::uint32_t step=0;step<steps;step++){
                if(spring&&steps>1){
                    auto* position=static_cast<const double*>(feed(17));
                    const auto* left=static_cast<const double*>(feed(5));
                    const auto* right=static_cast<const double*>(feed(6));
                    const auto* up=static_cast<const double*>(feed(7));
                    const auto* down=static_cast<const double*>(feed(8));
                    auto* neighbor_left=feed(11);
                    auto* neighbor_right=feed(12);
                    auto* neighbor_up=feed(13);
                    auto* neighbor_down=feed(14);
                    for(std::uint64_t lane=0;lane<batch;lane++){
                        neighbor_left[lane]=left[lane]!=0&&lane>=3?
                            position[lane-3]:0;
                        neighbor_right[lane]=right[lane]!=0&&lane+3<batch?
                            position[lane+3]:0;
                        neighbor_up[lane]=up[lane]!=0&&lane>=row_stride?
                            position[lane-row_stride]:0;
                        neighbor_down[lane]=down[lane]!=0&&lane+row_stride<batch?
                            position[lane+row_stride]:0;
                    }
                }
                const std::uint64_t element=std::uint64_t(step)*batch;
                for(std::size_t s=0;s<slots.size();s++)buffers[s]=sampled[s]?base[s]+element:base[s];
                if(reset_)reset_();
                entry_(buffers.data(),nullptr);
                validation=take_?take_():0;
                if(validation)break;
                if(carry)for(const auto& [from,to]:layout.state){
                    const double* next=feed(from);
                    if(contains(layout.per_sample,from))next+=element;
                    std::memcpy(feed(to),next,batch*sizeof(double));
                }
            }
            elapsed_ns=static_cast<std::uint64_t>(std::chrono::duration_cast<
                std::chrono::nanoseconds>(std::chrono::steady_clock::now()-started).count());
            status=validation?2:0;
        }else status=3;
    }
    const auto total_ns=static_cast<std::uint64_t>(std::chrono::duration_cast<
        std::chrono::nanoseconds>(std::chrono::steady_clock::now()-total_started).count());
    if(status==0)library_->record_work_completion(
        TensorStateLibraryTool::ExecutionApi::Cpu,0,settings_.program_id,request[2],
        lease_ns,elapsed_ns,total_ns);
    const std::uint64_t shape[1]={9};
    const std::array<std::uint64_t,9> receipt{
        status,UINT64_MAX,request[2],elapsed_ns,request[3],request[1],lease_ns,total_ns,
        status==0?steps:0};
    const auto output=nodus::mint_blank_or_create(context,0,NODUS_DTYPE_U64,1,shape);
    if(!output||nodus_tensor_write(output,0,receipt.data(),sizeof(receipt))!=sizeof(receipt)||
       !raw_stack_push_abstract_tensor(stack,{output})){
        if(output)nodus_tensor_destroy(output);
        raw_stack_push_abstract_tensor(stack,input);return;
    }
    context.succeeded=true;
}

} // namespace nodus::gpu

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new nodus::gpu::CpuFabricDispatchTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* tool) { delete tool; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
