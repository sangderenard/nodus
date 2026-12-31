#pragma once
// Native wiring for engine_toy/cable_projection_board.py. No graph calls. All
// inputs are borrowed for this turn, the one returned tensor belongs to the caller.
#include "tensor_state_library_tool.h"
#include "value_types.h"
#include <Eigen/Core>
#include <algorithm>
#include <array>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <utility>

namespace nodus::house {
class CableProjectionBoard {
    using Library = gpu::TensorStateLibraryTool;
    using U = std::uint64_t;
    using Clock = std::chrono::steady_clock;
    using Matrix = Eigen::Matrix<double,Eigen::Dynamic,3,Eigen::RowMajor>;
    using Handle = tensors::AbstractTensorHandle;
    static void require(bool ok,const char* message) {
        if(!ok) throw std::runtime_error(message);
    }
    struct Lease {
        U id=0;
        Lease()=default;
        Lease(const Lease&)=delete;
        ~Lease(){if(id)nodus_tensor_destroy(id);}
        U create(U rows,U cols=0) {
            U shape[]={rows,cols};
            id=nodus_tensor_create(NODUS_DTYPE_F64,cols?2:1,shape);
            require(id!=0,"cable tensor allocation");
            return id;
        }
        U release(){return std::exchange(id,0);}
    };
    struct Mapping {
        U id;
        double* data;
        Mapping(const Mapping&)=delete;
        Mapping(U tensor,U elements):id(tensor){
            void* p=nullptr;U bytes=0;
            require(nodus_tensor_map(id,&p,&bytes)==NODUS_OK,"cable tensor mapping");
            if(!p||bytes<elements*sizeof(double)){
                nodus_tensor_unmap(id);throw std::runtime_error("short cable tensor");
            }
            data=static_cast<double*>(p);
        }
        ~Mapping(){nodus_tensor_unmap(id);}
    };
    static U rows(U id,U width) {
        NodusTensorDesc desc{};
        require(nodus_tensor_describe(id,&desc)==NODUS_OK && desc.dtype==NODUS_DTYPE_F64 &&
                desc.rank==(width?2:1) && (!width||desc.shape[1]==width),"cable column shape");
        return desc.shape[0];
    }
    static U resized(U src,U n,U cap,U width,bool split,double padding,Lease& storage) {
        if(n==cap && !split)return src;
        auto id=storage.create(cap,split?0:width);
        Mapping dst(id,cap*width);
        auto bytes=n*width*sizeof(double);
        require(nodus_tensor_read(src,0,dst.data,bytes)==std::int64_t(bytes),"read cable column");
        std::fill(dst.data+n*width,dst.data+cap*width,padding);
        return id;
    }

public:
    // The program is the Fabricator contract ID. Two builds of the same
    // entry can have different shapes and must never share a timing window.
    struct Throw {U program,capacity; ITool* chip; bool split;};
    struct Receipt {U program=0,output=0,elapsed_ns=0;};
    explicit CableProjectionBoard(Library& library):library_(library) {
        axes_.create(3,1);
        const double ones[]={1,1,1};
        require(nodus_tensor_write(axes_.id,0,ones,sizeof(ones))==sizeof(ones),"cable axes");
    }
    void fit(Throw t) {
        require(t.program&&t.capacity&&t.chip&&t.chip->tensor_role()==ToolTensorRole::Borrower
             && t.chip->port_count()==2 && t.chip->port_spec(0).kind==ToolPortKind::Argument
             && t.chip->port_spec(1).kind==ToolPortKind::Return
             && t.chip->port_spec(0).count==(t.split?6:5)
             && t.chip->port_spec(1).count==(t.split?3:1)
             && t.chip->id()==(t.split?"imported.cable_link_projection.llvm":"imported.cable_projection.llvm"),
             "unmatched cable row");
        for(const auto& k:throws_)require(t.program!=k.program,"duplicate cable route");
        throws_.push_back(t);
    }
    // Only whole jobs fit. Unmeasured sizes start with the smallest fitting
    // chip. The test station can address one specific throw during calibration.
    const Throw* select(U n,U requested=0) const {
        if(!n)return nullptr;
        const Throw* best=nullptr;
        U fastest=0;
        for(const auto& t:throws_){
            if(t.capacity<n)continue;
            if(requested){if(t.program==requested)return &t;continue;}
            auto m=library_.work_performance(Library::ExecutionApi::Cpu,0,t.program,n);
            const auto ns=m&&m->samples?m->average_total_ns:0;
            if(!best || (ns&&(!fastest||ns<fastest)) || (ns==fastest&&t.capacity<best->capacity)){
                best=&t;fastest=ns;
            }
        }
        return best;
    }
    Receipt project(U delta,U rest,U enabled,U mobility,U requested=0){
        const U n=rows(delta,3);
        require(rows(rest,1)==n&&rows(enabled,1)==n&&rows(mobility,1)==n,"mixed cable sizes");
        if(!n)return {};
        const auto* t=select(n,requested);
        require(t,"no fitting whole-batch cable row");
        const auto start=Clock::now();
        const auto result=execute(*t,n,delta,rest,enabled,mobility);
        const auto ns=U(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count());
        library_.record_work_completion(Library::ExecutionApi::Cpu,0,t->program,n,0,ns,ns);
        return {t->program,result,ns};
    }
private:
    U execute(const Throw& t,U n,U d,U r,U o,U m){
        const U cap=t.capacity;
        std::array<Lease,6> feed;
        std::array<U,6> input{};
        if(t.split){
            for(int j=0;j<3;++j)input[j]=feed[j].create(cap);
            Mapping delta(d,3*n);
            for(int j=0;j<3;++j){
                Mapping x(input[j],cap);
                Eigen::Map<Eigen::VectorXd>(x.data,n)=Eigen::Map<const Matrix>(delta.data,n,3).col(j);
                std::fill(x.data+n,x.data+cap,0.);
            }
        }else{
            input[0]=resized(d,n,cap,3,false,0.,feed[0]);input[4]=axes_.id;
        }
        input[t.split?5:1]=resized(r,n,cap,1,t.split,0.,feed[1+2*t.split]);
        input[t.split?3:2]=resized(o,n,cap,1,t.split,0.,feed[2+2*t.split]);
        input[t.split?4:3]=resized(m,n,cap,1,t.split,1.,feed[3+2*t.split]);
        std::unique_ptr<RawStackFrame,decltype(&raw_stack_destroy_frame)> frame(
            new RawStackFrame{},raw_stack_destroy_frame);
        require(raw_stack_init_frame(*frame,1024),"cable stack");
        for(int i=0;i<(t.split?6:5);++i)
            require(raw_stack_push_abstract_tensor(*frame,Handle{input[i]}),"cable input");
        ToolStackContext ctx{};ctx.stack.raw=frame.get();
        t.chip->execute_stack(ctx);
        require(ctx.succeeded,"programmed cable row refused packet");
        std::array<Lease,3> out;
        for(int j=0;j<(t.split?3:1);++j){
            Handle h{};
            require(raw_stack_pop_abstract_tensor(*frame,h)&&h.id&&
                    std::find(input.begin(),input.end(),h.id)==input.end(),"missing or aliased cable output");
            out[j].id=h.id;
        }
        require(!frame->byte_count,"residual cable stack");
        for(int j=0;j<(t.split?3:1);++j)
            require(rows(out[j].id,t.split?0:3)==cap,"short cable output");
        if(!t.split&&n==cap)return out[0].release();
        Lease correction;correction.create(n,3);
        Mapping dst(correction.id,n*3);
        if(t.split){
            for(int j=0;j<3;++j){
                Mapping x(out[j].id,cap);
                Eigen::Map<Matrix>(dst.data,n,3).col(j)=Eigen::Map<const Eigen::VectorXd>(x.data,n);
            }
        }else{
            const U bytes=n*3*sizeof(double);
            require(nodus_tensor_read(out[0].id,0,dst.data,bytes)==std::int64_t(bytes),"trim cable padding");
        }
        return correction.release();
    }
    Library& library_;
    std::vector<Throw> throws_;
    Lease axes_;
};
} // namespace nodus::house

