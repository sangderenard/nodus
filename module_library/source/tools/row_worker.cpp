// row_worker: this instance's processors for rows that another one sends. Ports: "orders" in, "results" out, the same
// records as the law worker's, and what they say is in row_program.h: describe yourself, take this row's source and build
// it, run these rows on these tensors. A row arrives as source and is compiled here, by the row builder in a process of its
// own, so it fits this processor whatever it came from. A built row is kept in the settings' folder and found again.
//
// It also lays kits (kit_records.h): a row it has built, as a table of this canvas with cables of its own. That is the
// canvas's doing, so the order goes on through ports "asks" and "answers", cabled to a hook port of the canvas, and the
// canvas's answer is the order's.
//
// Offering this is offering to run the peer's code: it is laid only when this instance asks for it (offer_rows), on a link
// both sides hold the key of. The table can be guarded or put in a process of its own like any other.
#include "row_program.h"
#include "row_chain.h"
#include "kit_records.h"
#include "canvas_hook.h"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <fstream>
#include <mutex>
#include <set>
#include <thread>

namespace nodus::work {

// ---- platform region: what this machine calls itself, and how its shell takes a quoted command ----
#if defined(_WIN32)
inline const char* this_system() { return "windows"; }
inline std::string shell_command(const std::string& c) { return "\"" + c + "\""; }   // cmd takes the outermost pair away
#elif defined(__APPLE__)
inline const char* this_system() { return "macos"; }
inline std::string shell_command(const std::string& c) { return c; }
#else
inline const char* this_system() { return "linux"; }
inline std::string shell_command(const std::string& c) { return c; }
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
inline const char* this_processor() { return "aarch64"; }
#else
inline const char* this_processor() { return "x86_64"; }
#endif
// ---- end of platform region ----

class RowWorkerTool final : public ITool {
public:
    ~RowWorkerTool() override { shutdown(); }
    const char* id_cstr() const noexcept override { return "nodus.row.worker"; }
    const char* name_cstr() const noexcept override { return "Row worker"; }
    ToolCaps caps() const override { return ToolCaps::None; }
    void initialize(const ToolInitContext& ctx) override {
        if (ctx.serialized_path && ctx.serialized_path[0]) { FileInputArchive in(ctx.serialized_path); if (in.ok()) deserialize(in); }
    }
    void shutdown() override {
        { std::lock_guard lock(mutex_); stop_ = true; }
        wake_.notify_all();
        for (auto& t : threads_) t.join();
        threads_.clear();
        for (auto t : pending_) nodus_tensor_destroy(t);
        for (auto t : finished_) nodus_tensor_destroy(t);
        pending_.clear(); finished_.clear();
        stop_ = false; running_ = 0;
    }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        RowWorkerSettings s;
        if (!s.deserialize(in)) return false;
        shutdown();
        settings_ = std::move(s);
        return true;
    }
    int32_t port_count() const override { return 0; }
    ToolPortSpec port_spec(int32_t) const override { return {}; }
    int32_t row_port_count() const override { return 4; }
    ToolRowPort row_port(int32_t i) const override {
        if (i == 0) return {ToolPortKind::Argument, 0.f, .35f, "orders", 8};
        if (i == 1) return {ToolPortKind::Return, 1.f, .35f, "results", 8};
        if (i == 2) return {ToolPortKind::Return, 1.f, .7f, "asks", 8};
        if (i == 3) return {ToolPortKind::Argument, 0.f, .7f, "answers", 8};
        return {};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        const auto* ports = ctx.row_ports;
        if (!ports || !ports->consume || !ports->publish || settings_.folder.empty()) return;
        if (threads_.empty())
            for (uint32_t i = 0; i < threads(); ++i) threads_.emplace_back([this] { serve(); });
        {   // what only the canvas can do is asked of it, and answered a tick or more later
            std::lock_guard lock(mutex_);
            while (!asks_.empty()) {
                const uint64_t h = link::handle_of(bytes_tensor(asks_.front()));
                if (!h || !ports->publish(ports->host, 2, &h, sizeof(h))) { if (h) nodus_tensor_destroy(h); break; }
                asks_.pop_front();
            }
        }
        for (uint64_t h = 0;;) {
            size_t got = 0;
            if (!ports->consume(ports->host, 3, &h, sizeof(h), &got) || got != sizeof(h)) break;
            if (!h) continue;
            const auto t = link::tensor_of(h);
            nodus_tensor_destroy(h);
            canvas_hook::Result r;
            if (t.dtype != NODUS_DTYPE_U8 || t.bytes.size() < sizeof(r)) continue;
            std::memcpy(&r, t.bytes.data(), sizeof(r));
            WorkOutputs out;
            out.id = r.tag; out.status = r.status == 1 ? kRowDone : r.value == -2 ? kRowMissing : kRowRefused;
            out.row_output = bytes_tensor({t.bytes.begin() + std::ptrdiff_t(sizeof(r)), t.bytes.end()});
            const uint64_t result = link::handle_of(bytes_tensor(link::encode_outputs(out)));
            std::lock_guard lock(mutex_);
            if (result) finished_.push_back(result);
        }
        std::vector<uint64_t> taken;
        size_t room = 0;
        {
            std::lock_guard lock(mutex_);
            while (!finished_.empty() && ports->publish(ports->host, 1, &finished_.front(), sizeof(uint64_t))) finished_.pop_front();
            const size_t held = pending_.size() + running_ + finished_.size();
            room = held < settings_.pending ? settings_.pending - held : 0;
        }
        while (taken.size() < room) {
            uint64_t h = 0;
            size_t got = 0;
            if (!ports->consume(ports->host, 0, &h, sizeof(h), &got) || got != sizeof(h)) break;
            if (h) taken.push_back(h);
        }
        if (taken.empty()) return;
        { std::lock_guard lock(mutex_); pending_.insert(pending_.end(), taken.begin(), taken.end()); }
        wake_.notify_all();
    }

private:
    using Chains = std::map<std::vector<uint8_t>, std::vector<std::unique_ptr<CarriedRow>>>;   // by the program's bytes
    uint32_t threads() const { return settings_.threads ? settings_.threads : std::clamp(std::thread::hardware_concurrency(), 1u, 256u); }
    void serve() {
        Chains chains;                                        // each thread's own: a row is never in two runs at once
        for (std::unique_lock lock(mutex_);;) {
            wake_.wait(lock, [this] { return stop_ || !pending_.empty(); });
            if (stop_) return;
            const uint64_t order = pending_.front();
            pending_.pop_front();
            ++running_;
            lock.unlock();
            const uint64_t result = perform(order, chains);
            nodus_tensor_destroy(order);
            lock.lock();
            --running_;
            if (result) finished_.push_back(result);
        }
    }
    uint64_t perform(uint64_t order, Chains& chains) {
        WorkItem item;
        const auto given = link::tensor_of(order);
        if (given.dtype != NODUS_DTYPE_U8 || !link::decode_work(given.bytes, item)) return 0;   // no order: nobody waits
        WorkOutputs out;
        out.id = item.id;
        const auto began = std::chrono::steady_clock::now();
        if (item.definition == kDescribeWorker) {
            const std::string says = std::string("os=") + this_system() + " arch=" + this_processor() + " threads=" + std::to_string(threads()) + " source=1 gpu=0";
            out.row_output = bytes_tensor({says.begin(), says.end()});
            out.status = kRowDone;
        } else if (item.definition == kBuildRow) out.status = build(item, out);
        else if (item.definition == kRunRows) out.status = run(item, out, chains);
        else if (item.definition == kLayKit || item.definition == kLiftKit || item.definition == kDutyKit) {
            if ((out.status = ask_canvas(item)) == kRowDone) return 0;        // asked: the canvas's answer is this order's
        } else out.status = kRowMissing;
        out.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
        return link::handle_of(bytes_tensor(link::encode_outputs(out)));
    }
    // A kit's order, passed on to the canvas. kRowDone: it has been asked.
    uint64_t ask_canvas(const WorkItem& item) {
        if (item.inputs.empty() || item.inputs[0].bytes.size() != 8) return kRowWrongOrder;
        const uint64_t key = link::get_le(item.inputs[0].bytes.data(), 8);
        std::vector<uint8_t> ask;
        if (item.definition == kLiftKit) ask = canvas_hook::request(canvas_hook::Op::LiftKit, item.id, -1, -1, item.inputs.size() > 1 ? 1 : 0, 0, kit_name(key), nullptr, 0);
        else if (item.definition == kDutyKit) {
            if (item.inputs.size() < 2) return kRowWrongOrder;
            ask = canvas_hook::request(canvas_hook::Op::StandKit, item.id, -1, -1, 0, 0, kit_name(key), item.inputs[1].bytes.data(), item.inputs[1].bytes.size());
        }
        else {
            if (item.inputs.size() < 2) return kRowWrongOrder;
            // A kit compiled as one row has that row's library; one carried whole has a library for each row it needs.
            KitPlan plan;
            std::string at;
            if (plan.decode(item.inputs[1].bytes) && plan.carried()) {
                for (const auto need : plan.needs) {
                    if (plan.is_absent(need)) continue;      // one this side could not build: the kit is laid without it
                    const auto one = library(need);
                    if (one.empty()) return kRowMissing;
                    at += one + "\n";
                }
            } else at = library(key);
            if (at.empty()) return kRowMissing;
            // A third input: only whether it stands (kit_records.h). The canvas answers -2 when its table is not there.
            ask = canvas_hook::request(canvas_hook::Op::LayKit, item.id, -1, -1, item.inputs.size() > 2 ? 1 : 0, 0, at, item.inputs[1].bytes.data(), item.inputs[1].bytes.size());
        }
        std::lock_guard lock(mutex_);
        asks_.push_back(std::move(ask));
        return kRowDone;
    }
    static std::string hex(uint64_t v) { char b[17]; std::snprintf(b, sizeof(b), "%016llx", static_cast<unsigned long long>(v)); return b; }
    // The built library of a row, or "".
    std::string library(uint64_t key) const {
        std::ifstream in(std::filesystem::path(settings_.folder) / (hex(key) + ".library"));
        std::string at;
        std::error_code e;
        return std::getline(in, at) && std::filesystem::is_regular_file(at, e) ? at : std::string();
    }
    uint64_t build(const WorkItem& item, WorkOutputs& out) {
        namespace fs = std::filesystem;
        if (item.inputs.empty() || item.inputs[0].bytes.size() != 8) return kRowWrongOrder;
        const uint64_t key = link::get_le(item.inputs[0].bytes.data(), 8);
        {   // one build of a row at a time; a second order for it waits for the first one's answer
            std::unique_lock lock(building_mutex_);
            built_.wait(lock, [&] { return !building_.count(key); });
            if (!library(key).empty()) return kRowDone;
            if (item.inputs.size() < 2) return kRowMissing;
            building_.insert(key);
        }
        struct End {
            RowWorkerTool& t; uint64_t k;
            ~End() { { std::lock_guard lock(t.building_mutex_); t.building_.erase(k); } t.built_.notify_all(); }
        } end{*this, key};
        RowParcel parcel;
        if (!parcel.decode(item.inputs[1].bytes) || parcel.key() != key) return kRowWrongOrder;
        for (const auto& [name, text] : parcel.files) if (!row_file_name_ok(name)) return kRowRefused;
        const fs::path root = fs::absolute(fs::path(settings_.folder)) / hex(key);
        std::error_code e;
        for (const auto& [name, text] : parcel.files) {
            const fs::path at = root / fs::path(name);
            fs::create_directories(at.parent_path(), e);
            std::ofstream file(at, std::ios::binary);
            file << text;
            if (!file) return kRowNotBuilt;
        }
        std::string said;
        const bool good = plugin_versions::run(shell_command("\"" + settings_.builder + "\" \"" + (root / parcel.main).generic_string() +
                                                             "\" \"--repo=" + root.generic_string() + "\" 2>&1"), &said);
        const size_t at = said.rfind("\nlibrary ");
        if (!good || at == std::string::npos) {
            // What the compiler said, not the build's last lines: the lines that name an error, as many as fit.
            std::string errors;
            for (size_t i = 0; i < said.size();) {
                size_t end = said.find('\n', i);
                if (end == std::string::npos) end = said.size();
                const std::string line = said.substr(i, end - i);
                if ((line.find("error") != std::string::npos || line.find("Error") != std::string::npos) && errors.size() + line.size() < 1500) errors += line + "\n";
                i = end + 1;
            }
            if (errors.empty()) errors = said.size() > 1500 ? said.substr(said.size() - 1500) : said;
            said = parcel.main + " was not built there: " + errors;
            out.row_output = bytes_tensor({said.begin(), said.end()});
            std::fprintf(stderr, "[row worker] %s was not built here\n", parcel.main.c_str());
            return kRowNotBuilt;
        }
        const size_t from = at + 9;
        std::ofstream(fs::path(settings_.folder) / (hex(key) + ".library"), std::ios::binary)
            << said.substr(from, said.find_first_of("\r\n", from) - from) << "\n";
        return library(key).empty() ? kRowNotBuilt : kRowDone;
    }
    uint64_t run(const WorkItem& item, WorkOutputs& out, Chains& chains) {
        RowProgram program;
        if (item.inputs.empty() || !decode_program(item.inputs[0].bytes, program)) return kRowWrongOrder;
        auto found = chains.find(item.inputs[0].bytes);
        if (found == chains.end()) {
            std::vector<std::unique_ptr<CarriedRow>> rows;
            for (const auto& r : program.rows) {
                const auto at = library(r.key);
                if (at.empty()) return kRowMissing;
                std::string why;
                auto row = CarriedRow::open(at, r.settings, why);
                if (!row) { out.row_output = bytes_tensor({why.begin(), why.end()}); return kRowRefused; }
                rows.push_back(std::move(row));
            }
            if (chains.size() >= 64) chains.clear();
            found = chains.emplace(item.inputs[0].bytes, std::move(rows)).first;
        }
        std::vector<uint64_t> stack;
        for (size_t i = 1; i < item.inputs.size(); ++i) stack.push_back(link::handle_of(item.inputs[i]));
        bool good = true;
        for (auto& row : found->second) if (!(good = row->run(stack, 0))) break;
        std::vector<TensorBytes> left;
        for (const auto t : stack) { if (good) left.push_back(link::tensor_of(t)); nodus_tensor_destroy(t); }
        if (good) out.row_output = bytes_tensor(encode_tensors(left));
        return good ? kRowDone : kRowFailed;
    }

    RowWorkerSettings settings_;
    std::vector<std::thread> threads_;
    std::mutex mutex_, building_mutex_;
    std::condition_variable wake_, built_;
    std::set<uint64_t> building_;
    std::deque<uint64_t> pending_, finished_;
    std::deque<std::vector<uint8_t>> asks_;
    size_t running_ = 0;
    bool stop_ = false;
};

}  // namespace nodus::work

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new nodus::work::RowWorkerTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
