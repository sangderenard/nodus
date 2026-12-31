#include "row_process.h"

#include "common/tensors/abstraction/tensor_abi.h"
#include "plugin_manager.h"
#include "row_guard.h"
#include "table_object.h"
#include "tool_registry.h"
#include "value_types.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <unordered_map>
#include <vector>

#ifndef _WIN32
namespace nodus {
class RowProcess {};
std::string why_not_apart(ITool&, const std::string&, size_t) { return "rows run apart only on Windows so far"; }
std::string why_not_asleep(ITool& row, const std::string& library, size_t bytes) { return why_not_apart(row, library, bytes); }
std::shared_ptr<RowProcess> start_row_process(const std::string&, std::string& why) { why = "rows run apart only on Windows so far"; return {}; }
RowInstance row_apart(std::shared_ptr<RowProcess>) { return {nullptr, [](ITool*) {}}; }
bool is_row_apart(const ITool*) { return false; }
int row_host_main(int, char**) { return 1; }
}  // namespace nodus
#else
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <intrin.h>

namespace nodus {
namespace {

constexpr size_t kRoom = size_t(8) << 20;   // the most one message carries; untouched pages cost nothing
constexpr size_t kInMessage = size_t(1) << 20;   // a tensor up to this goes in the message: a copy between processes costs
                                                 // about 150 us before its first byte, and saves one of two copies after

enum class Op : uint32_t {
    // the house asks
    Load = 1, Initialize, Restore, Save, Control, Run, Shutdown, Quit,
    // the row's process answers
    Done, Failed,
    // the row asks, during a run
    Publish, Consume, CanPublish, Connected, Carries, Batch, Describe, Fill, Take, Stress,
};
enum : uint32_t { House = 0, Row = 1 };

struct Wire {
    std::atomic<uint32_t> turn, asleep[2];
    Op op;
    int32_t a, b;
    uint64_t id, at, bytes;   // `bytes` of data follow; for Fill and Take they are the tensor's, at `at` in the row's process,
                              // or with `at` 0 in the message (Take: after its NodusTensorDesc)
    alignas(16) uint8_t data[1];
};
constexpr size_t kWireBytes = offsetof(Wire, data) + kRoom;

struct RunHead {
    ToolInputState input{};
    double dt = 0.;
    uint64_t tick = 0, capacity = 0;
    int32_t default_type = 0, arrival = 0;
    uint32_t has_input = 0, has_ports = 0, gone = 0, ended = 0;
    uint64_t class_bytes = 0, field_bytes = 0;
    // Then `gone` or `ended` handles of the house, the shared fields' class when it is new (there only) and the fields,
    // and the stack.
};

struct Handle {
    HANDLE h = nullptr;
    Handle() = default;
    explicit Handle(HANDLE given) : h(given) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); }
};

struct Out {
    std::vector<uint8_t> bytes;
    template <class T> void value(const T& v) { raw(&v, sizeof(v)); }
    void raw(const void* p, size_t n) { const auto* b = static_cast<const uint8_t*>(p); bytes.insert(bytes.end(), b, b + n); }
    void text(const char* s) { const uint32_t n = uint32_t(s ? std::strlen(s) : 0); value(n); if (n) raw(s, n); }
};
struct In {
    const uint8_t* at;
    size_t left;
    template <class T> T value() { T v{}; raw(&v, sizeof(v)); return v; }
    void raw(void* p, size_t n) {
        if (n > left) throw std::runtime_error("a short message");
        if (n) std::memcpy(p, at, n);
        at += n;
        left -= n;
    }
    std::string text() { std::string s(std::min<size_t>(value<uint32_t>(), left), '\0'); raw(s.data(), s.size()); return s; }
};

// One side of the wire. The other side's turn ends when it gives the turn back.
struct Side {
    Wire* wire = nullptr;
    uint32_t me = House;
    HANDLE wake_me = nullptr, wake_other = nullptr, other = nullptr;   // `other`: the row's process, on the house's side

    void give() {
        const uint32_t to = me ^ 1u;
        wire->turn.store(to);
        if (wire->asleep[to].load()) SetEvent(wake_other);
    }
    // True when it is this side's turn; false when the other is gone, or `ms` went by.
    bool wait(DWORD ms) {
        for (int i = 0; i < 600; ++i) {   // a port call is back well within this; past it the thread sleeps
            if (wire->turn.load(std::memory_order_acquire) == me) return true;
            _mm_pause();
        }
        wire->asleep[me].store(1);
        const HANDLE on[2] = {wake_me, other};
        const uint64_t until = GetTickCount64() + ms;
        bool mine = false;
        while (!(mine = wire->turn.load() == me)) {
            const uint64_t now = GetTickCount64();
            if (ms != INFINITE && now >= until) break;
            const DWORD w = WaitForMultipleObjects(other ? 2 : 1, on, FALSE, ms == INFINITE ? INFINITE : DWORD(until - now));
            if (w == WAIT_OBJECT_0 + 1 || w == WAIT_FAILED) { mine = wire->turn.load() == me; break; }
        }
        wire->asleep[me].store(0);
        return mine;
    }
    void say(Op op, int32_t a = 0, int32_t b = 0, const void* data = nullptr, size_t bytes = 0) {
        if (bytes > kRoom) throw std::runtime_error("more than 8 MiB in one message to or from the row's process");
        wire->op = op; wire->a = a; wire->b = b; wire->bytes = bytes;
        if (bytes) std::memmove(wire->data, data, bytes);
    }
};

std::vector<uint8_t> stack_bytes(const RawStackFrame* frame) {
    size_t n = 0;
    if (!frame) return std::vector<uint8_t>(sizeof(uint64_t));
    if (!gp_raw_stack_frame_serialized_size(frame, &n)) throw std::runtime_error("its stack could not be read");
    std::vector<uint8_t> out(n);
    if (!gp_raw_stack_frame_serialize(frame, out.data(), out.size(), &n)) throw std::runtime_error("its stack could not be read");
    return out;
}
// Every tensor handle on a serialised stack, given to `change`. Pointers mean nothing in another process.
template <class F> void stack_handles(std::vector<uint8_t>& stack, F&& change) {
    auto& types = ValueTypeRegistry::global();
    static const ValueTypeId tensor = types.builtin(VT_ABSTRACT_TENSOR), last = types.builtin(VT_ROW_ADDRESS);
    static const ValueTypeId pointers[] = {types.builtin(VT_VOID_PTR), types.builtin(VT_EIGEN_TENSOR), types.builtin(VT_TORCH_TENSOR), types.builtin(VT_UTF16_VIEW)};
    uint64_t count = 0;
    std::memcpy(&count, stack.data(), sizeof(count));
    uint8_t* bytes = stack.data() + sizeof(count);
    for (uint64_t i = 0; i < count;) {
        ValueTypeId id = kInvalidValueTypeId;
        std::memcpy(&id, bytes + count + i * sizeof(id), sizeof(id));
        const ValueType* type = types.get(id);
        if (!type || !type->size || id > last || std::find(std::begin(pointers), std::end(pointers), id) != std::end(pointers))
            throw std::runtime_error("its stack holds a pointer or a type only the house knows");
        if (id == tensor && type->size == sizeof(uint64_t)) {
            uint64_t handle = 0;
            std::memcpy(&handle, bytes + i, sizeof(handle));
            if (handle) { handle = change(handle); std::memcpy(bytes + i, &handle, sizeof(handle)); }
        }
        i += type->size;
    }
}

struct Mapped {   // a tensor's own memory while it is copied
    uint64_t id;
    void* data = nullptr;
    uint64_t bytes = 0;
    explicit Mapped(uint64_t handle) : id(handle) { if (nodus_tensor_map(id, &data, &bytes) != NODUS_OK) { data = nullptr; bytes = 0; } }
    ~Mapped() { if (data) nodus_tensor_unmap(id); }
    Mapped(const Mapped&) = delete;
    Mapped& operator=(const Mapped&) = delete;
};

// A freed handle's number goes to the next tensor made, so a number is the same tensor only while it looks the same.
bool alike(const NodusTensorDesc& a, const NodusTensorDesc& b) {
    return a.dtype == b.dtype && a.rank == b.rank && a.rank <= NODUS_TENSOR_MAX_RANK && std::equal(a.shape, a.shape + a.rank, b.shape);
}

std::string exit_text(DWORD code) {
    if (code == EXCEPTION_ACCESS_VIOLATION) return "its process touched memory it may not";
    if (code == 0xC0000374) return "its process spoiled its heap";
    if (code == EXCEPTION_STACK_OVERFLOW) return "its process ran out of stack";
    char text[64];
    std::snprintf(text, sizeof(text), "its process ended (0x%08lx)", code);
    return text;
}
std::string windows_error(const char* what) { return std::string(what) + " failed (" + std::to_string(GetLastError()) + ")"; }

}  // namespace

// ---- the house's side ----------------------------------------------------------------------------------------------

class RowProcess {
public:
    RowProcess() = default;
    RowProcess(const RowProcess&) = delete;
    RowProcess& operator=(const RowProcess&) = delete;
    ~RowProcess() {
        if (ready_ && !dead_) try {   // what the row held and lets go of now is let go of here too
            ask(Op::Quit, 2000);
            In in{side_.wire->data, size_t(side_.wire->bytes)};
            for (uint32_t n = in.value<uint32_t>(); n--;) destroyed(in.value<uint64_t>());
            WaitForSingleObject(process_.h, 500);
        } catch (...) {}
        if (side_.wire) UnmapViewOfFile(side_.wire);
        // The job goes with its handle, and the process with the job.
    }

    bool start(const std::string& library, std::string& why) {
        HMODULE core = GetModuleHandleA("nodus_tensor_core.dll");   // the host stands beside the library both load
        std::vector<wchar_t> beside(32768);
        if (!core || !GetModuleFileNameW(core, beside.data(), DWORD(beside.size()))) { why = "the tensor library's place is unknown"; return false; }
        const std::filesystem::path exe = std::filesystem::path(beside.data()).replace_filename(L"nodus_row_host.exe");
        std::error_code e;
        if (!std::filesystem::is_regular_file(exe, e)) { why = "nodus_row_host.exe is not beside the tensor library"; return false; }

        SECURITY_ATTRIBUTES shared{sizeof(shared), nullptr, TRUE};
        memory_.h = CreateFileMappingW(INVALID_HANDLE_VALUE, &shared, PAGE_READWRITE, 0, DWORD(kWireBytes), nullptr);
        wake_house_.h = CreateEventW(&shared, FALSE, FALSE, nullptr);
        wake_row_.h = CreateEventW(&shared, FALSE, FALSE, nullptr);
        job_.h = CreateJobObjectW(nullptr, nullptr);
        if (!memory_.h || !wake_house_.h || !wake_row_.h || !job_.h) { why = windows_error("making its channel"); return false; }
        side_.wire = static_cast<Wire*>(MapViewOfFile(memory_.h, FILE_MAP_ALL_ACCESS, 0, 0, kWireBytes));
        if (!side_.wire) { why = windows_error("mapping its channel"); return false; }
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
        if (!SetInformationJobObject(job_.h, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) { why = windows_error("limiting its job"); return false; }

        // It gets the channel and the house's error log, and no other handle of the house.
        Handle log;
        const HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
        if (err && err != INVALID_HANDLE_VALUE) DuplicateHandle(GetCurrentProcess(), err, GetCurrentProcess(), &log.h, 0, TRUE, DUPLICATE_SAME_ACCESS);
        HANDLE given[4] = {memory_.h, wake_house_.h, wake_row_.h, log.h};
        SIZE_T need = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &need);
        std::vector<uint8_t> room(need);
        auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(room.data());
        if (!InitializeProcThreadAttributeList(list, 1, 0, &need)) { why = windows_error("starting its process"); return false; }
        const bool listed = UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, given, (log.h ? 4 : 3) * sizeof(HANDLE), nullptr, nullptr);
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.lpAttributeList = list;
        if (log.h) { startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES; startup.StartupInfo.hStdOutput = startup.StartupInfo.hStdError = log.h; }
        std::wstring command = L"\"" + exe.wstring() + L"\"";
        for (HANDLE h : {memory_.h, wake_house_.h, wake_row_.h}) command += L" " + std::to_wstring(reinterpret_cast<uintptr_t>(h));
        PROCESS_INFORMATION made{};
        const bool started = listed && CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE,
                                                      CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &startup.StartupInfo, &made);
        if (!started) why = windows_error("starting its process");
        DeleteProcThreadAttributeList(list);
        if (!started) return false;
        process_.h = made.hProcess;
        const Handle thread(made.hThread);
        if (!AssignProcessToJobObject(job_.h, process_.h) || ResumeThread(thread.h) == DWORD(-1)) {
            why = windows_error("starting its process");
            TerminateProcess(process_.h, 1);
            return false;
        }
        side_.wake_me = wake_house_.h; side_.wake_other = wake_row_.h; side_.other = process_.h;
        try {
            side_.say(Op::Load, 0, 0, library.data(), library.size());
            exchange(kStartLimitMs, nullptr);
        } catch (const std::exception& error) { why = error.what(); return false; }
        return ready_ = true;
    }

    // Asks, and serves the row's own calls until it is done; throws with why not. What it said is then on the wire.
    void ask(Op op, DWORD limit = kStartLimitMs, int32_t a = 0, const void* data = nullptr, size_t bytes = 0, const ToolRowPortAccess* ports = nullptr) {
        if (dead_) throw std::runtime_error(why_dead_);
        side_.say(op, a, 0, data, bytes);
        exchange(limit, ports);
    }
    const Wire& said() const { return *side_.wire; }
    bool dead() const { return dead_; }

    // Drops the handles the house no longer has from those the row's process holds a copy of, giving each to `gone`.
    template <class F> void forget_gone(F&& gone) {
        NodusTensorDesc d{};
        std::erase_if(known_, [&](const auto& k) { if (nodus_tensor_describe(k.first, &d) == NODUS_OK && alike(d, k.second)) return false; gone(k.first); return true; });
    }
    void destroyed(uint64_t id) { if (known_.erase(id)) nodus_tensor_destroy(id); }

private:
    [[noreturn]] void end(const std::string& why) {
        dead_ = true;
        why_dead_ = why;
        TerminateJobObject(job_.h, 1);
        throw std::runtime_error(why);
    }
    void exchange(DWORD limit, const ToolRowPortAccess* ports) {
        Wire& w = *side_.wire;
        for (;;) {
            side_.give();
            if (!side_.wait(limit)) {
                DWORD code = STILL_ACTIVE;
                GetExitCodeProcess(process_.h, &code);
                end(code == STILL_ACTIVE ? "it did not return within " + std::to_string(limit / 1000) + " s, so its process was ended" : exit_text(code));
            }
            if (w.op == Op::Done) return;
            if (w.op == Op::Failed) {
                const std::string why(reinterpret_cast<const char*>(w.data), size_t(std::min<uint64_t>(w.bytes, 2000)));
                if (w.a) end(why);   // a fault: what it holds cannot be trusted
                throw std::runtime_error(why);
            }
            serve(w, ports);
        }
    }
    void serve(Wire& w, const ToolRowPortAccess* p) {
        const size_t bytes = size_t(std::min<uint64_t>(w.bytes, kRoom));
        switch (w.op) {
        case Op::Publish: w.a = p && p->publish ? p->publish(p->host, w.a, w.data, bytes) : 0; w.bytes = 0; return;
        case Op::Consume: {
            size_t got = 0;
            const int32_t port = w.a, carries = p && p->carries ? p->carries(p->host, port, 0) : 0;
            w.a = p && p->consume ? p->consume(p->host, port, w.data, bytes, &got) : 0;
            if (w.a && carries == 2) end("its port carries a pointer, which means nothing in another process");
            w.b = carries;
            w.bytes = got;
            return;
        }
        case Op::CanPublish: w.a = p && p->can_publish ? p->can_publish(p->host, w.a, w.b) : 0; return;
        case Op::Connected: w.a = p && p->connected ? p->connected(p->host, w.a) : 0; return;
        case Op::Carries: w.a = p && p->carries ? p->carries(p->host, w.a, 1) : 0; return;
        case Op::Batch: w.a = p && p->batch ? p->batch(p->host, w.a) : w.a; return;
        case Op::Stress: {
            int32_t level = 0, budget = 0;
            if (p && p->stress) p->stress(p->host, &level, &budget);
            w.a = level; w.b = budget;
            return;
        }
        case Op::Describe: {
            NodusTensorDesc d{};
            w.a = nodus_tensor_describe(w.id, &d) == NODUS_OK && d.dtype != NODUS_DTYPE_PTR;
            std::memcpy(w.data, &d, sizeof(d));
            w.bytes = sizeof(d);
            return;
        }
        case Op::Fill: {
            const Mapped m(w.id);
            w.a = m.data && m.bytes == w.bytes;
            if (w.a && w.at) w.a = WriteProcessMemory(process_.h, reinterpret_cast<void*>(w.at), m.data, size_t(m.bytes), nullptr);
            else if (w.a && (w.a = m.bytes <= kInMessage)) std::memcpy(w.data, m.data, size_t(m.bytes));
            if (w.a) know(w.id);
            w.bytes = 0;
            return;
        }
        case Op::Take: take(w); return;
        default: end("its process said something unknown");
        }
    }
    bool read(const Wire& w, uint64_t from, void* to, size_t n) const {   // part of the tensor a Take is about
        if (w.at) return ReadProcessMemory(process_.h, reinterpret_cast<void*>(w.at + from), to, n, nullptr) != 0;
        if (from + n > kInMessage) return false;
        std::memcpy(to, w.data + sizeof(NodusTensorDesc) + from, n);
        return true;
    }
    // The row's tensor into the house's: a new one, or the one it came from where the two differ.
    void take(Wire& w) {
        const uint64_t bytes = w.bytes;
        w.bytes = 0;
        w.a = 0;
        NodusTensorDesc d{}, now{};
        std::memcpy(&d, w.data, sizeof(d));
        if (!w.id) {
            if (d.dtype == NODUS_DTYPE_PTR || d.rank > NODUS_TENSOR_MAX_RANK) return;
            const uint64_t made = nodus_tensor_create(d.dtype, d.rank, d.shape);
            if (!made) return;
            bool copied = false;
            {
                const Mapped m(made);
                copied = !bytes || (m.data && m.bytes == bytes && read(w, 0, m.data, size_t(bytes)));
            }
            if (!copied) { nodus_tensor_destroy(made); return; }
            know(made);
            w.id = made;
            w.a = 1;
            return;
        }
        if (nodus_tensor_describe(w.id, &now) != NODUS_OK) return;
        if (!alike(d, now)) {   // one of the two numbers went to another tensor: when it is the row's, it has ended this one
            if (const auto k = known_.find(w.id); k != known_.end() && alike(k->second, now)) destroyed(w.id);
            return;
        }
        const Mapped m(w.id);
        if (!m.data || m.bytes != bytes) return;
        chunk_.resize(size_t(1) << 18);
        for (uint64_t at = 0; at < bytes; at += chunk_.size()) {
            const size_t n = size_t(std::min<uint64_t>(chunk_.size(), bytes - at));
            if (!read(w, at, chunk_.data(), n)) return;
            auto* to = static_cast<uint8_t*>(m.data) + at;
            if (std::memcmp(to, chunk_.data(), n)) std::memcpy(to, chunk_.data(), n);
        }
        w.a = 1;
    }
    void know(uint64_t id) { NodusTensorDesc d{}; if (nodus_tensor_describe(id, &d) == NODUS_OK) known_[id] = d; }

    Side side_;
    Handle memory_, wake_house_, wake_row_, job_, process_;
    std::unordered_map<uint64_t, NodusTensorDesc> known_;   // the house's tensors the row's process has a copy of
    std::vector<uint8_t> chunk_;
    bool ready_ = false, dead_ = false;
    std::string why_dead_ = "its process is gone";
};

namespace {

class RowApart final : public ITool {
public:
    explicit RowApart(std::shared_ptr<RowProcess> p) : p_(std::move(p)) { look(); }
    const char* id_cstr() const noexcept override { return id_.c_str(); }
    const char* name_cstr() const noexcept override { return name_.c_str(); }
    ToolCaps caps() const override { return ToolCaps::None; }   // it cannot draw into the house's memory
    void initialize(const ToolInitContext& c) override {
        const uint64_t user = reinterpret_cast<uintptr_t>(c.user);
        const std::lock_guard<std::mutex> lock(turn_);
        p_->ask(Op::Initialize, kStartLimitMs, 0, &user, sizeof(user));
        look();
    }
    void shutdown() override { const std::lock_guard<std::mutex> lock(turn_); try { p_->ask(Op::Shutdown); } catch (...) {} }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}

    void execute_stack(ToolStackContext& c) override {
        const std::lock_guard<std::mutex> lock(turn_);
        if (p_->dead()) p_->ask(Op::Run);   // says why again
        auto* fields = c.object ? static_cast<TableObject*>(c.object->host) : nullptr;
        if (fields && fields->table_class().bytes > kMostFields) throw std::runtime_error("its table's shared fields are more than 4 MiB");
        RunHead h;
        if (c.input) { h.input = *c.input; h.has_input = 1; }
        h.dt = c.dt; h.tick = c.tick_id; h.arrival = c.flow_arrival; h.default_type = int32_t(c.stack.default_type);
        h.has_ports = c.row_ports != nullptr;
        h.capacity = c.stack.raw ? c.stack.raw->byte_capacity : 0;
        out_.bytes.clear();
        out_.value(h);
        p_->forget_gone([&](uint64_t id) { out_.value(id); ++h.gone; });
        if (fields) {
            if (!class_.bytes || !class_.same_layout(fields->table_class())) {
                class_ = fields->table_class();
                const std::string text = serialize_table_class(class_);
                h.class_bytes = text.size();
                out_.raw(text.data(), text.size());
            }
            h.field_bytes = class_.bytes;
            out_.raw(fields->data(), size_t(class_.bytes));
        }
        std::memcpy(out_.bytes.data(), &h, sizeof(h));
        auto stack = stack_bytes(c.stack.raw);
        stack_handles(stack, [](uint64_t id) { return id; });   // refuses here what the other side could not hold
        out_.raw(stack.data(), stack.size());
        p_->ask(Op::Run, kRunLimitMs, 0, out_.bytes.data(), out_.bytes.size(), c.row_ports);
        const Wire& w = p_->said();
        In in{w.data, size_t(w.bytes)};
        const auto end = in.value<RunHead>();
        std::vector<uint64_t> ended(end.ended);
        in.raw(ended.data(), ended.size() * sizeof(uint64_t));
        if (fields && end.field_bytes == fields->table_class().bytes) in.raw(fields->data(), size_t(end.field_bytes));
        if (c.stack.raw && !gp_raw_stack_frame_deserialize(c.stack.raw, in.at, in.left)) throw std::runtime_error("its stack could not be put back");
        c.succeeded = w.a != 0;
        for (const uint64_t id : ended) p_->destroyed(id);
    }

    // One whose process is gone gives the last state it is known to have had, so another version can take its place.
    bool serialize(OutputArchive& out) const override {
        const std::lock_guard<std::mutex> lock(turn_);
        if (!p_->dead()) {
            p_->ask(Op::Save);
            const Wire& w = p_->said();
            saved_ = w.a != 0;
            state_.assign(w.data, w.data + w.bytes);
        }
        return saved_ && (state_.empty() || out.write(state_.data(), state_.size()));
    }
    bool deserialize(InputArchive& in) override {
        const std::lock_guard<std::mutex> lock(turn_);
        auto* memory = dynamic_cast<MemoryInputArchive*>(&in);
        if (!memory) return false;
        std::vector<uint8_t> state(memory->remaining());
        if (!state.empty() && !memory->read(state.data(), state.size())) return false;
        p_->ask(Op::Restore, kStartLimitMs, 0, state.data(), state.size());
        if (!p_->said().a) return false;
        state_ = std::move(state);
        saved_ = true;
        look();
        return true;
    }

    int32_t row_height_px() const override { return height_; }
    int32_t row_port_count() const override { return int32_t(ports_.size()); }
    ToolRowPort row_port(int32_t i) const override {
        if (i < 0 || size_t(i) >= ports_.size()) return {};
        auto p = ports_[size_t(i)].spec;
        p.name = ports_[size_t(i)].name.c_str();
        return p;
    }
    int32_t row_control_count() const override { return int32_t(controls_.size()); }
    ToolRowControl row_control(int32_t i) const override {
        if (i < 0 || size_t(i) >= controls_.size()) return {};
        auto c = controls_[size_t(i)].spec;
        c.label = controls_[size_t(i)].name.c_str();
        return c;
    }
    void on_row_control(int32_t id, const ToolRowControlEvent& event) override {
        const std::lock_guard<std::mutex> lock(turn_);
        p_->ask(Op::Control, kStartLimitMs, id, &event, sizeof(event));
        look();
    }
    ToolTensorRole tensor_role() const override { return role_; }

private:
    template <class T> struct Named { T spec; std::string name; };
    // Every answer but a run's and a save's carries how the row looks from outside.
    void look() {
        const Wire& w = p_->said();
        In in{w.data, size_t(w.bytes)};
        id_ = in.text(); name_ = in.text();
        height_ = in.value<int32_t>();
        role_ = in.value<ToolTensorRole>();
        ports_.resize(in.value<uint32_t>());
        for (auto& p : ports_) { p.spec = in.value<ToolRowPort>(); p.name = in.text(); }
        controls_.resize(in.value<uint32_t>());
        for (auto& c : controls_) { c.spec = in.value<ToolRowControl>(); c.name = in.text(); }
    }

    std::shared_ptr<RowProcess> p_;
    mutable std::mutex turn_;
    mutable std::vector<uint8_t> state_;
    mutable bool saved_ = false;
    Out out_;
    TableClass class_;   // of the shared fields its process has
    std::string id_, name_;
    int32_t height_ = 0;
    ToolTensorRole role_ = ToolTensorRole::Owner;
    std::vector<Named<ToolRowPort>> ports_;
    std::vector<Named<ToolRowControl>> controls_;
};

// The built rows a merged row makes from the catalogue (fuse_source.h), as their libraries: they go with it. False when
// one is missing or has none; a row that is not merged has none.
bool rows_of_merged(const std::string& library, std::vector<std::string>& out) {
    const HMODULE dll = GetModuleHandleA(library.c_str());
    const auto names = dll ? reinterpret_cast<const char* const* (*)()>(GetProcAddress(dll, "nodus_fused_rows")) : nullptr;
    if (!names) return false;
    for (const char* const* n = names(); *n; ++n) {
        const auto* entry = tool_registry_global().find(tool_registry_global().resolve(*n));
        if (!entry || entry->library_path.empty()) return false;
        if (std::find(out.begin(), out.end(), entry->library_path) == out.end()) out.push_back(entry->library_path);
    }
    return true;
}
// What a library asks of others, from its own loaded image: the parts of the house that are not in the row's process.
std::string shares_with_house(const std::string& library) {
    const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleA(library.c_str()));
    if (!base) return "its library is not loaded";
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const auto& table = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!table.VirtualAddress) return {};
    for (const auto* d = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + table.VirtualAddress); d->Name; ++d) {
        const char* from = reinterpret_cast<const char*>(base + d->Name);
        if (!_stricmp(from, "nodus_headless.dll")) return "it works on a graph itself";
        for (const char* graphics : {"opengl32.dll", "vulkan-1.dll", "SDL2.dll", "SDL3.dll"})
            if (!_stricmp(from, graphics)) return "it draws with the house's graphics";
        if (_stricmp(from, "nodus_tensor_core.dll") || !d->OriginalFirstThunk) continue;
        for (const auto* t = reinterpret_cast<const IMAGE_THUNK_DATA*>(base + d->OriginalFirstThunk); t->u1.AddressOfData; ++t) {
            if (IMAGE_SNAP_BY_ORDINAL(t->u1.Ordinal)) continue;
            const char* name = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + t->u1.AddressOfData)->Name;
            if (std::strstr(name, "tool_registry_global")) {
                std::vector<std::string> rows;
                if (!rows_of_merged(library, rows)) return "it makes other rows from the house's catalogue";
                for (const auto& row : rows) if (std::string no = shares_with_house(row); !no.empty()) return std::filesystem::path(row).stem().string() + " in it: " + no;
                continue;
            }
            for (const char* graphics : {"gl_context", "create_opengl", "opengl_storage", "vulkan"})
                if (std::strstr(name, graphics)) return "it uses the house's graphics memory";
        }
    }
    return {};
}

bool hears_from_outside(const std::string& library) {
    const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleA(library.c_str()));
    if (!base) return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const auto& table = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (table.VirtualAddress)
        for (const auto* d = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + table.VirtualAddress); d->Name; ++d)
            for (const char* outside : {"ws2_32.dll", "winhttp.dll", "wininet.dll", "winmm.dll", "hid.dll"})
                if (!_stricmp(reinterpret_cast<const char*>(base + d->Name), outside)) return true;
    return false;
}
}  // namespace

std::string why_not_apart(ITool& row, const std::string& library, size_t object_bytes) {
    if (library.empty()) return "it was made in memory, not from a library";
    if (row.nested_canvas()) return "it holds a canvas";
    if (row.flow_role() != ToolFlow::None) return "it steers its table";
    if (row.tensor_role() == ToolTensorRole::Returns) return "it hands back the table's used tensors";
    if (object_bytes > kMostFields) return "its table's shared fields are more than 4 MiB";
    return shares_with_house(library);
}

std::string why_not_asleep(ITool& row, const std::string& library, size_t object_bytes) {
    if (std::string no = why_not_apart(row, library, object_bytes); !no.empty()) return no;
    std::vector<std::string> all;
    (void)rows_of_merged(library, all);
    all.push_back(library);
    for (const auto& one : all) if (hears_from_outside(one)) return "it hears from outside the graph, and asleep it would not";
    return {};
}

std::shared_ptr<RowProcess> start_row_process(const std::string& library, std::string& why) {
    std::string all = library;
    std::vector<std::string> rows;
    (void)rows_of_merged(library, rows);
    for (const auto& row : rows) all += "\n" + row;
    auto p = std::make_shared<RowProcess>();
    return p->start(all, why) ? p : nullptr;
}
RowInstance row_apart(std::shared_ptr<RowProcess> process) {
    return RowInstance(new RowApart(std::move(process)), [](ITool* t) { delete t; });
}
bool is_row_apart(const ITool* row) { return dynamic_cast<const RowApart*>(row) != nullptr; }

// ---- the row's side ------------------------------------------------------------------------------------------------

namespace {

struct Host {
    Side side;
    ITool* row = nullptr;
    void (*destroy)(ITool*) = nullptr;
    RawStackFrame frame{};
    std::unordered_map<uint64_t, uint64_t> mine, theirs;   // the house's handle -> the copy here, and back
    std::vector<uint64_t> arrived;                          // copies filled this run and not handed on since
    std::vector<uint64_t> let_go;                           // the house's handles whose copy's number went to another tensor
    bool only_reads = false;
    std::unique_ptr<TableObject> fields;   // the table's shared fields here; where they are stays the same between runs

    Wire& w() { return *side.wire; }
    void turn() { side.give(); side.wait(INFINITE); }
    void call(Op op, int32_t a = 0, int32_t b = 0, const void* data = nullptr, size_t bytes = 0) { side.say(op, a, b, data, bytes); turn(); }

    uint64_t arrive(uint64_t theirs_id) {   // the house's handle, as a tensor here
        w().id = theirs_id;
        call(Op::Describe);
        if (!w().a) return 0;
        NodusTensorDesc d{}, have{};
        std::memcpy(&d, w().data, sizeof(d));
        uint64_t here = 0;
        if (const auto known = mine.find(theirs_id); known != mine.end()) {
            here = known->second;
            const bool lives = nodus_tensor_describe(here, &have) == NODUS_OK;
            if (!lives || !alike(have, d)) {
                if (lives) nodus_tensor_destroy(here);
                theirs.erase(here);
                mine.erase(known);
                here = 0;
            }
        }
        if (!here) {
            here = nodus_tensor_create(d.dtype, d.rank, d.shape);
            if (!here) throw std::runtime_error("no memory for a tensor in its process");
            // The library gives a number again: the copy that had it ended in this very run, and so did the house's own.
            if (const auto was = theirs.find(here); was != theirs.end()) { let_go.push_back(was->second); mine.erase(was->second); }
            mine[theirs_id] = here;
            theirs[here] = theirs_id;
        }
        const Mapped m(here);
        side.say(Op::Fill);
        w().id = theirs_id;
        w().at = m.bytes > kInMessage ? reinterpret_cast<uintptr_t>(m.data) : 0;
        w().bytes = m.bytes;
        turn();
        if (!w().a && m.bytes) throw std::runtime_error("a tensor could not be copied to its process");
        if (m.bytes && m.bytes <= kInMessage) std::memcpy(m.data, w().data, size_t(m.bytes));
        arrived.push_back(here);
        return here;
    }
    uint64_t hand_on(uint64_t id) {   // a tensor here, as the house's handle
        NodusTensorDesc d{};
        if (nodus_tensor_describe(id, &d) != NODUS_OK) return 0;
        const bool given = std::erase(arrived, id) != 0;
        const auto known = theirs.find(id);
        if (known != theirs.end() && only_reads && given) return known->second;
        const Mapped m(id);
        side.say(Op::Take, 0, 0, &d, sizeof(d));
        w().id = known == theirs.end() ? 0 : known->second;
        w().at = m.bytes > kInMessage ? reinterpret_cast<uintptr_t>(m.data) : 0;
        w().bytes = m.bytes;
        if (m.bytes && !w().at) std::memcpy(w().data + sizeof(d), m.data, size_t(m.bytes));
        turn();
        if (!w().a) {   // the house's own is another tensor or gone: this is one of the row's now
            if (known == theirs.end()) throw std::runtime_error("a tensor could not be copied to the house");
            mine.erase(known->second);
            theirs.erase(known);
            return hand_on(id);
        }
        const uint64_t out = w().id;
        mine[out] = id;
        theirs[id] = out;
        return out;
    }

    static int32_t publish(void* host, int32_t port, const void* bytes, size_t len) {
        auto& h = *static_cast<Host*>(host);
        if (!bytes) return 0;
        uint64_t id = 0;
        NodusTensorDesc d{};
        if (len == sizeof(id)) std::memcpy(&id, bytes, sizeof(id));
        if (id && nodus_tensor_describe(id, &d) == NODUS_OK) {
            h.call(Op::Carries, port);
            if (h.w().a == 1) { id = h.hand_on(id); bytes = &id; }
        }
        h.call(Op::Publish, port, 0, bytes, len);
        return h.w().a;
    }
    static int32_t consume(void* host, int32_t port, void* out, size_t capacity, size_t* written) {
        auto& h = *static_cast<Host*>(host);
        if (written) *written = 0;
        if (!out) return 0;
        h.side.say(Op::Consume, port);
        h.w().bytes = std::min(capacity, kRoom);
        h.turn();
        if (!h.w().a) return 0;
        const size_t got = std::min(size_t(h.w().bytes), capacity);
        const bool tensor = h.w().b == 1 && got == sizeof(uint64_t);
        std::memcpy(out, h.w().data, got);
        if (tensor) {
            uint64_t id = 0;
            std::memcpy(&id, out, sizeof(id));
            if (id) id = h.arrive(id);
            std::memcpy(out, &id, sizeof(id));
        }
        if (written) *written = got;
        return 1;
    }
    static int32_t can_publish(void* host, int32_t port, int32_t count) { auto& h = *static_cast<Host*>(host); h.call(Op::CanPublish, port, count); return h.w().a; }
    static int32_t batch(void* host, int32_t usual) { auto& h = *static_cast<Host*>(host); h.call(Op::Batch, usual); return h.w().a; }
    static int32_t stress(void* host, int32_t* level, int32_t* budget) {
        auto& h = *static_cast<Host*>(host);
        h.call(Op::Stress);
        *level = h.w().a; *budget = h.w().b;
        return *level || *budget ? 1 : 0;
    }
    static int32_t connected(void* host, int32_t port) { auto& h = *static_cast<Host*>(host); h.call(Op::Connected, port); return h.w().a; }

    void look(Out& out) {
        out.text(row->id_cstr()); out.text(row->name_cstr());
        out.value(row->row_height_px());
        out.value(row->tensor_role());
        const int32_t ports = std::max(0, row->row_port_count()), controls = std::max(0, row->row_control_count());
        out.value(uint32_t(ports));
        for (int32_t i = 0; i < ports; ++i) { const auto p = row->row_port(i); out.value(p); out.text(p.name); }
        out.value(uint32_t(controls));
        for (int32_t i = 0; i < controls; ++i) { const auto c = row->row_control(i); out.value(c); out.text(c.label); }
    }
    void load(const std::string& libraries) {
        std::string library, row_library;
        std::istringstream all(libraries);
        std::getline(all, library);
        for (char id[512]; std::getline(all, row_library);)
            if (!gp_plugin_load_from_path(row_library.c_str(), id, int(sizeof(id)))) throw std::runtime_error("a row in it does not load in its own process: " + row_library);
        const HMODULE dll = LoadLibraryA(library.c_str());
        if (!dll) throw std::runtime_error(windows_error("loading its library in its own process"));
        const auto make = reinterpret_cast<ITool* (*)()>(GetProcAddress(dll, "create_tool"));
        destroy = reinterpret_cast<void (*)(ITool*)>(GetProcAddress(dll, "destroy_tool"));
        row = make ? make() : nullptr;
        if (!row) throw std::runtime_error("its library makes no row in its own process");
        if (row->nested_canvas() || row->flow_role() != ToolFlow::None || row->tensor_role() == ToolTensorRole::Returns)
            throw std::runtime_error("this version holds a canvas, steers its table or hands back its tensors, so it runs in the house only");
    }
    void run(Out& out, int32_t& succeeded) {
        const std::vector<uint8_t> asked(w().data, w().data + w().bytes);
        In in{asked.data(), asked.size()};
        const auto h = in.value<RunHead>();
        for (uint32_t i = 0; i < h.gone; ++i)
            if (const auto it = mine.find(in.value<uint64_t>()); it != mine.end()) {
                theirs.erase(it->second);
                nodus_tensor_destroy(it->second);
                mine.erase(it);
            }
        if (h.class_bytes) {
            std::string text(size_t(std::min<uint64_t>(h.class_bytes, in.left)), '\0'), why;
            in.raw(text.data(), text.size());
            TableClass c;
            if (!parse_table_class(text, &c, &why)) throw std::runtime_error("its table's shared fields: " + why);
            fields = std::make_unique<TableObject>(std::move(c));
        }
        if (h.field_bytes) {
            if (!fields || fields->table_class().bytes != h.field_bytes) throw std::runtime_error("its table's shared fields are not the ones it knows");
            in.raw(fields->data(), size_t(h.field_bytes));
        }
        arrived.clear();
        only_reads = row->tensor_role() == ToolTensorRole::Borrower;
        std::vector<uint8_t> stack(in.at, in.at + in.left);
        stack_handles(stack, [&](uint64_t id) { return arrive(id); });
        if (!frame.backend && !raw_stack_init_frame(frame, std::max<size_t>(size_t(h.capacity), 4096))) throw std::runtime_error("no memory for its stack");
        if (!gp_raw_stack_frame_deserialize(&frame, stack.data(), stack.size())) throw std::runtime_error("its stack could not be set up");

        ToolRowPortAccess ports{};
        ports.host = this; ports.publish = publish; ports.consume = consume; ports.can_publish = can_publish; ports.connected = connected; ports.batch = batch; ports.stress = stress;
        ToolStackContext c{};
        c.stack.raw = &frame; c.stack.default_type = ValueTypeId(h.default_type);
        c.input = h.has_input ? &h.input : nullptr;
        c.row_ports = h.has_ports ? &ports : nullptr;
        auto shared = table_object_access(fields.get());
        c.object = h.field_bytes ? &shared : nullptr;
        c.dt = h.dt; c.tick_id = h.tick; c.flow_arrival = h.arrival;
        row->execute_stack(c);

        succeeded = c.succeeded;
        stack = stack_bytes(&frame);
        stack_handles(stack, [&](uint64_t id) { return hand_on(id); });
        if (!only_reads)   // what it was given to write into, and kept
            for (const uint64_t id : std::vector<uint64_t>(arrived)) hand_on(id);
        RunHead end{};
        end.field_bytes = h.field_bytes;
        out.value(end);
        ended(out, end.ended);
        if (h.field_bytes) out.raw(fields->data(), size_t(h.field_bytes));
        std::memcpy(out.bytes.data(), &end, sizeof(end));
        out.raw(stack.data(), stack.size());
    }
    void ended(Out& out, uint32_t& count) {   // the house's handles whose copy here the row has destroyed
        NodusTensorDesc d{};
        for (const uint64_t id : std::exchange(let_go, {})) { out.value(id); ++count; }
        for (auto it = theirs.begin(); it != theirs.end();) {
            if (nodus_tensor_describe(it->first, &d) == NODUS_OK) { ++it; continue; }
            out.value(it->second);
            ++count;
            mine.erase(it->second);
            it = theirs.erase(it);
        }
    }
    // One request; false after the last.
    bool answer() {
        Out out;
        int32_t a = 1;
        const Op op = w().op;
        switch (op) {
        case Op::Load: load(std::string(reinterpret_cast<const char*>(w().data), size_t(w().bytes))); look(out); break;
        case Op::Initialize: {
            ToolInitContext c{};
            uint64_t user = 0;
            std::memcpy(&user, w().data, sizeof(user));
            c.user = reinterpret_cast<void*>(uintptr_t(user));
            row->initialize(c);
            look(out);
            break;
        }
        case Op::Restore: {
            const std::vector<uint8_t> state(w().data, w().data + w().bytes);
            MemoryInputArchive in(state);
            a = row->deserialize(in);
            look(out);
            break;
        }
        case Op::Save: { MemoryOutputArchive state; a = row->serialize(state); out.bytes = std::move(state.bytes); break; }
        case Op::Control: {
            ToolRowControlEvent event{};
            std::memcpy(&event, w().data, sizeof(event));
            row->on_row_control(w().a, event);
            look(out);
            break;
        }
        case Op::Run: run(out, a); break;
        case Op::Shutdown: row->shutdown(); look(out); break;
        case Op::Quit: {
            if (destroy) destroy(row);
            uint32_t count = 0;
            out.value(count);
            ended(out, count);
            std::memcpy(out.bytes.data(), &count, sizeof(count));
            break;
        }
        default: throw std::runtime_error("its process was asked something unknown");
        }
        side.say(Op::Done, a, 0, out.bytes.data(), out.bytes.size());
        return op != Op::Quit;
    }
};

}  // namespace

int row_host_main(int argc, char** argv) {
    if (argc != 4) return 2;
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    const auto given = [&](int i) { return reinterpret_cast<HANDLE>(uintptr_t(std::strtoull(argv[i], nullptr, 10))); };
    auto host = std::make_unique<Host>();
    host->side.wire = static_cast<Wire*>(MapViewOfFile(given(1), FILE_MAP_ALL_ACCESS, 0, 0, kWireBytes));
    host->side.me = Row;
    host->side.wake_other = given(2);
    host->side.wake_me = given(3);
    if (!host->side.wire) return 3;
    host->side.wait(INFINITE);
    for (bool more = true; more;) {
        std::string why;
        bool fault = false, threw = false;
        try { fault = !guarded([&] { more = host->answer(); }, why); }
        catch (const std::exception& e) { threw = true; why = e.what(); }
        catch (...) { threw = true; why = "an exception that is not a std::exception"; }
        if (fault || threw) host->side.say(Op::Failed, fault, 0, why.data(), std::min<size_t>(why.size(), 2000));
        host->side.give();
        if (fault) Sleep(INFINITE);   // the house ends this process; nothing here is safe to run again
        if (more) host->side.wait(INFINITE);
    }
    std::fflush(nullptr);
    TerminateProcess(GetCurrentProcess(), 0);   // no end of its own for anything the row left running
    return 0;
}

}  // namespace nodus
#endif
