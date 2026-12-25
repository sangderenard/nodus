// gpu_work_row: the volunteer cycle's work row, one per GPU (include/gpu_work_row_tool.h, case
// a11b5c9b1be74c9b9fb684790f7fd5a3). The row tool's source, in the module library; the image registers it from this
// source (src/gpu_work_row_tool.cpp), over a KernelLibrarySession's device job rows.
#include "gpu_work_row_tool.h"
#include "value_types.h"
#include "common/tensors/abstraction/abstract_tensor_handle.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "plugin_manager.h"

#include <cstdio>
#include <vector>

namespace nodus::gpu {

GpuWorkRowTool::GpuWorkRowTool(std::string id, JobRow job, std::uint64_t target, std::uint64_t program,
                               std::size_t capacity)
    : id_(std::move(id)), job_(std::move(job)), target_(target), capacity_(capacity ? capacity : 1),
      program_(program) {}
GpuWorkRowTool::GpuWorkRowTool() = default;
GpuWorkRowTool::~GpuWorkRowTool() { shutdown(); }

void GpuWorkRowTool::initialize(const ToolInitContext&) {
    if (!job_ || inline_ || runner_.joinable()) return;
    job_->initialize({});
    start();
}

// A job with no row ports runs on the row's own thread; one with row ports runs in the table's pass.
void GpuWorkRowTool::start() {
    inline_ = job_ && job_->row_port_count() > 0;
    if (inline_ || runner_.joinable()) return;
    stop_ = false;
    runner_ = std::thread([this] { run(); });
}

bool GpuWorkRowTool::make_job(const std::string& id, const std::vector<std::uint8_t>& settings) {
    auto& registry = tool_registry_global();
    if (!registry.find(id) && !job_library_.empty()) {
        char loaded[1024] = {};
        if (!gp_plugin_load_from_path(job_library_.c_str(), loaded, static_cast<int>(sizeof(loaded))))
            std::fprintf(stderr, "[%s] cannot load the library %s for its job %s\n", id_.c_str(), job_library_.c_str(),
                         id.c_str());
    }
    auto job = registry.create(id);
    if (!job) {
        std::fprintf(stderr, "[%s] no registered tool for its job %s\n", id_.c_str(), id.c_str());
        return false;
    }
    if (!settings.empty()) {
        MemoryInputArchive in(settings);
        if (!job->deserialize(in)) {
            std::fprintf(stderr, "[%s] its job %s refused its settings\n", id_.c_str(), id.c_str());
            return false;
        }
    }
    shutdown();
    job_ = std::move(job);
    const auto at = id.rfind("_ver_");
    job_id_ = at == std::string::npos ? id : id.substr(0, at);
    if (const auto* entry = registry.find(id)) job_library_ = entry->library_path;
    return true;
}

bool GpuWorkRowTool::configure(const std::string& job_id, const std::vector<std::uint8_t>& job_settings,
                               std::uint64_t target, std::uint64_t program, std::uint64_t programs,
                               std::size_t capacity) {
    return configure(job_id,job_settings,target,program,programs,capacity,false);
}
bool GpuWorkRowTool::configure(const std::string& job_id, const std::vector<std::uint8_t>& job_settings,
                               std::uint64_t target, std::uint64_t program, std::uint64_t programs,
                               std::size_t capacity,bool assigned_identity) {
    if (!target || !programs || !capacity) return false;
    assigned_identity_=assigned_identity;
    target_ = target;
    program_ = program;
    programs_ = programs;
    capacity_ = capacity;
    if (!make_job(job_id, job_settings)) return false;
    job_->initialize({});
    start();
    return true;
}

namespace {
bool put_text(OutputArchive& out, const std::string& s) {
    const std::uint64_t n = s.size();
    return out.write(&n, sizeof(n)) && (!n || out.write(s.data(), n));
}
bool get_text(InputArchive& in, std::string& s, std::uint64_t most) {
    std::uint64_t n = 0;
    if (!in.read(&n, sizeof(n)) || n > most) return false;
    s.assign(static_cast<std::size_t>(n), '\0');
    return !n || in.read(s.data(), static_cast<std::size_t>(n));
}
constexpr std::uint32_t kSavedVersion = 2;
}  // namespace

bool GpuWorkRowTool::serialize(OutputArchive& out) const {
    if (!job_ || job_id_.empty()) return false;
    MemoryOutputArchive settings;
    if (!job_->serialize(settings)) settings.bytes.clear();  // a job with no settings of its own
    const std::uint64_t capacity = capacity_;
    std::string bytes(settings.bytes.begin(), settings.bytes.end());
    const std::uint32_t version=assigned_identity_?kSavedVersion:1;
    return out.write(&version, sizeof(version)) && out.write(&target_, sizeof(target_)) &&
           out.write(&program_, sizeof(program_)) && out.write(&programs_, sizeof(programs_)) &&
           out.write(&capacity, sizeof(capacity)) && put_text(out, job_id_) && put_text(out, job_library_) &&
           put_text(out, bytes);
}

bool GpuWorkRowTool::deserialize(InputArchive& in) {
    std::uint32_t version = 0;
    std::uint64_t target = 0, program = 0, programs = 0, capacity = 0;
    std::string job, library, bytes;
    if (!in.read(&version, sizeof(version)) || (version<1 || version>kSavedVersion) || !in.read(&target, sizeof(target)) ||
        !in.read(&program, sizeof(program)) || !in.read(&programs, sizeof(programs)) ||
        !in.read(&capacity, sizeof(capacity)) || !get_text(in, job, 4096) || !get_text(in, library, 1u << 16) ||
        !get_text(in, bytes, 1ull << 30) || job.empty() || !target || !programs || !capacity || capacity > 4096)
        return false;
    job_library_ = library;
    const std::vector<std::uint8_t> settings(bytes.begin(), bytes.end());
    return configure(job, settings, target, program, programs, static_cast<std::size_t>(capacity),version>=2);
}

void GpuWorkRowTool::shutdown() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    if (runner_.joinable()) runner_.join();
    if (inline_ && job_) job_->shutdown();  // a runner shuts its job down itself
    inline_ = false;
}

GpuWorkRowTool::Counts GpuWorkRowTool::counts() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return counts_;
}

// The runner thread: one dispatch at a time through the job row, on its own stack frame.
void GpuWorkRowTool::run() {
    for (;;) {
        Packet packet{};
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait(lock, [&] { return stop_ || !pending_.empty(); });
            if (stop_) break;
            packet = pending_.front();
            pending_.pop_front();
            ++running_;
        }
        const Receipt receipt = dispatch(packet);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            --running_;
            finished_.push_back(receipt);
            ++counts_.finished;
        }
    }
    job_->shutdown();
}

// The job row's own work token (U64[4], or U64[5] with Y invocations; U64[8] for a level) in, its receipt out. A job row that
// refuses leaves its token on the stack; the receipt then says so (status 4) with the work id, so the library retries.
GpuWorkRowTool::Receipt GpuWorkRowTool::dispatch(const Packet& p, const ToolRowPortAccess* ports) {
    const auto device = target_ == UINT64_MAX ? UINT64_MAX : target_ - 1;
    Receipt refused{4, device, p[2], 0, p[3], p[1], 0, 0, 0, 0};
    const bool level = p[9] && !p[4];
    const auto own = [&](std::uint64_t word) { return assigned_identity_ ? word : 0; };
    const std::array<std::uint64_t,8> assigned{p[0],p[1],p[2],p[3],own(p[5]),own(p[7]),own(p[8]),p[9]};
    const std::uint64_t words = level ? 8 : assigned_identity_ ? 7 : p[4] ? 5 : 4;
    const auto* payload = words > 5 ? assigned.data() : p.data();
    const std::uint64_t shape[1] = {words};
    const std::uint64_t token = nodus_tensor_create(NODUS_DTYPE_U64, 1, shape);
    if (!token) return refused;
    if (nodus_tensor_write(token, 0, payload, words * sizeof(std::uint64_t)) !=
        static_cast<std::int64_t>(words * sizeof(std::uint64_t))) {
        nodus_tensor_destroy(token);
        return refused;
    }
    RawStackFrame frame;
    if (!raw_stack_init_frame(frame, 4096)) {
        nodus_tensor_destroy(token);
        return refused;
    }
    raw_stack_push_abstract_tensor(frame, {token});
    ToolStackContext context;
    context.stack.raw = &frame;
    context.row_ports = ports;
    job_->execute_stack(context);
    Receipt receipt = refused;
    nodus::tensors::AbstractTensorHandle out{};
    if (context.succeeded && raw_stack_pop_abstract_tensor(frame, out)) {
        NodusTensorDesc desc{};
        if (nodus_tensor_describe(out.id, &desc) == NODUS_OK && desc.dtype == NODUS_DTYPE_U64 && desc.rank == 1 &&
            (desc.shape[0] == 9 || (level && desc.shape[0] == 10)) &&
            nodus_tensor_read(out.id, 0, receipt.data(), desc.shape[0] * sizeof(std::uint64_t)) ==
                static_cast<std::int64_t>(desc.shape[0] * sizeof(std::uint64_t))) {
        } else {
            receipt = refused;
        }
        nodus_tensor_destroy(out.id);
    }
    while (raw_stack_pop_abstract_tensor(frame, out)) {}  // a refusing row restored the token
    nodus_tensor_destroy(token);                           // the job row reads its token and never keeps it
    raw_stack_free_mask(frame);
    if (frame.backend) gp_mem_backend_release(frame.backend);
    return receipt;
}

bool GpuWorkRowTool::takes(const std::uint64_t* slot) const {
    if (slot[0] != VolunteerSlots::kWork || slot[6] != target_) return false;
    if (!program_ || !slot[7]) return true;  // a row for any program, or work for any program on this device
    return slot[7] >= program_ && slot[7] - program_ < programs_;
}

// A job with row ports runs here, in the table's pass: once with an empty stack so it takes its inputs and sends its
// orders, then once per work slot of its own, each receipt written into a null slot of the same batch.
void GpuWorkRowTool::execute_inline(ToolStackContext& context) {
    {
        RawStackFrame frame;
        if (raw_stack_init_frame(frame, 4096)) {
            ToolStackContext pass;
            pass.stack.raw = &frame;
            pass.row_ports = context.row_ports;
            job_->execute_stack(pass);
            for (nodus::tensors::AbstractTensorHandle left{}; raw_stack_pop_abstract_tensor(frame, left);)
                nodus_tensor_destroy(left.id);
            raw_stack_free_mask(frame);
            if (frame.backend) gp_mem_backend_release(frame.backend);
        }
    }
    if (!context.stack.raw) return;
    RawStackFrame& stack = *context.stack.raw;
    nodus::tensors::AbstractTensorHandle batch{};
    if (!raw_stack_peek_abstract_tensor(stack, batch)) return;
    NodusTensorDesc desc{};
    if (nodus_tensor_describe(batch.id, &desc) != NODUS_OK || desc.dtype != NODUS_DTYPE_U64 || desc.rank != 2 ||
        desc.shape[1] != VolunteerSlots::kWords || !desc.shape[0])
        return;
    const std::size_t slots = static_cast<std::size_t>(desc.shape[0]);
    std::vector<std::uint64_t> words(slots * VolunteerSlots::kWords);
    const auto bytes = static_cast<std::int64_t>(words.size() * sizeof(std::uint64_t));
    if (nodus_tensor_read(batch.id, 0, words.data(), bytes) != bytes) return;
    bool changed = false;
    for (std::size_t s = 0; s < slots; ++s) {
        std::uint64_t* slot = &words[s * VolunteerSlots::kWords];
        if (!takes(slot)) continue;
        const Packet packet{slot[1], slot[2], slot[3], slot[4], slot[5], slot[6], slot[7],
                            slot[VolunteerSlots::kAdapter], slot[VolunteerSlots::kAdapter + 1],
                            slot[VolunteerSlots::kLevel]};
        std::fill(slot, slot + VolunteerSlots::kWords, 0);
        const Receipt receipt = dispatch(packet, context.row_ports);
        std::lock_guard<std::mutex> lock(mutex_);
        ++counts_.taken;
        ++counts_.finished;
        finished_.push_back(receipt);
        changed = true;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (std::size_t s = 0; s < slots && !finished_.empty(); ++s) {
            std::uint64_t* slot = &words[s * VolunteerSlots::kWords];
            if (slot[0] != VolunteerSlots::kNull) continue;
            slot[0] = VolunteerSlots::kReceipt;
            std::copy(finished_.front().begin(), finished_.front().end(), slot + 1);
            finished_.pop_front();
            ++counts_.receipts_written;
            changed = true;
        }
    }
    if (changed && nodus_tensor_write(batch.id, 0, words.data(), bytes) != bytes)
        std::fprintf(stderr, "[%s] batch write failed\n", id_.c_str());
}

void GpuWorkRowTool::execute_stack(ToolStackContext& context) {
    context.succeeded = true;  // a batch passes on whether or not this row took anything from it
    if (inline_) {
        execute_inline(context);
        return;
    }
    if (!context.stack.raw) return;
    RawStackFrame& stack = *context.stack.raw;
    nodus::tensors::AbstractTensorHandle batch{};
    if (!raw_stack_peek_abstract_tensor(stack, batch)) return;
    NodusTensorDesc desc{};
    if (nodus_tensor_describe(batch.id, &desc) != NODUS_OK || desc.dtype != NODUS_DTYPE_U64 || desc.rank != 2 ||
        desc.shape[1] != VolunteerSlots::kWords || !desc.shape[0])
        return;  // not a batch: leave it for the rows after this one
    const std::size_t slots = static_cast<std::size_t>(desc.shape[0]);
    std::vector<std::uint64_t> words(slots * VolunteerSlots::kWords);
    const auto bytes = static_cast<std::int64_t>(words.size() * sizeof(std::uint64_t));
    if (nodus_tensor_read(batch.id, 0, words.data(), bytes) != bytes) return;
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (std::size_t s = 0; s < slots; ++s) {
            std::uint64_t* slot = &words[s * VolunteerSlots::kWords];
            if (!takes(slot)) continue;  // another device's, or another program's work on this device: its own row's
            if (!job_ || pending_.size() + running_ >= capacity_) break;  // no room: the slot stays for a later pass
            pending_.push_back({slot[1], slot[2], slot[3], slot[4], slot[5], slot[6], slot[7],
                                slot[VolunteerSlots::kAdapter], slot[VolunteerSlots::kAdapter + 1],
                                slot[VolunteerSlots::kLevel]});
            std::fill(slot, slot + VolunteerSlots::kWords, 0);
            ++counts_.taken;
            changed = true;
        }
        for (std::size_t s = 0; s < slots && !finished_.empty(); ++s) {
            std::uint64_t* slot = &words[s * VolunteerSlots::kWords];
            if (slot[0] != VolunteerSlots::kNull) continue;
            slot[0] = VolunteerSlots::kReceipt;
            std::copy(finished_.front().begin(), finished_.front().end(), slot + 1);
            finished_.pop_front();
            ++counts_.receipts_written;
            changed = true;
        }
    }
    if (changed) wake_.notify_all();
    if (changed && nodus_tensor_write(batch.id, 0, words.data(), bytes) != bytes)
        std::fprintf(stderr, "[%s] batch write failed\n", id_.c_str());
}

}  // namespace nodus::gpu

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new nodus::gpu::GpuWorkRowTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* tool) { delete tool; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
