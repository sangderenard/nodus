#pragma once
// A placed volunteer work row using the existing authenticated Nodus Link.
// One lane per authenticated peer connection. The library assigns the work;
// this transport never selects from its queue.
// WorkItem/WorkOutputs retain the existing typed bulk and loan wire formats.
#include "nodus_link_contracts.h"
#include "nodus_link_jobs.h"
#include "gpu_work_row_tool.h"

namespace nodus::link {
class LibraryVolunteerLane final : public ITool {
public:
    using Library=gpu::TensorStateLibraryTool;
    using Slot=std::array<std::uint64_t,gpu::VolunteerSlots::kWords>;
    // The native owner identifies the allowed program and prepares only its
    // authorized inputs/results. Result admission must validate the output
    // type, extent and provenance before committing the presentation product.
    using Prepare=std::function<std::optional<WorkItem>(const Slot&)>;
    using Admit=std::function<bool(const Slot&,const WorkOutputs&)>;
    using Authorize=std::function<bool(const Slot&)>;

    LibraryVolunteerLane(Library& library,ContractRouter& router,BulkMux& bulk,
        std::uint64_t host,std::uint64_t target,std::uint64_t program,Prepare prepare,Admit admit,
        std::chrono::milliseconds timeout=std::chrono::seconds(30))
        :library_(library),router_(router),bulk_(bulk),host_(host),target_(target),program_(program),
         prepare_(std::move(prepare)),admit_(std::move(admit)),timeout_(timeout),
         peer_(router_,host_,[this](const Loan& loan){send_inputs(loan);}){}
    ~LibraryVolunteerLane() override{shutdown();}
    void set_authorize(Authorize authorize){authorize_=std::move(authorize);}
    const char* id_cstr() const noexcept override{return "nodus.link.volunteer.lane";}
    const char* name_cstr() const noexcept override{return "Assigned remote volunteer";}
    void initialize(const ToolInitContext&) override{}
    // The enclosing native session calls enroll after settings, shader
    // capability and program qualification on the authenticated link.
    bool enroll(){
        if(!host_ || host_!=router_.link().account() || !program_ || !prepare_ || !admit_ || router_.link().closed() || timeout_.count()<=0)return false;
        return enrolled_=library_.set_remote_worker_ready(target_,true);
    }
    void shutdown() override {
        if(enrolled_)library_.set_remote_worker_ready(target_,false);
        enrolled_=false;
    }
    bool idle() const noexcept{return !active_ && !finished_;}
    void tick(double,HostAPI&) override{}
    void render(RenderContext&) override{}
    int32_t port_count() const override{return 2;}
    ToolPortSpec port_spec(int32_t pin) const override {
        if(pin==0)return {ToolPortKind::Argument,1};
        if(pin==1)return {ToolPortKind::Return,1};
        return {};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        poll();
        if(!context.stack.raw)return;
        nodus::tensors::AbstractTensorHandle batch{};
        if(!raw_stack_peek_abstract_tensor(*context.stack.raw,batch))return;
        NodusTensorDesc desc{};
        if(nodus_tensor_describe(batch.id,&desc)!=NODUS_OK || desc.dtype!=NODUS_DTYPE_U64 || desc.rank!=2 ||
           desc.shape[1]!=gpu::VolunteerSlots::kWords || !desc.shape[0])return;
        Slot slot{};
        for(std::uint64_t i=0;i<desc.shape[0];++i) {
            const auto offset=i*sizeof(slot);
            if(nodus_tensor_read(batch.id,offset,slot.data(),sizeof(slot))!=sizeof(slot))return;
            if(slot[0]==gpu::VolunteerSlots::kNull && finished_) {
                if(nodus_tensor_write(batch.id,offset,finished_->data(),sizeof(slot))!=sizeof(slot))return;
                finished_.reset();
                continue;
            }
            if(slot[0]!=gpu::VolunteerSlots::kWork || slot[6]!=target_ || slot[7]!=program_)continue;
            if(active_ || finished_)continue;
            if(enrolled_ && authorize_ && !authorize_(slot)) {
                const auto denied=receipt(slot,Library::kTerminalWorkFailure);
                if(nodus_tensor_write(batch.id,offset,denied.data(),sizeof(slot))!=sizeof(slot))return;
                continue;
            }
            if(!enrolled_ || !start(slot)) {
                const auto failed=receipt(slot,4);
                if(nodus_tensor_write(batch.id,offset,failed.data(),sizeof(slot))!=sizeof(slot))return;
            } else {
                const Slot empty{};
                if(nodus_tensor_write(batch.id,offset,empty.data(),sizeof(slot))!=sizeof(slot))return;
            }
        }
    }
private:
    struct Active {
        Slot slot{};
        Loan loan{};
        std::optional<WorkItem> item;
        std::optional<WorkOutputs> output;
        std::optional<Result> result;
        std::chrono::steady_clock::time_point begun;
        bool accepted=false;
    };
    static bool same_loan(const Loan& a,const Loan& b) {
        return a.generation==b.generation && a.host==b.host && a.work.id==b.work.id && a.work.engine==b.work.engine &&
            a.work.revision==b.work.revision && a.work.payload==b.work.payload && a.deadline==b.deadline;
    }
    Slot receipt(const Slot& slot,std::uint64_t status,std::uint64_t elapsed=0) const {
        return {gpu::VolunteerSlots::kReceipt,status,target_-1,slot[3],elapsed,slot[4],slot[2],0,0,status?0ull:1ull};
    }
    bool start(const Slot& slot) {
        auto item=prepare_(slot);
        if(!item || item->id!=slot[4] || item->definition!=slot[7] || item->card!=slot[1]) {
            shutdown();return false;
        }
        const auto now=std::chrono::steady_clock::now();
        Loan loan{{slot[4],slot[1],slot[7],slot[4]},++generation_,host_,std::uint64_t(timeout_.count())};
        active_=Active{slot,loan,std::move(item),{},{},now,false};
        return true;
    }
    void send_inputs(const Loan& loan) {
        if(!active_ || !same_loan(active_->loan,loan) || !active_->item)return;
        bulk_.send(BulkStreamKind::WorkItem,active_->item->id,encode_work(*active_->item));
        active_->item.reset();
        active_->accepted=true;
    }
    void poll() {
        router_.link().poll();
        if(router_.link().closed())shutdown();
        if(!active_)return;
        const auto now=std::chrono::steady_clock::now();
        if(!enrolled_ || now-active_->begun>=timeout_) {
            // A timed-out or departed device must return the ordinary failed
            // receipt to the owning library, which can reassign its work.
            shutdown();finished_=receipt(active_->slot,4);active_.reset();return;
        }
        bulk_.pump();
        const auto exchange=peer_.exchange(&active_->loan);
        if(exchange.has_result && active_->accepted && same_loan(exchange.result.loan,active_->loan))
            active_->result=exchange.result;
        TypedStream stream;
        while(bulk_.take(BulkStreamKind::Outputs,stream)) {
            WorkOutputs output;
            if(active_->accepted && stream.id==active_->loan.work.id && decode_outputs(stream.bytes,output) && output.id==stream.id)
                active_->output=std::move(output);
        }
        if(!active_->result || !active_->output)return;
        const bool accepted=active_->result->payload==0 && active_->output->status==0 && admit_(active_->slot,*active_->output);
        const auto elapsed=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(now-active_->begun).count());
        peer_.receipt(active_->loan.generation,accepted);
        finished_=receipt(active_->slot,accepted?0:4,elapsed);
        if(!accepted)shutdown();
        active_.reset();
    }
    Library& library_;
    ContractRouter& router_;
    BulkMux& bulk_;
    std::uint64_t host_,target_,program_,generation_{};
    Prepare prepare_;
    Admit admit_;
    Authorize authorize_;
    std::chrono::milliseconds timeout_;
    LinkHostPeer peer_;
    bool enrolled_=false;
    std::optional<Active> active_;
    std::optional<Slot> finished_;
};
} // namespace nodus::link
