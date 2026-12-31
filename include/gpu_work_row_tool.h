#pragma once
// The row's source: module_library/source/tools/gpu_work_row.cpp. The volunteer cycle's work row
// (case a11b5c9b1be74c9b9fb684790f7fd5a3): "A GPU is a work row; adding a GPU is adding a row."
#include "tool_api.h"
#include "tool_registry.h"

#include <array>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace nodus::gpu {

// In the library's U64[8] work request, this flag makes the level word a fixed
// level instead of an adaptive ceiling. Slots and receipts carry the actual level.
inline constexpr std::uint64_t kFixedWorkLevel = std::uint64_t{1} << 63;

// The cycle's batch: U64[N,12], one slot per row. Word 0 of a slot is its kind (the payload's size); the other eleven
// words are the payload and spare words, which are 0. The kinds (owner-agreed 2026-11-18; 12 words 2026-12-24):
//   0  null sentinel (an empty slot)
//   8  work packet: card, base, invocations, work id, Y invocations (0 = one-dimensional), target, program, level
//      (0 = the whole program); then at kAdapter the chosen device's adapter and its node mask (0 = not declared)
//  10  receipt: the job row's receipt U64[9], unchanged, and the level the work ran at
// A level is how much of its program an order runs: 0 all of it, each higher one less, for speed. A job row is told it
// only when it is not 0, on a ticket of its own form, U64[8]: card, base, invocations, work id, worker, adapter, node
// mask (these three 0 unless the row was configured with assigned_identity), level. It answers U64[10], its nine words
// and the level it ran at; one that answers nine ran it whole. Work with Y invocations is always run whole.
// A target names a Vulkan device as device + 1, UINT64_MAX for CPU, or 0 for library choice. The program is the job contract's
// program_id (owner, 2026-11-19: "Yes, add it"), so one device takes mixed jobs; 0 = any program on that device.
// The batch is a tensor the tensor mint lends; it travels library -> work -> library on two lossless edges.
struct VolunteerSlots {
    static constexpr std::size_t kWords = 12;
    static constexpr std::uint64_t kNull = 0, kWork = 8, kReceipt = 10;
    static constexpr std::size_t kLevel = 8, kAdapter = 9;  // words of a work slot; the node mask follows the adapter
};

// One GPU's work row for one program. It wraps that device's job row (a registered shader job row
// <contract>.vulkan.<device>) and runs it on its own thread, so a dispatch never holds up the table. A device runs
// mixed jobs as one work row per program. Per batch it is never blocked:
//   - it takes each work slot whose target is its own device and whose program is its own (or 0) while its runner
//     has room, and leaves a null slot; a slot it has no room for stays for a later pass;
//   - it writes each finished receipt into a null slot; receipts wait for a batch when none is passing.
class GpuWorkRowTool final : public ITool {
public:
    using JobRow = std::unique_ptr<ITool, std::function<void(ITool*)>>;
    GpuWorkRowTool(std::string id, JobRow job, std::uint64_t target, std::uint64_t program, std::size_t capacity);
    GpuWorkRowTool();  // no job row: the row passes batches through untouched
    ~GpuWorkRowTool() override;
    const char* id_cstr() const noexcept override { return id_.c_str(); }
    const char* name_cstr() const noexcept override { return "GPU work row"; }
    ToolCaps caps() const override {
        if (!job_) return ToolCaps::None;
        const auto child = job_->caps();
        return ((target_ && target_ != UINT64_MAX) || (child & ToolCaps::GpuWork) != ToolCaps::None)
            ? ToolCaps::GpuWork : ToolCaps::None;
    }
    int32_t port_count() const override { return 2; }
    ToolPortSpec port_spec(int32_t index) const override {
        if (index == 0) return {ToolPortKind::Argument, 1};
        if (index == 1) return {ToolPortKind::Return, 1};
        return {};
    }
    // A job with row ports of its own (a raster drawing from its inputs) shows them as this row's ports.
    int32_t row_port_count() const override { return job_ ? job_->row_port_count() : 0; }
    ToolRowPort row_port(int32_t index) const override { return job_ ? job_->row_port(index) : ToolRowPort{}; }
    void initialize(const ToolInitContext&) override;
    // The saved row: its job's catalogue id, the library it loads from, the job's own saved settings, and the work it
    // takes (target, programs [program, program + programs), capacity). A canvas holding the row brings its job back.
    bool serialize(OutputArchive& out) const override;
    bool deserialize(InputArchive& in) override;
    // The builder's form: wrap a catalogue row (by its registered id) with its settings.
    bool configure(const std::string& job_id, const std::vector<std::uint8_t>& job_settings, std::uint64_t target,
                   std::uint64_t program, std::uint64_t programs, std::size_t capacity);
    bool configure(const std::string& job_id, const std::vector<std::uint8_t>& job_settings, std::uint64_t target,
                   std::uint64_t program, std::uint64_t programs, std::size_t capacity,bool assigned_identity);
    void shutdown() override;
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    void execute_stack(ToolStackContext&) override;

    struct Counts { std::uint64_t taken = 0, finished = 0, receipts_written = 0; };
    Counts counts() const;

private:
    using Packet = std::array<std::uint64_t, 10>;
    using Receipt = std::array<std::uint64_t, 10>;   // the job row's nine words and the level it ran at
    void run();
    Receipt dispatch(const Packet& packet, const ToolRowPortAccess* ports = nullptr);
    bool takes(const std::uint64_t* slot) const;
    bool make_job(const std::string& id, const std::vector<std::uint8_t>& settings);
    void start();
    void execute_inline(ToolStackContext& context);

    std::string id_ = "nodus.volunteer.work";
    JobRow job_;
    std::uint64_t target_ = 1;
    std::size_t capacity_ = 4;
    std::uint64_t program_ = 0;
    std::uint64_t programs_ = 1;      // programs taken: [program_, program_ + programs_); program_ 0 takes any
    std::string job_id_;              // the job's catalogue id (base id) and library, for a saved row
    std::string job_library_;
    bool assigned_identity_ = false; // the job requires the library's actual selected adapter
    bool inline_ = false;             // the job has row ports: it runs in the table's pass, with the table's ports
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Packet> pending_;
    std::deque<Receipt> finished_;
    std::size_t running_ = 0;
    bool stop_ = false;
    Counts counts_;
    std::thread runner_;
};

// The cycle's rows on one KernelLibrarySession: the library row nodus.volunteer.library (the session's own state
// library) and, for each device, the work row nodus.volunteer.work.<job>.vulkan.<device> around <job>.vulkan.<device>,
// taking the work slots for `program` (the job contract's program_id).
bool register_volunteer_work_rows(ToolRegistry& registry, const std::string& job_id, std::uint64_t program,
                                  std::size_t devices, std::size_t capacity, std::vector<std::string>* registered);
bool register_volunteer_cpu_row(ToolRegistry& registry, const std::string& job_id, std::uint64_t program,
                               std::size_t capacity, std::vector<std::string>* registered);
bool register_volunteer_gpu_row(ToolRegistry& registry, const std::string& job_id, std::uint64_t program,
                                     std::size_t device, std::size_t capacity, std::vector<std::string>* registered);

}  // namespace nodus::gpu
