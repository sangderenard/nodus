#include "thread_manager.h"

#include "graph_runtime.h"
#include "table_abi.h"
#include "stage_abi.h"
#include "table_flow.h"
#include "canvas_abi.h"
#include "canvas_row_tool.h"
#include "tool_api.h"
#include "table_tensor_tool.h"
#include "value_types.h"
#include "common/tensors/abstraction/abstract_tensor.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "common/tensors/abstraction/in_memory_backend.h"
#include "common/tensors/abstraction/tensor_registry.h"
#include "common/tensors/abstraction/tensor_types.h"

#ifndef NODUS_ENABLE_TORCH
#define NODUS_ENABLE_TORCH 0
#endif

#include <chrono>
#include "stage_abi.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include "console_logger.h"
#include "row_capsule.h"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

// The stop every table on a period of its own sleeps against: one kernel wait per run, none in between.
class FreePeriodStop {
public:
    using Clock = std::chrono::steady_clock;
#ifdef _WIN32
    FreePeriodStop() : stop_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~FreePeriodStop() { if (stop_) CloseHandle(stop_); }
    void stop() { SetEvent(stop_); }
    // One per table: Windows' ordinary timed waits are as coarse as 15.6 ms, a high-resolution timer is not.
    class Timer {
    public:
        Timer() {
            timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002, TIMER_ALL_ACCESS);
            if (!timer_) timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
        }
        ~Timer() { if (timer_) CloseHandle(timer_); }
        Timer(const Timer&) = delete;
        Timer& operator=(const Timer&) = delete;
        // False once stopped.
        bool sleep_until(FreePeriodStop& owner, Clock::time_point at) {
            const auto left = std::chrono::duration_cast<std::chrono::nanoseconds>(at - Clock::now()).count();
            if (left <= 0) return WaitForSingleObject(owner.stop_, 0) == WAIT_TIMEOUT;
            LARGE_INTEGER due;
            due.QuadPart = -std::max<long long>(1, left / 100);
            if (!timer_ || !SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE))
                return WaitForSingleObject(owner.stop_, DWORD(left / 1000000 + 1)) == WAIT_TIMEOUT;
            const HANDLE both[2] = {owner.stop_, timer_};
            return WaitForMultipleObjects(2, both, FALSE, INFINITE) == WAIT_OBJECT_0 + 1;
        }
    private:
        HANDLE timer_ = nullptr;
    };
private:
    HANDLE stop_ = nullptr;
#else
    void stop() {
        { std::lock_guard<std::mutex> lock(mu_); stopped_ = true; }
        cv_.notify_all();
    }
    struct Timer {
        bool sleep_until(FreePeriodStop& owner, Clock::time_point at) {
            std::unique_lock<std::mutex> lock(owner.mu_);
            return !owner.cv_.wait_until(lock, at, [&] { return owner.stopped_; });
        }
    };
private:
    std::mutex mu_;
    std::condition_variable cv_;
    bool stopped_ = false;
#endif
};

namespace {
// A row whose run throws has failed this tick; its reason goes to stderr once for each new reason the row gives, so a
// faulted machine says why instead of going quiet, and a row failing every tick does not flood the log.
void report_row_fault(const ITool* row, const char* reason) {
    static std::mutex mutex;
    static std::unordered_map<const ITool*, std::string> last;
    const std::string text = reason ? reason : "";
    std::lock_guard<std::mutex> lock(mutex);
    auto& said = last[row];
    if (said == text) return;
    said = text;
    const char* name = row ? row->name_cstr() : "";
    std::fprintf(stderr, "[row fault] %s: %s\n", name && *name ? name : "(unnamed row)", text.c_str());
    std::fflush(stderr);
}
}  // namespace
#ifndef printf
#define printf(...) CONSOLE_PRINTF(__VA_ARGS__)
#endif
#ifndef fprintf
#define fprintf(file, ...) CONSOLE_PRINTF(__VA_ARGS__)
#endif
#ifndef NODUS_DEBUG_MOUSE_LISTENER
#define NODUS_DEBUG_MOUSE_LISTENER 0
#endif
#if NODUS_DEBUG_MOUSE_LISTENER
#define ML_DEBUGF(...) fprintf(stderr, __VA_ARGS__)
#else
#define ML_DEBUGF(...) do {} while (0)
#endif

// EventPayload is declared in canvas_abi.h and used for pointer-mode FIFO
// events published by the canvas.

extern bool canvas_get_module_input_state(GP_CanvasContext* canvas, int module_idx, ModuleInputState* out_state);
extern void canvas_clear_module_input_pulses(GP_CanvasContext* canvas, int module_idx);
extern void canvas_set_module_stack_snapshot(GP_CanvasContext* canvas, int module_idx, int row_idx, const float* values, int count);
extern void canvas_set_module_stack_snapshot_meta(GP_CanvasContext* canvas, int module_idx, int row_idx, const int* types, const int* counts, int count);

namespace {
// Set on every thread that runs a table's rows: the manager lane, pool lanes, Free lanes.
thread_local bool tl_table_worker = false;
struct ActiveRow {
    ITool* tool;
    double dt;
    bool forwarded = false;
};
thread_local ActiveRow* tl_active_row = nullptr;
struct RowScope {
    ActiveRow current;
    ActiveRow* previous = tl_active_row;
    RowScope(ITool* tool, double dt) : current{tool,dt} { tl_active_row = &current; }
    ~RowScope() { tl_active_row = previous; }
};
}  // namespace

bool nodus_current_thread_runs_tables() { return tl_table_worker; }
bool nodus_current_thread_forwards_tick(void* child, double dt) {
    auto* row = tl_active_row;
    if (!row || row->forwarded || row->dt != dt || !child) return false;
    const auto* id = row->tool->id_cstr();
    if (!id || std::strcmp(id,nodus::canvas_row::kCanvasRowToolId) || row->tool->nested_canvas() != child) return false;
    row->forwarded = true;
    return true;
}

namespace {
GP_TableTensorToolState* get_tensor_tool_state() {
    static GP_TableTensorToolState* state = gp_table_tensor_tool_create(nullptr);
    return state;
}
} // namespace
extern void canvas_set_module_stack_tail(GP_CanvasContext* canvas, int module_idx, const float* values, int count);

// Scheduling helpers used inside run_scheduled_tick.
namespace {

// Kahn topo sort. Returns empty vector on cycle.
static std::vector<int> topo_kahn(const std::vector<std::vector<int>>& succ) {
    int N = (int)succ.size();
    std::vector<int> indeg(N, 0);
    for (int i = 0; i < N; ++i) for (int j : succ[i]) if (j >= 0 && j < N) ++indeg[j];
    std::vector<int> q;
    q.reserve(N);
    for (int i = 0; i < N; ++i) if (indeg[i] == 0) q.push_back(i);
    std::vector<int> order;
    order.reserve(N);
    for (size_t idx = 0; idx < q.size(); ++idx) {
        int v = q[idx];
        order.push_back(v);
        for (int u : succ[v]) {
            if (u < 0 || u >= N) continue;
            --indeg[u];
            if (indeg[u] == 0) q.push_back(u);
        }
    }
    if ((int)order.size() != N) return {};
    return order;
}

// Compute ASAP times using iterative relaxation (works for cyclic graphs bounded by N iterations).
static std::vector<int> compute_asap_iter(int N, const std::vector<std::vector<int>>& succ) {
    std::vector<int> asap(N, 0);
    for (int iter = 0; iter < N; ++iter) {
        bool changed = false;
        for (int v = 0; v < N; ++v) {
            for (int u : succ[v]) {
                if (u < 0 || u >= N) continue;
                int want = asap[v] + 1;
                if (want > asap[u]) { asap[u] = want; changed = true; }
            }
        }
        if (!changed) break;
    }
    return asap;
}

static std::vector<int> compute_alap_iter(int N, const std::vector<std::vector<int>>& succ, int makespan) {
    std::vector<int> alap(N, makespan);
    for (int iter = 0; iter < N; ++iter) {
        bool changed = false;
        for (int v = 0; v < N; ++v) {
            for (int u : succ[v]) {
                if (u < 0 || u >= N) continue;
                int want = alap[u] - 1;
                if (want < alap[v]) { alap[v] = want; changed = true; }
            }
        }
        if (!changed) break;
    }
    return alap;
}

static bool point_in_rounded_rect(float px, float py, float w, float h, float r) {
    if (w <= 0.0f || h <= 0.0f) return false;
    r = std::clamp(r, 0.0f, 0.5f * std::min(w, h));
    float dx = 0.0f;
    float dy = 0.0f;
    if (px < r) {
        dx = r - px;
    } else if (px > w - r) {
        dx = px - (w - r);
    }
    if (py < r) {
        dy = r - py;
    } else if (py > h - r) {
        dy = py - (h - r);
    }
    return (dx * dx + dy * dy) <= (r * r);
}

// Helper: check whether an edge's tensor stride is large enough to safely carry a pointer value.
static bool edge_stride_allows_pointer(GP_TableContext* table, int edge_idx) {
    if (!table || edge_idx < 0) return false;
    GP_TableEdgeTensorSpecTyped spec{};
    if (!gp_table_edge_get_tensor_spec(table, edge_idx, &spec)) return false;
    uint64_t stride = 1;
    for (int32_t di = 0; di < spec.dim_count; ++di) {
        stride *= static_cast<uint64_t>(std::max(1, spec.dims[di]));
    }
    uint64_t bytes = stride * static_cast<uint64_t>(spec.elem_size);
    if (bytes >= static_cast<uint64_t>(sizeof(void*))) return true;
    // If the FIFO has an attached memory backend that explicitly supports
    // BYREF/pointer semantics, allow pointer-sized payloads even if the
    // configured elem_size is smaller than a host pointer.
    gp_mem_backend_handle_t h = gp_table_edge_get_backend(table, edge_idx);
    if (h && gp_mem_backend_supports_byref(h)) return true;
    return false;
}

static bool is_valid_event_payload_ptr(void* p) {
    uintptr_t v = reinterpret_cast<uintptr_t>(p);
    // Filter obvious invalids (null, all-ones) before dereferencing.
    if (v == 0 || v == static_cast<uintptr_t>(~0ULL)) return false;
    // Basic alignment check: payload contains pointers/ints so require pointer alignment.
    if ((v & (alignof(void*) - 1)) != 0) return false;
    return true;
}

static inline int32_t clamp_size_to_int32(size_t value) {
    constexpr size_t kMaxInt32 = static_cast<size_t>(std::numeric_limits<int32_t>::max());
    return static_cast<int32_t>(std::min(value, kMaxInt32));
}

// Helper: compute canonical table key for a module/contact, preferring
// the stable per-port UUID when the contact maps to a module frame port.
// The canvas a tick belongs to: the request names it (each canvas, nested or primary, submits its own); a request that
// names none is a standalone manager's and keeps the primary canvas.
static GP_CanvasContext* tick_canvas(const ThreadManager::TickRequest& req) {
    return req.canvas ? req.canvas : gp_canvas_get_singleton();
}

static uint64_t canvas_contact_key(GP_CanvasContext* cvs, int module_idx, int contact_idx) {
    // Fallback canonical composition
    uint64_t composed = ((uint64_t)static_cast<uint32_t>(module_idx) << 32) | ((uint64_t)static_cast<uint32_t>(contact_idx) << 16) | 0ull;
    if (!cvs) return composed;
    // Only consider module frame contacts
    const int frame_base = kModuleFrameContactBase;
    const int frame_end = frame_base + kModuleExtraLedCount * kModuleExtraLedRows;
    // Ordinary Input/Output row contacts use the canonical composed writer
    // identity.  Returning zero here made terminal scalar outputs resolve the
    // correct FIFO but then attempt publication with an invalid writer key;
    // the old headless smoke never noticed because it did not assert a value.
    if (contact_idx < frame_base || contact_idx >= frame_end) return composed;
    // Resolve the stable tool-row id only. Do NOT fall back to canonical
    // composed keys — the system now relies exclusively on the generated ids.
    uint64_t trid = gp_canvas_get_tool_row_id(cvs, module_idx, contact_idx);
    return trid;
}

// A row's authority over its own ports during its tick (research case 075069677cb74e3f9794914c9009cec5). The row's port
// p is the contact GP_CANVAS_ROW_PORT_CONTACT_BASE + row x GP_CANVAS_ROW_PORT_STRIDE + p; its edge is found and keyed
// exactly as an Output row (writer) or Input row (reader) finds and keys the edge at its contact.
struct RowPortBinding {
    const ThreadManager::TickRequest* req = nullptr;
    GP_TableContext* fifo_table = nullptr;
    int mod_idx = -1;
    int row = -1;
    int ports = 0;                                // it has contacts for this many (gp_canvas_row_port_span)
    bool owner = false;
    const char* trace = nullptr;
    int took_port = -1;                           // the input port that last gave a token in this run, and its edge's
    size_t took_edge = 0;                         // place in the request: a port with many edges goes on from there
};
// Opt-in FIFO diagnostics for live catalogue rows, including direct tree wires.
// Inspect only the handle value supplied by the row, never read a second sample.
static void trace_row_transfer(const RowPortBinding& b, int port, const char* op, const void* data, size_t len) {
    if (!b.trace) return;
    uint64_t word{};
    if (len==sizeof(word)) std::memcpy(&word,data,len);
    (std::fprintf)(stderr,"[row port] %s.%d %s bytes=%zu word=%llu\n",b.trace,port,op,len,(unsigned long long)word);
}
static int row_port_contact(int row, int port) {
    return GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE + port;
}
// An output of this table had no room: a table that runs on any input runs again once it has (port_empty.h).
static void refuse_output(const ThreadManager::TickRequest& req, int mod_idx, int contact, int32_t count) {
    if (const auto& settings = req.modules[static_cast<size_t>(mod_idx)].port_empty) settings->refuse(contact, count);
}
// The queue an output contact writes: its cable, else a declared port's own, else its wire to another canvas.
static bool output_queue(const ThreadManager::TickRequest& req, int mod_idx, int contact, GP_TableContext** table, int* edge) {
    *table = req.root_table ? req.root_table : req.modules[static_cast<size_t>(mod_idx)].table;
    for (const auto& e : req.edges)
        if (e.a_module == mod_idx && e.a_contact_idx == contact) { *edge = e.edge_idx; return *table != nullptr; }
    GP_CanvasContext* const canvas = tick_canvas(req);
    const uint64_t key = canvas && contact < GP_CANVAS_ROW_PORT_CONTACT_BASE ? gp_canvas_get_tool_row_id(canvas, mod_idx, contact) : 0;
    if (key && *table && gp_table_edge_index_for_key(*table, key, edge) && *edge >= 0) return true;
    return canvas && gp_canvas_find_tree_wire(canvas, mod_idx, contact, 1, table, edge) && *table;
}
static bool refused_has_room(const ThreadManager::TickRequest& req, int mod_idx) {
    const auto& settings = req.modules[static_cast<size_t>(mod_idx)].port_empty;
    return settings && std::any_of(settings->refused.begin(), settings->refused.end(), [&](const auto& r) {
        GP_TableContext* table = nullptr;
        int edge = -1;
        return output_queue(req, mod_idx, r.first, &table, &edge) && gp_table_edge_can_publish(table, edge, r.second);
    });
}
static int32_t row_port_publish(void* host, int32_t port, const void* bytes, size_t len) {
    auto* b = static_cast<RowPortBinding*>(host);
    if (!b || !b->req || !b->fifo_table || !bytes || port < 0 || port >= b->ports) return 0;
    const int contact = row_port_contact(b->row, port);
    // A direct Owner port hands ownership over on success. Unlike a stack
    // Input, its peer only sees delivered handles. Equal samples suppressed
    // by on_change and unread wheel evictions never reach that peer.
    const auto publish = [&](GP_TableContext* table, int edge) -> int32_t {
        int32_t dropped = 0;
        const auto key = canvas_contact_key(tick_canvas(*b->req), b->mod_idx, contact);
        const int32_t accepted = gp_table_edge_publish(table, edge, key, bytes, static_cast<int32_t>(len), &dropped);
        if (b->trace) trace_row_transfer(*b,port,accepted ? "out" : "blocked",bytes,len);
        if (b->owner && len == sizeof(uint64_t)) {
            unsigned long long ids[16];
            for (int32_t n; (n = gp_table_edge_take_overwritten(table, edge, ids, 16)) > 0;)
                for (int32_t i = 0; i < n; ++i) nodus_tensor_destroy(ids[i]);
        }
        if (!accepted) refuse_output(*b->req, b->mod_idx, contact, 1);
        return accepted ? 1 : 0;
    };
    for (const auto& e : b->req->edges) {
        if (e.a_module != b->mod_idx || e.a_contact_idx != contact) continue;
        return publish(b->fifo_table, e.edge_idx);
    }
    GP_TableContext* wire = nullptr;
    int wire_edge = -1;
    if (gp_canvas_find_tree_wire(tick_canvas(*b->req), b->mod_idx, contact, 1, &wire, &wire_edge)) {
        return publish(wire, wire_edge);
    }
    return 0;
}
static int32_t row_port_can_publish(void* host, int32_t port, int32_t count) {
    auto* b = static_cast<RowPortBinding*>(host);
    if (!b || !b->req || !b->fifo_table || port < 0 || port >= b->ports || count < 0) return 0;
    const int contact = row_port_contact(b->row, port);
    for (const auto& e : b->req->edges) {
        if (e.a_module != b->mod_idx || e.a_contact_idx != contact) continue;
        if (gp_table_edge_can_publish(b->fifo_table, e.edge_idx, count)) return 1;
        refuse_output(*b->req, b->mod_idx, contact, count);
        return 0;
    }
    GP_TableContext* wire = nullptr;
    int wire_edge = -1;
    if (gp_canvas_find_tree_wire(tick_canvas(*b->req), b->mod_idx, contact, 1, &wire, &wire_edge))
    {
        if (gp_table_edge_can_publish(wire, wire_edge, count)) return 1;
        refuse_output(*b->req, b->mod_idx, contact, count);
    }
    return 0;
}
static int32_t row_port_connected(void* host, int32_t port) {
    auto* b = static_cast<RowPortBinding*>(host);
    if (!b || !b->req || port < 0 || port >= b->ports) return 0;
    const int contact = row_port_contact(b->row, port);
    for (const auto& e : b->req->edges)
        if (e.a_module == b->mod_idx && e.a_contact_idx == contact) return 1;
    return gp_canvas_find_tree_wire(tick_canvas(*b->req), b->mod_idx, contact, 1, nullptr, nullptr) ? 1 : 0;
}
static int32_t row_port_batch(void* host, int32_t usual) {
    auto* b = static_cast<RowPortBinding*>(host);
    if (!b || !b->req || b->mod_idx < 0) return usual;
    const auto& batch = b->req->modules[static_cast<size_t>(b->mod_idx)].batch;
    if (!batch) return usual;
    batch->by_row.store(true, std::memory_order_relaxed);
    return batch->most;
}
static int32_t row_port_stress(void* host, int32_t* level, int32_t* budget) {
    auto* b = static_cast<RowPortBinding*>(host);
    if (!b || !b->req || b->mod_idx < 0 || !level || !budget) return 0;
    std::tie(*level, *budget) = b->req->modules[static_cast<size_t>(b->mod_idx)].stress;
    return *level || *budget ? 1 : 0;
}
static void row_port_holds(void* host, int32_t count) {
    auto* b = static_cast<RowPortBinding*>(host);
    if (!b || !b->req || b->mod_idx < 0 || count <= 0) return;
    if (const auto& batch = b->req->modules[static_cast<size_t>(b->mod_idx)].batch) batch->held.fetch_add(count, std::memory_order_relaxed);
}
static int32_t row_port_carries(void* host, int32_t port, int32_t output) {
    auto* b = static_cast<RowPortBinding*>(host);
    if (!b || !b->req || !b->fifo_table || port < 0 || port >= b->ports) return 0;
    const int contact = row_port_contact(b->row, port);
    const auto of = [](GP_TableContext* table, int edge) {
        static const ValueTypeId tensor = ValueTypeRegistry::global().builtin(VT_ABSTRACT_TENSOR);
        static const ValueTypeId pointer = ValueTypeRegistry::global().builtin(VT_VOID_PTR);
        GP_TableEdgeTensorSpecTyped spec{};
        if (!gp_table_edge_get_tensor_spec(table, edge, &spec)) return 0;
        return spec.type_id == tensor ? 1 : spec.type_id == pointer ? 2 : 0;
    };
    for (const auto& e : b->req->edges)
        if (output ? e.a_module == b->mod_idx && e.a_contact_idx == contact : e.b_module == b->mod_idx && e.b_contact_idx == contact)
            return of(b->fifo_table, e.edge_idx);
    GP_TableContext* wire = nullptr;
    int wire_edge = -1;
    return gp_canvas_find_tree_wire(tick_canvas(*b->req), b->mod_idx, contact, output ? 1 : 0, &wire, &wire_edge) ? of(wire, wire_edge) : 0;
}
static int32_t row_port_consume(void* host, int32_t port, void* out, size_t capacity, size_t* written) {
    auto* b = static_cast<RowPortBinding*>(host);
    if (written) *written = 0;
    if (!b || !b->req || !b->fifo_table || !out || port < 0 || port >= b->ports) return 0;
    const int contact = row_port_contact(b->row, port);
    // An input port may have several edges ending at it (a mint's "returned" taking every table's returns): the next
    // waiting token of any of them, an empty edge passing to the next one. A row that drains such a port asks once per
    // token, so the search goes on at the edge that gave the last one: from the start each time, a bin with many edges
    // spent its run finding the same empty ones again. The order the tokens come in is the same.
    const auto& edges = b->req->edges;
    const size_t first = b->took_port == port && b->took_edge < edges.size() ? b->took_edge : 0;
    for (size_t k = 0; k < edges.size(); ++k) {
        const size_t at = first + k < edges.size() ? first + k : first + k - edges.size();
        const auto& e = edges[at];
        if (e.b_module != b->mod_idx || e.b_contact_idx != contact) continue;
        const uint64_t reader = canvas_contact_key(tick_canvas(*b->req), b->mod_idx, contact);
        gp_table_edge_subscribe_ex(b->fifo_table, e.edge_idx, reader, /*start_at_head=*/1);
        int32_t got = 0;
        if (!gp_table_edge_consume(b->fifo_table, e.edge_idx, reader, out, static_cast<int32_t>(capacity), &got) || got <= 0) continue;
        b->took_port = port;
        b->took_edge = at;
        if (b->trace) trace_row_transfer(*b,port,"in",out,got);
        if (written) *written = static_cast<size_t>(got);
        return 1;
    }
    GP_TableContext* wire = nullptr;
    int wire_edge = -1;
    for (int n=0; gp_canvas_tree_wire_at(tick_canvas(*b->req), b->mod_idx, contact, 0, n, &wire, &wire_edge); ++n) {
        const uint64_t reader = canvas_contact_key(tick_canvas(*b->req), b->mod_idx, contact);
        gp_table_edge_subscribe_ex(wire, wire_edge, reader, /*start_at_head=*/1);
        int32_t got = 0;
        if (gp_table_edge_consume(wire, wire_edge, reader, out, static_cast<int32_t>(capacity), &got) && got > 0) {
            if (b->trace) trace_row_transfer(*b,port,"in",out,got);
            if (written) *written = static_cast<size_t>(got);
            return 1;
        }
    }
    return 0;
}


// Every AbstractTensor handle a stack entry names, bottom to top (research case 6393486c, the mint table). The walk is
// the StackDisplay walk: each entry's size is its registered type's size.
static void stack_tensor_ids(const RawStackFrame* frame, std::vector<uint64_t>& out) {
    out.clear();
    if (!frame || !frame->types_per_byte || !frame->backend) return;
    const ValueTypeId tensor_tid = ValueTypeRegistry::global().builtin(VT_ABSTRACT_TENSOR);
    const gp_mem_backend_vtable_t* bvt = gp_mem_backend_get_vtable(frame->backend);
    if (!bvt || !bvt->copy_from_backend) return;
    size_t idx = 0;
    while (idx < frame->byte_count) {
        const ValueTypeId tid = frame->types_per_byte[idx];
        const ValueType* vt = ValueTypeRegistry::global().get(tid);
        if (!vt || vt->size == 0) break;
        if (tid == tensor_tid && vt->size == sizeof(nodus::tensors::AbstractTensorHandle)) {
            nodus::tensors::AbstractTensorHandle h{};
            if (bvt->copy_from_backend(frame->backend, idx, &h, sizeof(h)) && h.id) out.push_back(h.id);
        }
        idx += vt->size;
    }
}

static float raw_stack_value_as_float(const uint8_t* bytes, size_t size) {
    if (!bytes || size == 0) return 0.0f;
    if (size == sizeof(float)) {
        float v = 0.0f;
        std::memcpy(&v, bytes, sizeof(float));
        return v;
    }
    if (size == sizeof(double)) {
        double d = 0.0;
        std::memcpy(&d, bytes, sizeof(double));
        return static_cast<float>(d);
    }
    return 0.0f;
}

static void raw_stack_to_float_values(const RawStackFrame& frame, ValueTypeId default_type, std::vector<float>& out) {
    out.clear();
    if (!frame.types_per_byte || frame.byte_count == 0) return;
    // Read frame bytes into a host buffer via backend copy/map so we can
    // safely interpret typed elements. If reading fails, treat bytes as zeros.
    std::vector<uint8_t> tmp;
    try { tmp.resize(frame.byte_count); } catch (...) { return; }
    bool read_ok = false;
    if (frame.backend) {
        const gp_mem_backend_vtable_t* bvt = gp_mem_backend_get_vtable(frame.backend);
        if (bvt && bvt->copy_from_backend) {
            if (bvt->copy_from_backend(frame.backend, 0, tmp.data(), frame.byte_count)) read_ok = true;
        }
        if (!read_ok) {
            void* m = gp_mem_backend_map_or_null(frame.backend);
            if (m) {
                std::memcpy(tmp.data(), m, frame.byte_count);
                gp_mem_backend_unmap(frame.backend);
                read_ok = true;
            }
        }
    }
    if (!read_ok) std::memset(tmp.data(), 0, tmp.size());

    size_t idx = 0;
    while (idx < frame.byte_count) {
        ValueTypeId tid = frame.types_per_byte[idx];
        if (tid == kInvalidValueTypeId) break;
        const ValueType* vt = ValueTypeRegistry::global().get(tid);
        if (!vt || vt->size == 0 || idx + vt->size > frame.byte_count) break;
        if ((vt->size == sizeof(double) && tid == default_type) || vt->size == sizeof(float)) {
            float value = raw_stack_value_as_float(tmp.data() + idx, vt->size);
            out.push_back(value);
        } else {
            out.push_back(0.0f);
        }
        idx += vt->size;
    }
}

} // namespace


ThreadManager::ThreadManager()
    : module_tool_stack_default_type_(ValueTypeRegistry::global().builtin(VT_FLOAT64)) {}

ThreadManager::~ThreadManager() {
    stop();
    nodus::KeptThread::settle(this);
}

void ThreadManager::set_module_tool_stack_default_type(ValueTypeId tid) {
    module_tool_stack_default_type_.store(tid, std::memory_order_relaxed);
}

ValueTypeId ThreadManager::module_tool_stack_default_type() const {
    return module_tool_stack_default_type_.load(std::memory_order_relaxed);
}

RawStackFrame* ThreadManager::ensure_module_tool_stack(int module_idx) {
    if (module_idx < 0) return nullptr;
    std::lock_guard<std::mutex> lk(module_tool_stacks_mu_);
    if (static_cast<size_t>(module_idx) >= module_tool_stacks_.size()) {
        module_tool_stacks_.resize(static_cast<size_t>(module_idx) + 1);
    }
    auto& ptr = module_tool_stacks_[static_cast<size_t>(module_idx)];
    if (!ptr) {
        ptr.reset(new RawStackFrame());
        if (!raw_stack_init_frame(*ptr, module_tool_stack_capacity_bytes_, module_tool_stack_default_type_.load(std::memory_order_relaxed))) {
            ptr.reset();
            return nullptr;
        }
    }
    return ptr.get();
}

void ThreadManager::reset_module_tool_stack(RawStackFrame& frame) {
    raw_stack_reset(frame);
}

void ThreadManager::set_module_sleep_delay(int module_idx, uint64_t delay_ticks, double delay_seconds) {
    if (module_idx < 0) return;
    uint64_t until_tick = 0;
    uint64_t until_time_us = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        // next_tick_id_ is the id that will be assigned to the next submitted tick.
        // Use that as a baseline for relative tick delays.
        until_tick = next_tick_id_ + delay_ticks;
        if (delay_seconds > 0.0) {
            using namespace std::chrono;
            until_time_us = static_cast<uint64_t>(duration_cast<microseconds>(high_resolution_clock::now().time_since_epoch()).count() + static_cast<int64_t>(std::lround(delay_seconds * 1e6)));
        }
        if (static_cast<size_t>(module_idx) >= module_ledger_.size()) module_ledger_.resize(static_cast<size_t>(module_idx) + 1);
        auto &ledger = module_ledger_[static_cast<size_t>(module_idx)];
        ledger.sleep_until_tick.store(until_tick, std::memory_order_relaxed);
        ledger.sleep_until_time_us.store(until_time_us, std::memory_order_relaxed);
    }
}

std::shared_ptr<ThreadManager::NetworkSnapshot> ThreadManager::get_table_snapshot(GP_TableContext* table) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = table_snapshots_.find(table);
    if (it == table_snapshots_.end()) return nullptr;
    return it->second;
}

int32_t ThreadManager::find_node_index(GP_TableContext* table, uint64_t key) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = table_snapshots_.find(table);
    if (it == table_snapshots_.end()) return -1;
    const auto &snap = it->second;
    auto nit = snap->node_index_map.find(key);
    if (nit == snap->node_index_map.end()) return -1;
    return clamp_size_to_int32(nit->second);
}

void ThreadManager::start() {
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true)) return;
    {
        std::lock_guard<std::mutex> lk(pool_mu_);
        pool_stop_ = false;
    }
    worker_ = nodus::KeptThread(this, this, [this]() { tl_table_worker = false; run_loop(); });
}

void ThreadManager::stop() {
    bool expected = true;
    if (!running_.compare_exchange_strong(expected, false)) return;
    {
        std::lock_guard<std::mutex> lk(mu_);
        queue_.clear();
    }
    cv_.notify_all();
    cv_done_.notify_all();
    if (worker_.joinable()) worker_.join();
    {
        std::lock_guard<std::mutex> lk(pool_mu_);
        pool_stop_ = true;
    }
    pool_cv_.notify_all();
    for (auto& lane : pool_workers_) if (lane.joinable()) lane.join();
    pool_workers_.clear();
    pool_task_ = {};
    pool_target_ = 0;
    pool_completed_ = 0;
}

void ThreadManager::set_mode(Mode mode) {
    mode_.store(mode, std::memory_order_relaxed);
}

ThreadManager::Mode ThreadManager::mode() const {
    return mode_.load(std::memory_order_relaxed);
}

void ThreadManager::set_persistent_workers(bool enabled) {
    persistent_workers_.store(enabled, std::memory_order_relaxed);
}

bool ThreadManager::persistent_workers() const {
    return persistent_workers_.load(std::memory_order_relaxed);
}

void ThreadManager::set_parallel_worker_limit(size_t count) {
    parallel_worker_limit_.store(count, std::memory_order_relaxed);
}

size_t ThreadManager::parallel_worker_limit() const {
    return parallel_worker_limit_.load(std::memory_order_relaxed);
}

void ThreadManager::ensure_pool_workers(size_t count) {
    // Called only by the manager lane, between parallel ticks.
    while (pool_workers_.size() < count) {
        const size_t index = pool_workers_.size();
        const uint64_t seen = pool_generation_;
        pool_workers_.emplace_back(this, reinterpret_cast<const char*>(this) + 1 + index, [this, index, seen]() { tl_table_worker = false; pool_worker_loop(index, seen); });
    }
}

void ThreadManager::pool_worker_loop(size_t index, uint64_t seen_generation) {
    tl_table_worker = true;
    for (;;) {
        std::function<void()> task;
        {
            std::unique_lock<std::mutex> lk(pool_mu_);
            pool_cv_.wait(lk, [&]() {
                return pool_stop_ || (pool_generation_ != seen_generation && index < pool_target_);
            });
            if (pool_stop_) return;
            seen_generation = pool_generation_;
            task = pool_task_;
        }
        task();
        {
            std::lock_guard<std::mutex> lk(pool_mu_);
            ++pool_completed_;
            if (pool_completed_ == pool_target_) pool_done_cv_.notify_one();
        }
    }
}

void ThreadManager::submit_tick(TickRequest req, bool wait) {
    if (req.tick_id == 0) {
        std::lock_guard<std::mutex> lk(mu_);
        req.tick_id = next_tick_id_++;
    }
    uint64_t wait_for = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        queue_.push_back(std::move(req));
        wait_for = ++submitted_;
    }
    cv_.notify_one();
    if (!wait) return;
    std::unique_lock<std::mutex> lk(mu_);
    cv_done_.wait(lk, [&]() { return processed_ >= wait_for || !running_.load(std::memory_order_relaxed); });
}

uint64_t ThreadManager::ticks_submitted() const {
    std::lock_guard<std::mutex> lk(mu_);
    return submitted_;
}

uint64_t ThreadManager::ticks_completed() const {
    std::lock_guard<std::mutex> lk(mu_);
    return completed_;
}

bool ThreadManager::wait_for_submitted_ticks() {
    std::unique_lock<std::mutex> lk(mu_);
    const uint64_t target = submitted_;
    cv_done_.wait(lk, [&]() {
        return processed_ >= target || !running_.load(std::memory_order_relaxed);
    });
    return processed_ >= target;
}

bool ThreadManager::free_request_matches(const TickRequest& req) const {
    if (!free_request_ || free_wire_revision_!=gp_canvas_tree_wire_revision(tick_canvas(req))) return false;
    const auto& old = *free_request_;
    if (old.root_table != req.root_table ||
        old.modules.size() != req.modules.size() || old.edges.size() != req.edges.size() ||
        old.stages.size() != req.stages.size()) return false;
    for (size_t i = 0; i < req.modules.size(); ++i) {
        const auto& a = old.modules[i];
        const auto& b = req.modules[i];
        if (a.module_idx != b.module_idx || a.table != b.table || a.in_count != b.in_count ||
            a.out_count != b.out_count || a.sim_enabled != b.sim_enabled ||
            a.module_skip != b.module_skip || a.exec_skip_count != b.exec_skip_count ||
            a.exec_mode != b.exec_mode || a.free_clock != b.free_clock || a.clock_source != b.clock_source || a.guard != b.guard || a.stack_contract != b.stack_contract || a.object != b.object) return false;
    }
    for (size_t i = 0; i < req.edges.size(); ++i) {
        const auto& a = old.edges[i];
        const auto& b = req.edges[i];
        if (a.edge_idx != b.edge_idx || a.type_id != b.type_id ||
            a.a_module != b.a_module || a.a_contact_idx != b.a_contact_idx ||
            a.b_module != b.b_module || a.b_contact_idx != b.b_contact_idx) return false;
    }
    for (size_t i = 0; i < req.stages.size(); ++i) {
        const auto& a = old.stages[i];
        const auto& b = req.stages[i];
        if (a.module_idx != b.module_idx || a.stage != b.stage || a.table != b.table ||
            a.out_rgba != b.out_rgba || a.out_pitch != b.out_pitch ||
            a.width != b.width || a.height != b.height || a.cache_mu != b.cache_mu) return false;
    }
    return true;
}

bool ThreadManager::free_tables_have_pending_ops(const TickRequest& req) const {
    if (req.root_table && gp_table_has_pending_ops(req.root_table)) return true;
    for (const auto& mod : req.modules) {
        if (mod.exec_mode == ExecMode::Free && mod.table && gp_table_has_pending_ops(mod.table)) return true;
    }
    return false;
}

bool gp_table_fifo_written(GP_TableContext*, int, uint64_t&);
bool gp_table_watch_fifo(GP_TableContext*, int, bool, const std::shared_ptr<std::atomic<uint64_t>>&);

nodus::RowPortTraffic nodus::row_port_traffic(const ToolRowPortAccess& ports, int32_t count) {
    RowPortTraffic out;
    const auto* b = ports.publish == &row_port_publish ? static_cast<const RowPortBinding*>(ports.host) : nullptr;
    if (!b || !b->req || !b->fifo_table) return out;
    auto* canvas = tick_canvas(*b->req);
    const auto in = [&](GP_TableContext* table, int edge, int contact) {
        const uint64_t reader = canvas_contact_key(canvas, b->mod_idx, contact);
        gp_table_edge_subscribe_ex(table, edge, reader, /*start_at_head=*/1);
        int32_t unread = 0;
        if (gp_table_edge_unread(table, edge, reader, &unread)) out.waiting += unread;
    };
    const auto wrote = [&](GP_TableContext* table, int edge) { uint64_t n = 0; if (gp_table_fifo_written(table, edge, n)) out.written += n; };
    const int first = row_port_contact(b->row, 0), end = first + count;
    for (const auto& e : b->req->edges) {
        if (e.b_module == b->mod_idx && e.b_contact_idx >= first && e.b_contact_idx < end) in(b->fifo_table, e.edge_idx, e.b_contact_idx);
        if (e.a_module == b->mod_idx && e.a_contact_idx >= first && e.a_contact_idx < end) wrote(b->fifo_table, e.edge_idx);
    }
    GP_TableContext* wire = nullptr;
    int edge = -1;
    for (int contact = first; contact < end; ++contact) {
        for (int n = 0; gp_canvas_tree_wire_at(canvas, b->mod_idx, contact, 0, n, &wire, &edge); ++n) in(wire, edge, contact);
        for (int n = 0; gp_canvas_tree_wire_at(canvas, b->mod_idx, contact, 1, n, &wire, &edge); ++n) wrote(wire, edge);
    }
    return out;
}

void ThreadManager::stop_free_workers() {
    free_running_.store(false, std::memory_order_release);
    for (const auto& wake:free_wakes_) {
        wake->fetch_add(1,std::memory_order_release);
        wake->notify_one();
    }
    if (free_period_stop_) free_period_stop_->stop();
    for (auto& worker : free_workers_) if (worker.joinable()) worker.join();
    free_period_stop_.reset();
    free_wakes_.clear();
    free_workers_.clear();
    free_request_.reset();
}

void ThreadManager::start_free_workers(const TickRequest& req) {
    std::vector<int> indices;
    for (size_t i = 0; i < req.modules.size(); ++i) {
        const auto& mod = req.modules[i];
        if (mod.exec_mode == ExecMode::Free && mod.table && !mod.module_skip)
            indices.push_back(static_cast<int>(i));
    }
    // A table that follows a clock keeps what it was given of it across a restart of the workers; one that did not follow
    // that clock until now starts from here.
    {
        std::vector<FreeServed> served(req.modules.size());
        for (int i : indices) {
            const auto& mod = req.modules[static_cast<size_t>(i)];
            if (mod.free_clock != 1 && mod.free_clock >= 0) continue;
            auto& now = served[static_cast<size_t>(i)];
            if (mod.free_clock < 0 && mod.clock_source) now.source = *mod.clock_source;
            else now.source.ticks = frames_;
            if (static_cast<size_t>(i) < free_served_.size() && free_served_[static_cast<size_t>(i)].source == now.source) {
                now = free_served_[static_cast<size_t>(i)];
                continue;
            }
            now.at = std::chrono::steady_clock::now();
            if (now.source.ticks) { now.count = now.source.ticks->count.load(); now.time = now.source.ticks->time.load(); }
            else gp_table_fifo_written(now.source.table, now.source.edge, now.count);
        }
        free_served_ = std::move(served);
        // So does a table with a period of its own: workers that are stopped for a moment more often than its period would
        // otherwise never let it run.
        std::vector<FreePeriod> periods(req.modules.size());
        for (int i : indices)
            if (req.modules[static_cast<size_t>(i)].free_clock > 1 && static_cast<size_t>(i) < free_periods_.size())
                periods[static_cast<size_t>(i)] = free_periods_[static_cast<size_t>(i)];
        free_periods_ = std::move(periods);
    }
    if (indices.empty()) return;
    free_request_ = std::make_shared<TickRequest>(req);
    free_wire_revision_=gp_canvas_tree_wire_revision(tick_canvas(req));
    struct InputChannel { int edge; uint64_t reader; int count; bool waits; bool any; };
    // A row port's input: an edge ending at the port or a tree wire from another canvas, read by the row itself.
    struct RowPortInput { GP_TableContext* table; int edge; uint64_t reader; int contact; bool waits; bool any; };
    struct ChannelSet {
        int module = -1;
        GP_TableContext* table = nullptr;
        std::vector<InputChannel> inputs;
        std::vector<std::pair<int, int>> outputs;
        std::vector<RowPortInput> row_inputs;
        std::vector<std::pair<GP_TableContext*,int>> row_outputs;
        std::vector<std::pair<GP_TableContext*,int>> relief;   // an any table's outputs: room in one may let it finish its work
    };
    std::vector<ChannelSet> channels;
    channels.reserve(indices.size());
    // A Free table waits for every input it reads (each must hold what it takes), unless the port's own empty setting
    // (port_empty.h) says it reads empty as zero, holds its last, or skips.
    const auto waits_of = [&](int module, int contact) {
        const auto& mod = req.modules[static_cast<size_t>(module)];
        const int8_t own = mod.port_empty ? mod.port_empty->of(contact) : nodus::kPortEmptyTable;
        return own == nodus::kPortEmptyTable || own == nodus::kPortEmptyWait;
    };
    // An any port: the table runs once at least one of its any ports holds (with every wait port).
    const auto any_of = [&](int module, int contact) {
        const auto& mod = req.modules[static_cast<size_t>(module)];
        return mod.port_empty && mod.port_empty->of(contact) == nodus::kPortEmptyAny;
    };
    GP_CanvasContext* canvas = tick_canvas(req);
    for (int idx : indices) {
        ChannelSet set;
        set.module = idx;
        set.table = req.root_table ? req.root_table : req.modules[static_cast<size_t>(idx)].table;
        if (graph_runtime_ && idx < static_cast<int>(graph_runtime_->module_io_rows.size())) {
            for (const auto& row : graph_runtime_->module_io_rows[static_cast<size_t>(idx)]) {
                if (row.kind != ModuleRowKind::Input && row.kind != ModuleRowKind::Output) continue;
                for (int ai = 0; ai < std::max(1, row.attachment_count); ++ai) {
                    const int contact = row.contact_idx + ai;
                    int edge_idx = -1;
                    for (const auto& edge : req.edges) {
                        if (row.kind == ModuleRowKind::Input && edge.b_module == idx && edge.b_contact_idx == contact) {
                            edge_idx = edge.edge_idx;
                            break;
                        }
                        if (row.kind == ModuleRowKind::Output && edge.a_module == idx && edge.a_contact_idx == contact) {
                            edge_idx = edge.edge_idx;
                            break;
                        }
                    }
                    if (edge_idx < 0 && canvas && set.table) {
                        const uint64_t port_key = gp_canvas_get_tool_row_id(canvas, idx, contact);
                        if (port_key) gp_table_edge_index_for_key(set.table, port_key, &edge_idx);
                    }
                    if (edge_idx < 0) continue;
                    if (row.kind == ModuleRowKind::Input) {
                        uint64_t reader = canvas_contact_key(tick_canvas(req), idx, contact);
                        if (!reader) reader = 0x8000000000000000ull;
                        auto found = std::find_if(set.inputs.begin(), set.inputs.end(), [&](const auto& entry) {
                            return entry.edge == edge_idx && entry.reader == reader;
                        });
                        if (found == set.inputs.end()) set.inputs.push_back({edge_idx, reader, 1, waits_of(idx, contact), any_of(idx, contact)});
                        else ++found->count;
                    } else {
                        auto found = std::find_if(set.outputs.begin(), set.outputs.end(), [&](const auto& entry) {
                            return entry.first == edge_idx;
                        });
                        if (found == set.outputs.end()) set.outputs.emplace_back(edge_idx, 1);
                        else ++found->second;
                    }
                }
            }
        }
        // The rows' own input ports: edges and tree wires ending at them, read by the rows themselves. A table whose
        // rows read only their ports (a receiver fed by a canvas port) has no Input row edge, and without these it
        // would run its rows with nothing to read, without end.
        if (canvas && set.table) {
            const int rows = gp_canvas_get_module_row_count(canvas, idx);
            for (int r = 0; r < rows; ++r)
                for (int port = 0, ports = gp_canvas_row_port_span(r, rows, std::max(GP_CANVAS_ROW_PORT_STRIDE, gp_canvas_module_row_port_count(canvas, idx, r))); port < ports; ++port) {
                    const int contact = row_port_contact(r, port);
                    const uint64_t reader = canvas_contact_key(canvas, idx, contact);
                    const bool waits = waits_of(idx, contact), any = any_of(idx, contact);
                    // Tool returns can be optional, so only an explicit wait
                    // asks for space before executing the table.
                    const auto& settings=req.modules[size_t(idx)].port_empty;
                    if (settings && settings->of(contact)==nodus::kPortEmptyWait) {
                        for (const auto& edge:req.edges)
                            if (edge.a_module==idx && edge.a_contact_idx==contact)
                                set.row_outputs.emplace_back(set.table,edge.edge_idx);
                        GP_TableContext* out=nullptr;
                        int e=-1;
                        if (gp_canvas_find_tree_wire(canvas,idx,contact,1,&out,&e) && out)
                            set.row_outputs.emplace_back(out,e);
                    }
                    for (const auto& edge : req.edges)
                        if (edge.b_module == idx && edge.b_contact_idx == contact)
                            set.row_inputs.push_back({set.table, edge.edge_idx, reader, contact, waits, any});
                    GP_TableContext* wire = nullptr;
                    int wire_edge = -1;
                    for (int n=0; gp_canvas_tree_wire_at(canvas,idx,contact,0,n,&wire,&wire_edge); ++n)
                        set.row_inputs.push_back({wire, wire_edge, reader, contact, waits, any});
                }
        }
        const auto& settings = req.modules[static_cast<size_t>(idx)].port_empty;
        if (settings && settings->has_any() && canvas && set.table) {
            const auto relieves = [&](int contact) {
                GP_TableContext* table = nullptr;
                int edge = -1;
                if (output_queue(req, idx, contact, &table, &edge)) set.relief.emplace_back(table, edge);
            };
            if (graph_runtime_ && idx < static_cast<int>(graph_runtime_->module_plugin_instances.size())) {
                const auto& rows = graph_runtime_->module_plugin_instances[static_cast<size_t>(idx)];
                for (int r = 0; r < static_cast<int>(rows.size()); ++r)
                    for (int port = 0, n = rows[static_cast<size_t>(r)] ? rows[static_cast<size_t>(r)]->row_port_count() : 0; port < n; ++port)
                        relieves(row_port_contact(r, port));
            }
        }
        channels.push_back(std::move(set));
    }
    // Register every reader before any producer starts. This preserves seed
    // tokens and avoids a producer outrunning a late first subscription.
    for (const auto& set : channels) {
        for (const auto& input : set.inputs)
            gp_table_edge_subscribe_ex(set.table, input.edge, input.reader, /*start_at_head=*/0);
        // The same subscription the row's own consume makes (row_port_consume), so its unread count is the row's.
        for (const auto& input : set.row_inputs)
            gp_table_edge_subscribe_ex(input.table, input.edge, input.reader, /*start_at_head=*/1);
    }
    free_running_.store(true, std::memory_order_release);
    for (auto& set : channels) {
        auto wake=std::make_shared<std::atomic<uint64_t>>(0);
        free_wakes_.push_back(wake);
        bool subscribed=true;
        const int32_t clock = req.modules[static_cast<size_t>(set.module)].free_clock;
        // An encapsidated table is looked at also when nothing comes, or it would never be found idle; asleep,
        // it wakes for a packet at any input, also one that holds nothing back.
        ITool* capsule = nullptr;
        if (clock == 0 && graph_runtime_ && set.module < static_cast<int>(graph_runtime_->module_plugin_instances.size())) {
            const auto& rows = graph_runtime_->module_plugin_instances[static_cast<size_t>(set.module)];
            if (rows.size() == 1 && nodus::is_row_capsule(rows[0].get())) capsule = rows[0].get();
        }
        for (const auto& i:set.inputs) if (i.waits || i.any || capsule) subscribed &= gp_table_watch_fifo(set.table,i.edge,false,wake);
        for (const auto& i:set.row_inputs) if (i.waits || i.any || capsule) subscribed &= gp_table_watch_fifo(i.table,i.edge,false,wake);
        for (const auto& o:set.outputs) subscribed &= gp_table_watch_fifo(set.table,o.first,true,wake);
        for (const auto& o:set.row_outputs) subscribed &= gp_table_watch_fifo(o.first,o.second,true,wake);
        for (const auto& o:set.relief) subscribed &= gp_table_watch_fifo(o.first,o.second,true,wake);
        if (clock == 1 || clock < 0) {
            const auto& source = free_served_[static_cast<size_t>(set.module)].source;
            if (source.ticks) source.ticks->follow(wake);
            else subscribed &= gp_table_watch_fifo(source.table, source.edge, false, wake);
        }
        if ((clock > 1 || capsule) && !free_period_stop_) free_period_stop_ = std::make_shared<FreePeriodStop>();
        const void* lane = req.modules[static_cast<size_t>(set.module)].table;
        free_workers_.emplace_back(this, lane, [this, wake, subscribed, clock, capsule, period_stop = free_period_stop_, set = std::move(set), snapshot = free_request_]() {
            tl_table_worker = true;
            TickRequest local = *snapshot;
            // A Free table runs when every input it waits on holds what it takes, at least one of its any inputs
            // (if it has any) holds a packet, and every output has room.
            auto channels_ready = [&]() {
                bool any_ports = false, any_holds = false;
                for (const auto& input : set.inputs) {
                    int32_t unread = 0;
                    const bool read = gp_table_edge_unread(set.table, input.edge, input.reader, &unread) != 0;
                    if (input.any) { any_ports = true; any_holds = any_holds || (read && unread > 0); continue; }
                    if (input.waits && (!read || unread < input.count)) return false;
                }
                for (const auto& output : set.outputs) {
                    if (!gp_table_edge_can_publish(set.table, output.first, output.second))
                        return false;
                }
                for (const auto& [table,edge]:set.row_outputs)
                    if (!gp_table_edge_can_publish(table,edge,1)) return false;
                // Each row port it waits on holds a packet on one of its edges or wires.
                for (std::size_t i = 0; i < set.row_inputs.size();) {
                    const int contact = set.row_inputs[i].contact;
                    const bool waits = set.row_inputs[i].waits;
                    bool holds = false;
                    for (; i < set.row_inputs.size() && set.row_inputs[i].contact == contact; ++i) {
                        int32_t unread = 0;
                        const auto& input = set.row_inputs[i];
                        holds = holds || (gp_table_edge_unread(input.table, input.edge, input.reader, &unread) && unread > 0);
                    }
                    if (set.row_inputs[i - 1].any) { any_ports = true; any_holds = any_holds || holds; continue; }
                    if (waits && !holds) return false;
                }
                return !any_ports || any_holds || refused_has_room(local, set.module);
            };
            if (clock == 1 || clock < 0) {
                // Once for every tick of the canvas it follows, or packet of the FIFO, or every few of them, with all
                // the time since its last run: what came meanwhile is in the next dt, not in extra runs. It sleeps on
                // its wake counter, which its clock, a port it waits on, or a stop changes.
                auto& served = free_served_[static_cast<size_t>(set.module)];
                const auto every = uint64_t(1) + uint64_t(std::max(0, std::exchange(local.modules[static_cast<size_t>(set.module)].exec_skip_count, 0)));   // counted here, so no time is lost with a run passed over
                while (free_running_.load(std::memory_order_acquire)) {
                    const auto observed = wake->load(std::memory_order_acquire);
                    uint64_t count = served.count;
                    double time = 0.0;
                    if (served.source.ticks) {
                        count = served.source.ticks->count.load(std::memory_order_acquire);
                        time = served.source.ticks->time.load(std::memory_order_acquire);
                    } else gp_table_fifo_written(served.source.table, served.source.edge, count);
                    if (count < served.count) served.count = count;      // a FIFO that began again
                    if (count - served.count >= every && (!served.source.ticks || time > served.time) && channels_ready()) {
                        const auto now = std::chrono::steady_clock::now();
                        local.dt = served.source.ticks ? time - served.time : std::chrono::duration<double>(now - served.at).count();
                        served.count = count; served.time = time; served.at = now;
                        ++local.tick_id;
                        execute_module_iteration(local, set.module, true);
                        continue;
                    }
                    if (subscribed) wake->wait(observed, std::memory_order_acquire);
                    else std::this_thread::yield();
                }
                return;
            }
            if (clock > 1) {
                const auto period = std::chrono::microseconds(clock);
                FreePeriodStop::Timer timer;
                auto& [last, next] = free_periods_[static_cast<size_t>(set.module)];
                if (last == FreePeriodStop::Clock::time_point{}) { last = FreePeriodStop::Clock::now(); next = last + period; }
                next = std::min(next, FreePeriodStop::Clock::now() + period);      // a shorter period set since
                while (timer.sleep_until(*period_stop, next)) {
                    if (channels_ready()) {
                        const auto now = FreePeriodStop::Clock::now();
                        local.dt = std::chrono::duration<double>(now - last).count();
                        last = now;
                        ++local.tick_id;
                        execute_module_iteration(local, set.module, true);
                    }
                    // Late, it goes on from now: the time passed is in the next dt, not in extra runs.
                    next = std::max(next + period, FreePeriodStop::Clock::now());
                }
                return;
            }
            if (capsule) {
                FreePeriodStop::Timer timer;
                auto last = std::chrono::steady_clock::now();
                while (free_running_.load(std::memory_order_acquire)) {
                    const auto observed = wake->load(std::memory_order_acquire);
                    const bool ready = channels_ready();
                    if (ready) {
                        const auto now = std::chrono::steady_clock::now();
                        local.dt = std::chrono::duration<double>(now - last).count();
                        last = now;
                        ++local.tick_id;
                        execute_module_iteration(local, set.module, true);
                    }
                    const int32_t again = nodus::row_capsule_look(capsule, ready);
                    if (again >= 0 || !subscribed) {
                        if (!timer.sleep_until(*period_stop, FreePeriodStop::Clock::now() + std::chrono::milliseconds(again < 0 ? 10 : again))) return;
                    } else wake->wait(observed, std::memory_order_acquire);
                }
                return;
            }
            uint32_t batch_size = 1;
            for (;;) {
                // Snapshot before testing readiness. A racing transfer or stop
                // changes the counter, so wait cannot miss the notification.
                const auto observed=wake->load(std::memory_order_acquire);
                const auto batch_start = std::chrono::steady_clock::now();
                uint32_t executed = 0;
                // A lifecycle check once per bounded batch, never a manager
                // handoff or an added check at the FIFO transfer.
                for (uint32_t batch = 0; batch < batch_size; ++batch) {
                    if (!channels_ready()) break;
                    local.dt = free_dt_.load(std::memory_order_acquire);
                    ++local.tick_id;
                    execute_module_iteration(local, set.module, true);
                    ++executed;
                }
                if (!free_running_.load(std::memory_order_acquire)) break;
                if (executed == 0) {
                    batch_size = 1;
                    if (subscribed) wake->wait(observed,std::memory_order_acquire);
                    else std::this_thread::yield();
                    continue;
                }
                const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - batch_start).count();
                const uint64_t per_row_us = std::max<uint64_t>(1, static_cast<uint64_t>(std::max<int64_t>(1, elapsed)) / executed);
                batch_size = static_cast<uint32_t>(std::clamp<uint64_t>(50000 / per_row_us, 1, 8192));
            }
        });
    }
}

void ThreadManager::run_loop() {
    tl_table_worker = true;
    for (;;) {
        TickRequest req;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [&]() { return !queue_.empty() || !running_.load(std::memory_order_relaxed); });
            if (!running_.load(std::memory_order_relaxed) && queue_.empty()) break;
            req = std::move(queue_.front());
            queue_.pop_front();
        }

        const bool preserve_free = free_request_matches(req) && !free_tables_have_pending_ops(req);
        if (!preserve_free) stop_free_workers();
        if (req.root_table) gp_table_meter_begin_tick(req.root_table);   // before the clock's tick wakes anybody
        frames_->add(req.dt);
        // The house clock measures elapsed time each tick. Recreating Free workers on
        // that change destroys thread-owned resources, including the raster's window.
        free_dt_.store(req.dt, std::memory_order_release);
        TickRequest scheduled = req;
        for (auto& mod : scheduled.modules) if (mod.exec_mode == ExecMode::Free) mod.module_skip = 1;
        run_scheduled_tick(scheduled, preserve_free);
        // Meta edges listen to their members: one observation record per member edge per tick, taken here on the
        // manager thread after the tick's rows ran. One branch when the root table has no meta groups.
        if (req.root_table) gp_table_meta_feed_tick(req.root_table, req.tick_id);
        if (!preserve_free) {
            start_free_workers(req);
            nodus::KeptThread::settle(this);
        }

        {
            std::lock_guard<std::mutex> lk(mu_);
            // Persist snapshot and derived indexing (edges grouped under their writer module).
            last_modules_ = req.modules;
            last_edges_ = req.edges;
            edges_by_writer_module_.clear();
            for (const auto& e : last_edges_) {
                edges_by_writer_module_[e.a_module].push_back(e.edge_idx);
            }
            completed_ = std::max(completed_, req.tick_id);
        }
        // Build and publish per-table network snapshots (manager thread only).
        for (const auto& mod : req.modules) {
            // The snapshot API is manager-lane only and has no read lock.
            // A FREE table owns its table continuously; retain its last safe
            // snapshot until an explicit quiescent graph edit.
            if (mod.exec_mode == ExecMode::Free && free_running_.load(std::memory_order_acquire)) continue;
            GP_TableContext* t = mod.table;
            if (!t) continue;
            int32_t node_count = 0, edge_count = 0; uint64_t stamp = 0;
            if (!gp_table_snapshot_network_size(t, &node_count, &edge_count, &stamp)) continue;
            auto snap = std::make_shared<ThreadManager::NetworkSnapshot>();
            snap->nodes.resize(static_cast<size_t>(node_count));
            snap->edges.resize(static_cast<size_t>(edge_count));
            if (!gp_table_snapshot_network_fill(t, snap->nodes.data(), node_count, snap->edges.data(), edge_count, stamp)) continue;
            snap->stamp = stamp;
            // Build quick lookup map from node key -> index for UI consumers.
            snap->node_index_map.clear();
            for (uint32_t ni = 0; ni < snap->nodes.size(); ++ni) {
                snap->node_index_map.emplace(snap->nodes[ni], ni);
            }
            {
                std::lock_guard<std::mutex> lk(mu_);
                table_snapshots_[t] = snap;
            }
        }
        {
            std::lock_guard<std::mutex> lk(mu_);
            ++processed_;
        }
        cv_done_.notify_all();
    }
    stop_free_workers();
}

// Reader-table bridge implementation
int ThreadManager::register_reader_for_edge(uint64_t edge_id) {
    return edge_reader_registry_.register_reader(edge_id);
}

void ThreadManager::unregister_reader_slot(int slot) {
    edge_reader_registry_.unregister_reader(slot);
}

uint64_t ThreadManager::min_reader_seq_for_edge(uint64_t edge_id) const {
    return edge_reader_registry_.min_reader_seq(edge_id);
}

void ThreadManager::update_reader_seq(int slot, uint64_t seq) {
    (void)edge_reader_registry_.update_reader(slot, seq);
}

// Global instance
static ThreadManager* g_thread_manager_instance = nullptr;
void ThreadManager::set_global(ThreadManager* mgr) { g_thread_manager_instance = mgr; }
ThreadManager* ThreadManager::global() { return g_thread_manager_instance; }

bool ThreadManager::get_module_timing(int module_idx, ModuleTiming* out) const {
    if (!out) return false;
    std::lock_guard<std::mutex> lk(mu_);
    if (module_idx < 0 || static_cast<size_t>(module_idx) >= module_ledger_.size()) return false;
    const auto &ledger = module_ledger_[static_cast<size_t>(module_idx)];
    out->run_count = ledger.run_count.load(std::memory_order_relaxed);
    const uint64_t last_ns = ledger.last_run_wall_time_ns.load(std::memory_order_relaxed);
    const uint64_t total_ns = ledger.total_run_wall_time_ns.load(std::memory_order_relaxed);
    out->last_run_wall_time = static_cast<double>(last_ns) / 1e9;
    out->total_run_wall_time = static_cast<double>(total_ns) / 1e9;
    return true;
}

void ThreadManager::run_again(const TickRequest& req, int idx) {
    const auto& mod = req.modules[static_cast<size_t>(idx)];
    const auto batch = mod.batch;
    GP_TableContext* const root = req.root_table ? req.root_table : mod.table;
    if (batch->most < 2 || !root || mod.module_skip != 0 || mod.exec_mode == ExecMode::Free) return;
    GP_CanvasContext* const canvas = tick_canvas(req);
    // What waits for the table, on its Input rows' edges and on its rows' own ports; and whether there is room after it.
    struct End { GP_TableContext* table; int edge; uint64_t reader; bool needed; };
    std::vector<End> in;
    std::vector<std::pair<GP_TableContext*, int>> out;
    for (const auto& e : req.edges) {
        if (e.b_module == idx) {
            const uint64_t reader = canvas_contact_key(canvas, idx, e.b_contact_idx);
            // An empty Input row reads as zero: another run waits for a whole set, as a Free table does.
            const int8_t empty = mod.port_empty ? mod.port_empty->of(e.b_contact_idx) : nodus::kPortEmptyTable;
            in.push_back({root, e.edge_idx, reader ? reader : 0x8000000000000000ull, e.b_contact_idx < GP_CANVAS_ROW_PORT_CONTACT_BASE &&
                          (empty == nodus::kPortEmptyTable || empty == nodus::kPortEmptyWait)});
        }
        if (e.a_module == idx) out.emplace_back(root, e.edge_idx);
    }
    // A declared port is not among the canvas's cables: its queue is found by the row's own id, as the Input row finds it.
    static const std::vector<ModuleIORow> kNoRows;
    const auto& io_rows = graph_runtime_ && idx < static_cast<int>(graph_runtime_->module_io_rows.size())
        ? graph_runtime_->module_io_rows[static_cast<size_t>(idx)] : kNoRows;
    for (const auto& meta : io_rows) {
        if (meta.kind != ModuleRowKind::Input) continue;
        for (int at = meta.contact_idx, end = at + std::max(1, meta.attachment_count); at < end; ++at) {
            if (std::any_of(req.edges.begin(), req.edges.end(), [&](const auto& e) { return e.b_module == idx && e.b_contact_idx == at; }))
                continue;   // a cable there is what the row reads
            const uint64_t id = canvas ? gp_canvas_get_tool_row_id(canvas, idx, at) : 0;
            int edge = -1;
            if (!id || !gp_table_edge_index_for_key(root, id, &edge) || edge < 0) continue;
            const uint64_t reader = canvas_contact_key(canvas, idx, at);
            in.push_back({root, edge, reader ? reader : 0x8000000000000000ull, true});
        }
    }
    if (canvas && graph_runtime_ && idx < static_cast<int>(graph_runtime_->module_plugin_instances.size())) {
        const auto& rows = graph_runtime_->module_plugin_instances[static_cast<size_t>(idx)];
        for (int r = 0; r < static_cast<int>(rows.size()); ++r)
            for (int port = 0, ports = rows[static_cast<size_t>(r)] ? rows[static_cast<size_t>(r)]->row_port_count() : 0; port < ports; ++port) {
                const int contact = row_port_contact(r, port);
                GP_TableContext* wire = nullptr;
                int edge = -1;
                for (int n = 0; gp_canvas_tree_wire_at(canvas, idx, contact, 0, n, &wire, &edge); ++n)
                    in.push_back({wire, edge, canvas_contact_key(canvas, idx, contact), false});
                if (gp_canvas_find_tree_wire(canvas, idx, contact, 1, &wire, &edge) && wire) out.emplace_back(wire, edge);
            }
    }
    const auto waiting = [&] {
        int64_t n = batch->held.load(std::memory_order_relaxed);
        for (const auto& e : in) {
            int32_t unread = 0;
            gp_table_edge_unread(e.table, e.edge, e.reader, &unread);
            if (e.needed && unread < 1) return int64_t(0);
            n += unread;
        }
        return n;
    };
    const auto room = [&] {
        return std::all_of(out.begin(), out.end(), [](const auto& e) { return gp_table_edge_can_publish(e.first, e.second, 1) != 0; });
    };
    int64_t left = waiting();
    for (int n = 1; n < batch->most && left > 0 && room() && !batch->by_row.load(std::memory_order_relaxed); ++n) {
        batch->held.store(0, std::memory_order_relaxed);
        execute_module_iteration(req, idx, false, true);
        const int64_t now = waiting();
        // It took nothing, or no faster than more comes on its cables. Arrivals from outside refill as they are taken.
        if (now >= left && !batch->held.load(std::memory_order_relaxed)) break;
        left = now;
    }
}

void ThreadManager::execute_module_iteration(const TickRequest& req, int mod_idx, bool channels_checked, bool again) {
        if (mod_idx < 0 || mod_idx >= (int)req.modules.size()) return;
        const auto& mod = req.modules[static_cast<size_t>(mod_idx)];
        // Skip modules that have no table or are marked to skip entirely by canvas UI
        if (!mod.table) return;
        if (mod.module_skip != 0) return;
        if (mod.guard && mod.guard->row.load(std::memory_order_acquire) >= 0) return;   // failed: paused at the next boundary
        struct Run {   // the packets its rows take are this run's
            const unsigned long long outer = gp_table_run_begin();
            ~Run() { gp_table_run_end(outer); }
        } const run;
        if (mod.drag > 0)
            for (const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(mod.drag); std::chrono::steady_clock::now() < until;) {}
        // Handle per-module execution cadence (exec_skip_count): manager maintains a persistent
        // counter per module and only executes the module once every (exec_skip_count+1) frames.
        if (mod.module_idx >= 0) {
            std::lock_guard<std::mutex> lk(mu_);
            if (static_cast<size_t>(mod.module_idx) >= module_ledger_.size()) {
                module_ledger_.resize(static_cast<size_t>(mod.module_idx) + 1);
            }
        }
        uint64_t exec_skip = 0;
        if (mod.exec_skip_count > 0) exec_skip = static_cast<uint64_t>(mod.exec_skip_count);
        if (exec_skip > 0 && !again) {
            // check ledger counter and possibly skip this module execution this tick
            bool should_execute = false;
            if (mod.module_idx >= 0) {
                std::lock_guard<std::mutex> lk(mu_);
                auto &ledger = module_ledger_[static_cast<size_t>(mod.module_idx)];
                // increment counter and test
                ledger.exec_tick_counter = ledger.exec_tick_counter + 1;
                should_execute = ((ledger.exec_tick_counter % (exec_skip + 1ull)) == 0ull);
            } else {
                // module has no ledger index; fall back to executing every frame
                should_execute = true;
            }
            if (!should_execute) return;
        }
        std::vector<ModuleIORow> io_rows;
        {
            // Tool/plugin bindings are GraphRuntime-owned (not a canvas/
            // rendering concern) -- read them directly from this
            // ThreadManager's own GraphRuntime instead of a canvas
            // singleton, so scheduling never depends on a live canvas.
            const std::vector<ModuleIORow>* rows = nullptr;
            if (graph_runtime_ && mod_idx >= 0 &&
                mod_idx < static_cast<int>(graph_runtime_->module_io_rows.size())) {
                rows = &graph_runtime_->module_io_rows[static_cast<size_t>(mod_idx)];
            }
            if (rows) {
                io_rows = *rows;
            } else {
                int row_count = gp_table_get_row_count(mod.table);
                io_rows.resize(row_count);
                int output_offset = std::max(0, mod.in_count);
                for (int i = 0; i < row_count; ++i) {
                    ModuleRowKind kind = ModuleRowKind::Tool;
                    if (i < mod.in_count) {
                        kind = ModuleRowKind::Input;
                    } else if (i >= row_count - mod.out_count) {
                        kind = ModuleRowKind::Output;
                    }
                    int contact_idx = (kind == ModuleRowKind::Output)
                        ? (output_offset + (i - (row_count - mod.out_count)))
                        : i;
                    io_rows[i] = ModuleIORow{kind, contact_idx, ModuleToolKind::None, 1};
                }
            }
        }
        // The row-execution loop below already defensively bounds-checks
        // against io_rows.size() before indexing (`row < (int)io_rows.size()
        // ? io_rows[row] : ...`), so it was always meant to iterate the real,
        // GraphRuntime-owned semantic row list -- not gp_table_get_row_count
        // (mod.table)'s row count, which reflects the per-module RENDERING
        // table and is only ever populated by sync_module_table_io_layout, a
        // GUI-only render-sync function. A headless-loaded canvas never calls
        // that function, so that table stays at 0 rows even though io_rows is
        // correctly loaded, and every row (Input/Tool/Output) silently never
        // executed for any module. Confirmed directly: table_row_count was 0
        // for all 4 modules of a real bridge-generated canvas while
        // io_rows.size() correctly read 4/5/4/17, matching the source file's
        // real row counts exactly.
        // A table that waits on empty inputs (its empty-input policy) runs only when every Input row's edge holds a
        // packet; otherwise it does not run this tick and its edges keep what they hold. The edge is found as the
        // consuming loop below finds it: the canvas edge into this contact, else the headless port's self-keyed edge.
        // Each Input port waits by its own empty setting (port_empty.h), else by the table's. A port fed by an Output row
        // of this same table never waits: a row before it fills it within the tick.
        const auto port_waits = [&](int contact) {
            const int8_t own = mod.port_empty ? mod.port_empty->of(contact) : nodus::kPortEmptyTable;
            return own == nodus::kPortEmptyTable ? mod.empty_input == 1 : own == nodus::kPortEmptyWait;
        };
        // An any port (port_empty.h) does not hold the table back alone: the table waits until at least one of them
        // holds a packet.
        const auto port_any = [&](int contact) {
            return mod.port_empty && mod.port_empty->of(contact) == nodus::kPortEmptyAny;
        };
        // The Free worker already checked the union of Input rows, tool ports and tree wires.
        // Checking only Input rows again would veto an order arriving on a tool's any port.
        if (!channels_checked && (mod.empty_input == 1 || mod.port_empty)) {
            GP_TableContext* local_wait_table = req.root_table ? req.root_table : mod.table;
            GP_CanvasContext* wait_canvas = tick_canvas(req);
            bool any_ports = false, any_holds = false;
            for (const auto& meta : io_rows) {
                if (meta.kind != ModuleRowKind::Input) continue;
                for (int ai = 0; ai < std::max(1, meta.attachment_count); ++ai) {
                    const int contact_idx = meta.contact_idx + ai;
                    GP_TableContext* wait_table = local_wait_table;
                    const bool any = port_any(contact_idx);
                    if (!any && !port_waits(contact_idx)) continue;
                    int edge_idx = -1;
                    bool self_fed = false;
                    for (const auto& e : req.edges)
                        if (e.b_module == mod_idx && e.b_contact_idx == contact_idx) {
                            edge_idx = e.edge_idx;
                            self_fed = e.a_module == mod_idx;
                            break;
                        }
                    if (self_fed) continue;
                    if (edge_idx < 0 && wait_table && wait_canvas) {
                        const uint64_t port_key = gp_canvas_get_tool_row_id(wait_canvas, mod_idx, contact_idx);
                        if (port_key != 0ull) gp_table_edge_index_for_key(wait_table, port_key, &edge_idx);
                    }
                    if (edge_idx < 0 && wait_canvas) {
                        GP_TableContext* wire = nullptr;
                        int wire_edge = -1;
                        if (gp_canvas_find_tree_wire(wait_canvas, mod_idx, contact_idx, 0, &wire, &wire_edge)) {
                            wait_table = wire;
                            edge_idx = wire_edge;
                        }
                    }
                    if (edge_idx < 0 || !wait_table) continue;   // no edge: nothing to wait on
                    uint64_t reader_key = canvas_contact_key(wait_canvas, mod_idx, contact_idx);
                    if (reader_key == 0) reader_key = 0x8000000000000000ull;
                    gp_table_edge_subscribe_ex(wait_table, edge_idx, reader_key, /*start_at_head=*/1);
                    int32_t unread = 0;
                    const bool holds = gp_table_edge_unread(wait_table, edge_idx, reader_key, &unread) && unread > 0;
                    if (any) { any_ports = true; any_holds = any_holds || holds; continue; }
                    if (!holds) {
                        if (mod.port_empty) mod.port_empty->waits.fetch_add(1, std::memory_order_relaxed);
                        return;
                    }
                }
            }
            // A scheduled tool can consume its own pins without a stack Input row. Only explicit
            // wait/any contracts gate those pins. Fan-in is one input: any incoming FIFO can supply it.
            if (mod.port_empty && wait_canvas && local_wait_table)
                for (const auto& [contact, setting] : mod.port_empty->by_contact) {
                    if (contact < GP_CANVAS_ROW_PORT_CONTACT_BASE ||
                        (setting != nodus::kPortEmptyWait && setting != nodus::kPortEmptyAny)) continue;
                    const auto reader = canvas_contact_key(wait_canvas, mod_idx, contact);
                    bool connected = false, holds = false, self = false;
                    const auto inspect = [&](GP_TableContext* table, int edge) {
                        connected = true;
                        gp_table_edge_subscribe_ex(table, edge, reader, 1);
                        int32_t unread = 0;
                        if (gp_table_edge_unread(table, edge, reader, &unread) && unread > 0) holds = true;
                    };
                    for (const auto& e : req.edges) {
                        if (e.b_module != mod_idx || e.b_contact_idx != contact) continue;
                        if (e.a_module == mod_idx) self = true;
                        else inspect(local_wait_table, e.edge_idx);
                    }
                    GP_TableContext* wire = nullptr;
                    int edge = -1;
                    for (int n=0; gp_canvas_tree_wire_at(wait_canvas,mod_idx,contact,0,n,&wire,&edge); ++n)
                        inspect(wire, edge);
                    if (!connected || self) continue;
                    if (setting == nodus::kPortEmptyAny) { any_ports = true; any_holds |= holds; }
                    else if (!holds) {
                        mod.port_empty->waits.fetch_add(1, std::memory_order_relaxed);
                        return;
                    }
                }
            if (any_ports && !any_holds && !refused_has_room(req, mod_idx)) {
                mod.port_empty->waits.fetch_add(1, std::memory_order_relaxed);
                return;
            }
        }
        // A cable this table writes is pinched (gp_table_edge_pinch: its reader is being let empty it). The table stands
        // still this tick, whatever it is, and what would have come in waits on its own cables: a table that ran would
        // have nowhere to put what it made. One load when no cable of the process is pinched.
        if (gp_table_pinched_total() > 0)
            for (const auto& meta : io_rows) {
                if (meta.kind != ModuleRowKind::Output) continue;
                for (int ai = 0; ai < std::max(1, meta.attachment_count); ++ai) {
                    GP_TableContext* queue = nullptr;
                    int edge = -1;
                    if (output_queue(req, mod_idx, meta.contact_idx + ai, &queue, &edge) && gp_table_edge_pinched(queue, edge)) return;
                }
            }
        if (mod.port_empty) mod.port_empty->refused.clear();   // this run finds out anew
        int row_count = static_cast<int>(io_rows.size());
        RawStackFrame* module_stack = (mod.module_idx >= 0) ? ensure_module_tool_stack(mod.module_idx) : nullptr;
        if (!module_stack) return;
        ValueTypeId stack_default_type = module_tool_stack_default_type();
        static const ValueTypeId scalar_type = ValueTypeRegistry::global().builtin(VT_FLOAT64);
        const bool scalar_stack = mod.stack_contract == ModuleStackContract::ScalarF32 &&
            stack_default_type == scalar_type;
        const ValueType* stack_type_info = scalar_stack ? nullptr : ValueTypeRegistry::global().get(stack_default_type);
        size_t stack_elem_size = scalar_stack ? sizeof(double) :
            (stack_type_info && stack_type_info->size > 0 ? stack_type_info->size : sizeof(double));
        // A table set in stack loopback keeps its stack: what a row refused is still on it this tick.
        if (!mod.stack_loopback) reset_module_tool_stack(*module_stack);
        // Loopback options (stack_loopback.h): expiry, then the wait, then the order. Nothing here with the plain policy.
        nodus::StackLoopbackState* loopback = mod.stack_loopback ? mod.loopback.get() : nullptr;
        bool inputs_held = false, carried_lifted = false;
        std::vector<uint8_t> lifted_bytes;
        std::vector<nodus::StackItem> lifted_items;
        std::vector<nodus::StackItemAge> carried_ages;   // this tick's carried items, at from the carried base
        size_t carried_base = 0, carried_top = 0, carried_low = 0;
        const bool track_ages = loopback && loopback->policy.expires();
        if (loopback) {
            const nodus::StackLoopbackPolicy& policy = loopback->policy;
            std::vector<nodus::StackItem> items;
            if (track_ages && nodus::stack_items(*module_stack, items)) {
                // Last tick's ages, if they still describe this stack; anything else starts at age 0.
                const auto& last = loopback->ages;
                std::vector<char> keep(items.size(), 1);
                size_t dropped = 0;
                for (size_t i = 0; i < items.size(); ++i) {
                    nodus::StackItemAge age{items[i].at, items[i].bytes, 0, 0.0};
                    if (i < last.size() && last[i].at == items[i].at && last[i].bytes == items[i].bytes) age = last[i];
                    age.ticks += 1;
                    age.seconds += again ? 0. : req.dt;
                    if ((policy.expire_ticks && age.ticks > policy.expire_ticks) ||
                        (policy.expire_seconds > 0.0 && age.seconds > policy.expire_seconds)) {
                        keep[i] = 0;
                        ++dropped;
                        continue;
                    }
                    carried_ages.push_back(age);
                }
                if (dropped) {
                    std::vector<uint8_t> bytes;
                    std::vector<nodus::StackItem> all;
                    if (nodus::stack_take_all(*module_stack, bytes, all)) nodus::stack_put(*module_stack, bytes, all, &keep);
                    size_t at = 0;
                    for (auto& a : carried_ages) { a.at = at; at += a.bytes; }
                    loopback->expired.fetch_add(dropped, std::memory_order_relaxed);
                }
            }
            if (policy.wait && module_stack->byte_count) {
                inputs_held = true;
                loopback->held.fetch_add(1, std::memory_order_relaxed);
            } else if (policy.order == nodus::kNewUnderCarried && module_stack->byte_count) {
                carried_lifted = nodus::stack_take_all(*module_stack, lifted_bytes, lifted_items);
            }
            carried_top = carried_low = module_stack->byte_count;   // the carried stack when it is not lifted
        }
        // A stateful table: every row of this tick shares the table's object.
        ToolTableObject table_object = nodus::table_object_access(mod.object.get());
        std::vector<float> stack_snapshot;
        auto push_value = [&](float value) {
            double dv = static_cast<double>(value);
            if (scalar_stack) {
                raw_stack_push_known_type(*module_stack, &dv, stack_default_type, sizeof(dv));
            } else {
                raw_stack_push_typed(*module_stack, &dv, stack_default_type);
            }
        };
        auto pop_value = [&]() -> float {
            if (!module_stack || module_stack->byte_count == 0) {
#if defined(NODUS_MODULE_ACTIVITY_DEBUG) && (NODUS_MODULE_ACTIVITY_DEBUG != 0)
                fprintf(stderr, "[DEBUG] pop_value mod=%d stack_empty\n", mod_idx);
#endif
                return 0.0f;
            }
            if (!scalar_stack) {
                ValueTypeId top_tid = kInvalidValueTypeId;
                if (!raw_stack_peek_type(*module_stack, top_tid) || top_tid != stack_default_type) {
                    return 0.0f;
                }
            }
            size_t before = module_stack->byte_count / (stack_elem_size ? stack_elem_size : 1);
            double dv = 0.0;
            const int popped = scalar_stack
                ? raw_stack_pop_known_type(*module_stack, &dv, stack_default_type, sizeof(dv), false)
                : raw_stack_pop_typed(*module_stack, &dv, stack_default_type);
            if (!popped) {
                return 0.0f;
            }
#if defined(NODUS_MODULE_ACTIVITY_DEBUG) && (NODUS_MODULE_ACTIVITY_DEBUG != 0)
            size_t after = module_stack->byte_count / (stack_elem_size ? stack_elem_size : 1);
            fprintf(stderr, "[DEBUG] pop_value mod=%d popped=%f stack_before=%zu stack_after=%zu\n", mod_idx, static_cast<float>(dv), before, after);
#endif
            return static_cast<float>(dv);
        };
        ModuleInputState input_state{};
        bool input_state_loaded = false;
        bool input_state_used = false;
        uint64_t tool_cycle = 0;
        bool has_ledger = false;
        int ledger_idx = mod.module_idx;
        if (ledger_idx >= 0) {
            std::lock_guard<std::mutex> lk(mu_);
            if (static_cast<size_t>(ledger_idx) >= module_ledger_.size()) {
                module_ledger_.resize(static_cast<size_t>(ledger_idx) + 1);
            }
            tool_cycle = module_ledger_[static_cast<size_t>(ledger_idx)].tool_cycle;
            has_ledger = true;
        }
        // If module requested a sleep/delay, honor it and skip execution until
        // either the tick threshold or the wall-time threshold has passed.
        if (has_ledger && mod.module_idx >= 0) {
            uint64_t sleep_tick = 0;
            uint64_t sleep_time_us = 0;
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (static_cast<size_t>(ledger_idx) < module_ledger_.size()) {
                    const auto &ledger = module_ledger_[static_cast<size_t>(ledger_idx)];
                    sleep_tick = ledger.sleep_until_tick.load(std::memory_order_relaxed);
                    sleep_time_us = ledger.sleep_until_time_us.load(std::memory_order_relaxed);
                }
            }
            bool tick_block = (sleep_tick > req.tick_id);
            bool time_block = false;
            if (sleep_time_us > 0) {
                using namespace std::chrono;
                uint64_t now_us = static_cast<uint64_t>(duration_cast<microseconds>(high_resolution_clock::now().time_since_epoch()).count());
                time_block = (now_us < sleep_time_us);
            }
            if (tick_block || time_block) {
                return; // skip module while sleeping
            }
        }
        auto load_input_state = [&]() -> bool {
            if (!input_state_loaded) {
                input_state_loaded = canvas_get_module_input_state(tick_canvas(req), mod_idx, &input_state);
            }
            return input_state_loaded;
        };
        GP_TableContext* fifo_table = req.root_table ? req.root_table : mod.table;
        // Optional timing measurement for this module execution
        bool _tm_measured = false;
        uint64_t _tm_last_run_ns = 0;
        bool _tm_enabled = timing_enabled_.load(std::memory_order_relaxed);
        std::chrono::high_resolution_clock::time_point _tm_start;
        if (_tm_enabled) {
            _tm_start = std::chrono::high_resolution_clock::now();
        }
        // The mint table's return path (research case 6393486c): only a module with a Returns row records the handles
        // its Borrower rows use up; they wait in the module's pending list until that row hands them on.
        std::vector<uint64_t>* pending_returns = nullptr;
        if (graph_runtime_ && mod_idx >= 0 &&
            mod_idx < static_cast<int>(graph_runtime_->module_plugin_instances.size())) {
            for (const auto& row_inst : graph_runtime_->module_plugin_instances[static_cast<size_t>(mod_idx)]) {
                if (row_inst && row_inst->tensor_role() == ToolTensorRole::Returns) {
                    std::lock_guard<std::mutex> lk(graph_runtime_->module_returns_mu);
                    pending_returns = &graph_runtime_->module_pending_returns[mod_idx];
                    break;
                }
            }
        }
        std::vector<uint64_t> tensors_before, tensors_after, forwarded_tensors;
        const auto queue_return = [&](uint64_t id) {
            if (!pending_returns || !id ||
                std::find(forwarded_tensors.begin(), forwarded_tensors.end(), id) != forwarded_tensors.end() ||
                std::find(pending_returns->begin(), pending_returns->end(), id) != pending_returns->end()) return;
            pending_returns->push_back(id);
        };
        // A table in stack loopback that starts its tick with a tensor still on its stack (a refused send, waiting) takes
        // no tensor from its edges this tick: the next one waits on its edge, where the edge's own policy holds it -- a
        // lossless edge refuses its writer, a wheel keeps its newest (owner, 2026-11-23). Only what was there before this
        // tick counts, so a table with two tensor Input rows still takes both.
        bool tensor_waiting = false;
        if (mod.stack_loopback) {
            stack_tensor_ids(module_stack, tensors_before);
            tensor_waiting = !tensors_before.empty();
        }
        // The table's logical flow rows (ToolFlow): their blocks paired from the declared roles, as brackets.
        TableFlow flow;
        if (graph_runtime_ && mod_idx >= 0 &&
            mod_idx < static_cast<int>(graph_runtime_->module_plugin_instances.size())) {
            const auto& insts = graph_runtime_->module_plugin_instances[static_cast<size_t>(mod_idx)];
            std::vector<ToolFlow> roles(static_cast<size_t>(row_count), ToolFlow::None);
            std::vector<double> cases(static_cast<size_t>(row_count), 0.0);
            std::vector<ToolFlowLoop> loops(static_cast<size_t>(row_count), ToolFlowLoop::Run);
            std::vector<int8_t*> memory(static_cast<size_t>(row_count), nullptr);
            for (int r = 0; r < row_count && r < static_cast<int>(insts.size()); ++r) {
                const ModuleIORow m = (r < (int)io_rows.size()) ? io_rows[r] : ModuleIORow{ModuleRowKind::Tool, r, ModuleToolKind::None, 0};
                if (m.kind != ModuleRowKind::Tool || m.tool_origin != ModuleToolOrigin::Plugin || !insts[static_cast<size_t>(r)]) continue;
                roles[static_cast<size_t>(r)] = insts[static_cast<size_t>(r)]->flow_role();
                cases[static_cast<size_t>(r)] = insts[static_cast<size_t>(r)]->flow_case();
                loops[static_cast<size_t>(r)] = insts[static_cast<size_t>(r)]->flow_loop();
                if (loops[static_cast<size_t>(r)] != ToolFlowLoop::Run)
                    memory[static_cast<size_t>(r)] = insts[static_cast<size_t>(r)]->flow_suspended();
            }
            std::string why;
            if (!flow.pair(std::move(roles), std::move(cases), std::move(loops), &why)) {
                fprintf(stderr, "[thread_manager] table %d: its flow rows do not pair (%s); the table does not run\n",
                             mod_idx, why.c_str());
                return;
            }
            flow.memory = std::move(memory);
            if (flow.any) flow.resume();
        }
        for (int row = 0; row < row_count; ++row) {
            // An Else, Case or Default row reached from the arm above goes to its block's End row.
            if (flow.any && row < (int)flow.role.size() &&
                (flow.role[row] == ToolFlow::Else || flow.role[row] == ToolFlow::Case || flow.role[row] == ToolFlow::Default)) {
                row = flow.end_of_block(row) - 1;
                continue;
            }
            ModuleIORow meta = (row < (int)io_rows.size()) ? io_rows[row] : ModuleIORow{ModuleRowKind::Tool, row, ModuleToolKind::None, 0};
            if (loopback) {
                // New under carried: the carried stack goes back on top before the first row that is not an Input row.
                if (carried_lifted && meta.kind != ModuleRowKind::Input) {
                    carried_base = module_stack->byte_count;
                    nodus::stack_put(*module_stack, lifted_bytes, lifted_items);
                    carried_lifted = false;
                    carried_top = carried_low = module_stack->byte_count;
                }
                if (track_ages && !carried_lifted) carried_low = std::min(carried_low, module_stack->byte_count);
                if (inputs_held && meta.kind == ModuleRowKind::Input) continue;   // no input until the stack is empty
            }
            if (meta.kind == ModuleRowKind::Input) {
                // Consume from FIFO for this input contact
                int attachments = std::max(1, meta.attachment_count);
                for (int ai = 0; ai < attachments; ++ai) {
                    float val = 0.0f;
                    bool typed_input = false;
                    bool took = false;
                    int contact_idx = meta.contact_idx + ai;
                    GP_TableContext* input_fifo_table = fifo_table;
                    const int8_t empty_setting = mod.port_empty ? mod.port_empty->of(contact_idx) : nodus::kPortEmptyTable;
                    // Find the edge index for this input (mod_idx is the consumer)
                    int edge_idx = -1;
                    uint64_t reader_key = canvas_contact_key(tick_canvas(req), mod_idx, contact_idx);
                    if (reader_key == 0) reader_key = 0x8000000000000000ull;
                    // Find the edge in req.edges where b_module == mod_idx and b_contact_idx == contact_idx
                    for (const auto& e : req.edges) {
                        if (e.b_module == mod_idx && e.b_contact_idx == contact_idx) {
                            edge_idx = e.edge_idx;
                            break;
                        }
                    }
                    // A genuinely external/boundary contact (nothing inside the
                    // canvas produces it) has no GP_CanvasEdgeDesc in c->edges,
                    // so it is absent from req.edges above -- but a headless-
                    // declared port (nodus_headless_declare_input_port) still
                    // creates a real table edge, self-keyed at exactly
                    // gp_canvas_get_tool_row_id(mod_idx, contact_idx), the same
                    // resolution canvas_abi_table_step.inl uses for every real
                    // inter-module edge. Without this fallback a value pushed
                    // through that port is silently invisible here and the row
                    // always sees the val=0.0f default below, regardless of
                    // what was pushed. Resolve it the same way real edges do.
                    if (edge_idx < 0 && input_fifo_table) {
                        GP_CanvasContext* cvs_for_key = tick_canvas(req);
                        if (cvs_for_key) {
                            uint64_t port_key = gp_canvas_get_tool_row_id(cvs_for_key, mod_idx, contact_idx);
                            if (port_key != 0ull) {
                                gp_table_edge_index_for_key(input_fifo_table, port_key, &edge_idx);
                            }
                        }
                    }
                    if (edge_idx < 0) {
                        GP_TableContext* wire = nullptr;
                        int wire_edge = -1;
                        if (gp_canvas_find_tree_wire(tick_canvas(req), mod_idx, contact_idx, 0, &wire, &wire_edge)) {
                            input_fifo_table = wire;
                            edge_idx = wire_edge;
                        }
                    }
                    // A wheel of tensor handles hands the reading table every handle it overwrote; they go to this
                    // table's Returns row, and on to the trash mint, like any handle a Borrower used up.
                    if (edge_idx >= 0 && input_fifo_table && pending_returns) {
                        unsigned long long overwritten[16];
                        for (int32_t n; (n = gp_table_edge_take_overwritten(input_fifo_table, edge_idx, overwritten, 16)) > 0;) {
                            for (int32_t k = 0; k < n; ++k) {
                                queue_return(static_cast<uint64_t>(overwritten[k]));
                            }
                        }
                    }
                    if (edge_idx >= 0 && input_fifo_table) {
                        int32_t unread = 0;
                        gp_table_edge_subscribe_ex(input_fifo_table, edge_idx, reader_key, /*start_at_head=*/1);
                        gp_table_edge_unread(input_fifo_table, edge_idx, reader_key, &unread);
                        if (unread > 0) {
                            GP_TableEdgeTensorSpecTyped edge_spec{};
                            const bool typed_contract =
                                mod.stack_contract == ModuleStackContract::AbstractTensorPointer &&
                                gp_table_edge_get_tensor_spec(input_fifo_table, edge_idx, &edge_spec) &&
                                edge_spec.type_id >= 0 &&
                                ValueTypeRegistry::global().get(edge_spec.type_id);
                            if (typed_contract) {
                                // The module execution contract owns stack currency. Do not let the
                                // legacy row marker reinterpret an explicitly typed tensor token.
                                typed_input = true;
                                static const int32_t tensor_edge_type =
                                    static_cast<int32_t>(ValueTypeRegistry::global().builtin(VT_ABSTRACT_TENSOR));
                                if (!tensor_waiting || edge_spec.type_id != tensor_edge_type)
                                    took = gp_table_edge_consume_into_frame(
                                        input_fifo_table, edge_idx, reader_key, module_stack, edge_spec.type_id) != 0;
                                // A hold port keeps what it took (never a tensor handle: it has one owner).
                                if (took && empty_setting == nodus::kPortEmptyHold && edge_spec.type_id != tensor_edge_type) {
                                    const ValueType* info = ValueTypeRegistry::global().get(edge_spec.type_id);
                                    if (info && info->size > 0) {
                                        auto& held = mod.port_empty->held[contact_idx];
                                        held.bytes.resize(info->size);
                                        if (raw_stack_peek_known_type(*module_stack, held.bytes.data(), edge_spec.type_id,
                                                                      info->size))
                                            held.type = edge_spec.type_id;
                                    }
                                }
                            } else {
                                // Legacy pointer-mode marker for EventPayload delivery.
                                GP_TableRow tbl_row{};
                                bool tried_row = false;
                                if (input_fifo_table && gp_table_get_row(input_fifo_table, row, &tbl_row)) {
                                    tried_row = true;
                                }
                                if (tried_row && tbl_row.reserved0 > 0) {
                                    // Pointer mode: consume opaque EventPayload when the FIFO stride can safely hold a pointer.
                                    if (edge_stride_allows_pointer(input_fifo_table, edge_idx)) {
                                        // Consume all available pointer-mode EventPayloads for bulk handling.
                                        while (true) {
                                            void* maybe_p = nullptr;
                                            if (!(gp_edge_consume_ptr(input_fifo_table, edge_idx, reader_key, &maybe_p) && is_valid_event_payload_ptr(maybe_p))) break;
                                            EventPayload* ep = reinterpret_cast<EventPayload*>(maybe_p);
                                            void* pa = ep->pending;
                                            GP_CanvasContext* canvas_single = tick_canvas(req);
                                            if (canvas_single && pa) {
                                                // If this pending action encodes a text/tensor action
                                                // deliver its payload into the module frame port and
                                                // stash it for the tool to consume and free.
                                                struct MinimalPending { int32_t action_id; };
                                                auto *ptest = reinterpret_cast<MinimalPending*>(pa);
                                                if (ptest && (ptest->action_id == CANVAS_ACT_TEXT_RENDER || ptest->action_id == CANVAS_ACT_TENSOR_ALLOC)) {
                                                    // set module receive frame ptr to pending payload
                                                    gp_canvas_set_module_frame_ptr(canvas_single, ep->src_module, 0, ep->frame_idx, pa);
                                                    // stash under managed map so tool can pop and free
                                                    gp_canvas_stash_managed_event_payload(canvas_single, ep->src_module, ep->frame_idx, pa);
                                                    // do not invoke or free here; tool will handle
                                                } else {
                                                    gp_canvas_set_module_frame_ptr(canvas_single, ep->src_module, 1, ep->frame_idx, nullptr);
                                                    gp_canvas_set_module_frame_ptr(canvas_single, ep->src_module, 0, ep->frame_idx, nullptr);
                                                    gp_canvas_invoke_pending_action(canvas_single, pa);
                                                    gp_canvas_free_pending_action(canvas_single, pa);
                                                }
                                            }
                                            delete ep;
                                        }
                                    }
                                } else {
                                    float sample[1] = {0.0f};
                                    int32_t written = 0;
                                    if (gp_table_edge_consume(input_fifo_table, edge_idx, reader_key, sample, static_cast<int32_t>(sizeof(float)), &written) && written > 0) {
                                        val = sample[0];
                                        took = true;
                                        if (empty_setting == nodus::kPortEmptyHold) {
                                            auto& held = mod.port_empty->held[contact_idx];
                                            held.type = -1;
                                            held.bytes.assign(reinterpret_cast<const uint8_t*>(&val),
                                                              reinterpret_cast<const uint8_t*>(&val) + sizeof(float));
                                        }
                                    }
                                }
                            }
                        }
                    }
                    // Nothing taken: the port's empty setting (port_empty.h). Zero, wait and the table's own push zero
                    // on a scalar port and nothing on a typed one, as before; skip pushes nothing; hold its last packet.
                    if (!took && (empty_setting == nodus::kPortEmptySkip || empty_setting == nodus::kPortEmptyAny)) {
                        mod.port_empty->skips.fetch_add(1, std::memory_order_relaxed);
                        continue;
                    }
                    if (!took && empty_setting == nodus::kPortEmptyHold) {
                        const auto found = mod.port_empty->held.find(contact_idx);
                        if (found != mod.port_empty->held.end() && !found->second.bytes.empty()) {
                            mod.port_empty->holds.fetch_add(1, std::memory_order_relaxed);
                            if (found->second.type < 0) {
                                std::memcpy(&val, found->second.bytes.data(), sizeof(float));
                                if (!typed_input) push_value(val);
                            } else {
                                raw_stack_push_known_type(*module_stack, found->second.bytes.data(), found->second.type,
                                                          found->second.bytes.size());
                            }
                            continue;
                        }
                    }
                    if (!typed_input) push_value(val);
                }
            }
            // Tool row: pass stack through (no-op for now)
            if (meta.kind == ModuleRowKind::Tool) {
                // If this is a plugin-origin row, attempt to dispatch to the live plugin instance
                if (meta.tool_origin == ModuleToolOrigin::Plugin) {
                    ITool* inst = nullptr;
                    if (graph_runtime_ && mod_idx >= 0 &&
                        mod_idx < static_cast<int>(graph_runtime_->module_plugin_instances.size()) &&
                        row >= 0 &&
                        row < static_cast<int>(graph_runtime_->module_plugin_instances[static_cast<size_t>(mod_idx)].size())) {
                        inst = graph_runtime_->module_plugin_instances[static_cast<size_t>(mod_idx)][static_cast<size_t>(row)].get();
                    }
                    // Row addressing (stack_address.h): one type compare on the top of the stack, only when it is on.
                    bool lifted_broadcast = false;
                    if (inst && mod.addressing && module_stack) {
                        static const ValueTypeId address_type = ValueTypeRegistry::global().builtin(VT_ROW_ADDRESS);
                        ValueTypeId top = kInvalidValueTypeId;
                        uint64_t address = 0;
                        if (raw_stack_peek_type(*module_stack, top) && top == address_type &&
                            raw_stack_peek_known_type(*module_stack, &address, address_type, sizeof(address))) {
                            const auto& rows_of = mod.addressing->row_address;
                            const uint64_t mine = row < static_cast<int>(rows_of.size()) ? rows_of[static_cast<size_t>(row)] : 0;
                            if (address == nodus::kStackBroadcastAddress) {
                                raw_stack_pop_known_type(*module_stack, &address, address_type, sizeof(address), false);
                                lifted_broadcast = true;
                                mod.addressing->broadcast.fetch_add(1, std::memory_order_relaxed);
                            } else if (mine && address == mine) {
                                raw_stack_pop_known_type(*module_stack, &address, address_type, sizeof(address), false);
                                mod.addressing->delivered.fetch_add(1, std::memory_order_relaxed);
                            } else if (mine != nodus::kStackEveryAddress) {
                                mod.addressing->skipped.fetch_add(1, std::memory_order_relaxed);
                                inst = nullptr;   // not this row's: it does not run, the stack goes on as it is
                            }
                        }
                    }
                    if (inst) {
                        ToolStackFrame frame{};
                        frame.raw = module_stack;
                        frame.default_type = stack_default_type;
                        ToolStackContext tctx;
                        tctx.stack = frame;
                        tctx.dt = again ? 0. : req.dt;
                        tctx.tick_id = req.tick_id;
                        tctx.object = mod.object ? &table_object : nullptr;
                        tctx.flow_arrival = flow.any ? flow.arrival_at(row) : 0;
                        // The row's own ports, if it declares any: it reads and writes them itself during this tick.
                        RowPortBinding row_port_binding;
                        ToolRowPortAccess row_port_access;
                        if (inst->row_port_count() > 0 || mod.batch) {   // or it may say what it holds (row_batch.h)
                            row_port_binding.req = &req;
                            row_port_binding.fifo_table = req.root_table ? req.root_table : mod.table;
                            row_port_binding.mod_idx = mod_idx;
                            row_port_binding.row = row;
                            row_port_binding.ports = gp_canvas_row_port_span(row, gp_canvas_get_module_row_count(tick_canvas(req), mod_idx), 65536);
                            row_port_binding.owner = inst->tensor_role() == ToolTensorRole::Owner;
                            static const std::string trace_filter = [] {
                                const char* pattern = std::getenv("NODUS_TRACE_ROW_PORTS");
                                return std::string(pattern ? pattern : "");
                            }();
                            if (!trace_filter.empty() && inst->id_cstr() && std::strstr(inst->id_cstr(),trace_filter.c_str()))
                                row_port_binding.trace = inst->id_cstr();
                            row_port_access.host = &row_port_binding;
                            row_port_access.publish = &row_port_publish;
                            row_port_access.consume = &row_port_consume;
                            row_port_access.can_publish = &row_port_can_publish;
                            row_port_access.connected = &row_port_connected;
                            row_port_access.carries = &row_port_carries;
                            row_port_access.batch = &row_port_batch;
                            row_port_access.holds = &row_port_holds;
                            row_port_access.stress = &row_port_stress;
                            tctx.row_ports = &row_port_access;
                        }
                        ToolInputState tinp;
                        if (load_input_state()) {
                            tinp.mouse_x = input_state.mouse_x;
                            tinp.mouse_y = input_state.mouse_y;
                            tinp.mouse_down = input_state.mouse_down;
                            tinp.mouse_up = input_state.mouse_up;
                            tinp.mouse_dx = input_state.mouse_dx;
                            tinp.mouse_dy = input_state.mouse_dy;
                            tinp.mouse_button = input_state.mouse_button;
                            tinp.mouse_scroll = input_state.mouse_scroll;
                            tinp.mouse_button_mask_down = input_state.mouse_button_mask_down;
                            tinp.mouse_button_mask_up = input_state.mouse_button_mask_up;
                            tinp.mouse_device_id = input_state.mouse_device_id;
                            tinp.key = input_state.key;
                            tinp.key_event = input_state.key_event;
                            tctx.input = &tinp;
                        } else {
                            tctx.input = nullptr;
                        }
                        const ToolTensorRole tensor_role = inst->tensor_role();
                        const bool track_used = pending_returns && tensor_role == ToolTensorRole::Borrower;
                        if (track_used) stack_tensor_ids(module_stack, tensors_before);
                        ToolReturnedTensors returns_view;
                        if (pending_returns && tensor_role == ToolTensorRole::Returns) {
                            // A wheel can hand back a repeated handle, and an
                            // unwired Output may discard only one stack copy.
                            // The surviving stack or a delivered edge owns it.
                            stack_tensor_ids(module_stack, tensors_after);
                            std::erase_if(*pending_returns, [&](uint64_t id) {
                                return std::find(tensors_after.begin(), tensors_after.end(), id) != tensors_after.end() ||
                                       std::find(forwarded_tensors.begin(), forwarded_tensors.end(), id) != forwarded_tensors.end();
                            });
                            returns_view.ids = pending_returns->data();
                            returns_view.count = pending_returns->size();
                            tctx.returns = &returns_view;
                        }
                        const bool guard = mod.guard && mod.guard->on(row);
                        bool failed = false;
                        try {
                            RowScope scope(inst,tctx.dt);
                            if (!guard) inst->execute_stack(tctx);
                            else if (std::string why; !nodus::guarded([&] { inst->execute_stack(tctx); }, why)) {
                                failed = true;
                                tctx.succeeded = false;
                                report_row_fault(inst, why.c_str());
                            }
                        } catch (const std::exception& e) {
                            failed = guard;
                            tctx.succeeded = false;
                            report_row_fault(inst, e.what());
                        } catch (...) {
                            failed = guard;
                            tctx.succeeded = false;
                            report_row_fault(inst, "an exception that is not a std::exception");
                        }
                        if (lifted_broadcast) {
                            const uint64_t broadcast = nodus::kStackBroadcastAddress;
                            raw_stack_push_known_type(*module_stack, &broadcast, ValueTypeRegistry::global().builtin(VT_ROW_ADDRESS),
                                                      sizeof(broadcast));
                        }
                        if (tctx.returns) {
                            const size_t taken = std::min(returns_view.taken, pending_returns->size());
                            pending_returns->erase(pending_returns->begin(), pending_returns->begin() + static_cast<std::ptrdiff_t>(taken));
                        }
                        if (failed) {   // the table stops here, and does not run again until it is told to
                            mod.guard->row.store(row, std::memory_order_release);
                            nodus::row_guard_faults.fetch_add(1, std::memory_order_release);
                            break;
                        }
                        if (track_used && tctx.succeeded) {
                            // A popped handle that no stack entry names any more is used up: every use of a duplicated
                            // handle is its own entry, so this is the last one.
                            stack_tensor_ids(module_stack, tensors_after);
                            for (uint64_t id : tensors_before) {
                                if (std::find(tensors_after.begin(), tensors_after.end(), id) != tensors_after.end()) continue;
                                queue_return(id);
                            }
                        }
                        // A refusing row restores its input to the stack by contract, and the table goes on: the rows
                        // after it run, so a refused tensor stays on the stack for them (owner, 2026-11-19: a table
                        // never stops at a refusal; the filter send and governed intake rows loop it back up).
                        // A logical flow row: where the turn goes next (ToolFlow, include/tool_api.h).
                        if (flow.any && row < (int)flow.role.size() && flow.role[row] != ToolFlow::None) {
                            const int next = flow.after(row, tctx.flow_taken, tctx.flow_value, row_count);
                            row = next - 1;
                        }
                        continue; // plugin handled this row
                    }
                }
                switch (meta.tool) {
                    case ModuleToolKind::KeyboardListener: {
                        float val = 0.0f;
                        if (load_input_state() && input_state.key_event) {
                            val = static_cast<float>(input_state.key);
                        }
                        push_value(val);
                        if (input_state_loaded) input_state_used = true;
                        break;
                    }
                    case ModuleToolKind::MouseListener: {
                        ML_DEBUGF("[DBG] MouseListener: executing for mod=%d contact=%d\n", mod_idx, meta.contact_idx);
                        float mx = 0.0f;
                        float my = 0.0f;
                        float mdx = 0.0f;
                        float mdy = 0.0f;
                        float scroll = 0.0f;
                        uint32_t button_mask_down = 0u;
                        uint32_t button_mask_up = 0u;
                        int32_t device_id = 0;
                        // Prefer FIFO-backed events published into root table FIFOs
                        // for module-frame bindings. If none available, fall back
                        // to the GUI-captured input_state as a last resort.
                        bool handled_fifo = false;
                        GP_TableContext* fifo_table = req.root_table ? req.root_table : mod.table;
                        if (fifo_table) {
                            // Only consider module-frame contacts that actually have
                            // an edge bound to this module (respect the binding)
                            GP_CanvasContext* canvas_single = tick_canvas(req);
                            for (const auto &e : req.edges) {
                                if (e.b_module != mod_idx) continue;
                                int contact_idx = e.b_contact_idx;
                                int edge_idx = e.edge_idx;
                                // Check whether this contact has a bound pending action
                                void* bound_ptr = canvas_single ? gp_canvas_get_module_frame_ptr_for_contact(canvas_single, mod_idx, contact_idx) : nullptr;
                                if (!bound_ptr) {
                                    ML_DEBUGF("[DBG] MouseListener: no bound_ptr for mod=%d contact=%d\n", mod_idx, contact_idx);
                                    continue;
                                }
                                struct MinimalPending { int32_t action_id; };
                                auto *bound_min = reinterpret_cast<MinimalPending*>(bound_ptr);
                                int32_t bound_action = bound_min ? bound_min->action_id : 0;
                                // Only process contacts bound to mouse actions
                                if (!(bound_action >= CANVAS_ACT_MOUSE_DOWN && bound_action <= CANVAS_ACT_MOUSE_SCROLL_DOWN)) continue;

                                uint64_t reader_key = canvas_contact_key(tick_canvas(req), mod_idx, contact_idx);
                                if (reader_key == 0) reader_key = 0x8000000000000000ull;
                                // Debug: report computed reader_key and target edge so we can
                                // compare it with the writer_key printed at publish time.
                                ML_DEBUGF("[DBG] sub edge=%d -> mod=%d contact=%d reader_key=%llu (0x%llx)\n", edge_idx, mod_idx, contact_idx, (unsigned long long)reader_key, (unsigned long long)reader_key);
                                int32_t unread = 0;
                                gp_table_edge_subscribe_ex(fifo_table, edge_idx, reader_key, /*start_at_head=*/1);
                                gp_table_edge_unread(fifo_table, edge_idx, reader_key, &unread);
                                ML_DEBUGF("[DBG] unread edge=%d reader_key=%llu -> %d\n", edge_idx, (unsigned long long)reader_key, unread);
                                if (unread <= 0) continue;
                                if (!edge_stride_allows_pointer(fifo_table, edge_idx)) continue;

                                // Consume all pointer-mode EventPayloads for this bound contact
                                bool any = false;
                                while (true) {
                                    void* maybe_p = nullptr;
                                    if (!(gp_edge_consume_ptr(fifo_table, edge_idx, reader_key, &maybe_p) && is_valid_event_payload_ptr(maybe_p))) break;
                                    any = true;
                                    EventPayload* ep = reinterpret_cast<EventPayload*>(maybe_p);
                                    if (!ep) { delete ep; continue; }
                                    void* pa_void = ep->pending;
                                    struct LocalPendingAction { int32_t action_id; GP_TableHitBox hit; float dx; float dy; int32_t button; float scroll; uint32_t button_mask_down; uint32_t button_mask_up; int32_t device_id; };
                                    auto *pa = reinterpret_cast<LocalPendingAction*>(pa_void);
                                    if (!pa) {
                                        // nothing to do
                                        if (ep) delete ep;
                                        continue;
                                    }
                                    // Only deliver payloads that match the contact's bound action
                                    if (pa->action_id != bound_action) {
                                        // Not our action: log and stash it back as managed payload
                                        ML_DEBUGF("[DBG] stash not-matching action=%d bound=%d mod=%d contact=%d edge=%d src_mod=%d frame=%d\n", pa->action_id, bound_action, mod_idx, contact_idx, edge_idx, ep->src_module, ep->frame_idx);
                                        GP_CanvasContext* c_single = tick_canvas(req);
                                        if (c_single) {
                                            gp_canvas_set_module_frame_ptr(c_single, ep->src_module, 0, ep->frame_idx, pa_void);
                                            gp_canvas_stash_managed_event_payload(c_single, ep->src_module, ep->frame_idx, pa_void);
                                        }
                                        if (ep) delete ep;
                                        continue;
                                    }

                                    // extract payload fields into locals
                                    if (pa->action_id == CANVAS_ACT_MOUSE_SCROLL_UP || pa->action_id == CANVAS_ACT_MOUSE_SCROLL_DOWN) scroll = pa->scroll;
                                    mx = static_cast<float>(pa->hit.x0);
                                    my = static_cast<float>(pa->hit.y0);
                                    mdx = pa->dx;
                                    mdy = pa->dy;
                                    if (pa->button_mask_down) button_mask_down = pa->button_mask_down;
                                    else if (pa->button > 0) button_mask_down = (1u << static_cast<uint32_t>(pa->button));
                                    if (pa->button_mask_up) button_mask_up = pa->button_mask_up;
                                    else if (pa->button > 0) button_mask_up = (1u << static_cast<uint32_t>(pa->button));
                                    device_id = pa->device_id;

                                    // deliver this payload to the module's MouseListener stack
                                    ML_DEBUGF("[DBG] deliver action=%d -> mod=%d contact=%d edge=%d src_mod=%d frame=%d mx=%f my=%f mdx=%f mdy=%f scroll=%f dev=%d down=0x%X up=0x%X\n", pa->action_id, mod_idx, contact_idx, edge_idx, ep->src_module, ep->frame_idx, mx, my, mdx, mdy, scroll, device_id, button_mask_down, button_mask_up);

                                    // Push typed values into the module's raw byte stack
                                    // (the single canonical stack). We require a RawStackFrame
                                    // to be present for this contact; otherwise the event is
                                    // dropped. Use the registry builtin id for float32.
                                    GP_CanvasContext* canvas_for_push = tick_canvas(req);
                                    RawStackFrame* rs_for_push = nullptr;
                                    if (canvas_for_push) {
                                        void* maybe_raw = gp_canvas_get_module_frame_ptr_for_contact(canvas_for_push, mod_idx, contact_idx);
                                        rs_for_push = reinterpret_cast<RawStackFrame*>(maybe_raw);
                                    }
                                    if (!rs_for_push) {
                                        ML_DEBUGF("[DBG] no raw stack frame for mod=%d contact=%d -> dropping event\n", mod_idx, contact_idx);
                                    } else {
                                        ValueTypeId vt_float = ValueTypeRegistry::global().builtin(VT_FLOAT32);
                                        ValueTypeId vt_uint32 = ValueTypeRegistry::global().builtin(VT_UINT32);
                                        ValueTypeId vt_int32 = ValueTypeRegistry::global().builtin(VT_INT32);

                                        uint32_t up_v = button_mask_up;
                                        uint32_t down_v = button_mask_down;
                                        int32_t dev_v = device_id;

                                        bool ok = raw_stack_push_typed(*rs_for_push, &up_v, vt_uint32)
                                               && raw_stack_push_typed(*rs_for_push, &down_v, vt_uint32)
                                               && raw_stack_push_typed(*rs_for_push, &dev_v, vt_int32)
                                               && raw_stack_push_typed(*rs_for_push, &scroll, vt_float)
                                               && raw_stack_push_typed(*rs_for_push, &my, vt_float)
                                               && raw_stack_push_typed(*rs_for_push, &mx, vt_float)
                                               && raw_stack_push_typed(*rs_for_push, &mdx, vt_float)
                                               && raw_stack_push_typed(*rs_for_push, &mdy, vt_float);
                                        if (!ok) {
                                            ML_DEBUGF("[DBG] raw_stack_push_typed failed for mod=%d contact=%d\n", mod_idx, contact_idx);
                                        }
                                    }

                                    if (canvas_single) {
                                        gp_canvas_set_module_frame_ptr(canvas_single, ep->src_module, 1, ep->frame_idx, nullptr);
                                        gp_canvas_set_module_frame_ptr(canvas_single, ep->src_module, 0, ep->frame_idx, nullptr);
                                        gp_canvas_free_pending_action(canvas_single, pa_void);
                                    }

                                    if (ep) delete ep;
                                }
                                if (any) {
                                    handled_fifo = true;
                                    input_state_used = true;
                                    break;
                                }
                            }
                        }
                        // Nothing further: per-payload pushes delivered inside the FIFO loop.
                        break;
                    }
                    case ModuleToolKind::StackDisplay: {
                        // Build float snapshot (for legacy preview) and metadata (type id + element count per item)
                        raw_stack_to_float_values(*module_stack, stack_default_type, stack_snapshot);
                        const float* snap_ptr = stack_snapshot.empty() ? nullptr : stack_snapshot.data();
                        canvas_set_module_stack_snapshot(tick_canvas(req), mod_idx, row, snap_ptr, static_cast<int>(stack_snapshot.size()));

                        // Build metadata by scanning the per-byte type mask
                        std::vector<int> types;
                        std::vector<int> counts;
                        if (module_stack && module_stack->types_per_byte) {
                            size_t idx = 0;
                            while (idx < module_stack->byte_count) {
                                int tid = static_cast<int>(module_stack->types_per_byte[idx]);
                                // Lookup element size via registry
                                const ValueType* vt = ValueTypeRegistry::global().get(module_stack->types_per_byte[idx]);
                                if (!vt || vt->size == 0) break;
                                int elem_size = static_cast<int>(vt->size);
                                // Append type id and element count (in bytes/units: 1 element)
                                types.push_back(tid);
                                counts.push_back(elem_size);
                                idx += static_cast<size_t>(elem_size);
                            }
                        }
                        if (!types.empty()) {
                            canvas_set_module_stack_snapshot_meta(tick_canvas(req), mod_idx, row, types.data(), counts.data(), static_cast<int>(types.size()));
                        }
                        break;
                    }
                    case ModuleToolKind::TableNumber: {
                        float val = static_cast<float>(std::max(0, meta.attachment_count));
                        push_value(val);
                        break;
                    }
                    case ModuleToolKind::Clone: {
                        float count_f = pop_value();
                        float value = pop_value();
                        int count = std::max(0, static_cast<int>(std::lround(count_f)));
                        for (int i = 0; i < count; ++i) {
                        push_value(value);
                        }
                        break;
                    }
                    case ModuleToolKind::TensorAllocator: {
                        // Built-in tensor allocator: operate on a RawStackFrame
                        // stored in the module frame pointer for this contact.
                        GP_CanvasContext* canvas_single = tick_canvas(req);
                        if (!canvas_single) break;
                        void* maybe_raw = gp_canvas_get_module_frame_ptr_for_contact(canvas_single, mod_idx, meta.contact_idx);
                        if (!maybe_raw) break;
                        RawStackFrame* rs = reinterpret_cast<RawStackFrame*>(maybe_raw);
                        if (!rs) break;

                        nodus::tensors::TensorBackend* backend = nodus::tensors::default_backend();
                        if (!backend) break;

                        // Collect old handles and shapes
                        std::vector<nodus::tensors::AbstractTensorHandle> old_handles;
                        std::vector<std::vector<uint32_t>> shapes;

                        ValueTypeId top_tid = kInvalidValueTypeId;
                        while (true) {
                            if (!raw_stack_peek_type(*rs, top_tid)) break;
                            if (top_tid != ValueTypeRegistry::global().builtin(VT_ABSTRACT_TENSOR)) break;

                            // Pop the tensor handle
                            nodus::tensors::AbstractTensorHandle h{};
                            if (!raw_stack_pop_abstract_tensor(*rs, h)) break;
                            old_handles.push_back(h);

                            // Pop consecutive int64 dims below the handle (top-first order)
                            std::vector<int64_t> dims_raw;
                            raw_stack_pop_int64s_while(*rs, dims_raw);
                            std::reverse(dims_raw.begin(), dims_raw.end()); // restore original push order
                            std::vector<uint32_t> dims;
                            dims.reserve(dims_raw.size());
                            for (int64_t v : dims_raw) {
                                int64_t clamped = std::max<int64_t>(1, v);
                                dims.push_back(static_cast<uint32_t>(clamped));
                            }
                            shapes.push_back(std::move(dims));
                        }

                        if (old_handles.empty()) break;

                        // Destroy old tensors
                        for (const auto& h : old_handles) {
                            if (nodus::tensors::abstract_tensor_handle_is_valid(h)) {
                                backend->destroy(h);
                            }
                        }

                        // Allocate new tensors for each recorded shape (same logical order)
                        std::vector<nodus::tensors::AbstractTensorHandle> new_handles;
                        new_handles.reserve(shapes.size());
                        bool alloc_ok = true;
                        for (const auto& dims : shapes) {
                            nodus::tensors::TensorDesc desc{};
                            desc.dtype = nodus::tensors::TensorDType::F32;
                            desc.layout = nodus::tensors::TensorLayout::Dense;
                            if (dims.empty()) {
                                desc.shape.dims = {1};
                            } else {
                                desc.shape.dims = dims;
                            }
                            nodus::tensors::AbstractTensorHandle h = backend->create(desc);
                            if (!nodus::tensors::abstract_tensor_handle_is_valid(h)) {
                                alloc_ok = false;
                                break;
                            }
                            new_handles.push_back(h);
                        }
                        if (!alloc_ok) {
                            for (const auto& h : new_handles) {
                                if (nodus::tensors::abstract_tensor_handle_is_valid(h)) {
                                    backend->destroy(h);
                                }
                            }
                            break;
                        }

                        // Push new handles back onto the raw stack in reverse so top ordering preserved
                        for (auto it = new_handles.rbegin(); it != new_handles.rend(); ++it) {
                            if (!raw_stack_push_abstract_tensor(*rs, *it)) {
                                // push failed: cleanup and abort
                                for (const auto& h : new_handles) {
                                    if (nodus::tensors::abstract_tensor_handle_is_valid(h)) {
                                        backend->destroy(h);
                                    }
                                }
                                alloc_ok = false;
                                break;
                            }
                        }
                        if (!alloc_ok) break;

                        // Clear and free any managed event payload that delivered this frame
                        {
                            int led_idx = (meta.contact_idx - kModuleFrameContactBase) % kModuleExtraLedCount;
                            GP_CanvasContext* canvas_single2 = tick_canvas(req);
                            if (canvas_single2) {
                                gp_canvas_set_module_frame_ptr(canvas_single2, mod_idx, 1, led_idx, nullptr);
                                gp_canvas_set_module_frame_ptr(canvas_single2, mod_idx, 0, led_idx, nullptr);
                                void* mp = gp_canvas_pop_managed_event_payload(canvas_single2, mod_idx, led_idx);
                                if (mp) {
                                    // payload for tensor allocator is expected to be a RawStackFrame*
                                    raw_stack_destroy_frame(reinterpret_cast<RawStackFrame*>(mp));
                                }
                            }
                        }
                        break;
                    }
                    case ModuleToolKind::TensorTool: {
                        GP_TableContext* table = req.root_table ? req.root_table : mod.table;
                        gp_table_tensor_tool_tick(get_tensor_tool_state(), table, mod_idx, row);
                        break;
                    }
                    case ModuleToolKind::RectRgba: {
                        float height = pop_value();
                        float width = pop_value();
                        float bg[4] = { pop_value(), pop_value(), pop_value(), pop_value() };
                        float border[4] = { pop_value(), pop_value(), pop_value(), pop_value() };
                        float border_width = pop_value();
                        float corner_radius = pop_value();
                        int raster_h = std::max(0, static_cast<int>(std::lround(height)));
                        int raster_w = std::max(0, static_cast<int>(std::lround(width)));
                        float out = 0.0f;
                        uint64_t cycle = tool_cycle++;
                        if (raster_w > 0 && raster_h > 0) {
                            uint64_t pixel_count = static_cast<uint64_t>(raster_w) * static_cast<uint64_t>(raster_h);
                            uint64_t total = pixel_count * 4ull;
                            if (total > 0) {
                                uint64_t idx = cycle % total;
                                int channel = static_cast<int>(idx % 4ull);
                                uint64_t pix = idx / 4ull;
                                int x = static_cast<int>(pix % static_cast<uint64_t>(raster_w));
                                int y = static_cast<int>(pix / static_cast<uint64_t>(raster_w));
                                float px = static_cast<float>(x) + 0.5f;
                                float py = static_cast<float>(y) + 0.5f;
                                float fw = static_cast<float>(raster_w);
                                float fh = static_cast<float>(raster_h);
                                float bw = std::max(0.0f, border_width);
                                float cr = std::max(0.0f, corner_radius);
                                bool inside = point_in_rounded_rect(px, py, fw, fh, cr);
                                if (inside) {
                                    bool use_bg = true;
                                    float inner_w = fw - 2.0f * bw;
                                    float inner_h = fh - 2.0f * bw;
                                    if (bw > 0.0f && inner_w > 0.0f && inner_h > 0.0f) {
                                        float inner_r = std::max(0.0f, cr - bw);
                                        use_bg = point_in_rounded_rect(px - bw, py - bw, inner_w, inner_h, inner_r);
                                    }
                                    const float* src = use_bg ? bg : border;
                                    out = src[channel];
                                }
                            }
                        }
                        push_value(out);
                        break;
                    }
                    case ModuleToolKind::Add:
                    case ModuleToolKind::Subtract:
                    case ModuleToolKind::Multiply:
                    case ModuleToolKind::Divide:
                    case ModuleToolKind::Modulo:
                    case ModuleToolKind::None:
                    default: {
                        ToolStackSpec spec = module_tool_stack_spec(meta.tool);
                        float b = (spec.consumes >= 1) ? pop_value() : 0.0f;
                        float a = (spec.consumes >= 2) ? pop_value() : 0.0f;
                        switch (meta.tool) {
                            case ModuleToolKind::Add:
                                push_value(a + b);
                                break;
                            case ModuleToolKind::Subtract:
                                push_value(a - b);
                                break;
                            case ModuleToolKind::Multiply:
                                push_value(a * b);
                                break;
                            case ModuleToolKind::Divide:
                                push_value((b == 0.0f) ? 0.0f : (a / b));
                                break;
                            case ModuleToolKind::Modulo:
                                push_value((b == 0.0f) ? 0.0f : std::fmod(a, b));
                                break;
                            case ModuleToolKind::None:
                            default:
                                break;
                        }
                        break;
                    }
                }
            }
            if (meta.kind == ModuleRowKind::Output) {
                // An address on top here leaves the table with its stack: no row of this table answered to it.
                if (mod.addressing && module_stack) {
                    static const ValueTypeId address_type = ValueTypeRegistry::global().builtin(VT_ROW_ADDRESS);
                    ValueTypeId top = kInvalidValueTypeId;
                    uint64_t address = 0;
                    if (raw_stack_peek_type(*module_stack, top) && top == address_type &&
                        raw_stack_peek_known_type(*module_stack, &address, address_type, sizeof(address)) &&
                        address != nodus::kStackBroadcastAddress)
                        mod.addressing->unclaimed.fetch_add(1, std::memory_order_relaxed);
                }
                // Output row: publish from stack to FIFO
                int attachments = std::max(1, meta.attachment_count);
                for (int ai = 0; ai < attachments; ++ai) {
                    int contact_idx = meta.contact_idx + ai;
                    GP_TableContext* output_fifo_table = fifo_table;
                    int edge_idx = -1;
                    uint64_t writer_key = canvas_contact_key(tick_canvas(req), mod_idx, contact_idx);
                    // Find the edge in req.edges where a_module == mod_idx and a_contact_idx == contact_idx
                    for (const auto& e : req.edges) {
                        if (e.a_module == mod_idx && e.a_contact_idx == contact_idx) {
                            edge_idx = e.edge_idx;
                            break;
                        }
                    }
                    // Mirror of the Input-row fallback above: a terminal output
                    // contact (nothing downstream consumes it inside the
                    // canvas -- e.g. a pipeline's final result) has no
                    // GP_CanvasEdgeDesc either, so it is likewise absent from
                    // req.edges and this publish was silently discarded every
                    // tick regardless of a headless-declared output port at
                    // the same (mod_idx, contact_idx). Same resolution, same
                    // reason: that port's edge was already created self-keyed
                    // at gp_canvas_get_tool_row_id(mod_idx, contact_idx).
                    if (edge_idx < 0 && output_fifo_table) {
                        GP_CanvasContext* cvs_for_key = tick_canvas(req);
                        if (cvs_for_key) {
                            uint64_t port_key = gp_canvas_get_tool_row_id(cvs_for_key, mod_idx, contact_idx);
                            if (port_key != 0ull) {
                                gp_table_edge_index_for_key(output_fifo_table, port_key, &edge_idx);
                            }
                        }
                    }
                    if (edge_idx < 0) {
                        GP_TableContext* wire = nullptr;
                        int wire_edge = -1;
                        if (gp_canvas_find_tree_wire(tick_canvas(req), mod_idx, contact_idx, 1, &wire, &wire_edge)) {
                            output_fifo_table = wire;
                            edge_idx = wire_edge;
                        }
                    }
                    if (edge_idx < 0 || !output_fifo_table) {
                        nodus::tensors::AbstractTensorHandle unused{};
                        if (pending_returns && raw_stack_pop_abstract_tensor(*module_stack, unused)) {
                            // Keep consuming the socket in its authored order,
                            // but return the last local use of its tensor.
                            stack_tensor_ids(module_stack, tensors_after);
                            if (std::find(tensors_after.begin(), tensors_after.end(), unused.id) == tensors_after.end())
                                queue_return(unused.id);
                        } else {
                            (void)pop_value();
                        }
                        continue;
                    }
                    if (edge_idx >= 0 && output_fifo_table) {
                        int dropped = 0;
                        GP_TableEdgeTensorSpecTyped edge_spec{};
                        const bool typed_output =
                            mod.stack_contract == ModuleStackContract::AbstractTensorPointer &&
                            gp_table_edge_get_tensor_spec(output_fifo_table, edge_idx, &edge_spec) &&
                            edge_spec.type_id >= 0 &&
                            ValueTypeRegistry::global().get(edge_spec.type_id);
                        if (typed_output) {
                            nodus::tensors::AbstractTensorHandle outgoing{};
                            if (mod.stack_loopback && !gp_table_edge_can_publish(output_fifo_table, edge_idx, 1)) {
                                ValueTypeId top = kInvalidValueTypeId;
                                if (raw_stack_peek_type(*module_stack, top) && top == edge_spec.type_id) refuse_output(req, mod_idx, contact_idx, 1);
                            }
                            if (pending_returns) raw_stack_peek_abstract_tensor(*module_stack, outgoing);
                            if (gp_table_edge_publish_from_frame(
                                output_fifo_table, edge_idx, writer_key, module_stack,
                                edge_spec.type_id, &dropped) && outgoing.id) {
                                // On-change suppression and wheel eviction are
                                // both accounted by that edge's reading table.
                                forwarded_tensors.push_back(outgoing.id);
                            }
                            continue;
                        }
                        float val = pop_value();
                        // If this output contact maps to a module-frame contact, publish the bound pointer instead of a float.
                        const int frame_base = kModuleFrameContactBase;
                        const int frame_end = frame_base + kModuleExtraLedCount * kModuleExtraLedRows;
                        if (contact_idx >= frame_base && contact_idx < frame_end) {
                            GP_CanvasContext* canvas_single = tick_canvas(req);
                            void* p = nullptr;
                            if (canvas_single) p = gp_canvas_get_module_frame_ptr_for_contact(canvas_single, mod_idx, contact_idx);
                            if (p && edge_stride_allows_pointer(output_fifo_table, edge_idx) && is_valid_event_payload_ptr(p)) {
                                // If pointer references a RawStackFrame and the FIFO has
                                // an attached backend, attempt an optimized in-backend
                                // transfer from the frame into the FIFO storage. Fall
                                // back to the existing EventPayload pointer publishing
                                // semantics if transfer not possible.
                                RawStackFrame* rs = reinterpret_cast<RawStackFrame*>(p);
                                gp_mem_backend_handle_t fifo_b = gp_table_edge_get_backend(output_fifo_table, edge_idx);
                                bool transferred = false;
                                if (rs && rs->backend && fifo_b) {
                                    // Determine top type id and try to publish from frame
                                    ValueTypeId top_tid = kInvalidValueTypeId;
                                    if (raw_stack_peek_type(*rs, top_tid)) {
                                        int dropped_local = 0;
                                        if (gp_table_edge_publish_from_frame(output_fifo_table, edge_idx, writer_key, rs, static_cast<int32_t>(top_tid), &dropped_local)) {
                                            transferred = true;
                                            dropped = dropped_local;
                                        }
                                    }
                                }
                                if (!transferred) {
                                    int local = contact_idx - frame_base;
                                    int frame_idx = local % kModuleExtraLedCount;
                                    // Wrap into EventPayload so consumers can clear the frame slot after handling
                                    EventPayload* ep = new EventPayload{p, mod_idx, frame_idx};
                                    gp_edge_publish_ptr(output_fifo_table, edge_idx, writer_key, reinterpret_cast<void*>(ep), &dropped);
                                }
                            } else {
                                float payload[1] = {val};
                                gp_edge_publish(output_fifo_table, edge_idx, writer_key, payload, static_cast<int32_t>(sizeof(payload)), &dropped);
                            }
                        } else {
                            float payload[1] = {val};
                            gp_edge_publish(output_fifo_table, edge_idx, writer_key, payload, static_cast<int32_t>(sizeof(payload)), &dropped);
                        }
                    }
                }
            }
        }
        // A once-per-turn loop in the middle of its iterations resumes there next turn.
        if (flow.any) flow.suspend();
        if (loopback) {
            if (carried_lifted) {   // a table of Input rows only: the carried stack goes back on top here
                carried_base = module_stack->byte_count;
                nodus::stack_put(*module_stack, lifted_bytes, lifted_items);
                carried_top = carried_low = module_stack->byte_count;
            }
            if (track_ages) {
                // The carried items below the lowest the stack reached keep their ages; everything else is new.
                carried_low = std::min(carried_low, module_stack->byte_count);
                const size_t standing = std::min(carried_low, carried_top);
                std::vector<nodus::StackItem> items;
                std::vector<nodus::StackItemAge> ages;
                if (nodus::stack_items(*module_stack, items)) {
                    size_t k = 0;
                    for (const auto& it : items) {
                        nodus::StackItemAge age{it.at, it.bytes, 0, 0.0};
                        if (it.at >= carried_base && it.at + it.bytes <= standing) {
                            const size_t rel = it.at - carried_base;
                            while (k < carried_ages.size() && carried_ages[k].at < rel) ++k;
                            if (k < carried_ages.size() && carried_ages[k].at == rel && carried_ages[k].bytes == it.bytes) {
                                age.ticks = carried_ages[k].ticks;
                                age.seconds = carried_ages[k].seconds;
                            }
                        }
                        ages.push_back(age);
                    }
                }
                loopback->ages = std::move(ages);
            }
        }
        if (input_state_used) {
            canvas_clear_module_input_pulses(tick_canvas(req), mod_idx);
        }
        raw_stack_to_float_values(*module_stack, stack_default_type, stack_snapshot);
        const float* tail_ptr = stack_snapshot.empty() ? nullptr : stack_snapshot.data();
        canvas_set_module_stack_tail(tick_canvas(req), mod_idx, tail_ptr, static_cast<int>(stack_snapshot.size()));
        // The stack's top tensor is the module's image when it is a rank-2
        // F64 field. Copy before the stack or mint can reclaim its handle.
        nodus::tensors::AbstractTensorHandle preview_handle{};
        NodusTensorDesc preview_desc{};
        if (raw_stack_peek_abstract_tensor(*module_stack, preview_handle) &&
            nodus_tensor_describe(preview_handle.id, &preview_desc) == NODUS_OK &&
            preview_desc.dtype == NODUS_DTYPE_F64 && preview_desc.rank == 2 &&
            preview_desc.shape[0] <= 4096 && preview_desc.shape[1] <= 4096 &&
            preview_desc.element_count <= 1048576 &&
            preview_desc.total_bytes == preview_desc.element_count * sizeof(double)) {
            std::vector<double> preview_values(static_cast<size_t>(preview_desc.element_count));
            if (nodus_tensor_read(preview_handle.id, 0, preview_values.data(), preview_desc.total_bytes) ==
                static_cast<int64_t>(preview_desc.total_bytes)) {
                gp_canvas_set_module_tensor_preview(tick_canvas(req), mod_idx, preview_values.data(),
                    static_cast<int>(preview_desc.shape[1]), static_cast<int>(preview_desc.shape[0]));
            } else {
                gp_canvas_set_module_tensor_preview(tick_canvas(req), mod_idx, nullptr, 0, 0);
            }
        } else {
            gp_canvas_set_module_tensor_preview(tick_canvas(req), mod_idx, nullptr, 0, 0);
        }
        if (_tm_enabled) {
            auto _tm_end = std::chrono::high_resolution_clock::now();
            _tm_last_run_ns = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                _tm_end - _tm_start).count());
            _tm_measured = true;
        }
        if (mod.module_idx >= 0) {
            // We must hold the mutex to safely resize/access the ledger vector,
            // but timing value updates use atomics to avoid prolonged locking.
            std::lock_guard<std::mutex> lk(mu_);
            if (static_cast<size_t>(mod.module_idx) >= module_ledger_.size()) {
                module_ledger_.resize(static_cast<size_t>(mod.module_idx) + 1);
            }
            auto& ledger = module_ledger_[static_cast<size_t>(mod.module_idx)];
            ledger.ticks += 1;
            ledger.last_tick_id = req.tick_id;
            ledger.last_dt = req.dt;
            if (has_ledger) {
                ledger.tool_cycle = tool_cycle;
            }
            if (_tm_measured) {
                ledger.run_count.fetch_add(1, std::memory_order_relaxed);
                ledger.last_run_wall_time_ns.store(_tm_last_run_ns, std::memory_order_relaxed);
                ledger.total_run_wall_time_ns.fetch_add(_tm_last_run_ns, std::memory_order_relaxed);
            }
        }
}

void ThreadManager::run_scheduled_tick(const TickRequest& req, bool preserve_free_tables) {
        // Apply any queued UI ops on each module's table before building the successor
        // adjacency. This ensures UI-side edits are applied on the manager thread
        // and will be visible to scheduling logic in this tick.
        for (const auto& m : req.modules) {
            if (m.table && !(preserve_free_tables && m.exec_mode == ExecMode::Free))
                gp_table_apply_pending_ops(reinterpret_cast<GP_TableContext*>(m.table));
        }
        if (req.root_table && !preserve_free_tables) {
            gp_table_apply_pending_ops(req.root_table);
        }

        // Build successor adjacency from edges (writer -> reader modules) using
    // module vector indices as canonical ids.
    int N = static_cast<int>(req.modules.size());
    std::vector<std::vector<int>> succ(N);
    // Note: GUI-originated events for bound ports are published into root
    // table FIFOs (pointer-mode). They are consumed during the normal per-row
    // FIFO consumption below; the legacy canvas pop-queue path was removed.
    for (const auto& e : req.edges) {
        // A delayed edge (its declared seed packets) is no precedence edge: the reader takes this tick what the writer
        // wrote a tick or more ago, so a cycle through it breaks there (owner, 2026-12-11).
        if (e.delay_frames > 0) continue;
        // A table's FIFO to itself (a tap from one of its Output rows to one of its Input rows) is no precedence edge:
        // its own row order decides it, and it must not make the whole canvas look cyclic.
        if (e.a_module == e.b_module) continue;
        if (e.a_module >= 0 && e.a_module < N && e.b_module >= 0 && e.b_module < N) {
            succ[e.a_module].push_back(e.b_module);
        }
    }

        // Special-case: consume root-table FIFO samples targeted at the canvas
        // synthetic root-reflection module and use them to update the canonical
        // subgroup toolbar RGBA values. We expect producers to publish 4-float
        // RGBA samples to the root-edge consuming the toolbar contact index.
        if (req.root_table) {
            GP_CanvasContext* canvas_single = tick_canvas(req);
            int root_mod = canvas_single ? gp_canvas_root_module_of(canvas_single) : -1;
            if (canvas_single && root_mod >= 0) {
                for (const auto &e : req.edges) {
                    // consume samples for edges where either endpoint is the synthetic root module
                    int edge_idx = e.edge_idx;
                    int contact_idx = -1;
                    if (e.b_module == root_mod) contact_idx = e.b_contact_idx;
                    else if (e.a_module == root_mod) contact_idx = e.a_contact_idx;
                    else continue;
                    // Canvas ports (canvas_abi.h GP_CANVAS_PORT_*) are the canvas's boundary: whoever is above reads or
                    // writes them (gp_canvas_port_consume / _publish). This block must neither take their samples as
                    // toolbar colours nor hold a never-draining reader on their lossless edges.
                    if (contact_idx >= GP_CANVAS_PORT_CONTACT_BASE &&
                        contact_idx < GP_CANVAS_PORT_CONTACT_BASE + GP_CANVAS_PORT_MAX) continue;
                    uint64_t reader_key = canvas_contact_key(tick_canvas(req), root_mod, contact_idx);
                    if (reader_key == 0) reader_key = 0x8000000000000000ull;
                    gp_table_edge_subscribe_ex(req.root_table, edge_idx, reader_key, /*start_at_head=*/1);
                    int32_t unread = 0;
                    gp_table_edge_unread(req.root_table, edge_idx, reader_key, &unread);
                            if (unread > 0) {
                                // Determine edge stride (cache if available).
                        int stride = 0;
                        auto itc = edge_stride_cache_.find(edge_idx);
                        if (itc != edge_stride_cache_.end()) stride = itc->second;
                        else {
                                GP_TableEdgeTensorSpecTyped spec{};
                                if (gp_table_edge_get_tensor_spec(req.root_table, edge_idx, &spec)) {
                                    stride = 1;
                                    for (int di = 0; di < spec.dim_count; ++di) stride *= std::max(1, spec.dims[di]);
                                } else stride = 1;
                            edge_stride_cache_[edge_idx] = stride;
                        }

                        int subgroup_idx = contact_idx;
                        const int toolbar_base = kModuleFrameContactBase + kModuleExtraLedCount * kModuleExtraLedRows;
                        if (contact_idx >= toolbar_base && contact_idx < toolbar_base + kModuleExtraLedCount) {
                            subgroup_idx = contact_idx - toolbar_base;
                        }

                        auto almost_equal = [](float a, float b) {
                            return std::fabs(a - b) <= 1e-6f;
                        };

                        if (stride == 4) {
                            float sample[4] = {0.0f,0.0f,0.0f,0.0f};
                            int32_t written = 0;
                            if (gp_table_edge_peek(req.root_table, edge_idx, reader_key, sample, static_cast<int32_t>(4 * sizeof(float)), &written) && written >= static_cast<int32_t>(4 * sizeof(float))) {
                                float rgba[4];
                                int32_t written2 = 0;
                                if (gp_table_edge_consume(req.root_table, edge_idx, reader_key, rgba, static_cast<int32_t>(4 * sizeof(float)), &written2) && written2 >= static_cast<int32_t>(4 * sizeof(float))) {
                                    bool changed = false;
                                    auto it = last_applied_rgba_subgroup_.find(subgroup_idx);
                                    if (it == last_applied_rgba_subgroup_.end()) changed = true;
                                    else {
                                        for (int i = 0; i < 4; ++i) if (!almost_equal(it->second[i], rgba[i])) { changed = true; break; }
                                    }
                                    if (changed) {
                                        printf("ThreadManager: consumed full sample for edge %d contact=%d mapped_subgroup=%d\n", edge_idx, contact_idx, subgroup_idx);
                                        gp_canvas_set_subgroup_toolbar_rgba_at(canvas_single, subgroup_idx, rgba);
                                        last_applied_rgba_subgroup_[subgroup_idx] = {rgba[0], rgba[1], rgba[2], rgba[3]};
                                    }
                                }
                            }
                        } else if (stride == 1) {
                            // Assemble RGBA from successive single-float samples.
                            while (true) {
                                // First check for pointer-mode events on stride-1 assembly pathway.
                                void* maybe_p = nullptr;
                                if (edge_stride_allows_pointer(req.root_table, edge_idx) &&
                                    gp_table_edge_consume_ptr(req.root_table, edge_idx, reader_key, &maybe_p) && is_valid_event_payload_ptr(maybe_p)) {
                                    // consumed a pointer EventPayload
                                    EventPayload* ep = reinterpret_cast<EventPayload*>(maybe_p);
                                    void* pa = ep->pending;
                                    if (canvas_single) {
                                        // clear the originating frame ptrs (both send/receive)
                                        gp_canvas_set_module_frame_ptr(canvas_single, ep->src_module, 1, ep->frame_idx, nullptr);
                                        gp_canvas_set_module_frame_ptr(canvas_single, ep->src_module, 0, ep->frame_idx, nullptr);
                                        // invoke and free the pending action
                                        gp_canvas_invoke_pending_action(canvas_single, pa);
                                        gp_canvas_free_pending_action(canvas_single, pa);
                                    }
                                    delete ep;
                                    continue; // continue consuming until FIFO empty
                                }
                                int32_t written = 0;
                                float s[1] = {0.0f};
                                if (!(gp_table_edge_consume(req.root_table, edge_idx, reader_key, s, static_cast<int32_t>(sizeof(float)), &written) && written == static_cast<int32_t>(sizeof(float)))) break;
                                auto &buf = edge_assemble_buf_[edge_idx];
                                buf.push_back(s[0]);
                                if (buf.size() >= 4) {
                                    float rgba[4] = {buf[0], buf[1], buf[2], buf[3]};
                                    bool changed = false;
                                    auto it = last_applied_rgba_subgroup_.find(subgroup_idx);
                                    if (it == last_applied_rgba_subgroup_.end()) changed = true;
                                    else {
                                        for (int i = 0; i < 4; ++i) if (!almost_equal(it->second[i], rgba[i])) { changed = true; break; }
                                    }
                                    if (changed) {
                                        printf("ThreadManager: assembled RGBA from stride-1 for edge %d contact=%d mapped_subgroup=%d\n", edge_idx, contact_idx, subgroup_idx);
                                        gp_canvas_set_subgroup_toolbar_rgba_at(canvas_single, subgroup_idx, rgba);
                                        last_applied_rgba_subgroup_[subgroup_idx] = {rgba[0], rgba[1], rgba[2], rgba[3]};
                                    }
                                    // remove consumed values
                                    if (buf.size() > 4) {
                                        std::vector<float> leftover(buf.begin() + 4, buf.end());
                                        buf.swap(leftover);
                                    } else buf.clear();
                                }
                            }
                        } else {
                            // Fallback: attempt to read stride (if >4 we ignore extras) and apply first 4 components.
                            int cap = std::max(1, std::min(4, stride));
                            std::vector<float> sample(cap, 0.0f);
                            int32_t written = 0;
                            if (gp_table_edge_peek(req.root_table, edge_idx, reader_key, sample.data(), static_cast<int32_t>(cap * sizeof(float)), &written) && written > 0) {
                                // consume only if we can read the full stride
                                std::vector<float> consumed(stride, 0.0f);
                                int32_t consumed_written = 0;
                                if (gp_table_edge_consume(req.root_table, edge_idx, reader_key, consumed.data(), static_cast<int32_t>(stride * sizeof(float)), &consumed_written) && consumed_written == static_cast<int32_t>(stride * sizeof(float))) {
                                    float rgba[4] = {0.0f,0.0f,0.0f,1.0f};
                                    for (int i = 0; i < std::min(4, stride); ++i) rgba[i] = consumed[i];
                                    bool changed = false;
                                    auto it = last_applied_rgba_subgroup_.find(subgroup_idx);
                                    if (it == last_applied_rgba_subgroup_.end()) changed = true;
                                    else {
                                        for (int i = 0; i < 4; ++i) if (!almost_equal(it->second[i], rgba[i])) { changed = true; break; }
                                    }
                                    if (changed) {
                                        printf("ThreadManager: consumed stride-%d sample for edge %d contact=%d mapped_subgroup=%d\n", stride, edge_idx, contact_idx, subgroup_idx);
                                        gp_canvas_set_subgroup_toolbar_rgba_at(canvas_single, subgroup_idx, rgba);
                                        last_applied_rgba_subgroup_[subgroup_idx] = {rgba[0], rgba[1], rgba[2], rgba[3]};
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

    // Prefer topological order when acyclic, otherwise use ASAP/ALAP slack heuristic.
    bool acyclic = true;
    std::vector<int> order = topo_kahn(succ);
    if (order.empty()) {
        acyclic = false;
        // cyclic: compute asap/alap and order by slack
        auto asap = compute_asap_iter(N, succ);
        int max_asap = 0; for (int v : asap) max_asap = std::max(max_asap, v);
        int makespan = max_asap + N;
        auto alap = compute_alap_iter(N, succ, makespan);
        struct Node { int idx; int slack; int a; };
        std::vector<Node> nodes; nodes.reserve(N);
        for (int i = 0; i < N; ++i) nodes.push_back({i, alap[i] - asap[i], asap[i]});
        std::sort(nodes.begin(), nodes.end(), [](const Node& A, const Node& B){
            if (A.slack != B.slack) return A.slack < B.slack;
            return A.a < B.a;
        });
        order.clear(); order.reserve(N);
        for (auto &n : nodes) order.push_back(n.idx);
    }

    // Execute modules in chosen order.
    // First, execute any stage tasks so their streamed samples arrive into
    // tables before table steps run in this tick. Stage tasks may write
    // into canvas-provided cache buffers (protected by optional mutex).
    for (const auto &st : req.stages) {
        if (!st.stage) continue;
        uint64_t batch_id = static_cast<uint64_t>(std::chrono::duration<double>(std::chrono::high_resolution_clock::now().time_since_epoch()).count());
        if (st.cache_mu) {
            std::lock_guard<std::mutex> lk(*st.cache_mu);
            gp_stage_perform_tick(reinterpret_cast<GP_StageContext*>(st.stage), st.table, batch_id, nullptr, st.out_rgba, st.out_pitch, st.width, st.height);
        } else {
            gp_stage_perform_tick(reinterpret_cast<GP_StageContext*>(st.stage), st.table, batch_id, nullptr, st.out_rgba, st.out_pitch, st.width, st.height);
        }
    }
    // Per-module, row-sequential, stack-based tool pipeline execution
    // For each module, wire up IO row metadata and FIFO consume/publish
    auto execute_module = [&](int mod_idx) {
        const auto* batch = mod_idx >= 0 && mod_idx < static_cast<int>(req.modules.size()) ? req.modules[static_cast<size_t>(mod_idx)].batch.get() : nullptr;
        if (batch) { batch->by_row.store(false, std::memory_order_relaxed); batch->held.store(0, std::memory_order_relaxed); }
        execute_module_iteration(req, mod_idx);
        if (batch) run_again(req, mod_idx);
    };

    auto run_sequential = [&]() {
        for (int mod_idx : order) {
            execute_module(mod_idx);
        }
    };

    auto run_parallel = [&]() {
        std::vector<std::atomic<int>> pred_count(N);
        for (int i = 0; i < N; ++i) pred_count[i].store(0, std::memory_order_relaxed);
        for (int from = 0; from < N; ++from) {
            for (int to : succ[from]) {
                if (to >= 0 && to < N) pred_count[to].fetch_add(1, std::memory_order_relaxed);
            }
        }
        std::deque<int> ready;
        for (int i = 0; i < N; ++i) {
            // Slip modules are enqueued immediately regardless of predecessor
            // counts. Pooled modules join the ready set when their predecessors
            // are satisfied. Sequential modules use the same dependency
            // queue, but only the manager thread may take them.
            if (pred_count[i].load(std::memory_order_relaxed) == 0 || req.modules[static_cast<size_t>(i)].exec_mode == ThreadManager::ExecMode::Slip) {
                ready.push_back(i);
            }
        }
        if (ready.empty()) {
            run_sequential();
            return;
        }
        int hw = static_cast<int>(std::thread::hardware_concurrency());
        if (hw <= 0) hw = 1;
        int thread_count = std::min(hw, std::max(1, static_cast<int>(order.size())));
        const auto limit = parallel_worker_limit();
        if (limit) thread_count = std::min(thread_count, static_cast<int>(std::min<size_t>(limit, std::numeric_limits<int>::max())));
        std::mutex ready_mu;
        std::condition_variable ready_cv;
        std::atomic<int> remaining(static_cast<int>(order.size()));
        auto worker = [&](bool manager_lane) {
            while (true) {
                int idx = -1;
                {
                    std::unique_lock<std::mutex> lk(ready_mu);
                    auto next_ready = [&]() {
                        return std::find_if(ready.begin(), ready.end(), [&](int candidate) {
                            const bool sequential = req.modules[static_cast<size_t>(candidate)].exec_mode == ExecMode::Sequential;
                            return sequential == manager_lane;
                        });
                    };
                    ready_cv.wait(lk, [&]() { return next_ready() != ready.end() || remaining.load(std::memory_order_relaxed) == 0; });
                    auto next = next_ready();
                    if (next == ready.end()) {
                        if (remaining.load(std::memory_order_relaxed) == 0) break;
                        continue;
                    }
                    idx = *next;
                    ready.erase(next);
                }
                execute_module(idx);
                {
                    std::lock_guard<std::mutex> lk(ready_mu);
                    for (int succ_idx : succ[idx]) {
                        if (succ_idx < 0 || succ_idx >= N) continue;
                        int prev = pred_count[succ_idx].fetch_sub(1, std::memory_order_relaxed);
                        // Slip modules were already admitted at tick start.
                        // Re-enqueuing them when predecessors finish would
                        // execute them twice and release their successors early.
                        if (prev == 1 && req.modules[static_cast<size_t>(succ_idx)].exec_mode != ExecMode::Slip) {
                            ready.push_back(succ_idx);
                        }
                    }
                    remaining.fetch_sub(1, std::memory_order_relaxed);
                }
                // A newly ready module may belong to either lane; waking an
                // arbitrary worker can leave the manager asleep indefinitely.
                ready_cv.notify_all();
            }
        };
        if (persistent_workers()) {
            ensure_pool_workers(static_cast<size_t>(thread_count));
            {
                std::lock_guard<std::mutex> lk(pool_mu_);
                pool_task_ = [&]() { worker(false); };
                pool_target_ = static_cast<size_t>(thread_count);
                pool_completed_ = 0;
                ++pool_generation_;
            }
            pool_cv_.notify_all();
            // Sequential rows still execute on the manager lane.
            worker(true);
            std::unique_lock<std::mutex> lk(pool_mu_);
            pool_done_cv_.wait(lk, [&]() { return pool_completed_ == pool_target_; });
            pool_task_ = {};
        } else {
            // Debug path: reproduce the former per-tick construction/join.
            std::vector<std::thread> workers;
            workers.reserve(thread_count);
            for (int ti = 0; ti < thread_count; ++ti)
                workers.emplace_back([&worker]() { tl_table_worker = true; worker(false); });
            worker(true);
            for (auto& lane : workers) if (lane.joinable()) lane.join();
        }
    };

        // Both modes need an acyclic graph for predecessor-count dispatch.
        // A partial cycle can have an initial ready node but then exhaust the
        // ready queue with unfinished nodes, deadlocking every pool worker.
        // Reuse the existing sequential cyclic order in either mode.
        auto cur_mode = mode_.load(std::memory_order_relaxed);
        if (acyclic && ((cur_mode == Mode::Scheduled && order.size() > 1) ||
                        cur_mode == Mode::FreeSpinning)) {
            run_parallel();
        } else {
            run_sequential();
        }
}
