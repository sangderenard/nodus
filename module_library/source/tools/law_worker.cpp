// law_worker: this instance's processors as a worker. Ports: "orders" in, "results" out. An order is a tensor holding a
// WorkItem (nodus_work_records.h) with every input in it, so the row needs no state of whoever sent it: the sender may be
// a table beside it or an instance at the other end of a link. Each visit takes all the waiting orders there is room for
// and hands them to its threads; finished results leave on the next visit, in the order they finish. Nothing waits.
//
// It runs only the laws its own settings name (law_worker.h). An order for any other, or with inputs of another shape, is
// answered with a status and runs nothing: 2 no such program here, 3 the inputs are not the program's, 4 the law failed.
//
// An order cut to a level (law_worker.h LawLevel) runs that level's entry on that level's inputs and gives back that
// level's outputs; the answer says the level. A level this worker's record does not list, or whose entry its library
// does not give, is answered 5 and runs nothing: whoever sent it may send the order whole.
#include "law_worker.h"
#include "nodus_work_records.h"
#include "platform_library.h"
#include "value_types.h"
#include "house/pose_change.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace {

namespace work = nodus::work;
using nodus::link::WorkItem;
using nodus::link::WorkOutputs;
enum Status : uint64_t { kDone = 0, kNoProgram = 2, kWrongInputs = 3, kLawFailed = 4, kNoLevel = 5 };

uint64_t bytes_of(const work::LawBuffer& b) {
    uint64_t n = nodus_tensor_dtype_size(b.dtype);
    for (auto s : b.shape) n = s && n > (uint64_t(1) << 40) / s ? 0 : n * s;
    return n;
}

struct Law {
    using Entry = void (*)(void**, int32_t*);
    work::LawProgram spec;
    void* module = nullptr;
    Entry entry = nullptr;
    std::vector<Entry> level_entry;   // one for each of spec.levels; null where the library does not give it
    void (*reset)() = nullptr;
    uint32_t (*take)() = nullptr;
    std::mutex one;               // held through a call of a law that is not concurrent
    std::vector<uint64_t> output_bytes;
    ~Law() { platform_library_close(module); }
    bool open() {
        module = platform_library_open(spec.library.c_str());
        if (!module) return false;
        entry = reinterpret_cast<Entry>(platform_library_symbol(module, spec.entry.c_str()));
        for (const auto& l : spec.levels) {
            level_entry.push_back(reinterpret_cast<Entry>(platform_library_symbol(module, l.entry.c_str())));
            if (!level_entry.back())
                std::fprintf(stderr, "[law worker] program %llu: %s does not give its level %zu, %s\n", static_cast<unsigned long long>(spec.id),
                             spec.library.c_str(), level_entry.size(), l.entry.c_str());
        }
        reset = reinterpret_cast<void (*)()>(platform_library_symbol(module, "turing_validation_error_reset"));
        take = reinterpret_cast<uint32_t (*)()>(platform_library_symbol(module, "turing_validation_error_take"));
        for (const auto& o : spec.outputs) {
            output_bytes.push_back(bytes_of(o));
            if (!output_bytes.back()) return false;
        }
        return entry != nullptr;
    }
};

class LawWorkerTool final : public ITool {
public:
    ~LawWorkerTool() override { shutdown(); }
    const char* id_cstr() const noexcept override { return "nodus.law.worker"; }
    const char* name_cstr() const noexcept override { return "Law worker"; }
    ToolCaps caps() const override { return ToolCaps::None; }
    void initialize(const ToolInitContext& ctx) override {
        if (ctx.serialized_path && ctx.serialized_path[0]) {
            FileInputArchive in(ctx.serialized_path);
            if (in.ok()) deserialize(in);
        }
    }
    void shutdown() override {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        wake_.notify_all();
        for (auto& t : threads_) t.join();
        threads_.clear();
        for (auto t : pending_) nodus_tensor_destroy(t);
        for (auto t : finished_) nodus_tensor_destroy(t);
        pending_.clear();
        finished_.clear();
        laws_.clear();
        stop_ = false;
        running_ = 0;
        load_samples_.clear();
        last_segments_ = -1;
    }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        work::LawWorkerSettings read;
        if (!read.deserialize(in)) return false;
        shutdown();               // its threads end before the laws they run are unloaded
        settings_ = std::move(read);
        return true;
    }
    int32_t port_count() const override { return 0; }
    ToolPortSpec port_spec(int32_t) const override { return {}; }
    int32_t row_port_count() const override { return settings_.load_meter_poses.empty() ? 2 : 3; }
    ToolRowPort row_port(int32_t i) const override {
        if (i == 0) return {ToolPortKind::Argument, 0.f, .5f, "orders", 8};
        if (i == 1) return {ToolPortKind::Return, 1.f, .5f, "results", 8};
        if (i == 2 && !settings_.load_meter_poses.empty())
            return {ToolPortKind::Return, 1.f, .8f, "batch load LEDs", 8};
        return {};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        const auto* ports = ctx.row_ports;
        if (!ports || !ports->consume || !ports->publish) return;
        if (threads_.empty()) start();
        size_t room = 0;
        {
            std::lock_guard lock(mutex_);
            while (!finished_.empty() && ports->publish(ports->host, 1, &finished_.front(), sizeof(uint64_t))) finished_.pop_front();
            const size_t held = pending_.size() + running_ + finished_.size();
            room = held < settings_.pending ? settings_.pending - held : 0;
        }
        meter(*ports);
        std::vector<uint64_t> taken;
        for (uint64_t h = 0; taken.size() < room; h = 0) {
            size_t got = 0;
            if (!ports->consume(ports->host, 0, &h, sizeof(h), &got) || got != sizeof(h)) break;
            if (h) taken.push_back(h);
        }
        if (taken.empty()) return;
        {
            std::lock_guard lock(mutex_);
            pending_.insert(pending_.end(), taken.begin(), taken.end());
        }
        taken.size() == 1 ? wake_.notify_one() : wake_.notify_all();
    }

private:
    using Clock = std::chrono::steady_clock;
    void meter(const ToolRowPortAccess& ports) {
        const auto& poses = settings_.load_meter_poses;
        if (poses.empty() || !ports.can_publish || !ports.can_publish(ports.host, 2, 1)) return;
        uint64_t capacity = 0;
        for (const auto& spec : settings_.programs) capacity = std::max(capacity, spec.inputs.front().shape.front());
        if (!capacity) return;
        int lit = 0;
        {
            std::lock_guard lock(mutex_);
            const auto cutoff = Clock::now() - std::chrono::seconds(2);
            while (!load_samples_.empty() && load_samples_.front().first <= cutoff) load_samples_.pop_front();
            double sum = 0;
            for (const auto& sample : load_samples_) sum += sample.second;
            if (!load_samples_.empty()) lit = int(std::ceil(poses.size() * sum / (load_samples_.size() * double(capacity))));
        }
        if (lit == last_segments_) return;
        using namespace studio::machines;
        const std::array<float,16> visible{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
        std::vector<PoseChange> changes;
        for (size_t i=0; i<poses.size(); ++i)
            changes.push_back({poses[i],pose_multiply,int(i) < lit ? visible : pose_hidden()});
        const auto token = pose_changes_tensor(std::move(changes));
        if (token && ports.publish(ports.host, 2, &token, sizeof(token))) last_segments_ = lit;
        else if (token) nodus_tensor_destroy(token);
    }
    void start() {
        for (const auto& p : settings_.programs) {
            auto law = std::make_unique<Law>();
            law->spec = p;
            if (law->open()) laws_[p.id] = std::move(law);
            else std::fprintf(stderr, "[law worker] program %llu: %s does not give %s\n", static_cast<unsigned long long>(p.id),
                              p.library.c_str(), p.entry.c_str());
        }
        const uint32_t n = settings_.threads ? settings_.threads
                                             : std::clamp(std::thread::hardware_concurrency(), 1u, work::LawWorkerSettings::kMostThreads);
        for (uint32_t i = 0; i < n; ++i) threads_.emplace_back([this] { run(); });
    }
    void run() {
        for (std::unique_lock lock(mutex_);;) {
            wake_.wait(lock, [this] { return stop_ || !pending_.empty(); });
            if (stop_) return;
            const uint64_t order = pending_.front();
            pending_.pop_front();
            ++running_;
            lock.unlock();
            const uint64_t result = perform(order);
            nodus_tensor_destroy(order);
            lock.lock();
            --running_;
            if (result) finished_.push_back(result);
        }
    }
    // The order as a result tensor; 0 when it is no order at all, which nobody waits for.
    uint64_t perform(uint64_t order) {
        NodusTensorDesc d{};
        if (nodus_tensor_describe(order, &d) != NODUS_OK || d.dtype != NODUS_DTYPE_U8 || d.rank != 1) return 0;
        std::vector<uint8_t> bytes(size_t(d.total_bytes));
        WorkItem item;
        if (nodus_tensor_read(order, 0, bytes.data(), bytes.size()) != int64_t(bytes.size()) || !nodus::link::decode_work(bytes, item)) return 0;
        WorkOutputs out;
        out.id = item.id;
        const auto began = std::chrono::steady_clock::now();
        out.status = call(item, out);
        if (!out.status && !settings_.load_meter_poses.empty()) {
            std::lock_guard lock(mutex_);
            load_samples_.emplace_back(Clock::now(), laws_.at(item.definition)->spec.inputs.front().shape.front());
            if (load_samples_.size() > 4096) load_samples_.pop_front();
        }
        if (out.status) out.state.clear();
        out.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
        const auto answer = nodus::link::encode_outputs(out);
        const uint64_t shape[1] = {answer.size()};
        const uint64_t t = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
        if (t && nodus_tensor_write(t, 0, answer.data(), answer.size()) == int64_t(answer.size())) return t;
        if (t) nodus_tensor_destroy(t);
        return 0;
    }
    uint64_t call(WorkItem& item, WorkOutputs& out) {
        const auto found = laws_.find(item.definition);   // laws_ does not change while threads run
        if (found == laws_.end()) return kNoProgram;
        Law& law = *found->second;
        // The order's level: its inputs and outputs are that level's, in the level's order.
        if (item.level > law.level_entry.size() || (item.level && !law.level_entry[size_t(item.level) - 1])) return kNoLevel;
        const work::LawLevel* level = item.level ? &law.spec.levels[size_t(item.level) - 1] : nullptr;
        const size_t ins = level ? level->inputs.size() : law.spec.inputs.size(), outs = level ? level->outputs.size() : law.spec.outputs.size();
        if (item.inputs.size() != ins || item.outputs.size() != outs) return kWrongInputs;
        std::vector<void*> buffers;
        for (size_t i = 0; i < ins; ++i) {
            const auto& want = law.spec.inputs[level ? level->inputs[i] : i];
            auto& given = item.inputs[i];
            if (given.dtype != want.dtype || given.shape != want.shape || given.bytes.size() != bytes_of(want)) return kWrongInputs;
            buffers.push_back(given.bytes.data());
        }
        for (size_t i = 0; i < outs; ++i)
            out.state.push_back({item.outputs[i], std::vector<uint8_t>(size_t(law.output_bytes[level ? level->outputs[i] : i]))});
        for (auto& [address, bytes] : out.state) { (void)address; buffers.push_back(bytes.data()); }
        std::unique_lock alone(law.one, std::defer_lock);
        if (!law.spec.concurrent) alone.lock();
        if (law.reset) law.reset();
        (level ? law.level_entry[size_t(item.level) - 1] : law.entry)(buffers.data(), nullptr);
        out.level = item.level;
        return law.take && law.take() ? kLawFailed : kDone;
    }

    work::LawWorkerSettings settings_;
    std::unordered_map<uint64_t, std::unique_ptr<Law>> laws_;
    std::vector<std::thread> threads_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<uint64_t> pending_, finished_;
    size_t running_ = 0;
    bool stop_ = false;
    std::deque<std::pair<Clock::time_point,uint64_t>> load_samples_;
    int last_segments_ = -1;
};

}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new LawWorkerTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
