#pragma once
// The row's source: module_library/source/tools/tensor_state_library.cpp.
#include "tensor_state_library.h"
#include "law_worker.h"
#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "mem_backend_opengl.h"
#include "opengl_device_identity.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <tuple>
#include <utility>
#include <chrono>
#include <iterator>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace nodus::gpu {

// FIFO-facing tensor library row. Both inputs and the receipt are abstract
// tensor tokens, so ordinary Nodus table edges own sequencing and backpressure.
// No raw Vulkan handle is published through a graph edge.
class TensorStateLibraryTool final : public ITool {
public:
    explicit TensorStateLibraryTool(
        std::uint64_t ram_budget_bytes=1024ull*1024*1024,
        std::vector<std::uint64_t> device_budget_bytes={},
        bool include_gpu=true)
        :ram_budget_(ram_budget_bytes),
         device_budget_bytes_(std::move(device_budget_bytes)),
         include_gpu_(include_gpu){}
    // No-argument construction is the defaults above (a row made with no saved settings); configure() or the saved
    // state (serialize/deserialize) gives it its budgets before initialize() opens the library.
    void configure(std::uint64_t ram_budget_bytes,
                   std::vector<std::uint64_t> device_budget_bytes,bool include_gpu);
    bool serialize(OutputArchive& out) const override;
    bool deserialize(InputArchive& in) override;
    enum class Operation : std::uint64_t {
        Card=1, Put=2, Remove=3, Status=4, ChooseResident=5,
        Pin=6, Unpin=7, Write=8, WriteRegion=9, Scatter=10, Allocate=11,
        Level=12, Route=13, Budget=14
    };
    enum class Result : std::uint64_t {
        Ok=0, Invalid=1, CardUnknown=2, Quota=3, StateConflict=4,
        DeviceUnavailable=5, LibraryUnavailable=6, NoCandidate=7
    };
    static constexpr std::size_t kRequestWords=12, kReceiptWords=32;
    static constexpr std::uint64_t kCpuTarget = UINT64_MAX;
    static constexpr std::uint64_t kCardProgramQuota = 1;
    // A placed volunteer lane identifies a transport device, not a Vulkan bank.
    static constexpr std::uint64_t kRemoteTargetBase=std::uint64_t{1}<<63;
    static constexpr bool remote_target(std::uint64_t target) noexcept {
        return target>=kRemoteTargetBase && target!=kCpuTarget;
    }
    // Law workers (nodus.law.worker), targets kLawTargetBase + n. They share no memory with this row, so what one is sent on
    // its port "law_<n>_work" carries its tensors (include/nodus_work_records.h), and it is the same whether the port's
    // cable stays in this canvas or crosses to another instance. Their answers come in on any order port.
    static constexpr std::uint64_t kLawTargetBase=std::uint64_t{1}<<62;
    static constexpr bool law_target(std::uint64_t target) noexcept {
        return target>=kLawTargetBase && target<kRemoteTargetBase;
    }
    // Request U64[12]: op, card, process, address, RAM quota, GPU0 quota,
    // GPU1 quota, GPU2 quota, flags, reserved... . A Card with flag
    // kCardProgramQuota takes program and GPU quota in words 9 and 10,
    // reserving the quota on its one verified eligible physical target.
    // Put reads its second
    // Argument port as an ordinary typed tensor. ChooseResident takes U64[N,2]
    // candidate rows {base_address, field_count}, device in request[5], and
    // selects the warmest admissible candidate; equal scores keep FIFO order.
    // Pin and Unpin use address in request[3], device in request[5], and
    // reserve/release that card's GPU quota. Write is Put for an address not yet held, and otherwise copies the
    // payload's bytes over the held state, which must be the card's and of the same size. Other operations ignore
    // payload. WriteRegion uses request[4] as a byte offset into an existing
    // fixed-size state and writes only the payload's extent. Scatter takes
    // request[4] global linear indices, each naming a value of request[5]
    // bytes. The payload contains U64[count] indices followed by their packed
    // values; overlapping indices use the last value in FIFO order.
    // Allocate reserves a U8 state of request[4] bytes without an initial payload.
    //
    // A request may also arrive as one token on the table's Input row, a request packet: a U8[96+n] tensor whose
    // first 96 bytes are the U64[12] request and whose n remaining bytes are its payload (a U8[n] tensor). A machine
    // sending its states on the same wire as its work has them applied in the order it sent them, before the work
    // that reads them. A packet's result leaves on the "settled" pin as {card, address, 0, result}.
    //
    // Level, Route and Budget are taken as request packets only, and need no card. They set the numbers that orders are
    // cut and routed by, on the running row, and are saved with it. They hold for a law and for a program that travels in
    // batches and has levels (configure_program_levels); "a law" below is either:
    //   Level  request[3] a law's program (0: every law), request[4] the level its orders are stripped to now (0: whole).
    //          An order is stripped no further than its own work packet allows or its law's record lists.
    //   Route  request[4] names the number and request[5] is its value (RouteNumber): 1 trial, 2 at once, 3 patience in
    //          ms, all with request[3] 0; 4 lean, with request[3] the worker's target; 5 look again, with request[3]
    //          0: after this many orders in a row that passed a worker over, or were cut for the budget, one goes the
    //          other way to measure it afresh (0: never). Trial, lean and look again hold for every worker the library
    //          chooses among; at once and patience for law workers.
    //   Budget request[3] a law's program (0: every law), request[4] the time in ns an order of it should be back in
    //          (0: none). Under a budget the library strips by itself: an order whose worker's answers say it would be
    //          back later is cut one level further, and so on, within what Level, its work packet and its law allow.
    //          When the worker is quick enough again its orders leave whole again; if it was the worker that was slow, not
    //          the number out, that is found by looking again (Route 5).
    // Each settles as {card, request[3], 0, Ok or Invalid}.
    const char* id_cstr() const noexcept override {return "nodus.tensor.state.library";}
    const char* name_cstr() const noexcept override {return "Tensor state library";}
    ToolCaps caps() const override;
    int32_t port_count() const override {return 3;}
    ToolPortSpec port_spec(int32_t index) const override {
        if(index==0||index==1)return {ToolPortKind::Argument,1};
        if(index==2)return {ToolPortKind::Return,1};
        return {};
    }
    void initialize(const ToolInitContext&) override;
    void shutdown() override;
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    void execute_stack(ToolStackContext&) override;

    // The volunteer cycle (case a11b5c9b1be74c9b9fb684790f7fd5a3): "the state library on a table that outputs work
    // and inputs state returns from the work". Besides its U64[12] requests the row takes, on its table's Input row:
    //   U64[8] work packet {card, base, invocations, work id, Y invocations, target, program, level}: queued (rule 3);
    //   U64[7] (no level word) is level 0: the work is never stripped. The level word is the adaptive ceiling, or a
    //   fixed level when kFixedWorkLevel is set (gpu_work_row_tool.h). Both are bounded by the program's levels;
    //   U64[6] (no program word) is program 0, any job on the target device;
    //   U64[N,12] batch (gpu_work_row_tool.h VolunteerSlots): each receipt slot finishes its work, or re-queues it
    //   when it failed (rule 2: retry, no re-checking); each null slot is filled with queued work, its target kept
    //   when set ahead of time and otherwise chosen by the library's metrics (rule 1).
    // Empty batches come from the tensor mint on the row's own port "blank"; a batch with nothing left to carry goes
    // back on "spent". At most one batch leaves per step, on the table's Output row, to the work table.
    // A placed optical backplane can give each worker its own return port.
    // An empty list keeps the single circulating Output row.
    void configure_worker_ports(std::vector<std::uint64_t> targets);
    // The session-owned authenticated adapter enrolls or withdraws its placed
    // lane. An outstanding loan still settles on its ordinary receipt FIFO.
    bool set_remote_worker_ready(std::uint64_t target,bool ready);
    // The library is one closed board: besides its Input row it takes work packets, request packets and returning
    // batches on its own named order ports (after "settled"), each drained in port order before the stack.
    void configure_order_ports(std::vector<std::string> names);
    // Optional reply per named order input; unlisted orders keep the original settled port.
    bool configure_order_replies(std::map<std::size_t,std::string> replies);
    // The installed work rows define which targets accept a program.
    // An unlisted program retains the legacy all-worker contract.
    void configure_program_targets(std::map<std::uint64_t,std::vector<std::uint64_t>> targets);
    // The native session may narrow a placed program after verifying the
    // actual devices. Empty eligibility represents no verified worker.
    bool restrict_program_targets(std::uint64_t program,std::vector<std::uint64_t> targets);
    // The laws law workers run for this library: program id, and its buffers in the law's own order. A work packet's base is
    // the address of the first input; the other inputs and then the outputs follow it, one address each. A program is
    // offered only to the law targets program_targets names for it. `at_once` orders may be out at one worker; one not
    // answered in `patience_ms` is sent again, to another worker where there is one, and whichever answer is first counts.
    struct Law {
        std::uint64_t program=0;
        std::vector<work::LawBuffer> inputs,outputs;
        // Its levels, as the workers' own records list them (law_worker.h LawLevel): which inputs each reads and which
        // outputs it writes. The entry's name is the worker's to know and is not kept here.
        std::vector<work::LawLevel> levels;
    };
    bool configure_laws(std::vector<Law> laws,std::uint32_t at_once=64,std::uint32_t patience_ms=10000);
    // The programs that travel in batches and can be run stripped: program -> how many levels its workers have. The batch
    // slot carries the level an order is to run at and its receipt the one it ran at, which is what its time is kept
    // under: a worker that cannot strip an order runs more of it and says so. What a level drops is the worker's to say.
    bool configure_program_levels(std::map<std::uint64_t,std::uint64_t> levels);
    // The numbers a Level or Route request sets, for a builder to set and anyone to read back.
    //   Trial       orders out at once at a law worker that has not yet answered this work (1): it is measured before it
    //               is trusted. Beyond them it gets an order only when no measured worker can take it
    //   AtOnce      orders out at once at any one law worker (configure_laws' at_once)
    //   PatienceMs  an order not answered in this long is sent again (configure_laws' patience_ms)
    //   Lean        per law worker, the weight on its expected wait when workers are compared, per mille (1000): below
    //               1000 it is preferred, above it avoided
    enum class RouteNumber : std::uint64_t { Trial=1, AtOnce=2, PatienceMs=3, Lean=4, LookAgain=5 };
    bool set_level(std::uint64_t program,std::uint64_t level);
    std::uint64_t level_now(std::uint64_t program) const;
    bool set_route(std::uint64_t target,RouteNumber which,std::uint64_t value);
    bool set_budget(std::uint64_t program,std::uint64_t ns);
    std::uint64_t budget_now(std::uint64_t program) const;
    // What the library knows of one worker for one law, or one program with levels, at one level: the numbers the choice of
    // worker is made from. Said on the "workers" port (a library with either has it, after its other ports) each time an
    // answer changes them; what nobody takes is dropped.
    struct WorkerState {
        std::uint64_t target=0,program=0,level=0;
        std::uint64_t out=0;        // orders out at that worker now
        std::uint64_t samples=0;    // answers the next three are worked out from, the newest eight at most
        std::uint64_t alone_ns=0;   // an order's time out and back with none ahead of it there: the trip and the work
        std::uint64_t each_ns=0;    // what every order already out there adds to that
        std::uint64_t work_ns=0;    // of an answer's time, the worker's own
        std::uint64_t wait_ns=0;    // so one more order sent now is expected back in this long
        std::uint64_t level_now=0;  // the level this program's orders are stripped to now
        std::uint64_t lean=1000;    // the weight on wait_ns when workers are compared, per mille
        std::uint64_t silent=0;     // 1 while the worker is passed over for leaving work unanswered
        std::uint64_t budget_ns=0;  // the time an order of this program should be back in; 0: none
    };
    static_assert(sizeof(WorkerState)==13*sizeof(std::uint64_t));
    // Settled: each finished work packet {card, base, work id, status} (status 0 done, otherwise the terminal
    // failure), and each request packet's {card, address, 0, result}, for whoever ordered it.
    using Settled = std::array<std::uint64_t,4>;
    int32_t settled_pin() const {return 2+static_cast<int32_t>(worker_ports_.size());}
    int32_t workers_pin() const {
        return laws_.empty() && batch_levels_.empty()?-1:3+static_cast<int32_t>(worker_ports_.size()+order_ports_.size()+order_replies_.size());
    }
    int32_t row_port_count() const override {
        return 3+static_cast<int32_t>(worker_ports_.size()+order_ports_.size()+order_replies_.size())+(laws_.empty() && batch_levels_.empty()?0:1);
    }
    ToolRowPort row_port(int32_t index) const override {
        if(index==0)return ToolRowPort{ToolPortKind::Argument,0.0f,0.5f,"blank",8};
        if(index==1)return ToolRowPort{ToolPortKind::Return,1.0f,0.5f,"spent",8};
        if(index>=2&&static_cast<std::size_t>(index-2)<worker_ports_.size())
            return ToolRowPort{ToolPortKind::Return,1.0f,(index-1.f)/(worker_ports_.size()+1),worker_ports_[index-2].c_str(),8};
        if(index==settled_pin())return ToolRowPort{ToolPortKind::Return,1.0f,0.95f,"settled",sizeof(Settled)};
        if(index>settled_pin()&&static_cast<std::size_t>(index-settled_pin()-1)<order_ports_.size())
            return ToolRowPort{ToolPortKind::Argument,0.0f,
                               (index-settled_pin()+0.f)/(order_ports_.size()+1),
                               order_ports_[index-settled_pin()-1].c_str(),8};
        const auto first_reply=settled_pin()+1+static_cast<int32_t>(order_ports_.size());
        if(index>=first_reply && static_cast<std::size_t>(index-first_reply)<order_replies_.size()) {
            auto reply=order_replies_.begin();
            std::advance(reply,index-first_reply);
            return ToolRowPort{ToolPortKind::Return,1.0f,.9f,reply->second.c_str(),sizeof(Settled)};
        }
        if(index==workers_pin())return ToolRowPort{ToolPortKind::Return,1.0f,.99f,"workers",sizeof(WorkerState)};
        return ToolRowPort{};
    }
    struct CycleCounts {
        std::uint64_t queued=0,outstanding=0,completed=0,retried=0,batches_in_hand=0;
        std::array<std::uint64_t,4> completed_by_device{};  // by the receipt's device word (first four devices)
        std::uint64_t completed_by_cpu = 0;
        std::uint64_t failed = 0;
    };
    // A failed sequence may have written state in an earlier stage.
    static constexpr std::uint64_t kTerminalWorkFailure = 5;
    CycleCounts cycle_counts() const;

    class GpuLoan {
    public:
        GpuLoan()=default;
        GpuLoan(TensorStateLibraryTool* owner,std::uint64_t card,
                std::size_t device,std::uint64_t bytes,
                TensorStateLibrary::GpuLease lease) noexcept
            :owner_(owner),card_(card),device_(device),bytes_(bytes),
             lease_(std::move(lease)){}
        GpuLoan(const GpuLoan&)=delete;
        GpuLoan& operator=(const GpuLoan&)=delete;
        GpuLoan(GpuLoan&& other) noexcept { *this=std::move(other); }
        GpuLoan& operator=(GpuLoan&& other) noexcept {
            if(this!=&other){reset();owner_=std::exchange(other.owner_,nullptr);
                card_=other.card_;device_=other.device_;bytes_=other.bytes_;
                lease_=std::move(other.lease_);}return *this;
        }
        ~GpuLoan(){reset();}
        void* handle() const noexcept {return lease_.handle();}
        std::size_t bytes() const noexcept {return lease_.bytes();}
        std::size_t offset() const noexcept {return lease_.offset();}
        std::size_t resident_origin() const noexcept {return lease_.resident_origin();}
        explicit operator bool() const noexcept {return static_cast<bool>(lease_);}
        void reset() noexcept;
    private:
        TensorStateLibraryTool* owner_=nullptr;
        std::uint64_t card_=0,bytes_=0;
        std::size_t device_=0;
        TensorStateLibrary::GpuLease lease_;
    };
    class CpuLoan {
    public:
        CpuLoan()=default;
        CpuLoan(TensorStateLibrary::CpuLease lease) noexcept
            :lease_(std::move(lease)){}
        CpuLoan(const CpuLoan&)=delete;
        CpuLoan& operator=(const CpuLoan&)=delete;
        CpuLoan(CpuLoan&&)=default;
        CpuLoan& operator=(CpuLoan&&)=default;
        void* data() const noexcept {return lease_.data();}
        std::size_t bytes() const noexcept {return lease_.bytes();}
        explicit operator bool() const noexcept {return static_cast<bool>(lease_);}
    private:
        TensorStateLibrary::CpuLease lease_;
    };
    // Same-process GPU rows call this only after a FIFO work token is theirs.
    // The library card limits simultaneously leased bytes for that client on each GPU.
    GpuLoan borrow_gpu(std::uint64_t card,std::uint64_t address,
                       std::size_t device,bool writable);
    GpuLoan borrow_gpu_region(std::uint64_t card,std::uint64_t address,
                              std::size_t device,std::size_t offset,std::size_t bytes,
                              bool writable=false,std::size_t resident_first=0,std::size_t resident_bytes=0);
    bool pin_gpu(std::uint64_t card,std::uint64_t address,
                 std::size_t device,bool pinned);
    CpuLoan borrow_cpu(std::uint64_t card,std::uint64_t address,bool writable);
    CpuLoan borrow_cpu_region(std::uint64_t card,std::uint64_t address,std::size_t offset,
                              std::size_t bytes,bool writable=false,bool preserve_resident=true);
    CpuLoan borrow_cpu_region(std::uint64_t card,std::uint64_t address,std::size_t offset,
                              std::size_t bytes,bool writable,bool preserve_resident,bool require_host_current);
    // Render state on an existing graphics worker's current context.
    // The returned range stays resident until this bank is released on that lane.
    class OpenGLBank {
    public:
        OpenGLBank(TensorStateLibraryTool& library,std::uint64_t card,std::size_t device,
                   const gp_gl_compute_context& context,const gp_mem_backend_opengl_limits& limits);
        ~OpenGLBank();
        gp_gl_storage_binding view(std::uint64_t address);
        gp_gl_storage_binding view(std::uint64_t address,std::size_t offset,std::size_t bytes);
        gp_gl_storage_binding view(std::uint64_t address,std::size_t offset,std::size_t bytes,
                                   std::size_t resident_first,std::size_t resident_bytes);
        void copy_slice(std::uint64_t address,std::span<const VulkanStateBank::Range> ranges);
        void update(std::uint64_t address,std::size_t offset,std::span<const std::byte> changed);
    private:
        using Buffer=std::unique_ptr<void,decltype(&gp_mem_backend_release)>;
        TensorStateLibraryTool& library_;
        std::uint64_t card_;
        std::size_t device_, reserved_;
        Buffer owner_;
        struct Resident {
            Buffer buffer{nullptr,&gp_mem_backend_release};
            std::size_t first{},bytes{},state_bytes{};
        };
        std::unordered_map<std::uint64_t,Resident> buffers_;
        bool reported_resident_ = false;
    };
    std::optional<TensorStateLibrary::Spec> describe_state(
        std::uint64_t card,std::uint64_t address) const;
    struct Candidate { std::uint64_t base=0, fields=0; };
    static_assert(sizeof(Candidate)==2*sizeof(std::uint64_t));
    struct ResidencyChoice {
        std::size_t index=0;
        std::uint64_t base=0,resident_bytes=0,total_bytes=0,fields=0;
    };
    // The manager can rank its ready work without transferring a tensor.
    std::optional<ResidencyChoice> choose_resident(
        std::uint64_t card,std::size_t device,
        std::span<const Candidate> candidates) const;
    std::uint64_t resident_bytes(std::uint64_t card,std::uint64_t address,
                                 std::size_t device) const;
    struct DevicePerformance {
        std::uint64_t samples=0,average_lease_ns=0,
                      average_dispatch_ns=0,average_total_ns=0;
        std::uint64_t cache_resident_bytes=0,cache_budget_bytes=0;
    };
    // Completion receipts feed the same library that owns the device cache.
    // These are observed host timings, not GPU hardware utilization.
    void record_completion(std::size_t device,std::uint64_t lease_ns,
                           std::uint64_t dispatch_ns,std::uint64_t total_ns);
    std::optional<DevicePerformance> device_performance(std::size_t device) const;
    enum class ExecutionApi : std::uint8_t { Cpu=0, Vulkan=1, OpenGL=2, Volunteer=3 };
    struct WorkPerformance {
        std::uint64_t samples=0,average_lease_ns=0,
                      average_dispatch_ns=0,average_total_ns=0;
        // What one more is expected to take: alone_ns with none ahead of it, and each_ns for every one that is.
        std::uint64_t alone_ns=0,each_ns=0;
    };
    // Exact program, lane shape and level it ran at, with API kept distinct even if two
    // runtimes select the same physical adapter. No cross-shape averages. `ahead` is how many were out there before it
    // when it left; `fresh` forgets what was known there first.
    void record_work_completion(ExecutionApi api,std::size_t device,
        std::uint64_t program,std::uint64_t lanes,
        std::uint64_t lease_ns,std::uint64_t dispatch_ns,
        std::uint64_t total_ns,std::uint64_t ahead=0,bool fresh=false,std::uint64_t level=0);
    std::optional<WorkPerformance> work_performance(ExecutionApi api,
        std::size_t device,std::uint64_t program,std::uint64_t lanes,std::uint64_t level=0) const;
    std::size_t device_count() const;
    // A work target counts the actual compacted library contexts from one.
    // Never infer its physical adapter from an enumeration ordinal.
    std::optional<OpenGLDeviceIdentity> device_identity(std::uint64_t target) const;
    std::string device_name(std::size_t device) const;

private:
    struct Card {
        std::uint64_t process=0,ram_quota=0,ram_used=0;
        std::vector<std::uint64_t> gpu_quota,gpu_leased,gpu_pinned;
    };
    void release_gpu_loan(std::uint64_t card,std::size_t device,
                          std::uint64_t bytes,
                          TensorStateLibrary::GpuLease& lease) noexcept;
    Result handle(const std::array<std::uint64_t,kRequestWords>&,
                  std::uint64_t payload,
                  std::array<std::uint64_t,kReceiptWords>& receipt);
    Result set_gpu_pin_locked(std::uint64_t card,std::uint64_t address,
                              std::size_t device,bool pinned);
    std::optional<ResidencyChoice> choose_resident_locked(
        std::uint64_t card,std::size_t device,
        std::span<const Candidate> candidates) const;
    mutable std::mutex mutex_;
    std::atomic<unsigned> resident_gl_banks_{0};
    std::vector<std::unique_ptr<void,decltype(&gp_mem_backend_release)>> contexts_;
    std::vector<std::optional<OpenGLDeviceIdentity>> device_identities_;
    std::unique_ptr<TensorStateLibrary> library_;
    std::unordered_map<std::uint64_t,Card> cards_;
    std::map<std::pair<std::uint64_t,std::size_t>,std::uint64_t> pins_;
    std::unordered_map<std::uint64_t,std::uint64_t> address_card_,address_bytes_;
    std::uint64_t ram_budget_;
    std::vector<std::uint64_t> device_budget_bytes_;
    bool include_gpu_ = true;
    std::uint64_t inflight_gpu_loans_=0;
    struct CompletionWindow {
        std::array<std::uint64_t,8> lease{},dispatch{},total{},ahead{};
        std::size_t count=0,next=0;
        std::uint64_t last_update_ns=0;
    };
    std::vector<CompletionWindow> completion_windows_;
    using WorkKey=std::tuple<ExecutionApi,std::size_t,std::uint64_t,std::uint64_t,std::uint64_t>;   // the last is the level
    std::map<WorkKey,CompletionWindow> work_windows_;

    // The volunteer cycle's state, under its own lock (device_performance takes mutex_).
    using WorkPacket=std::array<std::uint64_t,8>;
    bool cycle_step(ToolStackContext& context);
    bool eligible_target(std::uint64_t program,std::uint64_t target) const;
    std::uint64_t choose_target_locked(std::uint64_t program,std::uint64_t lanes,std::uint64_t level=0);
    void fill_and_settle_locked(std::vector<std::uint64_t>& words);
    void settle_locked(Settled result,int32_t order);
    mutable std::mutex cycle_mutex_;
    std::deque<Settled> settled_;  // waiting for room on the settled pin
    std::map<std::size_t,std::deque<Settled>> order_settled_;
    std::unordered_map<std::uint64_t,int32_t> work_reply_order_;
    std::deque<WorkPacket> work_queue_;
    std::unordered_map<std::uint64_t,WorkPacket> outstanding_;  // work id -> the packet as queued
    // `level` is the level it left at. `ahead` is how many orders were out at its worker before it, and
    // `look` whether it was sent to look again.
    struct SentWork {std::chrono::steady_clock::time_point when;std::uint64_t target;std::uint64_t level=0,ahead=0;bool look=false;};
    std::unordered_map<std::uint64_t,SentWork> sent_at_;  // work id -> library's assigned device and send time
    std::unordered_set<std::uint64_t> said_late_;               // work ids already said to be late
    std::vector<std::uint64_t> inflight_by_device_;
    std::deque<std::uint64_t> batches_;                          // batches in hand, oldest first
    std::vector<std::uint64_t> worker_targets_;
    std::unordered_set<std::uint64_t> ready_remote_workers_;
    std::vector<std::string> worker_ports_;
    std::vector<std::string> order_ports_;
    std::map<std::size_t,std::string> order_replies_;
    std::map<std::uint64_t,std::vector<std::uint64_t>> program_targets_;
    std::size_t next_worker_=0;
    std::uint64_t completed_=0,retried_=0,completed_by_cpu_=0,failed_=0;
    std::array<std::uint64_t,4> completed_by_device_{};

    // Law workers.
    bool law_only(std::uint64_t program) const;
    void send_laws_locked(ToolStackContext& context);
    void take_law_answer_locked(std::uint64_t token);
    std::map<std::uint64_t,Law> laws_;
    std::uint32_t law_at_once_=64,law_patience_ms_=10000;
    std::unordered_set<std::uint64_t> law_full_;       // targets whose cable had no room in this turn
    std::unordered_set<std::uint64_t> law_again_;      // work ids sent more than once: whose answer it is is not known
    std::map<std::uint64_t,std::chrono::steady_clock::time_point> law_silent_;  // targets that let work go unanswered, until when

    // Levels, and the choice among law workers.
    bool set_level_locked(std::uint64_t program,std::uint64_t level);
    bool set_route_locked(std::uint64_t target,std::uint64_t which,std::uint64_t value);
    bool has_levels_locked(std::uint64_t program) const {return laws_.contains(program) || batch_levels_.contains(program);}
    std::uint64_t deepest_level_locked(const WorkPacket& packet) const;
    std::uint64_t order_level_locked(const WorkPacket& packet) const;
    bool set_budget_locked(std::uint64_t program,std::uint64_t ns);
    void budget_level_locked(const WorkPacket& packet,std::uint64_t& level,std::uint64_t& target);
    struct LawWait {std::uint64_t samples=0,alone_ns=0,each_ns=0,work_ns=0,ns=0;};
    LawWait law_wait_locked(std::uint64_t target,std::uint64_t program,std::uint64_t level,std::uint64_t out,std::uint64_t lanes) const;
    void tell_locked(std::uint64_t target,std::uint64_t program,std::uint64_t level,std::uint64_t lanes);
    std::map<std::uint64_t,std::uint64_t> batch_levels_;   // program that travels in batches -> how many levels it has
    std::map<std::uint64_t,std::uint64_t> level_now_;   // program (0: every law) -> the level its orders are stripped to now
    std::uint64_t table_level_=0,table_budget_ns_=0;    // the table's own setting (graph_policy.h), read each cycle
    std::map<std::uint64_t,std::uint64_t> budget_ns_;   // program (0: every law) -> the time its orders should be back in
    std::uint32_t law_trial_=1;
    static constexpr std::uint32_t kLookAgain=64;        // the usual look-again number
    std::uint32_t look_again_=kLookAgain;
    bool look_again_locked(const WorkPacket& packet,std::uint64_t least,std::uint64_t& level,std::uint64_t& target) const;
    std::uint64_t passed_over_locked(const WorkPacket& packet,std::uint64_t target) const;
    void pass_over_locked(const WorkPacket& packet,std::uint64_t target);
    // (target, program): orders in a row cut there for the budget, and orders in a row that went to another worker.
    std::map<std::pair<std::uint64_t,std::uint64_t>,std::uint64_t> cut_since_,passed_;
    // (target, program) of batches: the level its last answer ran at, and those whose look has not yet had its answer.
    std::map<std::pair<std::uint64_t,std::uint64_t>,std::uint64_t> ran_at_;
    std::set<std::pair<std::uint64_t,std::uint64_t>> again_;
    std::map<std::uint64_t,std::uint32_t> lean_;         // target -> per mille, where it is not 1000
    // (target, program): that worker answered that it has not the level an order was cut to, so it is sent this program whole.
    std::set<std::pair<std::uint64_t,std::uint64_t>> whole_only_;
    // A law worker's newest eight answers for one program at one level: how many orders were out there ahead of each
    // when it left, how long it was away, and how much of that was the worker's own time.
    struct LawTiming {
        std::array<std::uint64_t,8> ahead{},total{},work{};
        std::size_t count=0,next=0;
    };
    using LawKey=std::tuple<std::uint64_t,std::uint64_t,std::uint64_t>;   // target, program, level
    std::map<LawKey,LawTiming> law_timings_;
    std::deque<WorkerState> told_;                       // waiting for room on the "workers" port
};

} // namespace nodus::gpu
