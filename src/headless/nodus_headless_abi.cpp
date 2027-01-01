// Winsock headers must precede anything that may pull in <windows.h>.
#include "clock_source.h"
#include "row_capsule.h"
#include "contract_port_canvas.h"
#include "contract_negotiator_registry.h"
#include "canvas_file_records.h"
#include "turing_compile_host_tool.h"
#include "cron_tool.h"
#include "tcp_byte_stream_tool.h"
#include "root_concentrator.h"
#include "nodus_link_rows.h"
#include "nodus_headless_abi.h"
#include "port_empty.h"

#include <array>

#include "common/tensors/abstraction/abstract_tensor_graph_ir.h"
#include "tool_registry.h"
#include "canvas_abi.h"
#include "table_abi.h"
#include "value_types.h"
#include "plugin_manager.h"
#include "repo_package.h"
#include "artifact_importer.h"
#include "canvas_mint.h"
#include "canvas_hook.h"
#include "canvas_timing_snapshot.h"
#include "edge_samples.h"
#include "graph_policy.h"
#include "canvas_row_tool.h"
#include "nodus_graph_report.h"

#include "row_process.h"
#include <future>
#include <climits>
#include <cmath>
#include <algorithm>
#include <cstdio>
#include <atomic>
#include <cstdlib>
#include "thread_manager.h"
#include "nodus_names.h"
#include "law_feed_tools.h"
#include "row_program.h"
#include "exec_pipe.h"
#include "fuse_source.h"
#include "table_flow.h"
#include "fuse_checks.h"
#include "process_cost.h"
#include "kit_records.h"
#include "plugin_versions.h"
#include "row_chain.h"
#include "cpu_fabric_dispatch_tool.h"
#include "table_object.h"
#include "graph_runtime.h"
#include <cstring>
#include <cctype>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <memory>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <tuple>
#include <vector>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace {

// Fixed subscriber/writer identity this runtime uses when it is itself the
// external party on a declared port's table edge (as opposed to another
// module in the graph). Any value distinct from module-derived keys works;
// module-derived keys are built from (module_idx<<32 | row_idx<<16), which
// never collides with this constant for valid module/row indices.
constexpr unsigned long long kHostKey = 0xE082D0A5E082D0A5ULL;
constexpr unsigned long long kEmptyComposedReaderKey = 0x8000000000000000ULL;
struct PortBinding {
    int32_t module_idx = -1;
    int32_t row_idx = -1;
    unsigned long long key = 0;
    int32_t edge_idx = -1;
    NodusHeadlessFifoConfig config{};
    int32_t start_at_head = 1;
    uint64_t declaration_order = 0;
};

struct EdgeBinding {
    GP_CanvasEdgeDesc desc{};
    int32_t table_edge_idx = -1;
    int32_t configured = 0;
    std::string medium;   // the cable's contract: what carries it
};

} // namespace

struct InstanceCopy;                                                // nodus_headless_copy.inl
struct InstanceKit;                                                 // nodus_headless_tuning.inl
// Orders for one linked instance, the oldest first; the answered ones stay a while to be asked for (nodus_headless_policy.inl).
struct PeerOrder {
    uint64_t number = 0, left_ns = 0, given_ns = 0;
    std::string text, answer;
    bool answered = false, good = false;
};
struct CanvasLook;                                                  // what a canvas last said of itself, below
static void copy_seen(struct NodusHeadlessGraph* top, const std::string& name);

struct NodusHeadlessGraph {
    GP_CanvasContext* ctx = nullptr;
    GP_TableContext* table = nullptr;

    std::unordered_map<std::string, PortBinding> input_ports;
    std::unordered_map<std::string, PortBinding> output_ports;
    std::vector<EdgeBinding> edges;
    std::vector<std::string> prebuilt_packages;
    std::vector<std::string> registered_tcp_stream_rows;
    std::vector<std::string> registered_links;  // nodus::link endpoints (two rows each)
    gp_mem_backend_handle_t vulkan_backend = nullptr;

    std::mutex events_mu;
    std::deque<NodusHeadlessEvent> events;

    uint64_t tick_id = 0;
    uint64_t next_port_declaration_order = 0;

    // Contract-port runtime shared with the GUI shell (include/contract_port_canvas.h).
    nodus::contracts::CanvasContractPorts contract_ports;

    // Hosted links of this canvas: LINK_HOST records, written by a save (nodus_headless_open_link_host, load).
    struct LinkHostRecord { std::string id, name; uint16_t port = 0; int32_t flags = 0; std::string key_file; };
    std::vector<LinkHostRecord> link_hosts;
    // Links this canvas keeps open by dialing, with their own key: LINK_DIAL records (nodus_headless_open_link_dial).
    struct LinkDialRecord { std::string id, transport, host, name; uint16_t port = 0; std::string key_file; };
    std::vector<LinkDialRecord> link_dials;
    // Cables of a hub: LINK_CABLE (asked for by name) and LINK_OFFER (offered) records (nodus_headless_hub_cable, _hub_offer).
    struct LinkCableRecord { std::string hub, id, offered; };
    struct LinkOfferRecord { std::string hub, id, transport, host; uint16_t port = 0; };
    std::vector<LinkCableRecord> link_cables;
    std::vector<LinkOfferRecord> link_offers;
    // Offers a load could not make yet: the link is one of a canvas inside (a kit's root), which is not there until its
    // holder's row has taken its canvas. Tried again at each boundary (serve_link_offers), and saved with the others.
    std::vector<LinkOfferRecord> link_offers_waiting;

    // The graph's own clock (nodus_headless_clock_start): a runtime thread ticking the top canvas in real time.
    std::thread clock;
    std::mutex clock_mu;
    std::condition_variable clock_cv;
    bool clock_stop = false;
    std::atomic<bool> clock_running{false};
    std::atomic<uint64_t> clock_ticks{0};
    std::unique_ptr<nodus::diagnostics::GraphRunReport> graph_report;
    nodus::edge_samples::Desk edge_samples;     // the top's: who wants to see what the cables carry, and what linked ones gave

    // Its tables' identities (nodus_headless_set_module_identity): the name each table answers to, unique in its tree.
    std::unordered_map<int32_t, std::string> module_identity;
    // The same identities interned: name hash -> table (include/nodus_names.h), so a place by identity is one lookup.
    std::unordered_map<std::uint64_t, int32_t> identity_module;
    // Row addresses set by hand on addressed tables (nodus_headless_set_row_address): table -> row -> address.
    std::unordered_map<int32_t, std::map<int32_t, uint64_t>> row_address_set;
    // Hook requests for tables that were running Free (canvas_hook.h): each such table is switched to Sequential, so the
    // next tick stops and joins its Free worker and runs it on the tick; at the boundary after that tick its requests
    // are run and it goes back to Free. Port name and request bytes, in arrival order; the tables to put back.
    std::vector<std::pair<std::string, std::vector<uint8_t>>> hook_parked;
    std::vector<int32_t> hook_refree;
    // Its place in the tree: the canvas holding it and the holder row (set by nodus_headless_row_canvas). Null: top.
    NodusHeadlessGraph* parent = nullptr;
    int32_t parent_module = -1, parent_row = -1;
    // At the top of a tree: the FIFOs of the tree's direct wires (nodus_headless_connect_across), one edge each.
    GP_TableContext* tree_wires = nullptr;
    struct TreeWireEnds {
        NodusHeadlessGraph* from = nullptr; int32_t from_module = -1, from_contact = -1;
        NodusHeadlessGraph* to = nullptr; int32_t to_module = -1, to_contact = -1;
        int32_t edge = -1;   // the FIFO in the wire table; a reseated wire gets a fresh one
        uint32_t generation = 0;
        bool plugged = true, on_change = false;
        // The rest of the cable's contract, put back on a fresh FIFO when the wire is reseated.
        bool sparse = false, sparse_accumulate = false;
        float sparse_threshold = 0.0f;
        int32_t order = 0;
        std::string medium;
        // A joined wire (nodus_headless_join_wire): two ordinary table contacts in two canvases sharing one FIFO, held
        // by `from`'s table at from_edge and shared into `to`'s at to_edge. It stays seated.
        bool joined = false;
        int32_t from_edge = -1, to_edge = -1;
    };
    std::vector<TreeWireEnds> tree_wire_ends;
    // At the top of a tree: cables of canvases below whose one end a fused table of another canvas holds (hold_ends).
    struct HeldEnd { NodusHeadlessGraph* canvas; GP_CanvasEdgeDesc desc; bool output; NodusHeadlessGraph* home; int32_t table, contact, slot; };
    std::vector<HeldEnd> held_ends;
    std::vector<int32_t> tree_wire_spares;   // cables of the wire table that a taken-over end used and gave back (wire_end_to)

    // The last graph policy change (graph_policy.h), at the top of a tree: what each changed setting was, while the
    // change is on trial, and the tick the trial ends.
    struct PolicySetting {
        enum Kind : int32_t { keep, on_change, empty, skip, clock, mode, paused, plugged, length, guard, batch, level, budget, workers };
        Kind kind;
        NodusHeadlessGraph* canvas;   // null: a tree wire's own setting, `a` its index
        NodusHeadlessGraph *from, *to;   // the canvases whose tables the setting reaches
        int32_t a, b;                 // a table and contact, or an edge or wire index
        const void* fifo;             // the store a path setting lands in, so two names of one FIFO are one setting
        int32_t slot, value, before;
        uint32_t record;
        int32_t from_module = -1, from_contact = -1, to_module = -1, to_contact = -1;   // a path setting's ends
    };
    std::vector<PolicySetting> policy_undo;
    // At the top of a tree: what each setting a policy has changed was when the graph was built, by the setting's kind
    // and its place, which hold across a save and an edit of the graph. A setting that is back is not here.
    using BuiltPlace = std::tuple<int32_t, std::string, int32_t, std::string, int32_t>;
    // What linked clocks follow, by place, so it holds across a save and an edit of the graph. A table's clock is
    // -(kClockLink + its number here): the table holding a canvas for that canvas's ticks (contact -1; none: the top's
    // own), or a table and its contact for the FIFO that ends or begins there.
    struct ClockLink { std::string place; int32_t contact = -1; bool operator==(const ClockLink&) const = default; };
    static constexpr int32_t kClockLink = 16;
    std::vector<ClockLink> clock_links;
    std::vector<std::pair<NodusHeadlessGraph*, int32_t>> linked_clocks;    // the tables that have one now
    uint64_t linked_epoch = ~0ull;
    std::map<BuiltPlace, int32_t> policy_built;
    // Named policies are retained independently of the active tables and the as-built policy.
    std::map<std::string, nodus::graph_policy::Policy> run_profiles;
    std::chrono::steady_clock::time_point policy_until{};   // and the time it ends, should the ticks themselves slow down
    uint64_t policy_deadline = 0, policy_generation = 0, policy_expired = 0;
    struct { uint32_t stage = 0; std::string now; std::vector<std::pair<NodusHeadlessGraph*, int32_t>> places; std::chrono::steady_clock::time_point since{}; } fusing;   // what the keeper is at, for a reading (see_units)
    uint64_t units_laid = 0;             // how often a table was fused or taken apart
    std::array<uint64_t, 3> units_seen{};      // what `units` was read at
    std::vector<nodus::canvas_hook::TimingUnit> units;         // the fused tables as a reading gives them (see_units)
    struct Still { NodusHeadlessGraph* canvas; int32_t module; std::string label; };
    std::vector<Still> held_still;       // tables standing still while the keeper times (FuseGroup b = 7): let go before a save
    std::vector<Still> held_for_tuning;  // tables standing still while another instance tunes a copy of this graph (nodus_headless_tuning.inl)
    std::chrono::steady_clock::time_point tuning_hold_until{};
    std::chrono::steady_clock::time_point tuning_original_until{};
    std::string tuning_original_link;
    std::shared_ptr<InstanceKit> instance_kit;      // the full kit another instance asked for, while it takes it
    uint64_t fuse_epoch = 0;             // how often its tables, rows or cables were changed, by whoever asked (FuseGroup b = 4)
    bool policy_trial = false;
    // At the top of a tree: rows being replaced by another version (canvas_hook.h ReplaceRows), and how the last went.
    struct Replacement {
        std::string base, library, state = "none", why;
        uint64_t deadline = 0, begun = 0, ended = 0;
        int32_t rows = 0, left = 0, fresh = 0;
        bool must_drain = false, waiting = false, guard = false, apart = false;
        // Rows that are to run apart have their processes started while the graph goes on.
        struct Started { std::vector<std::shared_ptr<nodus::RowProcess>> processes; std::string why; };
        std::future<Started> starting;
    } replacement;
    // At the top of a tree: kits asked to change hands (nodus_headless_hand_kit) that wait for the cables that move to
    // empty. One for each kit and link: which way (hand_kit's `hand`), the tick it began and the tick it is refused, how
    // many packets waited on its pinched supply at the last look, and how it stands ("waiting", or "refused" with why;
    // one that was done or withdrawn is not kept). Held under kit_mu.
    struct KitWait {
        std::string link, state = "waiting", why;
        uint64_t key = 0, begun = 0, deadline = 0;
        int32_t hand = 0, left = 0;
    };
    std::vector<KitWait> kit_waits;
    // Kits handed over to another instance, each with its roots' links, so that a boundary sees a root lost without
    // reading every planter: kept by change_hands, found once after a load. What a kit that came home by itself says
    // until it is handed over again. Held under kit_mu.
    struct KitAway { std::string link; uint64_t key = 0; std::vector<std::string> roots; bool stays = false; };
    std::vector<KitAway> kits_away;
    bool kits_away_known = false, kits_away_seen = false;
    std::map<uint64_t, std::string> kit_notes;
    // Duty (docs/TWIN_DUTY.md). On the instance a kit carried whole is laid on: the tables laid stopped for what this
    // machine lacks, by the kit's table's label; they stay stopped whatever duty names them. On the one that planted it:
    // the kits with tables stopped here because the other side runs them, which come home when that link is lost.
    std::map<std::string, std::set<std::pair<NodusHeadlessGraph*, int32_t>>> kit_dead;
    struct DutyAway { std::string link; uint64_t key = 0; };
    std::vector<DutyAway> duty_away;
    // The copies of this whole instance that are being made or run (nodus_headless_copy.inl); while one's canvas is
    // written, what is this process's own (links, hub offers, contract ports) is left out of the save.
    std::vector<std::shared_ptr<InstanceCopy>> copies;
    bool saving_copy = false;
    std::mutex kit_mu;
    // At the top of a tree: the edge meter's lease (canvas_hook.h MeterEdges). 0: off.
    uint64_t meter_until = 0;
    // Until when somebody is looking (steady_ns; canvas_hook.h Watched): anybody, and those who look here themselves. The
    // meter stays on as long, however fast this graph ticks.
    // `watched_feeds`: each linked instance somebody has on the page here by itself; `watched_all_ns` is everything at once.
    uint64_t watched_ns = 0, watched_here_ns = 0, watched_all_ns = 0;
    std::map<std::string, uint64_t> watched_feeds;
    std::atomic<bool> resting{false};        // tables of this one rest because nobody looks
    // What it may fuse with when an administrator switches that on (nodus_headless_may_fuse), how often it was told how to fuse and
    // encapsidate itself, and the orders for the instances it looks at, by their names here (nodus_headless_policy.inl).
    // `capsule_periods`: what the next table to be encapsidated gets; saved as CAPSULE_PERIODS.
    nodus::instance_policy::CapsulePolicy capsule_periods = nodus::kCapsuleAsMade;
    std::string fuse_checkout, fuse_builder;
    uint64_t policy_told = 0, order_number = 0;
    bool stop_asked = false;           // an order said so; the host that runs this graph looks
    std::map<std::string, std::deque<PeerOrder>> peer_orders;
    uint64_t watched_last() const { uint64_t at = std::max({watched_ns, watched_here_ns, watched_all_ns}); for (const auto& [n, t] : watched_feeds) at = std::max(at, t); return at; }
    std::string meter_name;
    double meter_tensor_ns = 0.;     // what sizing one tensor at a publish costs here, timed when the meter begins
    // Timing is on loan (docs/TIMING_ON_LOAN.md): on only while somebody looks, and then taken away whole. At the top: the
    // meter's loan, another number for each (0: none), how many ticks the tables' timing is still lent for without it, and
    // the loans so far. Each canvas joins and leaves at the start of a tick of its own (follow_loan), so none is stopped.
    std::atomic<uint64_t> meter_loan{0};
    std::atomic<int32_t> timing_ticks{0};
    uint64_t loans = 0;
    // Each canvas: the meter's loan it listens for, whether its tables are timed for a loan, and whether they are by a call
    // of their own (nodus_headless_set_module_timing_enabled), which no loan ends. The paths of it and those below it.
    uint64_t meter_on = 0;
    bool timing_on = false, timing_asked = false;
    std::atomic<int32_t> paths_below{0};
    // Held by a nested canvas through each of its ticks, and by whoever reads it between two of them, who never waits for
    // it: a canvas in the middle of a tick is asked for a reading (`look_wanted`) and leaves it here at that tick's end.
    std::mutex stepping;
    std::atomic<uint64_t> look_wanted{0};      // when it was asked for, 0: it is not
    std::mutex look_mu;
    std::shared_ptr<const CanvasLook> look;
    // Requests for a reading that some canvas was too busy for: answered at one of the next boundaries.
    struct LookWaiting { std::string port; std::vector<uint8_t> bytes; uint64_t asked_ns = 0; int32_t tries = 0; };
    std::vector<LookWaiting> looks_waiting;
    uint64_t report_asked_ns = 0;    // the same for the graph report's reading, 0: none is waiting
    int32_t report_tries = 0;
    struct HookPatch {
        NodusHeadlessGraph* canvas;
        std::string port;
        std::vector<uint8_t> bytes;
    };
    std::mutex hook_patch_mutex;
    std::vector<HookPatch> hook_patches;
};

namespace {

void push_event(NodusHeadlessGraph* g, int32_t kind, int32_t module_idx, int32_t edge_idx, int32_t code = 0) {
    NodusHeadlessEvent ev{};
    ev.kind = kind;
    ev.module_idx = module_idx;
    ev.edge_idx = edge_idx;
    ev.tick_id = g->tick_id;
    ev.code = code;
    std::lock_guard<std::mutex> lock(g->events_mu);
    g->events.push_back(ev);
}

// Mirrors the key-resolution the real TickRequest builder uses
// (include/inl/canvas_abi_table_step.inl) so a declared port lands on the
// same table edge the scheduler itself would resolve for that row.
unsigned long long resolve_row_key(NodusHeadlessGraph* g, int32_t module_idx, int32_t row_idx) {
    unsigned long long key = gp_canvas_get_tool_row_id(g->ctx, module_idx, row_idx);
    if (key == 0ull) {
        key = (static_cast<unsigned long long>(static_cast<uint32_t>(module_idx)) << 32) |
              (static_cast<unsigned long long>(static_cast<uint32_t>(row_idx)) << 16);
    }
    return key;
}

// ThreadManager subscribers for ordinary scalar rows use composed contact
// identity, not the table edge's stable row id.  The all-zero contact has a
// reserved nonzero fallback because the FIFO rejects reader key zero.
unsigned long long scalar_reader_key(int32_t module_idx, int32_t contact_idx) {
    unsigned long long key =
        (static_cast<unsigned long long>(static_cast<uint32_t>(module_idx)) << 32) |
        (static_cast<unsigned long long>(static_cast<uint32_t>(contact_idx)) << 16);
    return key == 0ull ? kEmptyComposedReaderKey : key;
}

int32_t declare_port(NodusHeadlessGraph* g, std::unordered_map<std::string, PortBinding>& ports,
                      const char* name, int32_t module_idx, int32_t contact_idx,
                      const NodusHeadlessFifoConfig& config, bool as_reader,
                      int32_t start_at_head) {
    if (!g || !g->ctx || !g->table || !name || !*name || config.token_bytes <= 0 ||
        config.slots <= 0 || config.top_k < 0 || config.top_k > config.slots) return 0;

    PortBinding pb;
    pb.module_idx = module_idx;
    pb.row_idx = contact_idx;
    pb.key = resolve_row_key(g, module_idx, contact_idx);
    pb.config = config;
    pb.start_at_head = start_at_head ? 1 : 0;
    pb.declaration_order = g->next_port_declaration_order++;

    int32_t edge_idx = -1;
    if (!gp_table_edge_index_for_key(g->table, pb.key, &edge_idx) || edge_idx < 0) {
        gp_table_add_edge(g->table, pb.key, pb.key);
        // gp_table_add_edge's own return value does not match the index
        // space gp_table_edge_set_tensor_spec/publish/consume validate
        // against (it can refer to a rope registration, not necessarily a
        // live ctx->edges slot yet) -- re-resolve the authoritative edge_idx
        // the same way the real TickRequest builder does
        // (canvas_abi_table_step.inl), rather than trusting that return
        // value directly.
        if (!gp_table_edge_index_for_key(g->table, pb.key, &edge_idx)) {
            edge_idx = -1;
        }
    }
    if (edge_idx < 0) return 0;
    pb.edge_idx = edge_idx;

    // The edge transport is fixed-shape and typed -- it must be configured
    // before any publish/consume succeeds (EdgeTensorFifo::push returns
    // false on an unconfigured FIFO). Treat the port as an opaque byte blob
    // of exactly `token_bytes` per sample: elem_size=1, a single dim of
    // token_bytes, Opaque layout, Unknown dtype. slots/top_k are small
    // finite defaults so a caller that never drains a port can observe
    // NODUS_EVT_OVERFLOW rather than growing unbounded.
    GP_TableEdgeTensorSpecTyped spec{};
    spec.dims[0] = config.token_bytes;
    spec.dim_count = 1;
    spec.slots = config.slots;
    spec.top_k = config.top_k;
    spec.elem_size = 1;
    spec.type_id = config.type_id;
    spec.layout = config.layout;
    spec.dtype = config.dtype;
    if (!gp_table_edge_set_tensor_spec(g->table, edge_idx, &spec)) return 0;
    if (config.backend_type == GP_MEM_BACKEND_VULKAN) {
        if (!g->vulkan_backend) g->vulkan_backend = gp_mem_backend_create_vulkan(nullptr);
        if (!g->vulkan_backend ||
            !gp_table_edge_set_backend(g->table, edge_idx, g->vulkan_backend)) return 0;
    } else if (config.backend_type != GP_MEM_BACKEND_CPU) {
        return 0;
    }

    if (as_reader) {
        if (!gp_table_edge_subscribe_ex(g->table, edge_idx, kHostKey, pb.start_at_head)) return 0;
    } else {
        // The ThreadManager consumes ordinary Input rows under their canonical
        // (module, contact) identity.  Install that exact reader before the
        // host can publish so a start-at-head subscription in the first tick
        // observes the first token instead of skipping it.
        if (!gp_table_edge_subscribe_ex(g->table, edge_idx,
                                        scalar_reader_key(module_idx, contact_idx),
                                        /*start_at_head=*/1)) return 0;
    }

    ports[name] = pb;
    return 1;
}

NodusHeadlessFifoConfig default_fifo_config(int32_t token_bytes) {
    NodusHeadlessFifoConfig config{};
    config.token_bytes = token_bytes;
    config.slots = 4;
    config.top_k = 1;
    config.type_id = -1;
    config.layout = 2;  // TensorLayout::Opaque
    config.dtype = 0;   // TensorDType::Unknown
    config.backend_type = GP_MEM_BACKEND_CPU;
    return config;
}

int32_t configure_table_edge(NodusHeadlessGraph* g, int32_t edge_idx,
                             const NodusHeadlessFifoConfig& config) {
    if (!g || !g->table || edge_idx < 0 || config.token_bytes <= 0 || config.slots <= 0 ||
        config.top_k < 0 || config.top_k > config.slots) return 0;
    GP_TableEdgeTensorSpecTyped spec{};
    spec.dims[0] = config.token_bytes;
    spec.dim_count = 1;
    spec.slots = config.slots;
    spec.top_k = config.top_k;
    spec.elem_size = 1;
    spec.type_id = config.type_id;
    spec.layout = config.layout;
    spec.dtype = config.dtype;
    if (!gp_table_edge_set_tensor_spec(g->table, edge_idx, &spec)) return 0;
    if (config.backend_type == GP_MEM_BACKEND_CPU) return 1;
    if (config.backend_type != GP_MEM_BACKEND_VULKAN) return 0;
    if (!g->vulkan_backend) g->vulkan_backend = gp_mem_backend_create_vulkan(nullptr);
    return g->vulkan_backend &&
           gp_table_edge_set_backend(g->table, edge_idx, g->vulkan_backend);
}

int32_t read_table_edge_config(GP_TableContext* table, int32_t edge_idx,
                               NodusHeadlessFifoConfig* out_config) {
    if (!table || edge_idx < 0 || !out_config) return 0;
    GP_TableEdgeTensorSpecTyped spec{};
    if (!gp_table_edge_get_tensor_spec(table, edge_idx, &spec) ||
        spec.dim_count != 1 || spec.dims[0] <= 0 || spec.elem_size <= 0) return 0;
    const int64_t bytes = static_cast<int64_t>(spec.dims[0]) * spec.elem_size;
    if (bytes <= 0 || bytes > INT32_MAX) return 0;
    out_config->token_bytes = static_cast<int32_t>(bytes);
    out_config->slots = spec.slots;
    out_config->top_k = spec.top_k;
    out_config->type_id = spec.type_id;
    out_config->layout = spec.layout;
    out_config->dtype = spec.dtype;
    const int backend_type = gp_mem_backend_get_type(
        gp_table_edge_get_storage_backend(table, edge_idx));
    out_config->backend_type = backend_type == GP_MEM_BACKEND_VULKAN
        ? GP_MEM_BACKEND_VULKAN : GP_MEM_BACKEND_CPU;
    return 1;
}

int32_t attach_edge_binding(NodusHeadlessGraph* g, const GP_CanvasEdgeDesc& desc,
                            int32_t canvas_edge_idx) {
    if (!g || !g->table || canvas_edge_idx < 0) return -1;
    gp_table_apply_pending_ops(g->table);
    uint64_t ka = (static_cast<uint64_t>(static_cast<uint32_t>(desc.a_module)) << 32) |
                  (static_cast<uint64_t>(static_cast<uint32_t>(desc.a_contact_idx)) << 16);
    uint64_t kb = (static_cast<uint64_t>(static_cast<uint32_t>(desc.b_module)) << 32) |
                  (static_cast<uint64_t>(static_cast<uint32_t>(desc.b_contact_idx)) << 16);
    int32_t table_edge_idx = -1;
    if (!gp_table_edge_index_for_pair(g->table, ka, kb, &table_edge_idx) || table_edge_idx < 0) {
        return -1;
    }
    if (static_cast<size_t>(canvas_edge_idx) >= g->edges.size()) {
        g->edges.resize(static_cast<size_t>(canvas_edge_idx) + 1);
    }
    g->edges[static_cast<size_t>(canvas_edge_idx)] = EdgeBinding{desc, table_edge_idx, 0};
    return canvas_edge_idx;
}

} // namespace

extern "C" NodusHeadlessGraph* nodus_headless_create(void) {
    // The static registrar in abstract_tensor_graph_ir.cpp is dropped when
    // canvas_tables_static is linked into this image, so register the
    // abstract_tensor.* vocabulary explicitly. register_tool refuses a
    // duplicate id without throwing (it only logs), so the call is
    // idempotent; the flag just avoids re-walking the table per graph.
    static std::once_flag abstract_tensor_vocabulary_once;
    std::call_once(abstract_tensor_vocabulary_once, [] {
        nodus::tensors::register_abstract_tensor_tool_ir(tool_registry_global());
        // The categories of rows registered in memory from settings (a machine's laws and feeds): a canvas saves those
        // rows under their category, and a load makes the blank row of it, which the row's saved state configures.
        nodus::gpu::register_law_categories(tool_registry_global());
        nodus::gpu::register_cpu_law_category(tool_registry_global());
        // Saved canvases can name these rows even when no link has been opened yet.
        nodus::link::register_shared_rows(tool_registry_global());
    });
    // Graphs coexist: each canvas runs on its own scheduler with its own tables, tick state and sim frame count
    // (ThreadManager::TickRequest::canvas, GP_TableContext::owner_canvas), so a graph made while another canvas exists
    // -- a canvas a table row holds (canvas_row) -- is a compartment of its own. gp_canvas_create keeps the first canvas
    // as the process's primary; a later one never loads or autosaves the workspace file.
    auto* g = new NodusHeadlessGraph();
    g->ctx = gp_canvas_create(1, 1);
    if (!g->ctx) {
        delete g;
        return nullptr;
    }
    g->table = gp_canvas_get_container_table(g->ctx);
    // gp_canvas_create is the interactive constructor: it restores the
    // default workspace and enables its autosave policy.  A headless graph is
    // an isolated programmatic document, so use the existing native clear and
    // autosave APIs immediately.  This avoids importing or overwriting the
    // user's live canvas while retaining the same Canvas/ThreadManager.
    if (!gp_canvas_set_autosave(g->ctx, nullptr, 0.0) ||
        !gp_canvas_clear_meta_and_overlays(g->ctx)) {
        gp_canvas_destroy(g->ctx);
        delete g;
        return nullptr;
    }
    g->table = gp_canvas_get_container_table(g->ctx);
    // GP_CanvasContextImpl::thread_mgr_paused defaults to true (canvas_abi_
    // context.inl); gp_canvas_step's real tick submission is entirely gated
    // on it being false (canvas_abi_table_step.inl's `if (c->thread_mgr &&
    // !c->thread_mgr_paused)`). The GUI path clears it once at canvas-head
    // init (frontend_shell.cpp) when the window opens; a headless graph has
    // no such init step, so without this call nodus_headless_step/run_to_
    // quiescence silently never submits a single tick, for any graph,
    // regardless of topology -- this is the ABI's own contract ("drive
    // ThreadManager's real scheduler to quiescence"), not an optional mode.
    if (!gp_canvas_set_thread_manager_paused(g->ctx, 0)) {
        gp_canvas_destroy(g->ctx);
        delete g;
        return nullptr;
    }
    return g;
}

extern "C" int32_t nodus_headless_row_address_type_id(void) {
    return static_cast<int32_t>(ValueTypeRegistry::global().builtin(VT_ROW_ADDRESS));
}

extern "C" int32_t nodus_headless_abstract_tensor_type_id(void) {
    return static_cast<int32_t>(
        ValueTypeRegistry::global().builtin(VT_ABSTRACT_TENSOR));
}

extern "C" int32_t nodus_headless_deploy_python_row(
    const char* descriptor_path, const char* target,
    const char* python_executable, const char* turing_root,
    const char* extraction_contract, const char* product_dir,
    const char* nodus_root, const char* module_library_root,
    GP_PythonRowDeploymentReport* report,
    char* out_tool_id, int32_t out_tool_id_cap,
    char* out_retained_python, int32_t out_retained_python_cap,
    char* out_staged_wrapper, int32_t out_staged_wrapper_cap) {
    return gp_python_row_deploy_and_load(
        descriptor_path, target, python_executable, turing_root,
        extraction_contract, product_dir, nodus_root, module_library_root,
        report, out_tool_id, out_tool_id_cap,
        out_retained_python, out_retained_python_cap,
        out_staged_wrapper, out_staged_wrapper_cap);
}

extern "C" int32_t nodus_headless_ingest_prebuilt_tools(NodusHeadlessGraph* g, const char* path) {
    if (!g || !g->ctx) return 0;
    std::string owner;
    if (!gp_repo_package_ingest_prebuilt_tools(path, owner)) return 0;
    g->prebuilt_packages.push_back(owner);
    return 1;
}

extern "C" int32_t nodus_headless_unload_plugin(const char* tool_id) {
    return gp_plugin_unload(tool_id);
}

extern "C" int32_t nodus_headless_prepare_plugin_sources(const char* const* source_paths, int32_t count, const char* nodus_root) {
    return gp_plugin_prepare_modules(source_paths, count, nodus_root);
}

extern "C" int32_t nodus_headless_build_plugin_source(
    const char* source_path, const char* nodus_root,
    const char* module_library_root,
    char* out_tool_id, int32_t out_tool_id_cap) {
    if (!source_path || !nodus_root || !module_library_root ||
        !out_tool_id || out_tool_id_cap <= 0) return 0;
    std::filesystem::path bin =
        std::filesystem::path(module_library_root) / "bin";
    std::error_code error;
    std::filesystem::create_directories(bin, error);
    if (error) return 0;
    return gp_plugin_build_module_and_load(
        source_path, nodus_root, bin.string().c_str(), nullptr,
        out_tool_id, out_tool_id_cap);
}

extern "C" int32_t nodus_headless_import_buffer_abi(
    const char* descriptor_path, const char* artifact_path,
    const char* module_library_root,
    char* out_wrapper_path, int32_t out_wrapper_path_cap) {
    if (!descriptor_path || !artifact_path || !module_library_root ||
        !out_wrapper_path || out_wrapper_path_cap <= 0) return 0;
    GP_ArtifactImportReport report{};
    char package_path[4096] = {};
    if (!gp_artifact_import_buffer_abi(descriptor_path, artifact_path, module_library_root, &report,
                                       out_wrapper_path, out_wrapper_path_cap,
                                       package_path, static_cast<int32_t>(sizeof(package_path))))
        return 0;
    return report.wrappers_written == 1 ? 1 : 0;
}

extern "C" int32_t nodus_headless_compile_turing_row(
    const char* python_executable, const char* request_json,
    const char* turing_root, const char* product_dir,
    const char* nodus_root, const char* module_library_root,
    GP_TuringProductAdoptionReport* report,
    char* out_tool_id, int32_t out_tool_id_cap,
    char* out_staged_source, int32_t out_staged_source_cap) {
    return gp_turing_row_tool_compile_and_load(
        python_executable, request_json, turing_root, product_dir,
        nodus_root, module_library_root, report, out_tool_id,
        out_tool_id_cap, out_staged_source, out_staged_source_cap);
}

extern "C" uint64_t nodus_headless_tensor_create(
    int32_t dtype, int32_t rank, const uint64_t* shape) {
    return nodus_tensor_create(dtype, rank, shape);
}

extern "C" int64_t nodus_headless_tensor_write(
    uint64_t handle, uint64_t byte_offset, const void* src,
    uint64_t byte_count) {
    return nodus_tensor_write(handle, byte_offset, src, byte_count);
}

extern "C" int64_t nodus_headless_tensor_read(
    uint64_t handle, uint64_t byte_offset, void* dst,
    uint64_t byte_count) {
    return nodus_tensor_read(handle, byte_offset, dst, byte_count);
}

extern "C" int32_t nodus_headless_tensor_describe(
    uint64_t handle, NodusTensorDesc* out_desc) {
    return nodus_tensor_describe(handle, out_desc);
}

extern "C" void nodus_headless_tensor_destroy(uint64_t handle) {
    nodus_tensor_destroy(handle);
}

extern "C" void nodus_headless_destroy(NodusHeadlessGraph* g) {
    if (!g) return;
    nodus_headless_clock_stop(g);
    // Listeners and sockets go before the graph. The negotiators are
    // process-owned and are deliberately NOT released here.
    g->contract_ports.clear();
    if (g->ctx) gp_canvas_destroy(g->ctx);
    if (g->tree_wires) gp_table_destroy(g->tree_wires);
    for (const auto& id : g->registered_tcp_stream_rows)
        tool_registry_global().unregister_tool(id);
    for (const auto& id : g->registered_links)
        nodus::link::unregister_link(tool_registry_global(), id);
    if (g->vulkan_backend) gp_mem_backend_release(g->vulkan_backend);
    for (auto it = g->prebuilt_packages.rbegin(); it != g->prebuilt_packages.rend(); ++it)
        gp_repo_package_unload(*it);
    delete g;
}

extern "C" int32_t nodus_headless_register_tcp_byte_stream(
    NodusHeadlessGraph* g, const char* tool_id, uint16_t port,
    uint64_t maximum_frame_bytes, uint32_t pending_frames) {
    if (!g || !g->ctx || !tool_id || !*tool_id || !port ||
        maximum_frame_bytes == 0 || maximum_frame_bytes > 64ull*1024*1024 ||
        pending_frames == 0 || pending_frames > 1024) return 0;
    nodus::net::TcpByteStreamConfig config;
    config.id=tool_id;config.port=port;
    config.maximum_frame_bytes=static_cast<std::size_t>(maximum_frame_bytes);
    config.pending_frames=pending_frames;
    if (!nodus::net::register_tcp_byte_stream(tool_registry_global(),std::move(config)))
        return 0;
    g->registered_tcp_stream_rows.emplace_back(tool_id);
    return 1;
}

extern "C" int32_t nodus_headless_register_tcp_broadcast(
    NodusHeadlessGraph* g, const char* tool_id, uint16_t port,
    uint64_t maximum_frame_bytes, uint32_t max_readers) {
    if (!g || !g->ctx || !tool_id || !*tool_id || !port ||
        maximum_frame_bytes == 0 || maximum_frame_bytes > 64ull*1024*1024 ||
        max_readers == 0 || max_readers > 64) return 0;
    nodus::net::TcpByteStreamConfig config;
    config.id=tool_id;config.port=port;
    config.maximum_frame_bytes=static_cast<std::size_t>(maximum_frame_bytes);
    config.pending_frames=1;config.broadcast_readers=max_readers;
    if (!nodus::net::register_tcp_byte_stream(tool_registry_global(),std::move(config)))
        return 0;
    g->registered_tcp_stream_rows.emplace_back(tool_id);
    return 1;
}

extern "C" int32_t nodus_headless_register_link_host(
    NodusHeadlessGraph* g, const char* tool_id, const char* prefix, uint16_t port,
    const uint8_t* key32, uint64_t maximum_bulk_bytes) {
    if (!g || !g->ctx || !tool_id || !*tool_id || !prefix || !*prefix || !key32) return 0;
    nodus::link::LinkHostConfig config;
    config.id = tool_id; config.prefix = prefix; config.port = port;
    std::memcpy(config.key.data(), key32, config.key.size());
    if (maximum_bulk_bytes) config.maximum_bulk_bytes = maximum_bulk_bytes;
    uint16_t bound = 0; std::string error;
    if (!nodus::link::register_link_host(tool_registry_global(), std::move(config), &bound, &error)) {
        std::fprintf(stderr, "nodus_headless_register_link_host: %s: %s\n", tool_id, error.c_str());
        return 0;
    }
    g->registered_links.emplace_back(tool_id);
    return bound;
}

extern "C" int32_t nodus_headless_register_link_dialer(
    NodusHeadlessGraph* g, const char* tool_id, const char* host, uint16_t port, const char* prefix,
    const uint8_t* control_ticket128, const uint8_t* bulk_ticket128, int32_t timeout_ms,
    uint64_t maximum_bulk_bytes) {
    if (!g || !g->ctx || !tool_id || !*tool_id || !host || !prefix || !*prefix || !port ||
        !control_ticket128 || !bulk_ticket128) return 0;
    nodus::link::LinkDialConfig config;
    config.id = tool_id; config.target.host = host; config.target.port = port; config.target.prefix = prefix;
    if (timeout_ms > 0) config.target.timeout_ms = timeout_ms;
    std::memcpy(config.control_ticket.data(), control_ticket128, config.control_ticket.size());
    std::memcpy(config.bulk_ticket.data(), bulk_ticket128, config.bulk_ticket.size());
    if (maximum_bulk_bytes) config.maximum_bulk_bytes = maximum_bulk_bytes;
    std::string error;
    if (!nodus::link::register_link_dialer(tool_registry_global(), std::move(config), &error)) {
        std::fprintf(stderr, "nodus_headless_register_link_dialer: %s: %s\n", tool_id, error.c_str());
        return 0;
    }
    g->registered_links.emplace_back(tool_id);
    return 1;
}

extern "C" int32_t nodus_headless_renew_link_dialer(
    NodusHeadlessGraph* g, const char* tool_id, const uint8_t* control_ticket128, const uint8_t* bulk_ticket128) {
    if (!g || !g->ctx || !tool_id || !control_ticket128 || !bulk_ticket128 ||
        std::find(g->registered_links.begin(), g->registered_links.end(), tool_id) == g->registered_links.end()) return 0;
    nodus::link::TicketBytes control{}, bulk{};
    std::memcpy(control.data(), control_ticket128, control.size());
    std::memcpy(bulk.data(), bulk_ticket128, bulk.size());
    try {
        return nodus::link::renew_link_dialer(tool_id, control, bulk) ? 1 : 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "nodus_headless_renew_link_dialer: %s: %s\n", tool_id, error.what());
        return 0;
    }
}

extern "C" int32_t nodus_headless_renew_link_udp_dialer(
    NodusHeadlessGraph* g, const char* tool_id, const uint8_t* link_id16, uint64_t expires_at, const uint8_t* key32) {
    if (!g || !g->ctx || !tool_id || !link_id16 || !key32 ||
        std::find(g->registered_links.begin(), g->registered_links.end(), tool_id) == g->registered_links.end()) return 0;
    nodus::link::LinkId id{};
    nodus::link::Key key{};
    std::memcpy(id.data(), link_id16, id.size());
    std::memcpy(key.data(), key32, key.size());
    try {
        return nodus::link::renew_link_udp_dialer(tool_id, id, expires_at, key) ? 1 : 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "nodus_headless_renew_link_udp_dialer: %s: %s\n", tool_id, error.what());
        return 0;
    }
}

extern "C" int32_t nodus_headless_register_link_wss_dialer(
    NodusHeadlessGraph* g, const char* tool_id, const char* host, uint16_t port, const char* path_base,
    const char* prefix, int32_t secure, const uint8_t* pin32, const uint8_t* control_ticket128,
    const uint8_t* bulk_ticket128, int32_t timeout_ms, uint64_t maximum_bulk_bytes) {
    if (!g || !g->ctx || !tool_id || !*tool_id || !host || !*host || !prefix || !*prefix || !port ||
        !control_ticket128 || !bulk_ticket128) return 0;
    nodus::link::LinkDialConfig config;
    config.id = tool_id; config.wss = true;
    config.wss_target.host = host; config.wss_target.port = port; config.wss_target.prefix = prefix;
    if (path_base && *path_base) config.wss_target.path_base = path_base;
    config.wss_target.secure = secure != 0;
    if (pin32) { config.wss_target.pinned = true; std::memcpy(config.wss_target.pin.data(), pin32, 32); }
    if (timeout_ms > 0) config.wss_target.timeout_ms = timeout_ms;
    std::memcpy(config.control_ticket.data(), control_ticket128, config.control_ticket.size());
    std::memcpy(config.bulk_ticket.data(), bulk_ticket128, config.bulk_ticket.size());
    if (maximum_bulk_bytes) config.maximum_bulk_bytes = maximum_bulk_bytes;
    std::string error;
    if (!nodus::link::register_link_dialer(tool_registry_global(), std::move(config), &error)) {
        std::fprintf(stderr, "nodus_headless_register_link_wss_dialer: %s: %s\n", tool_id, error.c_str());
        return 0;
    }
    g->registered_links.emplace_back(tool_id);
    return 1;
}

extern "C" int32_t nodus_headless_register_link_udp_dialer(
    NodusHeadlessGraph* g, const char* tool_id, const char* broker_host, uint16_t broker_port, const char* prefix,
    int32_t role, const uint8_t* link_id16, uint64_t expires_at, const uint8_t* key32, uint64_t account,
    int32_t timeout_ms, uint64_t maximum_bulk_bytes) {
    if (!g || !g->ctx || !tool_id || !*tool_id || !broker_host || !*broker_host || !broker_port || !prefix || !*prefix ||
        (role != 1 && role != 2) || !link_id16 || !key32) return 0;
    nodus::link::LinkDialConfig config;
    config.id = tool_id; config.udp = true;
    auto& t = config.udp_target;
    t.broker_host = broker_host; t.broker_port = broker_port; t.prefix = prefix;
    t.role = static_cast<nodus::link::Role>(role); t.expires_at = expires_at; t.account = account;
    std::memcpy(t.link_id.data(), link_id16, 16); std::memcpy(t.key.data(), key32, 32);
    if (timeout_ms > 0) t.timeout_ms = timeout_ms;
    if (maximum_bulk_bytes) config.maximum_bulk_bytes = maximum_bulk_bytes;
    std::string error;
    if (!nodus::link::register_link_dialer(tool_registry_global(), std::move(config), &error)) {
        std::fprintf(stderr, "nodus_headless_register_link_udp_dialer: %s: %s\n", tool_id, error.c_str());
        return 0;
    }
    g->registered_links.emplace_back(tool_id);
    return 1;
}

// ---- links declared in the canvas (stage C of docs/NODUS_NATIVE_HOST_PLAN_2026-11-23.md) ---------------------------
namespace {

std::mutex& link_route_map_mutex() { static std::mutex m; return m; }
std::string& link_route_map() { static std::string path; return path; }

bool link_name_ok(const std::string& s, size_t max) {
    if (s.empty() || s.size() > max) return false;
    for (char c : s)
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')) return false;
    return true;
}

int32_t module_by_label(NodusHeadlessGraph* g, const std::string& label) {
    const int32_t n = nodus_headless_get_module_count(g);
    for (int32_t m = 0; m < n; ++m) {
        GP_CanvasModuleDesc d{};
        if (nodus_headless_get_module_desc(g, m, &d) && std::string(d.label, strnlen(d.label, sizeof(d.label))) == label) return m;
    }
    return -1;
}

std::string row_base(const std::string& id) { return id.substr(0, id.rfind("_ver_")); }
int32_t row_of(NodusHeadlessGraph* g, int32_t m, const std::string& id) {
    for (int32_t r = 0, n = nodus_headless_get_module_row_count(g, m); r < n; ++r) {
        GP_CanvasModuleRowInfo info{};
        char name[256] = {};
        if (gp_canvas_get_declared_module_row(g->ctx, m, r, &info, name, sizeof(name)) >= 0 && id == name) return r;
    }
    return -1;
}

// The rows a table has now, when these are among them in this order; else none.
std::vector<GP_CanvasModuleRowDesc> rows_with(NodusHeadlessGraph* g, int32_t m, const std::vector<GP_CanvasModuleRowDesc>& wanted,
                                              std::vector<std::string>& ids) {
    std::vector<GP_CanvasModuleRowDesc> all;
    size_t met = 0;
    const int32_t n = nodus_headless_get_module_row_count(g, m);
    ids.assign(size_t(std::max(0, n)), {});
    for (int32_t r = 0; r < n; ++r) {
        GP_CanvasModuleRowInfo info{};
        char id[256] = {};
        if (gp_canvas_get_declared_module_row(g->ctx, m, r, &info, id, sizeof(id)) < 0) return {};   // also where no tool is bound
        ids[size_t(r)] = id;
        all.push_back({info.kind, info.tool, info.attachment_count, info.tool_origin, ids[size_t(r)].empty() ? nullptr : ids[size_t(r)].c_str()});
        if (met < wanted.size() && wanted[met].kind == info.kind && ids[size_t(r)] == (wanted[met].plugin_id ? wanted[met].plugin_id : "")) ++met;
    }
    return met == wanted.size() ? all : std::vector<GP_CanvasModuleRowDesc>{};
}

// One link table: found by its label or made, given these rows, the tensor-handle stack contract and stack loopback.
// A saved table may hold more rows than these, with cables on them (a shared graph's): it keeps them all, and its rows
// are set again as they are, with the settings each had, so those the load found no tool for bind now.
int32_t link_table(NodusHeadlessGraph* g, const std::string& label, const std::vector<GP_CanvasModuleRowDesc>& rows, int32_t x, int32_t y) {
    int32_t m = module_by_label(g, label);
    if (m < 0) {
        GP_CanvasModuleDesc d{};
        d.x = x; d.y = y; d.w = 220; d.h = 140;
        std::snprintf(d.label, sizeof(d.label), "%s", label.c_str());
        m = nodus_headless_add_module(g, &d);
        if (m < 0) return -1;
    }
    std::vector<std::string> ids;
    const auto kept = rows_with(g, m, rows, ids);
    const auto& use = kept.empty() ? rows : kept;
    std::vector<std::vector<uint8_t>> settings(kept.size());
    for (size_t r = 0; r < kept.size(); ++r) {
        size_t n = 0;
        nodus_headless_get_row_state(g, m, static_cast<int32_t>(r), nullptr, 0, &n);
        settings[r].resize(n);
        if (n && !nodus_headless_get_row_state(g, m, static_cast<int32_t>(r), settings[r].data(), n, &n)) settings[r].clear();
    }
    if (!nodus_headless_set_module_rows(g, m, use.data(), static_cast<int32_t>(use.size())) ||
        !nodus_headless_set_module_stack_contract(g, m, 1) || !nodus_headless_set_module_stack_loopback(g, m, 1)) return -1;
    for (size_t r = 0; r < settings.size(); ++r)
        if (!settings[r].empty()) nodus_headless_set_row_state(g, m, static_cast<int32_t>(r), settings[r].data(), settings[r].size());
    return m;
}

// Loads the link host a LINK_HOST record names: the endpoint and, for a routed link, its route row; no tables (a load
// brings them from the file, an open composes them). The bound port, or 0.
int32_t register_recorded_link_host(NodusHeadlessGraph* g, const NodusHeadlessGraph::LinkHostRecord& r) {
    std::ifstream in(r.key_file, std::ios::binary);
    std::string key((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (key.size() != 32) {
        std::fprintf(stderr, "nodus link %s: the key file %s does not hold 32 bytes\n", r.id.c_str(), r.key_file.c_str());
        return 0;
    }
    std::string map;
    if (r.flags & NODUS_LINK_ROUTE) {
        std::lock_guard<std::mutex> lk(link_route_map_mutex());
        map = link_route_map();
        if (map.empty()) {
            std::fprintf(stderr, "nodus link %s: routed, but this host has no front route map\n", r.id.c_str());
            return 0;
        }
    }
    const int32_t bound = nodus_headless_register_link_host(g, r.id.c_str(), r.name.c_str(), r.port,
                                                            reinterpret_cast<const uint8_t*>(key.data()), 0);
    if (bound <= 0) return 0;
    std::string error;
    if ((r.flags & NODUS_LINK_ROUTE) && !nodus::link::register_link_route(tool_registry_global(), r.id, r.name, map, &error)) {
        std::fprintf(stderr, "nodus link %s: %s\n", r.id.c_str(), error.c_str());
        nodus::link::unregister_link(tool_registry_global(), r.id);
        g->registered_links.erase(std::remove(g->registered_links.begin(), g->registered_links.end(), r.id), g->registered_links.end());
        return 0;
    }
    return bound;
}

int32_t register_recorded_link_dial(NodusHeadlessGraph* g, const NodusHeadlessGraph::LinkDialRecord& r) {
    const bool udp = r.transport == "udp-host" || r.transport == "udp-dialer";
    if (!link_name_ok(r.id, 60) || !link_name_ok(r.name, 60) || !link_name_ok(r.host, 253) || !r.port ||
        (!udp && r.transport != "wss" && r.transport != "ws")) return 0;
    std::ifstream in(r.key_file, std::ios::binary);
    std::string key((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (key.size() != 32) {
        std::fprintf(stderr, "nodus link %s: the key file %s does not hold 32 bytes\n", r.id.c_str(), r.key_file.c_str());
        return 0;
    }
    nodus::link::LinkDialConfig config;
    config.id = r.id; config.keyed = true;
    std::memcpy(config.key.data(), key.data(), key.size());
    if (udp) {
        config.udp = true;
        config.udp_target.broker_host = r.host; config.udp_target.broker_port = r.port; config.udp_target.prefix = r.name;
        config.udp_target.role = r.transport == "udp-host" ? nodus::link::Role::Host : nodus::link::Role::Dialer;
    } else {
        config.wss = true;
        config.wss_target.host = r.host; config.wss_target.port = r.port; config.wss_target.prefix = r.name;
        config.wss_target.secure = r.transport == "wss";
    }
    std::string error;
    if (!nodus::link::register_link_dialer(tool_registry_global(), std::move(config), &error)) {
        std::fprintf(stderr, "nodus link %s: %s\n", r.id.c_str(), error.c_str());
        return 0;
    }
    g->registered_links.push_back(r.id);
    return 1;
}

int32_t register_recorded_link_cable(NodusHeadlessGraph* g, const NodusHeadlessGraph::LinkCableRecord& r) {
    if (!link_name_ok(r.id, 60) || !link_name_ok(r.hub, 60) || !link_name_ok(r.offered, 60) || r.id == r.hub) return 0;
    nodus::link::LinkDialConfig config;
    config.id = r.id; config.hub = r.hub; config.offered = r.offered;
    std::string error;
    if (!nodus::link::register_link_dialer(tool_registry_global(), std::move(config), &error)) {
        std::fprintf(stderr, "nodus link %s: %s\n", r.id.c_str(), error.c_str());
        return 0;
    }
    g->registered_links.push_back(r.id);
    return 1;
}
int32_t offer_recorded_link(const NodusHeadlessGraph::LinkOfferRecord& r) {
    const int kind = r.transport == "ws" ? 0 : r.transport == "wss" ? 1 : r.transport == "udp" ? 2 : -1;
    return kind >= 0 && link_name_ok(r.id, 60) && link_name_ok(r.host, 100) &&
        nodus::link::offer_link(r.id, r.hub, uint8_t(kind), r.host, r.port);
}

} // namespace

extern "C" int32_t nodus_headless_link_hub(NodusHeadlessGraph* g, const char* link_id) {
    if (!g || !g->ctx || g->parent || !link_id || !link_name_ok(link_id, 60)) return 0;
    const std::string id = link_id, row = id + ".hub";
    const int32_t receive = module_by_label(g, "link " + id + " control receive"), send = module_by_label(g, "link " + id + " control send");
    if (receive < 0 || send < 0) return 0;
    if (row_of(g, send, row) >= 0) return 1;
    const int32_t from = row_of(g, receive, id + ".control.receive"), before = row_of(g, send, id + ".control.send");
    const int32_t sorter = from < 0 || before < 0 ? -1 : nodus_headless_insert_row(g, receive, from + 1, "nodus.link.hub.sort", nullptr, 0);
    const int32_t at = sorter < 0 ? -1 : nodus_headless_insert_row(g, send, before, row.c_str(), nullptr, 0);
    if (at >= 0) {
        NodusHeadlessFifoConfig fifo{};
        fifo.token_bytes = 8; fifo.slots = 64; fifo.type_id = nodus_headless_abstract_tensor_type_id();
        fifo.layout = 2; fifo.dtype = 16;
        GP_CanvasEdgeDesc cable{};
        cable.a_module = receive; cable.a_contact_idx = GP_CANVAS_ROW_PORT_CONTACT_BASE + sorter * GP_CANVAS_ROW_PORT_STRIDE;
        cable.b_module = send; cable.b_contact_idx = GP_CANVAS_ROW_PORT_CONTACT_BASE + at * GP_CANVAS_ROW_PORT_STRIDE;
        const int32_t edge = nodus_headless_add_edge(g, &cable, 0);
        if (edge >= 0 && nodus_headless_configure_edge_fifo(g, edge, &fifo) && gp_canvas_set_module_batch(g->ctx, send, 16) &&
            gp_canvas_set_module_batch(g->ctx, receive, 16)) return 1;
        nodus_headless_remove_row(g, send, at, nullptr, 0);   // nothing half made: its cable goes with it
    }
    if (sorter >= 0) nodus_headless_remove_row(g, receive, sorter, nullptr, 0);
    return 0;
}

extern "C" int32_t nodus_headless_hub_offer(NodusHeadlessGraph* g, const char* hub, const char* link_id, const char* transport,
                                            const char* host, uint16_t port) {
    if (!g || !g->ctx || !hub || !link_id || !transport || !host || !port) return 0;
    NodusHeadlessGraph::LinkOfferRecord r{hub, link_id, transport, host, port};
    if (!nodus_headless_link_hub(g, hub) || !offer_recorded_link(r)) return 0;
    std::erase_if(g->link_offers, [&](const auto& o) { return o.id == r.id; });
    g->link_offers.push_back(std::move(r));
    return 1;
}

extern "C" int32_t nodus_headless_hub_cable(NodusHeadlessGraph* g, const char* hub, const char* link_id, const char* offered) {
    if (!g || !g->ctx || !hub || !link_id || !offered) return 0;
    for (const auto& r : g->link_cables) if (r.id == link_id) return r.hub == hub && r.offered == offered;
    const NodusHeadlessGraph::LinkCableRecord r{hub, link_id, offered};
    if (!nodus_headless_link_hub(g, hub) || !register_recorded_link_cable(g, r)) return 0;
    if (!nodus_headless_compose_link_tables(g, link_id, 0)) {
        nodus::link::unregister_link(tool_registry_global(), r.id);
        std::erase(g->registered_links, r.id);
        return 0;
    }
    g->link_cables.push_back(r);
    return 1;
}

extern "C" int32_t nodus_headless_close_link(NodusHeadlessGraph* g, const char* link_id) {
    if (!g || !g->ctx || !link_id || !link_name_ok(link_id, 60)) return 0;
    const std::string id = link_id;
    if (std::find(g->registered_links.begin(), g->registered_links.end(), id) == g->registered_links.end()) return 0;
    const std::string labelled = "link " + id + " ";
    for (int32_t m = 0, n = nodus_headless_get_module_count(g); m < n; ++m) {
        GP_CanvasModuleDesc d{};
        if (gp_canvas_get_module_desc(g->ctx, m, &d) && std::string(d.label).rfind(labelled, 0) == 0) nodus_headless_set_module_paused(g, m, 1);
    }
    nodus::link::close_link(tool_registry_global(), id);
    std::erase(g->registered_links, id);
    NodusHeadlessGraph* top = g;
    while (top->parent) top = top->parent;
    for (NodusHeadlessGraph* at : {g, top}) {      // a root's offer is kept by the tree's top
        std::erase_if(at->link_hosts, [&](const auto& r) { return r.id == id; });
        std::erase_if(at->link_dials, [&](const auto& r) { return r.id == id; });
        std::erase_if(at->link_cables, [&](const auto& r) { return r.id == id; });
        std::erase_if(at->link_offers, [&](const auto& r) { return r.id == id; });
        std::erase_if(at->link_offers_waiting, [&](const auto& r) { return r.id == id; });
    }
    std::fprintf(stderr, "[link] %s closed; its tables are stopped\n", id.c_str());
    return 1;
}

extern "C" int32_t nodus_headless_hub_peer(const char* link_id, uint64_t* out9) {
    nodus::link::LinkPeerState s;
    if (!link_id || !out9 || !nodus::link::link_peer_state(link_id, &s)) return 0;
    out9[0] = uint64_t(s.state);
    std::copy(s.counts.begin(), s.counts.end(), out9 + 1);
    return 1;
}

extern "C" int32_t nodus_headless_open_link_dial(NodusHeadlessGraph* g, const char* tool_id, const char* transport,
                                                 const char* host, uint16_t port, const char* name, const char* key_file) {
    if (!g || !g->ctx || !tool_id || !transport || !host || !name || !key_file || !*key_file || std::strpbrk(key_file, "\r\n")) return 0;
    for (const auto& r : g->link_dials)
        if (r.id == tool_id) { std::fprintf(stderr, "nodus_headless_open_link_dial: %s is already open\n", tool_id); return 0; }
    NodusHeadlessGraph::LinkDialRecord record{tool_id, transport, host, name, port, key_file};
    if (!register_recorded_link_dial(g, record)) return 0;
    if (!nodus_headless_compose_link_tables(g, tool_id, 0)) {
        nodus::link::unregister_link(tool_registry_global(), tool_id);
        g->registered_links.erase(std::remove(g->registered_links.begin(), g->registered_links.end(), record.id), g->registered_links.end());
        return 0;
    }
    g->link_dials.push_back(std::move(record));
    return 1;
}

extern "C" int32_t nodus_headless_set_link_route_map(const char* path) {
    std::lock_guard<std::mutex> lk(link_route_map_mutex());
    link_route_map() = path ? path : "";
    return 1;
}

extern "C" int32_t nodus_headless_compose_link_tables(NodusHeadlessGraph* g, const char* tool_id, int32_t flags) {
    if (!g || !g->ctx || !tool_id || !link_name_ok(tool_id, 60) || flags < 0 || flags > 3) return 0;
    const std::string id = tool_id;
    const std::string bulk_send = id + ".bulk.send", bulk_receive = id + ".bulk.receive";
    const std::string control_send = id + ".control.send", control_receive = id + ".control.receive";
    const std::string metrics = id + ".metrics", route = id + ".route";
    constexpr int32_t kInput = 0, kTool = 1, kOutput = 2, kPlugin = 1;
    const int32_t y = 40 + 180 * (std::max<int32_t>(0, nodus_headless_get_module_count(g)) / 6);   // a new link's tables: a row below
    NodusHeadlessFifoConfig port{};
    port.token_bytes = 8; port.slots = 4; port.top_k = 0; port.type_id = nodus_headless_abstract_tensor_type_id();
    port.layout = 2; port.dtype = 16; port.backend_type = 0;
    struct Table { std::string label; std::vector<GP_CanvasModuleRowDesc> rows; const char* in_port; const char* out_port; };
    const std::string in_bulk = id + ".send", out_bulk = id + ".received", in_control = id + ".control", out_control = id + ".control.received";
    // A send row copies what it sends and never keeps or destroys it (a Borrower): the returns row of its table hands
    // each sent tensor to that table's trash, a mint with no size, which frees it (owner, 2026-11-23: "send the copied
    // into transit data to a mint to be disposed of").
    std::vector<Table> tables = {
        {"link " + id + " bulk send", {{kInput, 0, 1, 0, nullptr}, {kTool, 0, 0, kPlugin, bulk_send.c_str()},
                                       {kTool, 0, 0, kPlugin, "nodus.link.returns"}}, in_bulk.c_str(), nullptr},
        {"link " + id + " bulk receive", {{kTool, 0, 0, kPlugin, bulk_receive.c_str()}, {kOutput, 0, 1, 0, nullptr}}, nullptr, out_bulk.c_str()},
        {"link " + id + " control send", {{kInput, 0, 1, 0, nullptr}, {kTool, 0, 0, kPlugin, control_send.c_str()},
                                          {kTool, 0, 0, kPlugin, "nodus.link.returns"}}, in_control.c_str(), nullptr},
        {"link " + id + " control receive", {{kTool, 0, 0, kPlugin, control_receive.c_str()}, {kOutput, 0, 1, 0, nullptr}}, nullptr, out_control.c_str()},
        {"link " + id + " bulk trash", {{kTool, 0, 0, kPlugin, "nodus.link.trash"}}, nullptr, nullptr},
        {"link " + id + " control trash", {{kTool, 0, 0, kPlugin, "nodus.link.trash"}}, nullptr, nullptr},
    };
    if (flags & NODUS_LINK_METRICS) tables.push_back({"link " + id + " metrics", {{kTool, 0, 0, kPlugin, metrics.c_str()}}, nullptr, nullptr});
    if (flags & NODUS_LINK_ROUTE) tables.push_back({"link " + id + " route", {{kTool, 0, 0, kPlugin, route.c_str()}}, nullptr, nullptr});
    // A canvas inside another has no host to put tensors on these tables or take them off: its link's tables are reached
    // by cables only. Declared there, their ports would become ports of the canvas row that holds it, 4 for each link of a
    // canvas row's 63, with nothing cabled to them.
    const bool host_ports = !g->parent;
    std::vector<int32_t> modules;
    for (size_t k = 0; k < tables.size(); ++k) {
        const Table& t = tables[k];
        const int32_t m = link_table(g, t.label, t.rows, 40 + 240 * static_cast<int32_t>(k), y);
        if (m < 0) {
            std::fprintf(stderr, "nodus_headless_compose_link_tables: %s: table \"%s\" refused\n", tool_id, t.label.c_str());
            return 0;
        }
        modules.push_back(m);
        if (host_ports && t.in_port && !g->input_ports.count(t.in_port) && !nodus_headless_declare_input_port_ex(g, t.in_port, m, 0, &port)) return 0;
        if (host_ports && t.out_port && !g->output_ports.count(t.out_port) && !nodus_headless_declare_output_port_ex(g, t.out_port, m, 0, &port, 1)) return 0;
    }
    // Each send table's returns row (its port "returns") to its trash's port "returned" (row 0, port 0): a
    // lossless edge of tensor handles, made once (a load brings it back with its EDGE_FIFO record).
    for (const auto& [send, trash] : {std::pair<size_t, size_t>{0, 4}, std::pair<size_t, size_t>{2, 5}}) {
        GP_CanvasEdgeDesc e{};
        e.a_module = modules[send]; e.a_contact_idx = GP_CANVAS_ROW_PORT_CONTACT_BASE + row_of(g, modules[send], "nodus.link.returns") * GP_CANVAS_ROW_PORT_STRIDE;
        e.b_module = modules[trash]; e.b_contact_idx = GP_CANVAS_ROW_PORT_CONTACT_BASE;
        bool present = false;
        for (int32_t k = 0, n = nodus_headless_get_edge_count(g); k < n && !present; ++k) {
            GP_CanvasEdgeDesc d{};
            int32_t type_id = 0;
            present = nodus_headless_get_edge(g, k, &d, &type_id) && d.a_module == e.a_module && d.a_contact_idx == e.a_contact_idx &&
                      d.b_module == e.b_module && d.b_contact_idx == e.b_contact_idx;
        }
        if (present) continue;
        const int32_t edge = nodus_headless_add_edge(g, &e, 0);
        if (edge < 0 || !nodus_headless_configure_edge_fifo(g, edge, &port)) {
            std::fprintf(stderr, "nodus_headless_compose_link_tables: %s: the returns edge to %s refused\n", tool_id, tables[trash].label.c_str());
            return 0;
        }
    }
    return 1;
}

namespace {

// `row` (nodus.graph.share or .view) above a link's bulk send row, fed by `sorted` of the sorter in its receive table
// and cabled both ways to a hook port of the canvas. `state` is the row's saved state.
int32_t graph_peer_row(NodusHeadlessGraph* g, const char* link_id, const char* row, int32_t sorted, const std::vector<uint8_t>& state) {
    if (!g || !g->ctx || g->parent || !link_id || !link_name_ok(link_id, 60)) return 0;
    const std::string id = link_id;
    if (!sorted && std::any_of(g->link_hosts.begin(), g->link_hosts.end(), [&](const auto& host) {
        return host.id == id && nodus::link::leased_link_name(id);
    })) return 0;
    const int32_t send = module_by_label(g, "link " + id + " bulk send"), receive = module_by_label(g, "link " + id + " bulk receive");
    if (send < 0 || receive < 0) return 0;
    if (const int32_t there = row_of(g, send, row); there >= 0)
        return state.empty() || nodus_headless_set_row_state(g, send, there, state.data(), state.size()) ? 1 : 0;
    int32_t sorter = row_of(g, receive, "nodus.graph.sort");
    if (sorter < 0) {
        const int32_t from = row_of(g, receive, id + ".bulk.receive");
        sorter = from < 0 ? -1 : nodus_headless_insert_row(g, receive, from + 1, "nodus.graph.sort", nullptr, 0);
        if (sorter < 0) return 0;
    }
    const int32_t before = row_of(g, send, id + ".bulk.send");
    const int32_t at = before < 0 ? -1 : nodus_headless_insert_row(g, send, before, row, nullptr, 0);
    if (at < 0) return 0;
    const std::string hook = id + "." + (sorted ? "view" : "share");
    const int32_t port = nodus_headless_declare_canvas_port(g, hook.c_str(), GP_CANVAS_PORT_HOOK, 0);
    const int32_t root = nodus_headless_canvas_root_module(g);   // there once a port is
    const auto contact = [](int32_t r, int32_t pin) { return GP_CANVAS_ROW_PORT_CONTACT_BASE + r * GP_CANVAS_ROW_PORT_STRIDE + pin; };
    NodusHeadlessFifoConfig fifo{};
    fifo.token_bytes = 8; fifo.slots = 4; fifo.type_id = nodus_headless_abstract_tensor_type_id();
    fifo.layout = 2; fifo.dtype = 16;
    const GP_CanvasEdgeDesc cables[] = {{receive, contact(sorter, sorted), send, contact(at, 0)},
                                        {send, contact(at, 1), root, port}, {root, port, send, contact(at, 2)}};
    bool laid = port >= 0 && (state.empty() || nodus_headless_set_row_state(g, send, at, state.data(), state.size()));
    for (const auto& cable : cables) {
        const int32_t edge = laid ? nodus_headless_add_edge(g, &cable, 0) : -1;
        laid = edge >= 0 && nodus_headless_configure_edge_fifo(g, edge, &fifo);
    }
    if (laid) return 1;
    nodus_headless_remove_row(g, send, at, nullptr, 0);   // nothing half made: its cables go with it
    return 0;
}

} // namespace

extern "C" int32_t nodus_headless_set_link_buffer(const char* link_id, uint64_t out_bytes, uint64_t in_bytes) {
    constexpr uint64_t least = uint64_t(1) << 16, most = uint64_t(16) << 30;
    if (!link_id || out_bytes < least || in_bytes < least || out_bytes > most || in_bytes > most) return 0;
    return nodus::link::set_link_buffer(link_id, out_bytes, in_bytes) ? 1 : 0;
}

extern "C" int32_t nodus_headless_link_buffer(const char* link_id, uint64_t* out6) {
    nodus::link::EndpointReport r;
    if (!link_id || !out6 || !nodus::link::link_endpoint_report(link_id, &r)) return 0;
    const uint64_t v[6] = {r.buffer_out, r.buffer_in, r.held_out, r.held_in, r.pauses_sent, r.pauses_received};
    std::copy(v, v + 6, out6);
    return 1;
}

extern "C" int32_t nodus_headless_set_link_options(const char* link_id, int32_t pack, int32_t repair, int32_t seal) {
    return link_id && nodus::link::set_link_options(link_id, {pack, repair, seal}) ? 1 : 0;
}

extern "C" int32_t nodus_headless_link_options(const char* link_id, int32_t* out3) {
    nodus::link::LinkOptions o;
    if (!link_id || !out3 || !nodus::link::link_options(link_id, &o)) return 0;
    out3[0] = o.pack; out3[1] = o.repair; out3[2] = o.seal;
    return 1;
}

extern "C" int32_t nodus_headless_link_traffic(const char* link_id, uint64_t* out10) {
    nodus::link::EndpointReport r;
    if (!link_id || !out10 || !nodus::link::link_endpoint_report(link_id, &r)) return 0;
    const uint64_t v[10] = {r.raw_out, r.wire_out, r.pack_us, r.raw_in, r.wire_in, r.unpack_us, r.traffic[0], r.traffic[1], r.traffic[2], r.traffic[3]};
    std::copy(v, v + 10, out10);
    return 1;
}

// A canvas whose Free tables are running is changed only while its workers stand. A Free table's worker runs all the
// time, reading the canvas's tables and cables; a table or a cable laid beside it meanwhile moved those under it, and
// the process died (found 2026-12-24, when the kit packer became the first Free table of a top canvas; owner: a table
// beside running ones "should probably not die because of that but just be ineffective"). So the calls that change a
// canvas's structure stop its workers themselves, and those of the canvases above it, which may be running it, for the
// length of the change. With no Free table running this costs one look; under a suspension already taken it does nothing.
// From inside a table's own run the workers cannot be stopped (gp_canvas_suspend_workers refuses), as before.
namespace {
struct WorkersStand {
    std::vector<GP_CanvasContext*> stopped;
    explicit WorkersStand(NodusHeadlessGraph* g) {
        std::vector<NodusHeadlessGraph*> up;
        for (; g; g = g->parent) up.push_back(g);
        for (auto it = up.rbegin(); it != up.rend(); ++it)
            if ((*it)->ctx && gp_canvas_free_workers_running((*it)->ctx) && gp_canvas_suspend_workers((*it)->ctx)) stopped.push_back((*it)->ctx);
    }
    ~WorkersStand() { for (auto it = stopped.rbegin(); it != stopped.rend(); ++it) gp_canvas_resume_workers(*it); }
    WorkersStand(const WorkersStand&) = delete;
    WorkersStand& operator=(const WorkersStand&) = delete;
};
} // namespace

extern "C" int32_t nodus_headless_cross_cable(NodusHeadlessGraph* g, const char* link_id, int32_t module, int32_t contact,
                                              int32_t outward, int32_t slots) {
    if (!g || !g->ctx || g->parent || !link_id || !link_name_ok(link_id, 60) || slots < 1 || slots > 65536) return 0;
    const WorkersStand still(g);
    const int32_t end = module_by_label(g, std::string("link ") + link_id + (outward ? " bulk send" : " bulk receive"));
    if (end < 0 || module == end) return 0;
    // The link's own Input or Output row is its contact 0: the cable is an ordinary one, and the link its far half.
    GP_CanvasEdgeDesc cable{};
    cable.a_module = outward ? module : end; cable.a_contact_idx = outward ? contact : 0;
    cable.b_module = outward ? end : module; cable.b_contact_idx = outward ? 0 : contact;
    for (int32_t k = 0, n = nodus_headless_get_edge_count(g); k < n; ++k) {
        GP_CanvasEdgeDesc d{};
        int32_t type_id = 0;
        if (nodus_headless_get_edge(g, k, &d, &type_id) && d.a_module == cable.a_module && d.a_contact_idx == cable.a_contact_idx &&
            d.b_module == cable.b_module && d.b_contact_idx == cable.b_contact_idx) return 1;   // a load brought it back
    }
    NodusHeadlessFifoConfig fifo{};
    fifo.token_bytes = 8; fifo.slots = slots; fifo.type_id = nodus_headless_abstract_tensor_type_id();
    fifo.layout = 2; fifo.dtype = 16;
    const int32_t edge = nodus_headless_add_edge(g, &cable, 0);
    // The link's table takes all that waits in one run, not one tensor a tick (row_batch.h; the owner's setting after this).
    if (edge >= 0 && nodus_headless_configure_edge_fifo(g, edge, &fifo) && gp_canvas_set_module_batch(g->ctx, end, slots)) return 1;
    if (edge >= 0) nodus_headless_remove_edge(g, edge);
    return 0;
}

// A link's answers go to one asker: two would each be handed the other's. The table that already takes what comes in on
// that link, other than `mine`, by its label; "" when none does.
static std::string link_taker(NodusHeadlessGraph* g, const std::string& link, int32_t mine) {
    const int32_t end = module_by_label(g, "link " + link + " bulk receive");
    for (int32_t k = 0, n = end < 0 ? 0 : nodus_headless_get_edge_count(g); k < n; ++k) {
        GP_CanvasEdgeDesc d{};
        int32_t type_id = 0;
        if (!nodus_headless_get_edge(g, k, &d, &type_id) || d.a_module != end || d.b_module == mine) continue;
        GP_CanvasModuleDesc m{};
        return nodus_headless_get_module_desc(g, d.b_module, &m) ? std::string(m.label, strnlen(m.label, sizeof(m.label))) : std::string("another table");
    }
    return {};
}
// Takes a table's cables to and from every link away, so the link is free for another asker.
static void unplug_from_links(NodusHeadlessGraph* g, int32_t table) {
    for (int32_t k = nodus_headless_get_edge_count(g); k-- > 0;) {
        GP_CanvasEdgeDesc d{};
        int32_t type_id = 0;
        if (!nodus_headless_get_edge(g, k, &d, &type_id) || (d.a_module != table && d.b_module != table)) continue;
        GP_CanvasModuleDesc m{};
        if (!nodus_headless_get_module_desc(g, d.a_module == table ? d.b_module : d.a_module, &m)) continue;
        const std::string label(m.label, strnlen(m.label, sizeof(m.label)));
        if (label.rfind("link ", 0) == 0 && (label.ends_with(" bulk send") || label.ends_with(" bulk receive"))) nodus_headless_remove_edge(g, k);
    }
}

// A worker's table on that link, laid once: its orders come from the link and its results go to it.
namespace { bool cable_worker_hook(NodusHeadlessGraph* g, const std::string& link, int32_t table, int32_t row); }
static int32_t lay_link_worker(NodusHeadlessGraph* g, const char* link_id, const char* what, const char* tool, const uint8_t* settings, size_t bytes) {
    if (!g || !g->ctx || g->parent || !link_id || !link_name_ok(link_id, 60) || !settings || !bytes) return 0;
    const std::string label = std::string("link ") + link_id + what;
    int32_t table = module_by_label(g, label);
    if (const bool laid = table >= 0; !laid) {
        GP_CanvasModuleDesc d{};
        d.x = 40; d.y = 220 + 180 * (nodus_headless_get_module_count(g) / 6); d.w = 220; d.h = 140;
        std::snprintf(d.label, sizeof(d.label), "%s", label.c_str());
        table = nodus_headless_add_module(g, &d);
        const GP_CanvasModuleRowDesc worker{1, 0, 0, 1, tool};
        if (table < 0 || !nodus_headless_set_module_rows(g, table, &worker, 1)) return 0;
    }
    const int32_t row = row_of(g, table, tool);
    const int32_t at = GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE;
    return row >= 0 && nodus_headless_set_row_state(g, table, row, settings, bytes) &&
           nodus_headless_cross_cable(g, link_id, table, at, 0, 64) && nodus_headless_cross_cable(g, link_id, table, at + 1, 1, 64) &&
           // A row worker lays kits too, which only its canvas can do: it asks through a hook port (kit_records.h).
           (std::string(tool) != "nodus.row.worker" || cable_worker_hook(g, link_id, table, row)) ? 1 : 0;
}

extern "C" int32_t nodus_headless_offer_worker(NodusHeadlessGraph* g, const char* link_id, const uint8_t* settings, size_t bytes) {
    return lay_link_worker(g, link_id, " worker", "nodus.law.worker", settings, bytes);
}

extern "C" int32_t nodus_headless_offer_rows(NodusHeadlessGraph* g, const char* link_id, const char* folder, const char* builder, int32_t threads) {
    std::error_code e;
    if (!folder || !*folder || !builder || threads < 0 || threads > 256 || !std::filesystem::is_regular_file(builder, e)) return 0;
    nodus::work::RowWorkerSettings s;
    s.folder = std::filesystem::absolute(folder).generic_string(); s.builder = std::filesystem::absolute(builder).generic_string(); s.threads = uint32_t(threads);
    if ((s.folder + s.builder).find_first_of("\"\r\n") != std::string::npos || (!std::filesystem::create_directories(s.folder, e) && e)) return 0;
    MemoryOutputArchive bytes;
    return s.serialize(bytes) ? lay_link_worker(g, link_id, " row worker", "nodus.row.worker", bytes.bytes.data(), bytes.bytes.size()) : 0;
}

// An unused place of the wire table at the top of the tree, for holding a queue that belongs to a cable elsewhere; -1: none.
// The table lasts as long as the tree does. Give it back with return_spare_slot.
static int32_t spare_slot(NodusHeadlessGraph* top) {
    if (!top->tree_wires) top->tree_wires = gp_table_create(nullptr);
    if (!top->tree_wires) return -1;
    if (!top->tree_wire_spares.empty()) { const int32_t slot = top->tree_wire_spares.back(); top->tree_wire_spares.pop_back(); return slot; }
    const int32_t slot = gp_table_get_edge_count(top->tree_wires);
    const uint64_t key = (1ull << 63) | (uint64_t(slot) << 1);
    return gp_table_add_edge(top->tree_wires, key, key | 1) && gp_table_get_edge_count(top->tree_wires) == slot + 1 ? slot : -1;
}
static void return_spare_slot(NodusHeadlessGraph* top, int32_t slot) {
    if (slot >= 0 && gp_table_edge_unshare(top->tree_wires, slot)) top->tree_wire_spares.push_back(slot);
}
// Cables from (module, contact) are plugged into (to, to_contact) instead, contract and all, with the queue itself: what waits
// in it is still there. What a port does when nothing waits is that port's own setting, and stays it.
static bool move_cables(NodusHeadlessGraph* g, int32_t module, int32_t contact, int32_t to, int32_t to_contact, bool outward,
                        bool reuse_empty = false) {
    struct Laid { GP_CanvasEdgeDesc desc; int32_t index; bool fresh; };
    std::vector<Laid> laid;
    const auto refuse = [&](const char* why) {
        for (auto it = laid.rbegin(); it != laid.rend(); ++it) {
            if (!it->fresh) continue;
            const int32_t edge = gp_canvas_find_edge(g->ctx, &it->desc);
            if (edge >= 0) nodus_headless_remove_edge(g, edge);
        }
        std::fprintf(stderr, "[cable move] %d:%d to %d:%d: %s\n", module, contact, to, to_contact, why);
        return false;
    };
    int32_t empty = 0;
    if (!outward) nodus_headless_get_port_empty(g, to, to_contact, &empty, nullptr);
    for (int32_t e = 0, count = nodus_headless_get_edge_count(g); e < count; ++e) {
        GP_CanvasEdgeDesc desc{};
        int32_t type = 0;
        if (!nodus_headless_get_edge(g, e, &desc, &type)) continue;
        auto& end = outward ? desc.a_module : desc.b_module;
        auto& at = outward ? desc.a_contact_idx : desc.b_contact_idx;
        if (end != module || at != contact) continue;
        NodusCableContract contract{};
        if (!nodus_headless_get_edge_contract(g, e, &contract)) return refuse("could not read the source contract");
        if (!outward) contract.empty = empty;
        end = to; at = to_contact;
        int32_t added = gp_canvas_find_edge(g->ctx, &desc);
        const bool fresh = added < 0;
        if (!fresh) {
            GP_CanvasEdgeDesc duplicate{};
            int32_t duplicate_type = 0;
            if (!reuse_empty || !nodus_headless_get_edge(g, added, &duplicate, &duplicate_type) || duplicate_type != type ||
                gp_table_edge_waiting(g->table, g->edges[size_t(added)].table_edge_idx) != 0)
                return refuse("the destination already has a cable that cannot be reused");
        } else added = nodus_headless_add_edge(g, &desc, type);
        if (gp_canvas_find_edge(g->ctx, &desc) >= 0) laid.push_back({desc, e, fresh});
        if (added < 0 || !nodus_headless_set_edge_contract(g, added, &contract)) return refuse("could not lay the destination cable");
    }
    // Keep the originals in place until the destination cables have all been validated and share the original queues.
    for (const auto& l : laid) {
        const int32_t added = gp_canvas_find_edge(g->ctx, &l.desc);
        const int32_t from = g->edges[size_t(l.index)].table_edge_idx;
        if (added < 0 || !gp_table_edge_share(g->table, g->edges[size_t(added)].table_edge_idx, g->table, from))
            return refuse("could not give the destination its queue");
    }
    bool good = !laid.empty();
    for (auto it = laid.rbegin(); it != laid.rend(); ++it) {
        if (!nodus_headless_remove_edge(g, it->index)) good = false;
        const int32_t added = gp_canvas_find_edge(g->ctx, &it->desc);
        if (added < 0) { good = false; continue; }
        const int32_t now = g->edges[size_t(added)].table_edge_idx;
        const auto reader = scalar_reader_key(it->desc.b_module, it->desc.b_contact_idx);
        if (outward) gp_table_edge_release_writer(g->table, now);
        else if (!gp_table_edge_pass_reader(g->table, now, scalar_reader_key(module, contact), g->table, now, reader))
            good = gp_table_edge_subscribe_ex(g->table, now, reader, 1) && good;
    }
    return good;
}

extern "C" int32_t nodus_headless_shift_table(NodusHeadlessGraph* g, int32_t module, const char* link_id, const char* repo,
                                              char* error, int32_t error_capacity) {
    const auto fail = [&](const std::string& why) {
        if (error && error_capacity > 0) std::snprintf(error, static_cast<size_t>(error_capacity), "%s", why.c_str());
        return -1;
    };
    if (!g || !g->ctx || g->parent) return fail("only a table of the top canvas");
    if (!link_id || !link_name_ok(link_id, 60) || module_by_label(g, std::string("link ") + link_id + " bulk send") < 0) return fail("no such link");
    nodus::work::WorkShiftSettings s;
    s.repo = repo ? repo : "";
    int32_t in = -1, out = -1;
    const int32_t rows = nodus_headless_get_module_row_count(g, module);
    for (int32_t r = 0; r < rows; ++r) {
        GP_CanvasModuleRowInfo info{};
        char name[512] = {};
        if (gp_canvas_get_declared_module_row(g->ctx, module, r, &info, name, sizeof(name)) < 0) return fail("row " + std::to_string(r) + " cannot be read");
        if (info.kind == 0 && info.attachment_count <= 1 && r == 0) { in = info.contact_idx; continue; }
        if (info.kind == 2 && info.attachment_count <= 1 && r == rows - 1) { out = info.contact_idx; continue; }
        if (info.kind != 1 || !name[0]) return fail("the table is not one Input, plugin rows, one Output");
        const auto* entry = tool_registry_global().find(tool_registry_global().resolve(name));
        if (!entry || entry->library_path.empty()) return fail(std::string(name) + " has no library of its own");
        nodus::work::ShiftRow row{row_base(entry->id), entry->library_path, nodus::plugin_versions::version_of(entry->library_path), {}};
        size_t n = 0;
        nodus_headless_get_row_state(g, module, r, nullptr, 0, &n);
        row.settings.resize(n);
        if (n && !nodus_headless_get_row_state(g, module, r, row.settings.data(), n, &n)) return fail(std::string(name) + " does not give its settings");
        std::string why;
        if (!nodus::work::CarriedRow::open(row.library, row.settings, why)) return fail(std::string(name) + ": " + why);
        s.rows.push_back(std::move(row));
    }
    if (in < 0 || out < 0 || s.rows.empty()) return fail("the table is not one Input, plugin rows, one Output");
    MemoryOutputArchive bytes;
    if (!s.serialize(bytes)) return fail("its settings could not be written");
    GP_CanvasModuleDesc d{};
    d.x = 40; d.y = 220 + 180 * (nodus_headless_get_module_count(g) / 6); d.w = 260; d.h = 160;
    std::snprintf(d.label, sizeof(d.label), "shift %d to %s", module, link_id);
    if (const int32_t was = module_by_label(g, d.label); was >= 0) {
        if (link_taker(g, link_id, -1) == d.label) return fail("that table is handed over already");
        return fail("that table was handed over before; its old shift table is still here");
    }
    if (const std::string taker = link_taker(g, link_id, -1); !taker.empty()) return fail(std::string("link ") + link_id + " already answers to \"" + taker + "\"");
    const int32_t table = nodus_headless_add_module(g, &d);
    const GP_CanvasModuleRowDesc shift{1, 0, 0, 1, "nodus.work.shift"};
    if (table < 0 || !nodus_headless_set_module_rows(g, table, &shift, 1) ||
        !nodus_headless_set_row_state(g, table, 0, bytes.bytes.data(), bytes.bytes.size())) return fail("the new table could not be laid");
    const int32_t at = GP_CANVAS_ROW_PORT_CONTACT_BASE;
    if (!nodus_headless_cross_cable(g, link_id, table, at + 2, 1, 64) || !nodus_headless_cross_cable(g, link_id, table, at + 3, 0, 64)) return fail("no cable to the link");
    // It has work that no arrival announces: an answer that is late, a row to send.
    nodus_headless_set_port_empty(g, table, at, nodus::kPortEmptySkip);
    if (!move_cables(g, module, in, table, at, false) || !move_cables(g, module, out, table, at + 1, true)) return fail("its cables could not all be moved");
    nodus_headless_set_module_paused(g, module, 1);
    return table;
}

extern "C" int32_t nodus_headless_unshift_table(NodusHeadlessGraph* g, int32_t shift, int32_t module) {
    if (!g || !g->ctx || row_of(g, shift, "nodus.work.shift") != 0) return 0;
    const int32_t rows = nodus_headless_get_module_row_count(g, module);
    GP_CanvasModuleRowInfo in{}, out{};
    char name[512] = {};
    if (rows < 3 || gp_canvas_get_declared_module_row(g->ctx, module, 0, &in, name, sizeof(name)) < 0 || in.kind != 0 ||
        gp_canvas_get_declared_module_row(g->ctx, module, rows - 1, &out, name, sizeof(name)) < 0 || out.kind != 2) return 0;
    const int32_t at = GP_CANVAS_ROW_PORT_CONTACT_BASE;
    if (!move_cables(g, shift, at, module, in.contact_idx, false) || !move_cables(g, shift, at + 1, module, out.contact_idx, true) ||
        !nodus_headless_set_module_paused(g, module, 0) || !nodus_headless_set_module_paused(g, shift, 1)) return 0;
    unplug_from_links(g, shift);      // the link is free again for another asker
    return 1;
}

static NodusHeadlessGraph* held_canvas(NodusHeadlessGraph* g, int32_t module);
bool gp_canvas_set_clock_source(GP_CanvasContext* ctx, int module_idx, const nodus::ClockSource* source);
std::shared_ptr<nodus::TickPulse> gp_canvas_ticks(GP_CanvasContext* ctx);
static std::shared_ptr<void> hold_tree(NodusHeadlessGraph* top, std::vector<NodusHeadlessGraph*>& canvases);
#include "graph_tuning.h"
#include "nodus_headless_fuse.inl"

extern "C" int32_t nodus_headless_share_graph(NodusHeadlessGraph* g, const char* link_id) {
    return graph_peer_row(g, link_id, "nodus.graph.share", 0, {});
}

// One of the things the row that shares this graph on that link may allow (graph_share.cpp): the others stay as they are.
static int32_t share_allows(NodusHeadlessGraph* g, const char* link_id, uint32_t what, int32_t on) {
    if (!g || !g->ctx || g->parent || !link_id) return 0;
    constexpr uint32_t kMagic = 0x3153474Eu;
    uint32_t state[2] = {kMagic, 0};
    if (const int32_t send = module_by_label(g, std::string("link ") + link_id + " bulk send"); send >= 0)
        if (const int32_t row = row_of(g, send, "nodus.graph.share"); row >= 0) {
            size_t size = 0;
            if (!nodus_headless_get_row_state(g, send, row, reinterpret_cast<uint8_t*>(state), sizeof(state), &size) || size != sizeof(state) || state[0] != kMagic) state[1] = 0;
        }
    state[0] = kMagic;
    state[1] = on ? state[1] | what : state[1] & ~what;
    const auto* bytes = reinterpret_cast<const uint8_t*>(state);
    return graph_peer_row(g, link_id, "nodus.graph.share", 0, std::vector<uint8_t>(bytes, bytes + sizeof(state)));
}

extern "C" int32_t nodus_headless_share_samples(NodusHeadlessGraph* g, const char* link_id, int32_t on) {
    return share_allows(g, link_id, 1, on);
}

extern "C" int32_t nodus_headless_share_control(NodusHeadlessGraph* g, const char* link_id, int32_t on) {
    return share_allows(g, link_id, 2, on);
}

extern "C" int32_t nodus_headless_view_graph(NodusHeadlessGraph* g, const char* link_id, const char* name, int32_t period_ms) {
    if (!name || !*name || std::strlen(name) > 200 || period_ms < 500 || period_ms > 600000) return 0;
    const uint32_t head[4] = {0x3156474Eu, 1, uint32_t(period_ms), uint32_t(std::strlen(name))};   // graph_view_peer.cpp
    std::vector<uint8_t> state(sizeof(head) + head[3]);
    std::memcpy(state.data(), head, sizeof(head));
    std::memcpy(state.data() + sizeof(head), name, head[3]);
    return graph_peer_row(g, link_id, "nodus.graph.view", 1, state);
}

extern "C" int32_t nodus_headless_open_link_host(NodusHeadlessGraph* g, const char* tool_id, const char* name,
                                                 uint16_t port, int32_t flags, const char* key_file) {
    if (!g || !g->ctx || !tool_id || !link_name_ok(tool_id, 60) || !name || !link_name_ok(name, 60) || flags < 0 || flags > 3 ||
        !key_file || !*key_file || std::strpbrk(key_file, "\r\n")) return 0;
    for (const auto& r : g->link_hosts)
        if (r.id == tool_id) { std::fprintf(stderr, "nodus_headless_open_link_host: %s is already hosted\n", tool_id); return 0; }
    NodusHeadlessGraph::LinkHostRecord record{tool_id, name, port, flags, key_file};
    const int32_t bound = register_recorded_link_host(g, record);
    if (bound <= 0) return 0;
    if (!nodus_headless_compose_link_tables(g, tool_id, flags)) {   // nothing half-open: the endpoint goes again
        nodus::link::unregister_link(tool_registry_global(), tool_id);
        g->registered_links.erase(std::remove(g->registered_links.begin(), g->registered_links.end(), std::string(tool_id)), g->registered_links.end());
        return 0;
    }
    g->link_hosts.push_back(std::move(record));
    return bound;
}

extern "C" int32_t nodus_headless_arm_play_link(NodusHeadlessGraph* g, const char* id, const char* key_file,
                                                const uint8_t* link_id16, uint64_t account, uint64_t expires_at, int32_t renew) {
    return nodus_headless_arm_leased_link(g, id, key_file, link_id16, account, expires_at, renew, nullptr);
}

extern "C" int32_t nodus_headless_arm_leased_link(NodusHeadlessGraph* g, const char* id, const char* key_file,
                                                  const uint8_t* link_id16, uint64_t account, uint64_t expires_at, int32_t renew,
                                                  const char* name) {
    if (!g || !g->ctx || g->parent || !id || !nodus::link::leased_link_name(id) || !key_file || !*key_file ||
        !link_id16 || !account || (renew != 0 && renew != 1)) return 0;
    if (name && (!*name || std::strlen(name) > 200 || std::strpbrk(name, "\r\n"))) return 0;
    const auto now = uint64_t(std::time(nullptr));
    nodus::link::LinkId link;
    std::copy_n(link_id16, link.size(), link.begin());
    if (link == nodus::link::LinkId{} || expires_at <= now || expires_at - now > 300) return 0;
    const auto host = std::find_if(g->link_hosts.begin(), g->link_hosts.end(), [&](const auto& h) { return h.id == id; });
    if (host == g->link_hosts.end()) {
        if (renew || !nodus_headless_open_link_host(g, id, id, 0, NODUS_LINK_ROUTE, key_file)) return 0;
    } else if (host->name != id || host->key_file != key_file || !(host->flags & NODUS_LINK_ROUTE)) return 0;
    if (!renew) {
        const int32_t send = module_by_label(g, std::string("link ") + id + " bulk send");
        if (send < 0 || row_of(g, send, "nodus.graph.share") >= 0) return 0;
        if (row_of(g, send, "nodus.graph.view") < 0 && !nodus_headless_view_graph(g, id, name ? name : id, 2000)) return 0;
    }
    return nodus::link::arm_play_link(id, link, account, expires_at, renew != 0) ? 1 : 0;
}

extern "C" int32_t nodus_headless_disarm_play_link(NodusHeadlessGraph* g, const char* id, const uint8_t* link_id16) {
    if (!g || !g->ctx || g->parent || !id || !link_id16 || !nodus::link::leased_link_name(id)) return 0;
    const auto hosted = std::any_of(g->link_hosts.begin(), g->link_hosts.end(), [&](const auto& h) {
        return h.id == id && h.name == id && (h.flags & NODUS_LINK_ROUTE);
    });
    nodus::link::LinkId link;
    std::copy_n(link_id16, link.size(), link.begin());
    return hosted && nodus::link::disarm_play_link(id, link) ? 1 : 0;
}

extern "C" int32_t nodus_headless_link_reason(const char* tool_id, char* out, int32_t capacity) {
    nodus::link::EndpointReport r;
    if (!tool_id || !nodus::link::link_endpoint_report(tool_id, &r)) return -1;
    if (out && capacity > 0) {
        const size_t n = std::min(r.reason.size(), size_t(capacity - 1));
        std::memcpy(out, r.reason.data(), n); out[n] = 0;
    }
    return int32_t(r.reason.size());
}

extern "C" int32_t nodus_headless_set_link_metrics_channel(const char* tool_id, int32_t channel) {
    nodus::link::EndpointReport r;
    if (!tool_id || channel < 0 || !nodus::link::link_endpoint_report(tool_id, &r)) return 0;
    nodus::link::set_link_metrics_channel(tool_id, channel);
    return 1;
}

extern "C" int32_t nodus_headless_link_report(const char* tool_id, int32_t* state, uint64_t* out16) {
    nodus::link::EndpointReport r;
    if (!tool_id || !nodus::link::link_endpoint_report(tool_id, &r)) return 0;
    if (state) *state = static_cast<int32_t>(r.state);
    if (out16) {
        nodus::link::link_report_counters(r, out16);
    }
    return 1;
}

namespace {

// Trailer records appended after the CANVAS V4 body by nodus_headless_save_file.
// The canvas loader skips tags it does not know, so the file stays a valid V4
// canvas; these records carry the process-local state V4 itself does not.
struct TrailerEdge {
    GP_CanvasEdgeDesc desc{};
    NodusHeadlessFifoConfig config{};
};
struct TrailerPort {
    int32_t is_output = 0;
    int32_t module_idx = 0;
    int32_t row_idx = 0;
    int32_t start_at_head = 1;
    uint64_t order = 0;
    NodusHeadlessFifoConfig config{};
    std::string name;
};

void write_config_fields(std::ostream& os, const NodusHeadlessFifoConfig& c) {
    os << c.token_bytes << " " << c.slots << " " << c.top_k << " " << c.type_id << " "
       << c.layout << " " << c.dtype << " " << c.backend_type;
}

bool read_config_fields(std::istream& is, NodusHeadlessFifoConfig& c) {
    return static_cast<bool>(is >> c.token_bytes >> c.slots >> c.top_k >> c.type_id >>
                             c.layout >> c.dtype >> c.backend_type);
}

// Points the canvas module-library root at <path>.modules for one save/load and
// restores the previous root on scope exit, so serialized tables never touch the cwd.
struct ScopedModuleRoot {
    GP_CanvasContext* ctx;
    std::string prev;
    ScopedModuleRoot(GP_CanvasContext* c, const std::string& root, bool create) : ctx(c) {
        const int len = gp_canvas_get_module_library_root(c, nullptr, 0);
        if (len > 0) {
            std::vector<char> buf(static_cast<size_t>(len) + 1, '\0');
            gp_canvas_get_module_library_root(c, buf.data(), len + 1);
            prev.assign(buf.data(), static_cast<size_t>(len));
        }
        if (create) { std::error_code ec; std::filesystem::create_directories(root, ec); }
        gp_canvas_set_module_library_root(c, root.c_str());
    }
    ~ScopedModuleRoot() { gp_canvas_set_module_library_root(ctx, prev.c_str()); }
};

} // namespace

namespace {
thread_local bool loading_supercanvas_member = false;
struct SupercanvasMemberLoad {
    const bool previous = std::exchange(loading_supercanvas_member, true);
    ~SupercanvasMemberLoad() { loading_supercanvas_member = previous; }
};
constexpr std::string_view supercanvas_member = "supercanvas/member/";
constexpr std::string_view supercanvas_trunk = "supercanvas/trunk/";
bool supercanvas_route_owner(NodusHeadlessGraph* g, int32_t module) {
    if (!g) return false;
    const auto identity = g->module_identity.find(module);
    return identity != g->module_identity.end() &&
        (identity->second.starts_with(supercanvas_member) || identity->second.starts_with(supercanvas_trunk));
}
}

// A named Input/Output cable must share a direct wire's FIFO when they meet at the same contact.
static bool wire_shares_own_cable(NodusHeadlessGraph* top, NodusHeadlessGraph* canvas, int32_t table, int32_t contact, int32_t wire);

// Load a saved canvas (`append` false: nodus_headless_load_file) or unite one into this graph's canvas (`append`
// true: nodus_headless_union_file). United, the file's modules follow the ones here and every module index its
// records name (the canvas body's and the trailer's: EDGE_FIFO, PORT, MODULE_POLICY, MODULE_STACK_LOOPBACK,
// MODULE_CLASS, CONTRACT_PORT) is shifted by their number; nothing here is dropped.
static int32_t headless_load_impl(NodusHeadlessGraph* g, const char* path, bool append) {
    if (!g || !g->ctx || !path) return 0;
    const int32_t base = append ? gp_canvas_get_module_count(g->ctx) : 0;
    // LINK_HOST records first: the link's endpoint and rows are registered before the canvas body loads, so the rows
    // its tables name resolve as they load (run_canvas registered --link-host before its load for the same reason).
    std::vector<NodusHeadlessGraph::LinkHostRecord> trailer_links;
    std::vector<NodusHeadlessGraph::LinkDialRecord> trailer_dials;
    struct LinkOptionsRecord { std::string id; int32_t pack = -1, repair = -1, seal = 0; uint64_t out = 0, in = 0; };
    std::vector<LinkOptionsRecord> trailer_options;
    std::vector<NodusHeadlessGraph::LinkCableRecord> trailer_cables;
    std::vector<NodusHeadlessGraph::LinkOfferRecord> trailer_offers;
    {
        std::ifstream ifs(path, std::ios::binary);
        std::string line;
        while (nodus::canvas_file::next_canvas_line(ifs, line)) {
            if (loading_supercanvas_member && (line.starts_with("LINK_") || line.starts_with("CONTRACT_PAIR ") ||
                                               line.starts_with("CONTRACT_PORT "))) return 0;
            if (line.rfind("CONTRACT_PAIR ", 0) == 0) {
                std::istringstream ss(line.substr(14));
                std::string prefix;
                uint64_t capacity = 0, loan = 0;
                if (!(ss >> prefix >> capacity >> loan) || prefix.empty() || capacity == 0 || capacity > (1u << 20) ||
                    !nodus_headless_acquire_contract_pair_with_loan(prefix.c_str(), static_cast<int32_t>(capacity),
                                                                    loan ? loan : 60)) {
                    std::fprintf(stderr, "nodus_headless_load_file: cannot acquire %s\n", line.c_str());
                    return 0;
                }
                continue;
            }
            if (line.rfind("LINK_DIAL ", 0) == 0) {
                std::istringstream ss(line.substr(10));
                NodusHeadlessGraph::LinkDialRecord r;
                unsigned long port = 0;
                if (!(ss >> r.id >> r.transport >> r.host >> port >> r.name) || !port || port > 65535) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                std::getline(ss, r.key_file);
                if (!r.key_file.empty() && r.key_file[0] == ' ') r.key_file.erase(0, 1);
                r.port = static_cast<uint16_t>(port);
                trailer_dials.push_back(std::move(r));
                continue;
            }
            if (line.rfind("LINK_OPTIONS ", 0) == 0) {
                std::istringstream ss(line.substr(13));
                LinkOptionsRecord o;
                if (!(ss >> o.id >> o.pack >> o.repair >> o.seal >> o.out >> o.in)) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                trailer_options.push_back(std::move(o));
                continue;
            }
            if (line.rfind("LINK_CABLE ", 0) == 0 || line.rfind("LINK_OFFER ", 0) == 0) {
                std::istringstream ss(line.substr(11));
                const bool cable = line[5] == 'C';
                NodusHeadlessGraph::LinkCableRecord c;
                NodusHeadlessGraph::LinkOfferRecord o;
                unsigned long port = 1;
                if (cable ? !(ss >> c.hub >> c.id >> c.offered) : !(ss >> o.hub >> o.id >> o.transport >> o.host >> port) || !port || port > 65535) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                o.port = static_cast<uint16_t>(port);
                if (cable) trailer_cables.push_back(std::move(c));
                else trailer_offers.push_back(std::move(o));
                continue;
            }
            if (line.rfind("LINK_HOST ", 0) != 0) continue;
            std::istringstream ss(line.substr(10));
            NodusHeadlessGraph::LinkHostRecord r;
            unsigned long port = 0;
            if (!(ss >> r.id >> r.name >> port >> r.flags) || port > 65535 || r.flags < 0 || r.flags > 3) {
                std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                return 0;
            }
            std::getline(ss, r.key_file);
            if (!r.key_file.empty() && r.key_file[0] == ' ') r.key_file.erase(0, 1);
            r.port = static_cast<uint16_t>(port);
            trailer_links.push_back(std::move(r));
        }
    }
    for (const auto& r : trailer_links) {
        bool held = false;   // this graph hosts it already (the same canvas loaded again)
        for (const auto& h : g->link_hosts) held = held || h.id == r.id;
        if (!held && register_recorded_link_host(g, r) <= 0) {
            std::fprintf(stderr, "nodus_headless_load_file: cannot host LINK_HOST %s\n", r.id.c_str());
            return 0;
        }
    }
    std::erase_if(trailer_dials, [&](const auto& r) {   // this graph keeps it open already
        return std::any_of(g->link_dials.begin(), g->link_dials.end(), [&](const auto& h) { return h.id == r.id; });
    });
    for (const auto& r : trailer_dials)
        if (!register_recorded_link_dial(g, r)) {
            std::fprintf(stderr, "nodus_headless_load_file: cannot open LINK_DIAL %s\n", r.id.c_str());
            return 0;
        }
    std::erase_if(trailer_cables, [&](const auto& r) {
        return std::any_of(g->link_cables.begin(), g->link_cables.end(), [&](const auto& h) { return h.id == r.id; });
    });
    for (const auto& r : trailer_cables)
        if (!register_recorded_link_cable(g, r)) {
            std::fprintf(stderr, "nodus_headless_load_file: cannot open LINK_CABLE %s\n", r.id.c_str());
            return 0;
        }
    for (const auto& o : trailer_options)
        if (!nodus_headless_set_link_options(o.id.c_str(), o.pack, o.repair, o.seal) || !nodus_headless_set_link_buffer(o.id.c_str(), o.out, o.in))
            std::fprintf(stderr, "nodus_headless_load_file: the options of link %s could not be set\n", o.id.c_str());
    int32_t rc;
    {
        ScopedModuleRoot root(g->ctx, std::string(path) + ".modules", false);
        rc = append ? gp_canvas_union_from_file(g->ctx, path) : gp_canvas_load_from_file(g->ctx, path);
    }
    if (!rc) return 0;
    for (auto& r : trailer_dials) g->link_dials.push_back(std::move(r));
    for (auto& r : trailer_cables) g->link_cables.push_back(std::move(r));
    for (auto& r : trailer_offers) {
        if (!offer_recorded_link(r)) {
            std::fprintf(stderr, "nodus_headless_load_file: %s is not there to offer on hub %s yet; offered when it is\n", r.id.c_str(), r.hub.c_str());
            g->link_offers_waiting.push_back(std::move(r));
            continue;
        }
        std::erase_if(g->link_offers, [&](const auto& o) { return o.id == r.id; });
        g->link_offers.push_back(std::move(r));
    }
    if (append) {
        for (auto& r : trailer_links) {
            bool held = false;
            for (const auto& h : g->link_hosts) held = held || h.id == r.id;
            if (!held) g->link_hosts.push_back(std::move(r));
        }
    } else {
        g->link_hosts = std::move(trailer_links);
        g->table = gp_canvas_get_container_table(g->ctx);
        // Port and edge bindings are process-local host views; CANVAS V4 does not
        // carry them. Drop stale ones, then restore from the trailer records
        // written by nodus_headless_save_file (absent in plain V4 files).
        g->input_ports.clear();
        g->output_ports.clear();
        g->edges.clear();
        g->contract_ports.clear();
        g->next_port_declaration_order = 0;
    }

    std::vector<TrailerEdge> trailer_edges;
    std::vector<TrailerPort> trailer_ports;
    struct ModulePolicy { int32_t module; int32_t exec; int32_t stack; };
    std::vector<ModulePolicy> trailer_policies;
    std::vector<std::pair<int32_t, int32_t>> trailer_loopbacks;  // MODULE_STACK_LOOPBACK module on
    std::vector<int32_t> trailer_addressed;                       // MODULE_STACK_ADDRESSED module 1
    std::vector<std::pair<int32_t, NodusHeadlessLoopbackPolicy>> trailer_loopback_policies;   // MODULE_LOOPBACK_POLICY
    std::vector<std::array<int32_t, 3>> trailer_port_empty;   // MODULE_PORT_EMPTY: module, contact, setting
    struct RowAddress { int32_t module, row; uint64_t address; };
    std::vector<RowAddress> trailer_row_addresses;                 // MODULE_ROW_ADDRESS module row address
    std::vector<std::pair<int32_t, int32_t>> trailer_empty_inputs;  // MODULE_EMPTY_INPUT module policy
    std::vector<std::pair<int32_t, int32_t>> trailer_guards;        // MODULE_GUARD module guard
    std::vector<std::pair<int32_t, int32_t>> trailer_batches;       // MODULE_BATCH module most
    std::vector<std::array<int32_t, 3>> trailer_stress;             // MODULE_STRESS module level budget
    std::vector<std::pair<int32_t, int32_t>> trailer_apart;         // ROW_APART module row
    std::vector<std::tuple<int32_t, nodus::instance_policy::CapsulePolicy, nodus::CapsuleBefore>> trailer_capsules;   // MODULE_CAPSULE module fast slow idle awake asleep, and how it ran before: mode clock
    std::vector<std::pair<int32_t, int32_t>> trailer_free_clocks;   // MODULE_FREE_CLOCK module clock
    struct EdgeDelay { GP_CanvasEdgeDesc desc; int32_t frames; };
    std::vector<EdgeDelay> trailer_delays;                         // EDGE_DELAY a_module a_contact b_module b_contact frames
    std::map<int32_t, std::string> trailer_classes;               // MODULE_CLASS / MODULE_CLASS_FIELD, per module
    std::map<int32_t, std::vector<std::pair<std::string, std::string>>> trailer_object_fields;  // MODULE_OBJECT_FIELD: name, hex
    std::vector<nodus::contracts::CanvasContractPorts::Record> trailer_contract_ports;
    std::vector<std::pair<int32_t, std::string>> trailer_identities;   // MODULE_IDENTITY module identity
    struct EdgeContract { GP_CanvasEdgeDesc desc; std::string text; };
    std::vector<EdgeContract> trailer_edge_contracts;                  // EDGE_CONTRACT a_module a_contact b_module b_contact text
    struct TreeWire { std::string from, to; int32_t from_contact, to_contact; std::string text; };
    std::vector<TreeWire> trailer_wires;                               // TREE_WIRE "from" contact "to" contact text
    {
        std::ifstream ifs(path, std::ios::binary);
        std::string line;
        while (nodus::canvas_file::next_canvas_line(ifs, line)) {
            std::istringstream ss(line);
            std::string tag; ss >> tag;
            if (tag == "EDGE_FIFO") {
                TrailerEdge te;
                if (!(ss >> te.desc.a_module >> te.desc.a_contact_idx >> te.desc.b_module >>
                      te.desc.b_contact_idx) || !read_config_fields(ss, te.config)) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                te.desc.a_module += base;
                te.desc.b_module += base;
                trailer_edges.push_back(te);
            } else if (tag == "PORT") {
                TrailerPort tp;
                std::string dir; ss >> dir;
                if ((dir != "in" && dir != "out") ||
                    !(ss >> tp.module_idx >> tp.row_idx >> tp.start_at_head >> tp.order) ||
                    !read_config_fields(ss, tp.config)) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                tp.is_output = dir == "out" ? 1 : 0;
                tp.module_idx += base;
                std::getline(ss, tp.name);
                if (!tp.name.empty() && tp.name[0] == ' ') tp.name.erase(0, 1);
                trailer_ports.push_back(std::move(tp));
            } else if (tag == "MODULE_POLICY") {
                ModulePolicy policy{};
                if (!(ss >> policy.module >> policy.exec >> policy.stack) ||
                    policy.exec < -1 || policy.exec > 3 || policy.stack < 0 || policy.stack > 2) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                policy.module += base;
                trailer_policies.push_back(policy);
            } else if (tag == "MODULE_LOOPBACK_POLICY") {
                int32_t module = -1;
                NodusHeadlessLoopbackPolicy p{};
                if (!(ss >> module >> p.order >> p.wait >> p.expire_ticks >> p.expire_seconds) || module < 0) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                trailer_loopback_policies.emplace_back(module + base, p);
            } else if (tag == "MODULE_PORT_EMPTY") {
                int32_t module = -1, contact = -1, setting = -1;
                if (!(ss >> module >> contact >> setting) || module < 0 || contact < 0 || setting < 1 || setting > nodus::kPortEmptyAny) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                trailer_port_empty.push_back({module + base, contact, setting});
            } else if (tag == "MODULE_STACK_ADDRESSED") {
                int32_t module = -1, on = 0;
                if (!(ss >> module >> on) || module < 0 || on != 1) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                trailer_addressed.push_back(module + base);
            } else if (tag == "MODULE_ROW_ADDRESS") {
                int32_t module = -1, row = -1;
                uint64_t address = 0;
                if (!(ss >> module >> row >> address) || module < 0 || row < 0 || !address) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                trailer_row_addresses.push_back({module + base, row, address});
            } else if (tag == "MODULE_STACK_LOOPBACK") {
                int32_t module = -1, on = 0;
                if (!(ss >> module >> on) || module < 0 || (on != 0 && on != 1)) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                trailer_loopbacks.emplace_back(module + base, on);
            } else if (tag == "MODULE_EMPTY_INPUT") {
                int32_t module = -1, policy = 0;
                if (!(ss >> module >> policy) || module < 0 || (policy != 0 && policy != 1)) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                trailer_empty_inputs.emplace_back(module + base, policy);
            } else if (tag == "MODULE_GUARD") {
                int32_t module = -1, guard = 0;
                if (!(ss >> module >> guard) || module < 0) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                trailer_guards.emplace_back(module + base, guard);
            } else if (tag == "WORKERS") {   // the canvas's own: one taken into another graph runs as that one does
                int32_t most = 0;
                if (!(ss >> most) || most < 0) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                if (!base) gp_canvas_set_parallel_worker_limit(g->ctx, most);
            } else if (tag == "MODULE_BATCH") {
                int32_t module = -1, most = 0;
                if (!(ss >> module >> most) || module < 0) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                trailer_batches.emplace_back(module + base, most);
            } else if (tag == "MODULE_STRESS") {
                std::array<int32_t, 3> at{};
                if (!(ss >> at[0] >> at[1] >> at[2]) || at[0] < 0) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                at[0] += base;
                trailer_stress.push_back(at);
            } else if (tag == "ROW_APART") {
                int32_t module = -1, row = -1;
                if (!(ss >> module >> row) || module < 0 || row < 0) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                trailer_apart.emplace_back(module + base, row);
            } else if (tag == "MODULE_CAPSULE") {
                int32_t module = -1;
                nodus::instance_policy::CapsulePolicy p;
                p.changed = 1;
                int32_t asleep = 0;
                nodus::CapsuleBefore was;
                if (!(ss >> module >> p.fast_ms >> p.slow_ms >> p.idle_ms >> p.awake >> asleep >> was.mode >> was.clock) || module < 0 || !p.ok()) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                if (!asleep) p.now = p.again;
                trailer_capsules.emplace_back(module + base, p, was);
            } else if (tag == "CAPSULE_PERIODS") {
                auto p = nodus::kCapsuleAsMade;
                if (!(ss >> p.fast_ms >> p.slow_ms >> p.idle_ms) || !p.ok()) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                if (!base) g->capsule_periods = p;
            } else if (tag == "MODULE_FREE_CLOCK") {
                int32_t module = -1, clock = 0;
                if (!(ss >> module >> clock) || module < 0) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                trailer_free_clocks.emplace_back(module + base, base && clock < 0 ? 1 : clock);   // a link is one of the file's own
            } else if (tag == "EDGE_DELAY") {
                EdgeDelay d{};
                if (!(ss >> d.desc.a_module >> d.desc.a_contact_idx >> d.desc.b_module >> d.desc.b_contact_idx >>
                      d.frames) || d.frames < 0) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                d.desc.a_module += base;
                d.desc.b_module += base;
                trailer_delays.push_back(d);
            } else if (tag == "MODULE_IDENTITY") {
                int32_t module = -1;
                std::string id;
                if (!(ss >> module >> std::quoted(id)) || module < 0 || id.empty()) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                trailer_identities.emplace_back(module + base, std::move(id));
            } else if (tag == "EDGE_CONTRACT") {
                EdgeContract c{};
                if (!(ss >> c.desc.a_module >> c.desc.a_contact_idx >> c.desc.b_module >> c.desc.b_contact_idx) ||
                    !std::getline(ss, c.text)) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                c.desc.a_module += base;
                c.desc.b_module += base;
                trailer_edge_contracts.push_back(std::move(c));
            } else if (tag == "CLOCK_LINK") {
                NodusHeadlessGraph::ClockLink link;
                if (!(ss >> std::quoted(link.place) >> link.contact)) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                if (!base) g->clock_links.push_back(std::move(link));
            } else if (tag == "BUILT_SETTING") {
                int32_t kind = -1, from_contact = -1, to_contact = -1, value = 0;
                std::string from, to;
                if (!(ss >> kind >> std::quoted(from) >> from_contact >> std::quoted(to) >> to_contact >> value) || kind < 0 ||
                    kind > NodusHeadlessGraph::PolicySetting::workers) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                if (!base) g->policy_built[{kind, from, from_contact, to, to_contact}] = value;
            } else if (tag == "RUN_PROFILE") {
                std::string name, hex;
                if (!(ss >> std::quoted(name) >> hex) || !nodus::graph_policy::valid_profile_name(name) || hex.size() % 2 ||
                    hex.find_first_not_of("0123456789abcdef") != std::string::npos) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed run profile\n");
                    return 0;
                }
                std::vector<uint8_t> bytes(hex.size() / 2);
                const auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
                for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = uint8_t(16 * digit(hex[2 * i]) + digit(hex[2 * i + 1]));
                nodus::graph_policy::Policy saved;
                if (!nodus::graph_policy::decode(bytes.data(), bytes.size(), saved) || !saved.head.topology ||
                    saved.head.command != uint32_t(nodus::graph_policy::Command::current)) {
                    std::fprintf(stderr, "nodus_headless_load_file: invalid policy in run profile '%s'\n", name.c_str());
                    return 0;
                }
                if (!base) g->run_profiles.insert_or_assign(std::move(name), std::move(saved));
            } else if (tag == "TREE_WIRE") {
                TreeWire w{};
                if (!(ss >> std::quoted(w.from) >> w.from_contact >> std::quoted(w.to) >> w.to_contact) ||
                    !std::getline(ss, w.text)) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                trailer_wires.push_back(std::move(w));
            } else if (tag == "MODULE_CLASS" || tag == "MODULE_CLASS_FIELD") {
                int32_t module = -1;
                std::string rest;
                if (!(ss >> module) || module < 0 || !std::getline(ss, rest) ||
                    (tag == "MODULE_CLASS" ? trailer_classes.count(module + base) != 0 : trailer_classes.count(module + base) == 0)) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                if (tag == "MODULE_CLASS") trailer_classes[module + base] = "nodus.table-class.v1\nclass" + rest + "\n";
                else trailer_classes[module + base] += "field" + rest + "\n";
            } else if (tag == "MODULE_OBJECT_FIELD") {
                int32_t module = -1;
                std::string name, hex;
                if (!(ss >> module >> std::quoted(name) >> hex) || module < 0 || hex.size() % 2) {
                    std::fprintf(stderr, "nodus_headless_load_file: malformed record: %s\n", line.c_str());
                    return 0;
                }
                trailer_object_fields[module + base].emplace_back(std::move(name), std::move(hex));
            }
        }
    }

    for (const auto& [module, id] : trailer_identities)
        if (!nodus_headless_set_module_identity(g, module, id.c_str())) {
            std::fprintf(stderr, "nodus_headless_load_file: cannot restore MODULE_IDENTITY %d %s\n", module, id.c_str());
            return 0;
        }
    for (const auto& policy : trailer_policies) {
        if (!nodus_headless_set_module_exec_mode(g, policy.module, policy.exec) ||
            !nodus_headless_set_module_stack_contract(g, policy.module, policy.stack)) {
            std::fprintf(stderr, "nodus_headless_load_file: cannot restore MODULE_POLICY %d\n", policy.module);
            return 0;
        }
    }
    for (const auto& cls : trailer_classes) {
        if (!nodus_headless_set_module_class(g, cls.first, cls.second.c_str())) {
            std::fprintf(stderr, "nodus_headless_load_file: cannot restore MODULE_CLASS %d\n", cls.first);
            return 0;
        }
    }
    // The table objects' values: a table's state is its object, saved with the canvas.
    for (const auto& [module, fields] : trailer_object_fields)
        for (const auto& [name, hex] : fields) {
            uint64_t count = 0;
            const char* storage = nullptr;
            auto* data = static_cast<uint8_t*>(nodus_headless_module_object_field(g, module, name.c_str(), &count, &storage));
            const uint64_t bytes = storage ? count * nodus::table_storage_itemsize(storage) : 0;
            if (!data || bytes * 2 != hex.size()) {
                std::fprintf(stderr, "nodus_headless_load_file: cannot restore MODULE_OBJECT_FIELD %d %s\n", module, name.c_str());
                return 0;
            }
            for (uint64_t b = 0; b < bytes; ++b) data[b] = static_cast<uint8_t>(std::stoul(hex.substr(2 * b, 2), nullptr, 16));
        }
    for (const auto& [module, guard] : trailer_guards) {
        if (!gp_canvas_set_module_guard(g->ctx, module, guard)) {
            std::fprintf(stderr, "nodus_headless_load_file: cannot restore MODULE_GUARD %d\n", module);
            return 0;
        }
    }
    for (const auto& [module, most] : trailer_batches)
        if (!gp_canvas_set_module_batch(g->ctx, module, most)) {
            std::fprintf(stderr, "nodus_headless_load_file: the batch of module %d cannot be set\n", module);
            return 0;
        }
    for (const auto& [module, level, budget] : trailer_stress)
        if (!gp_canvas_set_module_stress(g->ctx, module, level, budget)) {
            std::fprintf(stderr, "nodus_headless_load_file: the level and budget of module %d cannot be set\n", module);
            return 0;
        }
    for (const auto& [module, row] : trailer_apart) {   // one that cannot be moved out again runs here, and the graph still loads
        GP_CanvasModuleRowInfo info{};
        char id[512] = {};
        std::string why = "no such row";
        if (gp_canvas_get_declared_module_row(g->ctx, module, row, &info, id, sizeof(id)) > 0 && id[0]) {
            const auto* entry = tool_registry_global().find(id);
            const auto process = nodus::start_row_process(entry ? entry->library_path : "", why);
            char said[256] = {};
            if (process && gp_canvas_replace_module_row(g->ctx, module, row, id, &process, nullptr, said, int(sizeof(said)))) continue;
            if (process) why = said;
        }
        std::fprintf(stderr, "nodus_headless_load_file: row %d of module %d runs in this process: %s\n", row, module, why.c_str());
    }
    for (const auto& [module, policy, was] : trailer_capsules)
        if (char said[256] = {}; !gp_canvas_set_module_capsule(g->ctx, module, &policy, said, int(sizeof(said))))
            std::fprintf(stderr, "nodus_headless_load_file: table %d is not encapsidated: %s\n", module, said);
        else *nodus::row_capsule_before(static_cast<ITool*>(gp_canvas_module_row_tool(g->ctx, module, 0))) = was;
    for (const auto& [module, clock] : trailer_free_clocks) {
        if (!nodus_headless_set_module_free_clock(g, module, clock)) {
            std::fprintf(stderr, "nodus_headless_load_file: cannot restore MODULE_FREE_CLOCK %d\n", module);
            return 0;
        }
    }
    for (const auto& ei : trailer_empty_inputs) {
        if (!nodus_headless_set_module_empty_input(g, ei.first, ei.second)) {
            std::fprintf(stderr, "nodus_headless_load_file: cannot restore MODULE_EMPTY_INPUT %d\n", ei.first);
            return 0;
        }
    }
    for (const auto& lb : trailer_loopbacks) {
        if (!nodus_headless_set_module_stack_loopback(g, lb.first, lb.second)) {
            std::fprintf(stderr, "nodus_headless_load_file: cannot restore MODULE_STACK_LOOPBACK %d\n", lb.first);
            return 0;
        }
    }
    for (const auto& pe : trailer_port_empty)
        if (!nodus_headless_set_port_empty(g, pe[0], pe[1], pe[2])) {
            std::fprintf(stderr, "nodus_headless_load_file: cannot restore MODULE_PORT_EMPTY %d\n", pe[0]);
            return 0;
        }
    for (const auto& [m, p] : trailer_loopback_policies)
        if (!nodus_headless_set_module_loopback_policy(g, m, &p)) {
            std::fprintf(stderr, "nodus_headless_load_file: cannot restore MODULE_LOOPBACK_POLICY %d\n", m);
            return 0;
        }
    for (const int32_t m : trailer_addressed)
        if (!nodus_headless_set_module_stack_addressed(g, m, 1)) {
            std::fprintf(stderr, "nodus_headless_load_file: cannot restore MODULE_STACK_ADDRESSED %d\n", m);
            return 0;
        }
    for (const auto& ra : trailer_row_addresses)
        if (!nodus_headless_set_row_address(g, ra.module, ra.row, ra.address)) {
            std::fprintf(stderr, "nodus_headless_load_file: cannot restore MODULE_ROW_ADDRESS %d %d\n", ra.module, ra.row);
            return 0;
        }

    {
        std::string perr;
        if (!nodus::contracts::CanvasContractPorts::parse_records(path, &trailer_contract_ports, &perr)) {
            std::fprintf(stderr, "nodus_headless_load_file: %s\n", perr.c_str());
            return 0;
        }
        for (auto& cp : trailer_contract_ports) {
            cp.desc.a_module += base;
            cp.desc.b_module += base;
        }
    }

    for (const auto& te : trailer_edges) {
        GP_CanvasEdgeDesc desc = te.desc;
        const int32_t canvas_edge_idx = nodus_headless_attach_edge(g, &desc);
        if (canvas_edge_idx < 0 ||
            !nodus_headless_configure_edge_fifo(g, canvas_edge_idx, &te.config)) {
            std::fprintf(stderr, "nodus_headless_load_file: cannot restore EDGE_FIFO %d %d %d %d\n",
                         te.desc.a_module, te.desc.a_contact_idx, te.desc.b_module, te.desc.b_contact_idx);
            return 0;
        }
    }
    for (const auto& d : trailer_delays) {
        const int32_t canvas_edge_idx = gp_canvas_find_edge(g->ctx, &d.desc);
        if (canvas_edge_idx < 0 || !gp_canvas_set_edge_delay(g->ctx, canvas_edge_idx, d.frames)) {
            std::fprintf(stderr, "nodus_headless_load_file: cannot restore EDGE_DELAY %d %d %d %d\n",
                         d.desc.a_module, d.desc.a_contact_idx, d.desc.b_module, d.desc.b_contact_idx);
            return 0;
        }
    }
    std::stable_sort(trailer_ports.begin(), trailer_ports.end(),
                     [](const TrailerPort& l, const TrailerPort& r) { return l.order < r.order; });
    for (const auto& tp : trailer_ports) {
        const int32_t ok = tp.is_output
            ? nodus_headless_declare_output_port_ex(g, tp.name.c_str(), tp.module_idx, tp.row_idx,
                                                    &tp.config, tp.start_at_head)
            : nodus_headless_declare_input_port_ex(g, tp.name.c_str(), tp.module_idx, tp.row_idx,
                                                   &tp.config);
        if (!ok) {
            std::fprintf(stderr, "nodus_headless_load_file: cannot restore PORT %s %d %d %s\n",
                         tp.is_output ? "out" : "in", tp.module_idx, tp.row_idx, tp.name.c_str());
            return 0;
        }
    }
    // Contract ports last: they need their result edge (EDGE_FIFO) restored.
    for (const auto& cp : trailer_contract_ports) {
        int32_t edge_id = -1;
        for (size_t i = 0; i < g->edges.size(); ++i) {
            const auto& e = g->edges[i];
            if (e.configured && e.desc.a_module == cp.desc.a_module &&
                e.desc.a_contact_idx == cp.desc.a_contact_idx &&
                e.desc.b_module == cp.desc.b_module && e.desc.b_contact_idx == cp.desc.b_contact_idx) {
                edge_id = static_cast<int32_t>(i);
                break;
            }
        }
        if (cp.loan_ticks && cp.capacity > 0 && cp.capacity <= INT32_MAX) {
            // The record carries the pair's loan length; a pair already acquired with a
            // different length is refused here rather than silently keeping its own.
            try {
                nodus::contracts::acquire(cp.prefix, static_cast<size_t>(cp.capacity), cp.loan_ticks);
            } catch (const std::exception& ex) {
                std::fprintf(stderr, "nodus_headless_load_file: CONTRACT_PORT %s: %s\n", cp.prefix.c_str(), ex.what());
                return 0;
            }
        }
        if (edge_id < 0 || cp.capacity <= 0 || cp.capacity > INT32_MAX ||
            nodus_headless_declare_contract_port(g, cp.prefix.c_str(), static_cast<int32_t>(cp.capacity),
                                                 edge_id, cp.listen_port) <= 0) {
            std::fprintf(stderr, "nodus_headless_load_file: cannot restore CONTRACT_PORT %s\n",
                         cp.prefix.c_str());
            return 0;
        }
    }
    // Each edge's whole cable contract (its modes, medium and empty setting), over the FIFO restored above.
    for (const auto& ec : trailer_edge_contracts) {
        int32_t edge_id = -1;
        for (size_t i = 0; i < g->edges.size() && edge_id < 0; ++i) {
            const auto& e = g->edges[i];
            if (e.configured && e.desc.a_module == ec.desc.a_module && e.desc.a_contact_idx == ec.desc.a_contact_idx &&
                e.desc.b_module == ec.desc.b_module && e.desc.b_contact_idx == ec.desc.b_contact_idx)
                edge_id = static_cast<int32_t>(i);
        }
        NodusCableContract c{};
        char why[256] = {};
        if (edge_id < 0 || !nodus_headless_get_edge_contract(g, edge_id, &c) ||
            !nodus_cable_contract_parse(ec.text.c_str(), &c, why, sizeof(why)) ||
            !nodus_headless_set_edge_contract(g, edge_id, &c)) {
            std::fprintf(stderr, "nodus_headless_load_file: cannot restore EDGE_CONTRACT %d %d %d %d %s\n",
                         ec.desc.a_module, ec.desc.a_contact_idx, ec.desc.b_module, ec.desc.b_contact_idx, why);
            return 0;
        }
    }
    // The wires between canvases, which the top of the tree owns: laid again by their ends' places, once every canvas
    // of the tree is loaded (the nested ones loaded with their holders' rows, above).
    for (const auto& w : trailer_wires) {
        NodusHeadlessGraph* from = nullptr;
        NodusHeadlessGraph* to = nullptr;
        const int32_t fm = nodus_headless_find_place(g, w.from.c_str(), &from);
        const int32_t tm = nodus_headless_find_place(g, w.to.c_str(), &to);
        NodusCableContract c{};
        char why[256] = {};
        if (fm < 0 || tm < 0 || !nodus_cable_contract_parse(w.text.c_str(), &c, why, sizeof(why))) {
            std::fprintf(stderr, "nodus_headless_load_file: cannot restore TREE_WIRE %s > %s %s\n", w.from.c_str(),
                         w.to.c_str(), why);
            return 0;
        }
        const int32_t wire = nodus_headless_connect_across(from, fm, w.from_contact, to, tm, w.to_contact, "", &c.fifo,
                                                           why, sizeof(why));
        const int32_t plugged = c.plugged;
        c.plugged = 1;
        const bool root_route = plugged && (supercanvas_route_owner(from, fm) || supercanvas_route_owner(to, tm));
        if (wire < 0 ||
            (root_route && w.from_contact < GP_CANVAS_ROW_PORT_CONTACT_BASE && !wire_shares_own_cable(g, from, fm, w.from_contact, wire)) ||
            (root_route && w.to_contact < GP_CANVAS_ROW_PORT_CONTACT_BASE && !wire_shares_own_cable(g, to, tm, w.to_contact, wire)) ||
            !nodus_headless_set_wire_contract(g, wire, &c) ||
            (!plugged && !nodus_headless_set_wire_plugged(g, wire, 0))) {
            std::fprintf(stderr, "nodus_headless_load_file: cannot restore TREE_WIRE %s > %s %s\n", w.from.c_str(),
                         w.to.c_str(), why);
            return 0;
        }
    }
    if (rc && !g->parent) resume_fused(g);
    return rc;
}

extern "C" int32_t nodus_headless_load_file(NodusHeadlessGraph* g, const char* path) {
    return headless_load_impl(g, path, false);
}

extern "C" int32_t nodus_headless_load_supercanvas(
    NodusHeadlessGraph* g, const char* path, int32_t copies, int32_t mode,
    char* error, int32_t error_capacity) {
    int32_t added = 0;
    const auto fail = [&](const char* why) {
        while (added > 0 && nodus_headless_remove_last_module(g, nullptr, 0)) --added;
        if (error && error_capacity > 0) std::snprintf(error, size_t(error_capacity), "%s", why);
        return int32_t{0};
    };
    if (!g || !g->ctx || g->parent || g->clock_running || nodus_headless_get_module_count(g) != 0)
        return fail("A supercanvas must start from an empty root between ticks");
    if (!path || !*path || copies < 1 || mode < -1 || mode > 3)
        return fail("Specify a saved program, a positive copy count and a valid run mode");

    // These are process-wide bindings. The separately configured host opens
    // them once on the root, after mounting the offline program.
    {
        std::ifstream source(path, std::ios::binary);
        if (!source) return fail("Cannot open the saved program");
        for (std::string line; nodus::canvas_file::next_canvas_line(source, line);)
            if (line.starts_with("LINK_") || line.starts_with("CONTRACT_PAIR ") ||
                line.starts_with("CONTRACT_PORT "))
                return fail("The program has saved host bindings; configure those once on the supercanvas host");
    }
    constexpr std::string_view empty = "CANVAS V4\n1280 720 48\nOFFSET 0 0\n";
    const uint32_t header[] = {0x3152434E, 1};
    const uint64_t length = empty.size();
    MemoryOutputArchive state;
    if (!state.write(header, sizeof(header)) || !state.write(&length, sizeof(length)) ||
        !state.write(empty.data(), empty.size())) return fail("Cannot encode the child canvas row");

    const SupercanvasMemberLoad offline;
    for (int32_t copy = 0; copy < copies; ++copy) {
        GP_CanvasModuleDesc desc{};
        desc.x = float(80 + 180 * (copy % 6));
        desc.y = float(80 + 110 * (copy / 6));
        desc.w = 150;
        desc.h = 80;
        std::snprintf(desc.label, sizeof(desc.label), "Instance %d", copy + 1);
        const int32_t holder = nodus_headless_add_module(g, &desc);
        if (holder < 0) return fail("Cannot add the child canvas holder");
        ++added;
        const auto identity = std::string(supercanvas_member) + std::to_string(copy + 1);
        const int32_t row = nodus_headless_bind_plugin_tool(g, holder, nodus::canvas_row::kCanvasRowToolId);
        if (row < 0 || !nodus_headless_set_module_identity(g, holder, identity.c_str()) ||
            !nodus_headless_set_row_state(g, holder, row, state.bytes.data(), state.bytes.size()) ||
            !nodus_headless_set_module_empty_input(g, holder, 1) ||
            !nodus_headless_set_module_stack_contract(g, holder, 1) ||
            !nodus_headless_set_module_exec_mode(g, holder, mode))
            return fail("Cannot configure the child canvas holder; load the native canvas row first");
        auto* child = nodus_headless_row_canvas(g, holder, row);
        if (!child || !nodus_headless_load_file(child, path))
            return fail("Cannot load the saved program into a child canvas");
        nodus_headless_row_canvas(g, holder, row);  // refresh the holder's declared boundary ports
    }
    return 1;
}

namespace {
bool supercanvas_port(NodusHeadlessGraph* g, int32_t member, const char* port, bool outward, int32_t& contact) {
    const auto identity = g->module_identity.find(member);
    if (identity == g->module_identity.end() || !identity->second.starts_with(supercanvas_member)) return false;
    auto* child = nodus_headless_row_canvas(g, member, 0);
    if (!child || nodus_headless_canvas_port_carries_tensors(child, port) != 1) return false;
    const std::string ref = "#" + std::to_string(member) + ".0:" + port;
    int32_t module = -1;
    return gp_canvas_resolve_port_ref(g->ctx, ref.c_str(), outward ? 1 : 0, &module, &contact, nullptr, 0) && module == member;
}

int32_t root_bulk_table(NodusHeadlessGraph* g, const char* link, bool outward) {
    // Only an owned network endpoint has authority over a bulk connection.
    if (std::find(g->registered_links.begin(), g->registered_links.end(), link) == g->registered_links.end()) return -1;
    if (nodus::link::link_endpoint_transport(link) == nodus::link::EndpointTransport::Unresolved ||
        nodus::link::leased_link_name(link)) return -1;
    const auto role = outward ? nodus::link::LinkRowRole::BulkSend : nodus::link::LinkRowRole::BulkReceive;
    const int32_t table = module_by_label(g, std::string("link ") + link + (outward ? " bulk send" : " bulk receive"));
    return table >= 0 && row_of(g, table, std::string(link) + nodus::link::link_row_suffix(role)) >= 0 ? table : -1;
}

bool root_contact_available(NodusHeadlessGraph* g, int32_t module, int32_t contact, bool outward) {
    for (int32_t e = 0; e < nodus_headless_get_edge_count(g); ++e) {
        GP_CanvasEdgeDesc edge{};
        int32_t type = 0;
        if (!nodus_headless_get_edge(g, e, &edge, &type)) continue;
        if (outward ? edge.a_module == module && edge.a_contact_idx == contact
                    : edge.b_module == module && edge.b_contact_idx == contact) return false;
    }
    for (const auto& wire : g->tree_wire_ends) {
        if (!wire.plugged) continue;
        if (outward ? wire.from == g && wire.from_module == module && wire.from_contact == contact
                    : wire.to == g && wire.to_module == module && wire.to_contact == contact) return false;
    }
    return true;
}

bool idle_bulk_port(NodusHeadlessGraph* g, const std::string& name, int32_t owner, bool output) {
    const auto& ports = output ? g->output_ports : g->input_ports;
    const auto route = ports.find(name);
    return route == ports.end() || (route->second.module_idx == owner && route->second.row_idx == 0 &&
                                   gp_table_edge_waiting(g->table, route->second.edge_idx) == 0);
}

void release_bulk_port(NodusHeadlessGraph* g, const std::string& name, bool output) {
    auto& ports = output ? g->output_ports : g->input_ports;
    const auto route = ports.find(name);
    if (route == ports.end()) return;
    if (output) gp_table_edge_unsubscribe(g->table, route->second.edge_idx, kHostKey);
    ports.erase(route);
}

NodusHeadlessFifoConfig supercanvas_tensor_fifo(int32_t slots) {
    NodusHeadlessFifoConfig fifo{};
    fifo.token_bytes = 8; fifo.slots = slots; fifo.type_id = nodus_headless_abstract_tensor_type_id();
    fifo.layout = 2; fifo.dtype = 16;
    return fifo;
}

int32_t supercanvas_wire(NodusHeadlessGraph* g, int32_t from, int32_t from_contact, int32_t to, int32_t to_contact,
                        const NodusHeadlessFifoConfig& fifo) {
    return nodus_headless_connect_across(g, from, from_contact, g, to, to_contact, "", &fifo, nullptr, 0);
}

void restore_bulk_port(NodusHeadlessGraph* g, const std::string& name, bool output) {
    auto& ports = output ? g->output_ports : g->input_ports;
    const auto route = ports.find(name);
    if (route == ports.end()) return;
    const auto& port = route->second;
    const uint64_t reader = output ? kHostKey : scalar_reader_key(port.module_idx, port.row_idx);
    if (gp_table_edge_unshare(g->table, port.edge_idx) && configure_table_edge(g, port.edge_idx, port.config))
        gp_table_edge_subscribe_ex(g->table, port.edge_idx, reader, port.start_at_head);
}
} // namespace

extern "C" int32_t nodus_headless_supercanvas_link(
    NodusHeadlessGraph* g, int32_t member, const char* port, const char* link, int32_t slots) {
    if (!g || !g->ctx || g->parent || g->clock_running || !port || !*port || !link || !*link || slots < 1 || slots > 65536) return 0;
    const WorkersStand still(g);
    int32_t contact = -1;
    const bool outward = supercanvas_port(g, member, port, true, contact);
    if (!outward && !supercanvas_port(g, member, port, false, contact)) return 0;
    const int32_t endpoint = root_bulk_table(g, link, outward);
    const std::string port_name = std::string(link) + (outward ? ".send" : ".received");
    if (endpoint < 0 || !root_contact_available(g, endpoint, 0, !outward) ||
        !root_contact_available(g, member, contact, outward) || !idle_bulk_port(g, port_name, endpoint, !outward)) return 0;
    const auto fifo = supercanvas_tensor_fifo(slots);
    const int32_t wire = outward ? supercanvas_wire(g, member, contact, endpoint, 0, fifo)
                                : supercanvas_wire(g, endpoint, 0, member, contact, fifo);
    if (wire < 0) return 0;
    if (!wire_shares_own_cable(g, g, endpoint, 0, wire)) {
        gp_canvas_remove_tree_wire(g->ctx, g->tree_wires, g->tree_wire_ends.back().edge);
        g->tree_wire_ends.pop_back();
        return 0;
    }
    release_bulk_port(g, port_name, !outward);
    return 1;
}

extern "C" int32_t nodus_headless_supercanvas_trunk(
    NodusHeadlessGraph* g, const char* link, const NodusSupercanvasLobe* lobes, int32_t count, int32_t slots) {
    using namespace nodus::concentrator;
    if (!g || !g->ctx || g->parent || g->clock_running || !link || !*link || !lobes || count < 1 ||
        size_t(count) > kMaxLobes || slots < 1 || slots > 65536) return 0;
    const WorkersStand still(g);
    const int32_t send = root_bulk_table(g, link, true), receive = root_bulk_table(g, link, false);
    const std::string send_port = std::string(link) + ".send", receive_port = std::string(link) + ".received";
    if (send < 0 || receive < 0 || !root_contact_available(g, send, 0, false) || !root_contact_available(g, receive, 0, true) ||
        !idle_bulk_port(g, send_port, send, false) || !idle_bulk_port(g, receive_port, receive, true)) return 0;
    std::vector<Lobe> routes;
    std::vector<std::pair<int32_t, int32_t>> contacts;
    std::set<int32_t> members;
    for (int32_t i = 0; i < count; ++i) {
        const auto& l = lobes[i];
        if (!members.insert(l.member).second) return 0;
        int32_t out = -1, in = -1;
        if (l.send_port && *l.send_port && (!supercanvas_port(g, l.member, l.send_port, true, out) ||
            !root_contact_available(g, l.member, out, true))) return 0;
        if (l.receive_port && *l.receive_port && (!supercanvas_port(g, l.member, l.receive_port, false, in) ||
            !root_contact_available(g, l.member, in, false))) return 0;
        routes.push_back({l.local_address, l.remote_address, out >= 0, in >= 0});
        contacts.emplace_back(out, in);
    }
    const auto state = settings(routes);
    if (state.empty()) return 0;
    GP_CanvasModuleDesc desc{};
    desc.x = 40; desc.y = 40; desc.w = 220; desc.h = 100;
    std::snprintf(desc.label, sizeof(desc.label), "IBM ring to %s", link);
    const int32_t table = nodus_headless_add_module(g, &desc);
    if (table < 0) return 0;
    const auto identity = std::string(supercanvas_trunk) + link;
    const int32_t row = nodus_headless_bind_plugin_tool(g, table, "nodus.root.concentrator");
    bool laid = row == 0 && nodus_headless_set_row_state(g, table, row, state.data(), state.size()) &&
        nodus_headless_set_module_identity(g, table, identity.c_str()) && nodus_headless_set_module_empty_input(g, table, 1);
    const auto fifo = supercanvas_tensor_fifo(slots);
    const auto pin = [](int32_t p) { return GP_CANVAS_ROW_PORT_CONTACT_BASE + p; };
    const int32_t from_bulk = laid ? supercanvas_wire(g, receive, 0, table, pin(kBulkIn), fifo) : -1;
    const int32_t to_bulk = from_bulk >= 0 ? supercanvas_wire(g, table, pin(kBulkOut), send, 0, fifo) : -1;
    laid = to_bulk >= 0;
    for (int32_t i = 0; laid && i < count; ++i) {
        const auto [out, in] = contacts[size_t(i)];
        const auto member = lobes[i].member;
        laid = (out < 0 || supercanvas_wire(g, member, out, table, pin(from_member(i)), fifo) >= 0) &&
               (in < 0 || supercanvas_wire(g, table, pin(to_member(i)), member, in, fifo) >= 0);
    }
    if (laid) {
        laid = wire_shares_own_cable(g, g, receive, 0, from_bulk);
        if (laid && !wire_shares_own_cable(g, g, send, 0, to_bulk)) {
            restore_bulk_port(g, receive_port, true);
            laid = false;
        }
    }
    if (laid) {
        release_bulk_port(g, send_port, false);
        release_bulk_port(g, receive_port, true);
    } else nodus_headless_remove_last_module(g, nullptr, 0);
    return laid ? 1 : 0;
}

extern "C" int32_t nodus_headless_union_file(NodusHeadlessGraph* g, const char* path) {
    return headless_load_impl(g, path, true);
}

namespace { bool end_policy_trial(NodusHeadlessGraph* g); void end_tuning_hold(NodusHeadlessGraph* g); }

// Tables that stood still while the canvas timed itself go on. One whose place another table has now is left alone.
static void let_go(NodusHeadlessGraph* g) {
    for (const auto& s : std::exchange(g->held_still, {})) {
        GP_CanvasModuleDesc d{};
        if (nodus_headless_get_module_desc(s.canvas, s.module, &d) && s.label == d.label) nodus_headless_set_module_paused(s.canvas, s.module, 0);
    }
}

extern "C" int32_t nodus_headless_save_file(NodusHeadlessGraph* g, const char* path) {
    if (!g || !g->ctx || !path) return 0;
    let_go(g);
    end_tuning_hold(g);                                      // asked for again a few seconds later, if it is still wanted
    if (g->policy_trial && !end_policy_trial(g)) return 0;   // a change nobody kept is not saved
    // Collect trailer state first so a refusal leaves no file behind.
    struct OutPort { const std::string* name; const PortBinding* pb; int32_t is_output; };
    std::vector<OutPort> ports;
    for (const auto& kv : g->input_ports) ports.push_back({&kv.first, &kv.second, 0});
    for (const auto& kv : g->output_ports) ports.push_back({&kv.first, &kv.second, 1});
    std::sort(ports.begin(), ports.end(), [](const OutPort& l, const OutPort& r) {
        return l.pb->declaration_order < r.pb->declaration_order;
    });
    std::ostringstream trailer;
    const int32_t module_count = nodus_headless_get_module_count(g);
    for (int32_t module = 0; module < module_count; ++module) {
        int32_t exec = -1;
        int32_t stack = 2;
        if (!nodus_headless_get_module_exec_mode(g, module, &exec) ||
            !nodus_headless_get_module_stack_contract(g, module, &stack)) return 0;
        trailer << "MODULE_POLICY " << module << " " << exec << " " << stack << "\n";
        int32_t loopback = 0;
        if (!nodus_headless_get_module_stack_loopback(g, module, &loopback)) return 0;
        if (loopback) trailer << "MODULE_STACK_LOOPBACK " << module << " 1\n";
        {
            const int count = gp_canvas_list_module_port_empty(g->ctx, module, nullptr, nullptr, 0);
            if (count < 0) return 0;
            std::vector<int> contacts(static_cast<size_t>(count)), settings(static_cast<size_t>(count));
            if (count) gp_canvas_list_module_port_empty(g->ctx, module, contacts.data(), settings.data(), count);
            for (int k = 0; k < count; ++k)
                trailer << "MODULE_PORT_EMPTY " << module << " " << contacts[static_cast<size_t>(k)] << " "
                        << settings[static_cast<size_t>(k)] << "\n";
        }
        NodusHeadlessLoopbackPolicy lbp{};
        if (!nodus_headless_get_module_loopback_policy(g, module, &lbp)) return 0;
        if (lbp.order || lbp.wait || lbp.expire_ticks || lbp.expire_seconds > 0.0) {
            std::ostringstream secs;
            secs.precision(17);
            secs << lbp.expire_seconds;
            trailer << "MODULE_LOOPBACK_POLICY " << module << " " << lbp.order << " " << lbp.wait << " " << lbp.expire_ticks
                    << " " << secs.str() << "\n";
        }
        int32_t addressed = 0;
        if (!nodus_headless_get_module_stack_addressed(g, module, &addressed)) return 0;
        if (addressed) {
            trailer << "MODULE_STACK_ADDRESSED " << module << " 1\n";
            if (const auto set = g->row_address_set.find(module); set != g->row_address_set.end())
                for (const auto& [r, a] : set->second) trailer << "MODULE_ROW_ADDRESS " << module << " " << r << " " << a << "\n";
        }
        if (const auto id = g->module_identity.find(module); id != g->module_identity.end()) {
            trailer << "MODULE_IDENTITY " << module << " " << std::quoted(id->second) << "\n";
        }
        int32_t empty_input = 0;
        if (!nodus_headless_get_module_empty_input(g, module, &empty_input)) return 0;
        if (empty_input) trailer << "MODULE_EMPTY_INPUT " << module << " " << empty_input << "\n";
        int32_t guard = 0, free_clock = 0;
        if (gp_canvas_get_module_guard(g->ctx, module, &guard, nullptr) && guard) trailer << "MODULE_GUARD " << module << " " << guard << "\n";
        if (int32_t batch = 0; gp_canvas_get_module_batch(g->ctx, module, &batch) && batch) trailer << "MODULE_BATCH " << module << " " << batch << "\n";
        if (int32_t level = 0, budget = 0; gp_canvas_get_module_stress(g->ctx, module, &level, &budget) && (level || budget)) trailer << "MODULE_STRESS " << module << " " << level << " " << budget << "\n";
        for (int32_t row = 0, rows = nodus_headless_get_module_row_count(g, module); row < rows; ++row)
            if (gp_canvas_module_row_apart(g->ctx, module, row)) trailer << "ROW_APART " << module << " " << row << "\n";
        if (nodus::instance_policy::CapsulePolicy p; gp_canvas_get_module_capsule(g->ctx, module, &p)) {
            const auto was = *nodus::row_capsule_before(static_cast<ITool*>(gp_canvas_module_row_tool(g->ctx, module, 0)));
            trailer << "MODULE_CAPSULE " << module << " " << p.fast_ms << " " << p.slow_ms << " " << p.idle_ms << " " << p.awake << " " << (p.state == p.dormant) << " " << was.mode << " " << was.clock << "\n";
        }
        if (!nodus_headless_get_module_free_clock(g, module, &free_clock)) return 0;
        if (free_clock) trailer << "MODULE_FREE_CLOCK " << module << " " << free_clock << "\n";
        int32_t needed = 0;
        nodus_headless_get_module_class(g, module, nullptr, 0, &needed);
        if (needed > 1) {
            std::string text(static_cast<size_t>(needed), '\0');
            if (!nodus_headless_get_module_class(g, module, text.data(), needed, &needed)) return 0;
            std::istringstream lines(text.c_str());
            std::string line;
            std::getline(lines, line);                                   // nodus.table-class.v1
            while (std::getline(lines, line)) {
                if (line.rfind("class ", 0) == 0) trailer << "MODULE_CLASS " << module << " " << line.substr(6) << "\n";
                else if (line.rfind("field ", 0) == 0) trailer << "MODULE_CLASS_FIELD " << module << " " << line.substr(6) << "\n";
            }
            // The object's values: every field that is not all zero (an object is zeroed when it is made).
            nodus::TableClass cls;
            std::string error;
            if (nodus::parse_table_class(std::string(text.c_str()), &cls, &error)) {
                static const char digits[] = "0123456789abcdef";
                for (const auto& field : cls.fields) {
                    uint64_t count = 0;
                    const char* storage = nullptr;
                    const auto* data = static_cast<const uint8_t*>(
                        nodus_headless_module_object_field(g, module, field.name.c_str(), &count, &storage));
                    const uint64_t bytes = storage ? count * nodus::table_storage_itemsize(storage) : 0;
                    if (!data || !bytes || std::all_of(data, data + bytes, [](uint8_t v) { return v == 0; })) continue;
                    std::string hex(bytes * 2, '0');
                    for (uint64_t b = 0; b < bytes; ++b) { hex[2 * b] = digits[data[b] >> 4]; hex[2 * b + 1] = digits[data[b] & 15]; }
                    trailer << "MODULE_OBJECT_FIELD " << module << " " << std::quoted(field.name) << " " << hex << "\n";
                }
            }
        }
    }
    for (const auto& e : g->edges) {
        if (!e.configured) continue;
        NodusHeadlessFifoConfig c{};
        if (!read_table_edge_config(g->table, e.table_edge_idx, &c)) {
            std::fprintf(stderr, "nodus_headless_save_file: cannot read FIFO config for edge %d %d %d %d\n",
                         e.desc.a_module, e.desc.a_contact_idx, e.desc.b_module, e.desc.b_contact_idx);
            return 0;
        }
        trailer << "EDGE_FIFO " << e.desc.a_module << " " << e.desc.a_contact_idx << " "
                << e.desc.b_module << " " << e.desc.b_contact_idx << " ";
        write_config_fields(trailer, c);
        trailer << "\n";
        int32_t delay = 0;
        const int32_t canvas_edge_idx = gp_canvas_find_edge(g->ctx, &e.desc);
        if (canvas_edge_idx >= 0 && gp_canvas_get_edge_delay(g->ctx, canvas_edge_idx, &delay) && delay > 0)
            trailer << "EDGE_DELAY " << e.desc.a_module << " " << e.desc.a_contact_idx << " "
                    << e.desc.b_module << " " << e.desc.b_contact_idx << " " << delay << "\n";
        NodusCableContract contract{};
        char text[512] = {};
        const auto index = static_cast<int32_t>(&e - g->edges.data());
        if (!nodus_headless_get_edge_contract(g, index, &contract) ||
            nodus_cable_contract_format(&contract, text, sizeof(text)) < 0) {
            std::fprintf(stderr, "nodus_headless_save_file: cannot read the contract of edge %d %d %d %d\n",
                         e.desc.a_module, e.desc.a_contact_idx, e.desc.b_module, e.desc.b_contact_idx);
            return 0;
        }
        trailer << "EDGE_CONTRACT " << e.desc.a_module << " " << e.desc.a_contact_idx << " "
                << e.desc.b_module << " " << e.desc.b_contact_idx << " " << text << "\n";
    }
    if (int workers = 0; gp_canvas_get_parallel_worker_limit(g->ctx, &workers) && workers) trailer << "WORKERS " << workers << "\n";
    // The wires between canvases belong to the top of the tree, so the top's file holds them, by their ends' places.
    if (!nodus_headless_canvas_parent(g, nullptr, nullptr)) {
        const int32_t wires = nodus_headless_wire_count(g);
        for (int32_t w = 0; w < wires; ++w) {
            NodusHeadlessGraph* from = nullptr;
            NodusHeadlessGraph* to = nullptr;
            int32_t fm = -1, fc = -1, tm = -1, tc = -1;
            NodusCableContract contract{};
            char from_place[512] = {}, to_place[512] = {}, text[512] = {};
            if (!nodus_headless_wire_ends(g, w, &from, &fm, &fc, &to, &tm, &tc)) continue;   // a wire taken out
            if (nodus_headless_place_of(from, fm, from_place, sizeof(from_place)) < 0 ||
                nodus_headless_place_of(to, tm, to_place, sizeof(to_place)) < 0 ||
                !nodus_headless_get_wire_contract(g, w, &contract) ||
                nodus_cable_contract_format(&contract, text, sizeof(text)) < 0) {
                std::fprintf(stderr, "nodus_headless_save_file: cannot record wire %d\n", w);
                return 0;
            }
            trailer << "TREE_WIRE " << std::quoted(std::string(from_place)) << " " << fc << " "
                    << std::quoted(std::string(to_place)) << " " << tc << " " << text << "\n";
        }
        for (const auto& link : g->clock_links) trailer << "CLOCK_LINK " << std::quoted(link.place) << " " << link.contact << "\n";
        for (const auto& [at, value] : g->policy_built)
            trailer << "BUILT_SETTING " << std::get<0>(at) << " " << std::quoted(std::get<1>(at)) << " " << std::get<2>(at) << " "
                    << std::quoted(std::get<3>(at)) << " " << std::get<4>(at) << " " << value << "\n";
        if (const auto &p = g->capsule_periods, &made = nodus::kCapsuleAsMade; p.fast_ms != made.fast_ms || p.slow_ms != made.slow_ms || p.idle_ms != made.idle_ms)
            trailer << "CAPSULE_PERIODS " << p.fast_ms << " " << p.slow_ms << " " << p.idle_ms << "\n";
        for (const auto& [name, profile] : g->run_profiles) {
            const auto bytes = nodus::graph_policy::encode(profile);
            static constexpr char digits[] = "0123456789abcdef";
            std::string hex(bytes.size() * 2, '0');
            for (size_t i = 0; i < bytes.size(); ++i) {
                hex[2 * i] = digits[bytes[i] >> 4];
                hex[2 * i + 1] = digits[bytes[i] & 15];
            }
            trailer << "RUN_PROFILE " << std::quoted(name) << " " << hex << "\n";
        }
    }
    for (const auto& p : ports) {
        if (p.name->find_first_of("\r\n") != std::string::npos) {
            std::fprintf(stderr, "nodus_headless_save_file: port name contains a newline; refusing to save\n");
            return 0;
        }
        NodusHeadlessFifoConfig c{};
        if (!read_table_edge_config(g->table, p.pb->edge_idx, &c)) {
            std::fprintf(stderr, "nodus_headless_save_file: cannot read FIFO config for port %s\n",
                         p.name->c_str());
            return 0;
        }
        trailer << "PORT " << (p.is_output ? "out" : "in") << " " << p.pb->module_idx << " "
                << p.pb->row_idx << " " << p.pb->start_at_head << " " << p.pb->declaration_order << " ";
        write_config_fields(trailer, c);
        trailer << " " << *p.name << "\n";
    }
    // A copy of the instance (nodus_headless_copy.inl) is another process: this one's contract ports, links and hub offers
    // are not its.
    bool for_copy = false;
    for (const NodusHeadlessGraph* over = g; over; over = over->parent) for_copy = over->saving_copy;
    if (!for_copy) {
        g->contract_ports.write_trailer(trailer);
        for (const auto& r : g->link_dials)
            trailer << "LINK_DIAL " << r.id << " " << r.transport << " " << r.host << " " << r.port << " " << r.name << " " << r.key_file << "\n";
        for (const auto& r : g->link_cables) trailer << "LINK_CABLE " << r.hub << " " << r.id << " " << r.offered << "\n";
        for (const auto& r : g->link_offers)
            trailer << "LINK_OFFER " << r.hub << " " << r.id << " " << r.transport << " " << r.host << " " << r.port << "\n";
        for (const auto& r : g->link_offers_waiting)
            trailer << "LINK_OFFER " << r.hub << " " << r.id << " " << r.transport << " " << r.host << " " << r.port << "\n";
        const auto options = [&](const std::string& id) {        // only what is not as built
            nodus::link::LinkOptions o;
            nodus::link::EndpointReport r;
            const nodus::link::EndpointReport built;
            if (!nodus::link::link_options(id, &o) || !nodus::link::link_endpoint_report(id, &r)) return;
            if (o.pack == -1 && o.repair == -1 && !o.seal && r.buffer_out == built.buffer_out && r.buffer_in == built.buffer_in) return;
            trailer << "LINK_OPTIONS " << id << " " << o.pack << " " << o.repair << " " << o.seal << " " << r.buffer_out << " " << r.buffer_in << "\n";
        };
        for (const auto& r : g->link_dials) options(r.id);
        for (const auto& r : g->link_cables) options(r.id);
        for (const auto& r : g->link_hosts) options(r.id);
        for (const auto& r : g->link_hosts)   // the key stays in its file; the record names the file
            trailer << "LINK_HOST " << r.id << " " << r.name << " " << r.port << " " << r.flags << " " << r.key_file << "\n";
    }
    // The contract pairs this canvas's rows are: a row "<prefix>.market" or "<prefix>.worker" is the process-owned
    // pair of that prefix (contract_negotiator_registry.h). CONTRACT_PAIR names its capacity and loan length, and a
    // load acquires it before the body, so those rows are made. (A compile host on the pair is the process's.)
    {
        std::set<std::string> pairs;
        for (int32_t module = 0; module < module_count; ++module)
            for (int32_t row = 0, rows = nodus_headless_get_module_row_count(g, module); row < rows; ++row) {
                GP_CanvasModuleRowInfo info{};
                char id[512] = {};
                if (!nodus_headless_get_module_row(g, module, row, &info, id, sizeof(id))) continue;
                const std::string tool(id);
                for (const char* suffix : {".market", ".worker"}) {
                    const std::string s(suffix);
                    if (tool.size() > s.size() && tool.compare(tool.size() - s.size(), s.size(), s) == 0)
                        pairs.insert(tool.substr(0, tool.size() - s.size()));
                }
            }
        for (const auto& prefix : pairs)
            if (const auto* n = nodus::contracts::find(prefix))
                trailer << "CONTRACT_PAIR " << prefix << " " << n->capacity() << " " << n->loan_ticks() << "\n";
    }
    // Written beside the file and put in its place only when it is whole: a save that is refused or fails part way
    // leaves the file that was there, and it still loads.
    const std::string writing = std::string(path) + ".saving";
    const auto give_up = [&](const char* why) {
        std::error_code e;
        std::filesystem::remove(writing, e);
        std::fprintf(stderr, "nodus_headless_save_file: %s; %s is left as it was\n", why, path);
        return 0;
    };
    {
        ScopedModuleRoot root(g->ctx, std::string(path) + ".modules", true);
        if (!gp_canvas_save_to_file(g->ctx, writing.c_str())) return give_up("the canvas could not be written");
    }
    if (const std::string text = trailer.str(); !text.empty()) {
        std::ofstream ofs(writing, std::ios::binary | std::ios::app);
        // Leading blank line guarantees the trailer starts on its own line; the
        // canvas loader skips empty lines.
        if (ofs) ofs << "\n" << text;
        ofs.flush();
        if (!ofs) return give_up("its trailer could not be written");
    }
    // A virus scanner opens a file just written, or the one before it, for a moment: that is waited out. What is
    // written is whole, so if it never gets its place it stays beside the old one.
    std::error_code moved;
    for (int tries = 0; tries < 100; ++tries) {
        std::filesystem::rename(writing, path, moved);
        if (!moved) return 1;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    std::fprintf(stderr, "nodus_headless_save_file: the new file could not take its place (%s); %s is left as it was, and the new one is %s\n",
                 moved.message().c_str(), path, writing.c_str());
    return 0;
}

extern "C" int32_t nodus_headless_export_module_to_root(
    NodusHeadlessGraph* g, int32_t module_idx, const char* output_root) {
    if (!g || !g->ctx || !output_root || !*output_root) return 0;
    return gp_canvas_export_module_to_root(g->ctx, module_idx, output_root);
}

extern "C" int32_t nodus_headless_add_module(NodusHeadlessGraph* g, const GP_CanvasModuleDesc* desc) {
    if (!g || !g->ctx || !desc) return -1;
    const WorkersStand still(g);
    return gp_canvas_add_module(g->ctx, desc);
}

extern "C" int32_t nodus_headless_get_module_count(NodusHeadlessGraph* g) {
    if (!g || !g->ctx) return -1;
    return gp_canvas_get_module_count(g->ctx);
}

extern "C" int32_t nodus_headless_get_module_desc(
    NodusHeadlessGraph* g, int32_t module_idx, GP_CanvasModuleDesc* out_desc) {
    if (!g || !g->ctx) return 0;
    return gp_canvas_get_module_desc(g->ctx, module_idx, out_desc);
}

extern "C" int32_t nodus_headless_set_module_desc(
    NodusHeadlessGraph* g, int32_t module_idx, const GP_CanvasModuleDesc* desc) {
    if (!g || !g->ctx) return 0;
    return gp_canvas_set_module_desc(g->ctx, module_idx, desc);
}

extern "C" int32_t nodus_headless_bind_builtin_tool(NodusHeadlessGraph* g, int32_t module_idx, int32_t tool_kind) {
    if (!g || !g->ctx) return -1;
    return gp_canvas_bind_builtin_tool(g->ctx, module_idx, tool_kind);
}

extern "C" int32_t nodus_headless_bind_plugin_tool(NodusHeadlessGraph* g, int32_t module_idx, const char* plugin_id) {
    if (!g || !g->ctx) return -1;
    return gp_canvas_bind_plugin_tool(g->ctx, module_idx, plugin_id);
}

static int32_t refresh_row_addresses(NodusHeadlessGraph* g, int32_t module);

extern "C" int32_t nodus_headless_set_module_rows(
    NodusHeadlessGraph* g, int32_t module_idx,
    const GP_CanvasModuleRowDesc* rows, int32_t row_count) {
    if (!g || !g->ctx) return 0;
    const WorkersStand still(g);
    if (!gp_canvas_set_module_rows(g->ctx, module_idx, rows, row_count)) return 0;
    return refresh_row_addresses(g, module_idx);
}

extern "C" int32_t nodus_headless_get_module_row_count(
    NodusHeadlessGraph* g, int32_t module_idx) {
    if (!g || !g->ctx) return -1;
    return gp_canvas_get_module_row_count(g->ctx, module_idx);
}

extern "C" int32_t nodus_headless_get_module_row(
    NodusHeadlessGraph* g, int32_t module_idx, int32_t row_idx,
    GP_CanvasModuleRowInfo* out_info, char* plugin_id,
    int32_t plugin_id_capacity) {
    if (!g || !g->ctx) return 0;
    return gp_canvas_get_module_row(
        g->ctx, module_idx, row_idx, out_info, plugin_id, plugin_id_capacity);
}

extern "C" int32_t nodus_headless_set_module_stack_contract(
    NodusHeadlessGraph* g, int32_t module_idx, int32_t contract) {
    if (!g || !g->ctx) return 0;
    return gp_canvas_set_module_stack_contract(g->ctx, module_idx, contract);
}

extern "C" int32_t nodus_headless_get_module_stack_contract(
    NodusHeadlessGraph* g, int32_t module_idx, int32_t* out_contract) {
    if (!g || !g->ctx) return 0;
    return gp_canvas_get_module_stack_contract(g->ctx, module_idx, out_contract);
}

extern "C" int32_t nodus_headless_set_module_empty_input(NodusHeadlessGraph* g, int32_t module_idx, int32_t policy) {
    if (!g || !g->ctx) return 0;
    return gp_canvas_set_module_empty_input(g->ctx, module_idx, policy);
}

extern "C" int32_t nodus_headless_get_module_empty_input(NodusHeadlessGraph* g, int32_t module_idx, int32_t* out_policy) {
    if (!g || !g->ctx) return 0;
    return gp_canvas_get_module_empty_input(g->ctx, module_idx, out_policy);
}

extern "C" int32_t nodus_headless_set_module_free_clock(NodusHeadlessGraph* g, int32_t module_idx, int32_t clock) {
    if (g && clock < 0) { auto* top = g; while (top->parent) top = top->parent; top->linked_epoch = ~0ull; }
    return g && g->ctx ? gp_canvas_set_module_free_clock(g->ctx, module_idx, clock) : 0;
}

extern "C" int32_t nodus_headless_get_module_free_clock(NodusHeadlessGraph* g, int32_t module_idx, int32_t* out_clock) {
    int clock = 0;
    if (!g || !g->ctx || !out_clock || !gp_canvas_get_module_free_clock(g->ctx, module_idx, &clock)) return 0;
    *out_clock = clock;
    return 1;
}

extern "C" int32_t nodus_headless_set_edge_delay(NodusHeadlessGraph* g, int32_t canvas_edge_idx, int32_t frames) {
    if (!g || !g->ctx) return 0;
    return gp_canvas_set_edge_delay(g->ctx, canvas_edge_idx, frames);
}

// One row's guard goes with it.
template <class To> static void guard_moves(NodusHeadlessGraph* g, int32_t module, To to) {
    int32_t guard = 0;
    if (gp_canvas_get_module_guard(g->ctx, module, &guard, nullptr) && guard >= nodus::kGuardRow)
        gp_canvas_set_module_guard(g->ctx, module, nodus::kGuardRow + to(guard - nodus::kGuardRow));
}
static int32_t move_row_impl(NodusHeadlessGraph* g, int32_t module, int32_t from, int32_t to, char* error,
                             int32_t error_capacity, bool through_io);
extern "C" int32_t nodus_headless_move_row(NodusHeadlessGraph* g, int32_t module, int32_t from, int32_t to, char* error,
                                           int32_t error_capacity) {
    return move_row_impl(g, module, from, to, error, error_capacity, false);
}
static int32_t move_row_impl(NodusHeadlessGraph* g, int32_t module, int32_t from, int32_t to, char* error,
                             int32_t error_capacity, bool through_io) {
    auto fail = [&](const std::string& why) {
        if (error && error_capacity > 0) std::snprintf(error, static_cast<size_t>(error_capacity), "%s", why.c_str());
        return 0;
    };
    if (!g || !g->ctx) return fail("no canvas");
    const int32_t rows = nodus_headless_get_module_row_count(g, module);
    if (from < 0 || to < 0 || from >= rows || to >= rows) return fail("no such row");
    if (from == to) return 1;
    const int lo = std::min(from, to), hi = std::max(from, to);
    // Where each shifted row goes.
    auto moved = [&](int row) {
        if (row == from) return to;
        if (from < to && row > from && row <= to) return row - 1;
        if (from > to && row >= to && row < from) return row + 1;
        return row;
    };
    auto shifted = [&](int contact, int* row, int* port) {
        return gp_canvas_row_port_of(contact, rows, row, port) && *row >= lo && *row <= hi;
    };
    int row = 0, port = 0;
    if (hi + 1 == rows && gp_canvas_module_row_port_count(g->ctx, module, hi) > GP_CANVAS_ROW_PORT_STRIDE) return fail("the last row has more ports than a row before the last may have");
    for (int r = lo; r <= hi; ++r)
        for (int p = 0; p < GP_CANVAS_ROW_PORT_STRIDE; ++p)
            for (int writer : {0, 1})
                if (gp_canvas_find_tree_wire(g->ctx, module,
                                             GP_CANVAS_ROW_PORT_CONTACT_BASE + r * GP_CANVAS_ROW_PORT_STRIDE + p, writer,
                                             nullptr, nullptr))
                    return fail("row " + std::to_string(r) + " port " + std::to_string(p) +
                                " has a direct wire to another canvas: unplug it first");
    struct Laid { GP_CanvasEdgeDesc desc; int32_t type; NodusCableContract contract; bool has_contract; };
    std::vector<Laid> laid;
    std::vector<int32_t> cut;
    const int32_t edges = nodus_headless_get_edge_count(g);
    for (int32_t e = 0; e < edges; ++e) {
        GP_CanvasEdgeDesc d{};
        int32_t type = 0;
        if (!nodus_headless_get_edge(g, e, &d, &type)) continue;
        const bool a = d.a_module == module && shifted(d.a_contact_idx, &row, &port);
        const bool b = d.b_module == module && shifted(d.b_contact_idx, &row, &port);
        if (!a && !b) continue;
        Laid l{d, type, {}, false};
        l.has_contract = nodus_headless_get_edge_contract(g, e, &l.contract) != 0;
        laid.push_back(l);
        cut.push_back(e);
    }
    for (auto it = cut.rbegin(); it != cut.rend(); ++it)
        if (!nodus_headless_remove_edge(g, *it)) return fail("cannot unplug edge " + std::to_string(*it));
    if (!gp_canvas_move_module_row_ex(g->ctx, module, from, to, through_io ? 1 : 0))
        return fail("only Tool rows move, past no Input or Output row");
    guard_moves(g, module, moved);
    auto renumber = [&](int contact) {
        int r = 0, p = 0;
        if (!shifted(contact, &r, &p)) return contact;
        return GP_CANVAS_ROW_PORT_CONTACT_BASE + moved(r) * GP_CANVAS_ROW_PORT_STRIDE + p;
    };
    std::string lost;
    for (auto& l : laid) {
        if (l.desc.a_module == module) l.desc.a_contact_idx = renumber(l.desc.a_contact_idx);
        if (l.desc.b_module == module) l.desc.b_contact_idx = renumber(l.desc.b_contact_idx);
        const int32_t e = nodus_headless_add_edge(g, &l.desc, l.type);
        if (e < 0 || (l.has_contract && !nodus_headless_set_edge_contract(g, e, &l.contract)))
            lost += (lost.empty() ? "" : ", ") + std::to_string(l.desc.a_module) + ":" + std::to_string(l.desc.a_contact_idx);
    }
    if (const auto set = g->row_address_set.find(module); set != g->row_address_set.end()) {   // set by hand: with its row
        std::map<int32_t, uint64_t> with;
        for (const auto& [r, a] : set->second) with[moved(r)] = a;
        set->second = std::move(with);
    }
    refresh_row_addresses(g, module);
    if (!lost.empty()) return fail("moved, but cables not re-laid: " + lost);
    return 1;
}

extern "C" int32_t nodus_headless_insert_row(NodusHeadlessGraph* g, int32_t module, int32_t row, const char* plugin_id,
                                             char* error, int32_t error_capacity) {
    auto fail = [&](const char* why) {
        if (error && error_capacity > 0) std::snprintf(error, static_cast<size_t>(error_capacity), "%s", why);
        return -1;
    };
    if (!g || !g->ctx || !plugin_id) return fail("no canvas");
    const int32_t rows = nodus_headless_get_module_row_count(g, module);
    if (row < 0 || row > rows) return fail("no such place");
    if (!tool_registry_global().find(plugin_id)) return fail("no such row tool");
    const int32_t at = gp_canvas_module_push_plugin_row(g->ctx, module, plugin_id);
    if (at < 0) return fail("the row did not mount");
    if (at == row) { refresh_row_addresses(g, module); return row; }
    if (move_row_impl(g, module, at, row, error, error_capacity, true)) return row;
    gp_canvas_remove_module_row(g->ctx, module, at);
    return -1;
}

extern "C" int32_t nodus_headless_remove_row(NodusHeadlessGraph* g, int32_t module, int32_t row, char* error,
                                             int32_t error_capacity) {
    auto fail = [&](const std::string& why) {
        if (error && error_capacity > 0) std::snprintf(error, static_cast<size_t>(error_capacity), "%s", why.c_str());
        return 0;
    };
    if (!g || !g->ctx) return fail("no canvas");
    const int32_t rows = nodus_headless_get_module_row_count(g, module);
    if (row < 0 || row >= rows) return fail("no such row");
    // A contact on a row port of this table at or after `row`: its row and port.
    auto at = [&](int contact, int* r, int* p) {
        return gp_canvas_row_port_of(contact, rows, r, p) && *r >= row;
    };
    auto up = [&](int contact) {
        int r = 0, p = 0;
        if (!at(contact, &r, &p)) return contact;
        return GP_CANVAS_ROW_PORT_CONTACT_BASE + (r - 1) * GP_CANVAS_ROW_PORT_STRIDE + p;
    };
    // Direct wires to another canvas: the removed row's are unplugged, a later row's re-bound one row up.
    struct Wire { int contact; int writer; GP_TableContext* table; int edge; };
    std::vector<Wire> wires;
    for (int r = row; r < rows; ++r)
        for (int p = 0, ports = std::max(GP_CANVAS_ROW_PORT_STRIDE, gp_canvas_module_row_port_count(g->ctx, module, r)); p < ports; ++p)
            for (int writer : {0, 1}) {
                const int contact = GP_CANVAS_ROW_PORT_CONTACT_BASE + r * GP_CANVAS_ROW_PORT_STRIDE + p;
                GP_TableContext* table = nullptr;
                int edge = -1;
                while (gp_canvas_find_tree_wire(g->ctx, module, contact, writer, &table, &edge)) {
                    gp_canvas_remove_tree_wire(g->ctx, table, edge);
                    if (r > row) wires.push_back({up(contact), writer, table, edge});
                }
            }
    struct Laid { GP_CanvasEdgeDesc desc; int32_t type; NodusCableContract contract; bool has_contract; };
    std::vector<Laid> laid;
    std::vector<int32_t> cut;
    const int32_t edges = nodus_headless_get_edge_count(g);
    for (int32_t e = 0; e < edges; ++e) {
        GP_CanvasEdgeDesc d{};
        int32_t type = 0;
        if (!nodus_headless_get_edge(g, e, &d, &type)) continue;
        int ra = -1, rb = -1, p = 0;
        const bool a = d.a_module == module && at(d.a_contact_idx, &ra, &p);
        const bool b = d.b_module == module && at(d.b_contact_idx, &rb, &p);
        if (!a && !b) continue;
        cut.push_back(e);
        if (ra == row || rb == row) continue;   // plugged into the removed row: unplugged
        Laid l{d, type, {}, false};
        l.has_contract = nodus_headless_get_edge_contract(g, e, &l.contract) != 0;
        laid.push_back(l);
    }
    for (auto it = cut.rbegin(); it != cut.rend(); ++it)
        if (!nodus_headless_remove_edge(g, *it)) return fail("cannot unplug edge " + std::to_string(*it));
    if (!gp_canvas_remove_module_row(g->ctx, module, row)) return fail("only a Tool row is removed");
    std::string lost;
    for (auto& l : laid) {
        if (l.desc.a_module == module) l.desc.a_contact_idx = up(l.desc.a_contact_idx);
        if (l.desc.b_module == module) l.desc.b_contact_idx = up(l.desc.b_contact_idx);
        const int32_t e = nodus_headless_add_edge(g, &l.desc, l.type);
        if (e < 0 || (l.has_contract && !nodus_headless_set_edge_contract(g, e, &l.contract)))
            lost += (lost.empty() ? "" : ", ") + std::to_string(l.desc.a_module) + ":" + std::to_string(l.desc.a_contact_idx);
    }
    for (const auto& w : wires)
        if (!gp_canvas_add_tree_wire(g->ctx, module, w.contact, w.writer, w.table, w.edge))
            lost += (lost.empty() ? "" : ", ") + std::string("wire at ") + std::to_string(w.contact);
    if (const auto set = g->row_address_set.find(module); set != g->row_address_set.end()) {
        std::map<int32_t, uint64_t> with;
        for (const auto& [r, a] : set->second) if (r != row) with[r > row ? r - 1 : r] = a;
        set->second = std::move(with);
    }
    refresh_row_addresses(g, module);
    if (!lost.empty()) return fail("removed, but cables not re-laid: " + lost);
    return 1;
}

extern "C" int32_t nodus_headless_add_rack(NodusHeadlessGraph* g, const char* identity, int32_t machines,
                                           const char* unpack_id, const char* canvas_row_id, const char* pack_id) {
    if (!g || !g->ctx || !identity || !*identity || machines < 0 || machines > 252 || !unpack_id || !canvas_row_id ||
        !pack_id) return -1;
    for (const char* id : {unpack_id, canvas_row_id, pack_id})
        if (!tool_registry_global().find(id)) return -1;   // a rack's rows are all registered before it is made
    GP_CanvasModuleDesc desc{};
    const int32_t count = nodus_headless_get_module_count(g);
    desc.x = 28 + 450 * (count % 2);
    desc.y = 112 + 350 * (count / 2);
    desc.w = 420;
    desc.h = 320;
    std::snprintf(desc.label, sizeof(desc.label), "%s", identity);
    const int32_t rack = nodus_headless_add_module(g, &desc);
    if (rack < 0) return -1;
    std::vector<GP_CanvasModuleRowDesc> rows;
    rows.push_back({0, 0, 1, 0, nullptr});                     // RING IN
    rows.push_back({1, 0, 0, 1, unpack_id});
    for (int32_t k = 0; k < machines; ++k) rows.push_back({1, 0, 0, 1, canvas_row_id});
    // The rack's ring controller, when that row is registered: after the machines, before the pack (ring_controller.cpp).
    const bool controlled = tool_registry_global().find("ring_controller") != nullptr;
    if (controlled) rows.push_back({1, 0, 0, 1, "ring_controller"});
    rows.push_back({1, 0, 0, 1, pack_id});
    rows.push_back({2, 0, 1, 0, nullptr});                     // RING OUT
    if (!nodus_headless_set_module_identity(g, rack, identity) ||
        !nodus_headless_set_module_rows(g, rack, rows.data(), static_cast<int32_t>(rows.size())) ||
        !nodus_headless_set_module_stack_contract(g, rack, 1) ||
        !nodus_headless_set_port_empty(g, rack, 0, nodus::kPortEmptySkip))
        return -1;
    if (controlled) {
        // Addressed, so a request addressed to the controller is delivered to it; its hooks to this canvas's hook port
        // and the results back; the rack's table in its state, for requests that name the rack as table -1.
        const int32_t row = 2 + machines;
        const std::string hook = std::string(identity) + ".hooks";
        const int32_t contact = nodus_headless_declare_canvas_port(g, hook.c_str(), 2, 0);
        const int32_t root = nodus_headless_canvas_root_module(g);
        const uint32_t head[2] = {0x31544352u, 1};
        uint8_t state[12];
        std::memcpy(state, head, sizeof(head));
        std::memcpy(state + sizeof(head), &rack, sizeof(rack));
        const NodusHeadlessFifoConfig fifo{8, 8, 0, nodus_headless_abstract_tensor_type_id(), 2, 0, 0};
        const int32_t port = GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE;
        const GP_CanvasEdgeDesc out{rack, port + 0, root, contact}, back{root, contact, rack, port + 1};
        // An answer addressed to a machine leaves by RING OUT and comes to it on the next turn: the pack takes it along.
        if (contact < 0 || root < 0 || !nodus_headless_set_module_stack_addressed(g, rack, 1) ||
            !nodus_headless_set_row_address(g, rack, row + 1, nodus::kStackEveryAddress) ||
            !nodus_headless_set_row_state(g, rack, row, state, sizeof(state)))
            return -1;
        const int32_t e1 = nodus_headless_add_edge(g, &out, 0), e2 = nodus_headless_add_edge(g, &back, 0);
        if (e1 < 0 || e2 < 0 || !nodus_headless_configure_edge_fifo(g, e1, &fifo) ||
            !nodus_headless_configure_edge_fifo(g, e2, &fifo))
            return -1;
    }
    return rack;
}

extern "C" int32_t nodus_headless_add_rack_machine(NodusHeadlessGraph* g, int32_t rack, const char* canvas_row_id,
                                                   char* error, int32_t error_capacity) {
    auto fail = [&](const char* why) {
        if (error && error_capacity > 0) std::snprintf(error, static_cast<size_t>(error_capacity), "%s", why);
        return -1;
    };
    if (!g || !g->ctx || !canvas_row_id) return fail("no canvas");
    const int32_t rows = nodus_headless_get_module_row_count(g, rack);
    if (rows < 4) return fail("not a rack");
    // RING IN | unpack | machines | [ring controller] | pack | RING OUT: the controller is there when the rack is addressed.
    const bool controlled = nodus_headless_get_module_row_addresses(g, rack, nullptr, 0, nullptr) >= 0;
    const int32_t at = rows - 2 - (controlled ? 1 : 0);
    if (gp_canvas_module_push_plugin_row(g->ctx, rack, canvas_row_id) < 0) return fail("the canvas row did not mount");
    return move_row_impl(g, rack, rows, at, error, error_capacity, true) ? at : -1;
}

extern "C" int32_t nodus_headless_set_port_empty(NodusHeadlessGraph* g, int32_t module, int32_t contact, int32_t setting) {
    if (!g || !g->ctx) return 0;
    return gp_canvas_set_module_port_empty(g->ctx, module, contact, setting);
}

extern "C" int32_t nodus_headless_get_port_empty(NodusHeadlessGraph* g, int32_t module, int32_t contact,
                                                 int32_t* setting, uint64_t* report3) {
    if (!g || !g->ctx) return 0;
    int value = 0;
    if (!gp_canvas_get_module_port_empty(g->ctx, module, contact, &value, report3)) return 0;
    if (setting) *setting = value;
    return 1;
}

extern "C" int32_t nodus_headless_set_edge_on_change(NodusHeadlessGraph* g, int32_t canvas_edge_idx, int32_t on) {
    if (!g || !g->table || canvas_edge_idx < 0 || static_cast<size_t>(canvas_edge_idx) >= g->edges.size() ||
        (on != 0 && on != 1)) return 0;
    const auto& edge = g->edges[static_cast<size_t>(canvas_edge_idx)];
    if (!edge.configured) return 0;   // configuring the FIFO rebuilds it, so on-change is set after
    return gp_table_edge_set_delta_mode(g->table, edge.table_edge_idx, on);
}

extern "C" int32_t nodus_headless_get_edge_delay(NodusHeadlessGraph* g, int32_t canvas_edge_idx, int32_t* out_frames) {
    if (!g || !g->ctx) return 0;
    return gp_canvas_get_edge_delay(g->ctx, canvas_edge_idx, out_frames);
}

extern "C" int32_t nodus_headless_set_module_stack_loopback(
    NodusHeadlessGraph* g, int32_t module_idx, int32_t on) {
    if (!g || !g->ctx) return 0;
    return gp_canvas_set_module_stack_loopback(g->ctx, module_idx, on);
}

extern "C" int32_t nodus_headless_get_module_stack_loopback(
    NodusHeadlessGraph* g, int32_t module_idx, int32_t* out_on) {
    if (!g || !g->ctx) return 0;
    return gp_canvas_get_module_stack_loopback(g->ctx, module_idx, out_on);
}

// An addressed table's row addresses from its place and rows, with those set by hand; its counts start again.
static int32_t refresh_row_addresses(NodusHeadlessGraph* g, int32_t module) {
    if (gp_canvas_get_module_row_addresses(g->ctx, module, nullptr, 0, nullptr) < 0) return 1;   // off
    char place[1024] = {};
    if (nodus_headless_place_of(g, module, place, static_cast<int32_t>(sizeof(place))) < 0) return 0;
    const int32_t rows = nodus_headless_get_module_row_count(g, module);
    std::vector<uint64_t> addresses(static_cast<size_t>(std::max(0, rows)));
    for (int32_t r = 0; r < rows; ++r) addresses[static_cast<size_t>(r)] = nodus::stack_row_address(place, r);
    if (const auto set = g->row_address_set.find(module); set != g->row_address_set.end())
        for (const auto& [r, a] : set->second)
            if (r < rows) addresses[static_cast<size_t>(r)] = a;
    return gp_canvas_set_module_row_addresses(g->ctx, module, addresses.data(), static_cast<int>(addresses.size()));
}

extern "C" int32_t nodus_headless_set_module_loopback_policy(NodusHeadlessGraph* g, int32_t module,
                                                             const NodusHeadlessLoopbackPolicy* p) {
    if (!g || !g->ctx || !p) return 0;
    return gp_canvas_set_module_loopback_policy(g->ctx, module, p->order, p->wait, p->expire_ticks, p->expire_seconds);
}

extern "C" int32_t nodus_headless_get_module_loopback_policy(NodusHeadlessGraph* g, int32_t module,
                                                             NodusHeadlessLoopbackPolicy* out) {
    if (!g || !g->ctx || !out) return 0;
    int order = 0, wait = 0;
    unsigned ticks = 0;
    double seconds = 0.0;
    if (!gp_canvas_get_module_loopback_policy(g->ctx, module, &order, &wait, &ticks, &seconds, nullptr)) return 0;
    out->order = order; out->wait = wait; out->expire_ticks = ticks; out->expire_seconds = seconds;
    return 1;
}

extern "C" int32_t nodus_headless_module_loopback_report(NodusHeadlessGraph* g, int32_t module, uint64_t* out2) {
    if (!g || !g->ctx || !out2) return 0;
    return gp_canvas_get_module_loopback_policy(g->ctx, module, nullptr, nullptr, nullptr, nullptr, out2);
}

extern "C" int32_t nodus_headless_set_module_stack_addressed(NodusHeadlessGraph* g, int32_t module, int32_t on) {
    if (!g || !g->ctx || module < 0 || module >= gp_canvas_get_module_count(g->ctx) || (on != 0 && on != 1)) return 0;
    if (!on) return gp_canvas_set_module_row_addresses(g->ctx, module, nullptr, -1);
    if (gp_canvas_get_module_row_addresses(g->ctx, module, nullptr, 0, nullptr) < 0 &&
        !gp_canvas_set_module_row_addresses(g->ctx, module, nullptr, 0)) return 0;
    return refresh_row_addresses(g, module);
}

extern "C" int32_t nodus_headless_get_module_stack_addressed(NodusHeadlessGraph* g, int32_t module, int32_t* out_on) {
    if (!g || !g->ctx || !out_on || module < 0 || module >= gp_canvas_get_module_count(g->ctx)) return 0;
    *out_on = gp_canvas_get_module_row_addresses(g->ctx, module, nullptr, 0, nullptr) >= 0 ? 1 : 0;
    return 1;
}

extern "C" int32_t nodus_headless_set_row_address(NodusHeadlessGraph* g, int32_t module, int32_t row, uint64_t address) {
    if (!g || !g->ctx || row < 0 || row >= nodus_headless_get_module_row_count(g, module) ||
        address == nodus::kStackBroadcastAddress) return 0;
    if (gp_canvas_get_module_row_addresses(g->ctx, module, nullptr, 0, nullptr) < 0) return 0;   // addressing is off
    auto& set = g->row_address_set[module];
    if (address) set[row] = address;
    else set.erase(row);
    return refresh_row_addresses(g, module);
}

extern "C" uint64_t nodus_headless_row_address(NodusHeadlessGraph* g, int32_t module, int32_t row) {
    if (!g || !g->ctx || row < 0) return 0;
    std::vector<uint64_t> addresses(static_cast<size_t>(std::max(0, nodus_headless_get_module_row_count(g, module))));
    const int n = gp_canvas_get_module_row_addresses(g->ctx, module, addresses.data(), static_cast<int>(addresses.size()), nullptr);
    return row < n ? addresses[static_cast<size_t>(row)] : 0;
}

extern "C" int32_t nodus_headless_module_address_report(NodusHeadlessGraph* g, int32_t module, uint64_t* out4) {
    if (!g || !g->ctx || !out4) return 0;
    return gp_canvas_get_module_row_addresses(g->ctx, module, nullptr, 0, out4) >= 0 ? 1 : 0;
}

extern "C" int32_t nodus_headless_set_module_class(
    NodusHeadlessGraph* g, int32_t module_idx, const char* class_text) {
    if (!g || !g->ctx) return 0;
    return gp_canvas_set_module_class(g->ctx, module_idx, class_text);
}

extern "C" int32_t nodus_headless_get_module_class(
    NodusHeadlessGraph* g, int32_t module_idx, char* out, int32_t capacity, int32_t* out_needed) {
    if (!g || !g->ctx || !out_needed) return 0;
    int needed = 0;
    const int ok = gp_canvas_get_module_class(g->ctx, module_idx, out, capacity, &needed);
    *out_needed = needed;
    return ok;
}

extern "C" void* nodus_headless_module_object_field(
    NodusHeadlessGraph* g, int32_t module_idx, const char* name, uint64_t* out_count, const char** out_storage) {
    if (!g || !g->ctx) return nullptr;
    unsigned long long count = 0;
    void* data = gp_canvas_module_object_field(g->ctx, module_idx, name, &count, out_storage);
    if (data && out_count) *out_count = count;
    return data;
}

extern "C" int32_t nodus_headless_set_module_exec_mode(
    NodusHeadlessGraph* g, int32_t module_idx, int32_t mode) {
    const WorkersStand still(g);
    return g && g->ctx ? gp_canvas_set_module_exec_mode(g->ctx, module_idx, mode) : 0;
}

extern "C" int32_t nodus_headless_get_module_exec_mode(
    NodusHeadlessGraph* g, int32_t module_idx, int32_t* out_mode) {
    return g && g->ctx ? gp_canvas_get_module_exec_mode(g->ctx, module_idx, out_mode) : 0;
}

extern "C" int32_t nodus_headless_set_module_drag(NodusHeadlessGraph* g, int32_t module_idx, int32_t us) {
    return g && g->ctx ? gp_canvas_set_module_drag(g->ctx, module_idx, us) : 0;
}
extern "C" int32_t nodus_headless_set_module_exec_skip_count(NodusHeadlessGraph* g, int32_t module_idx, int32_t count) {
    return g && g->ctx && count >= 0 ? gp_canvas_set_module_exec_skip_count(g->ctx, module_idx, count) : 0;
}
extern "C" int32_t nodus_headless_get_module_exec_skip_count(NodusHeadlessGraph* g, int32_t module_idx,
                                                             int32_t* out_count) {
    int count = 0;
    if (!g || !g->ctx || !out_count || !gp_canvas_get_module_exec_skip_count(g->ctx, module_idx, &count)) return 0;
    *out_count = count;
    return 1;
}
static void canvases_of(NodusHeadlessGraph* g, std::vector<NodusHeadlessGraph*>& out);
// A paused table runs none of its rows, so a canvas one of them holds gets no tick, and neither does anything under
// that canvas. Free tables run between their canvas's ticks and would go on alone: on a pause their workers are stopped
// in every canvas under the table. Nothing remembers that: a canvas starts the Free tables it finds not running on
// its next tick (thread_manager.cpp), and that tick comes when the table runs again. From a thread that runs tables
// the workers cannot be stopped (gp_canvas_suspend_workers), and the pause alone is set.
extern "C" int32_t nodus_headless_set_module_paused(NodusHeadlessGraph* g, int32_t module_idx, int32_t paused) {
    if (!g || !g->ctx || !gp_canvas_set_module_paused(g->ctx, module_idx, paused)) return 0;
    if (!paused) return 1;
    std::vector<NodusHeadlessGraph*> below;
    for (int32_t r = 0, rows = nodus_headless_get_module_row_count(g, module_idx); r < rows; ++r)
        if (auto* held = nodus_headless_row_canvas(g, module_idx, r); held && held != g) canvases_of(held, below);
    for (auto* c : below)
        if (c->ctx && gp_canvas_free_workers_running(c->ctx) && gp_canvas_suspend_workers(c->ctx)) gp_canvas_resume_workers(c->ctx);
    return 1;
}
extern "C" int32_t nodus_headless_free_workers_running(NodusHeadlessGraph* g) {
    return g && g->ctx && gp_canvas_free_workers_running(g->ctx) ? 1 : 0;
}
extern "C" int32_t nodus_headless_get_module_paused(NodusHeadlessGraph* g, int32_t module_idx, int32_t* out_paused) {
    int paused = 0;
    if (!g || !g->ctx || !out_paused || !gp_canvas_get_module_paused(g->ctx, module_idx, &paused)) return 0;
    *out_paused = paused;
    return 1;
}
extern "C" int32_t nodus_headless_set_thread_manager_paused(NodusHeadlessGraph* g, int32_t paused) {
    return g && g->ctx ? gp_canvas_set_thread_manager_paused(g->ctx, paused) : 0;
}
extern "C" int32_t nodus_headless_get_thread_manager_paused(NodusHeadlessGraph* g, int32_t* out_paused) {
    int paused = 0;
    if (!g || !g->ctx || !out_paused || !gp_canvas_get_thread_manager_paused(g->ctx, &paused)) return 0;
    *out_paused = paused;
    return 1;
}
extern "C" int32_t nodus_headless_get_parallel_worker_limit(NodusHeadlessGraph* g, int32_t* out_limit) {
    int limit = 0;
    if (!g || !g->ctx || !out_limit || !gp_canvas_get_parallel_worker_limit(g->ctx, &limit)) return 0;
    *out_limit = limit;
    return 1;
}
extern "C" int32_t nodus_headless_set_module_row_addresses(NodusHeadlessGraph* g, int32_t module_idx,
                                                           const uint64_t* addresses, int32_t count) {
    return g && g->ctx ? gp_canvas_set_module_row_addresses(g->ctx, module_idx, addresses, count) : 0;
}
extern "C" int32_t nodus_headless_get_module_row_addresses(NodusHeadlessGraph* g, int32_t module_idx, uint64_t* out,
                                                           int32_t capacity, uint64_t* report) {
    return g && g->ctx ? gp_canvas_get_module_row_addresses(g->ctx, module_idx, out, capacity, report) : -1;
}
extern "C" int32_t nodus_headless_list_port_empty(NodusHeadlessGraph* g, int32_t module_idx, int32_t* contacts,
                                                  int32_t* settings, int32_t capacity) {
    return g && g->ctx ? gp_canvas_list_module_port_empty(g->ctx, module_idx, contacts, settings, capacity) : -1;
}
extern "C" int32_t nodus_headless_move_module(NodusHeadlessGraph* g, int32_t module_idx, int32_t x, int32_t y) {
    return g && g->ctx ? gp_canvas_move_module(g->ctx, module_idx, x, y) : 0;
}
extern "C" int32_t nodus_headless_move_module_row(NodusHeadlessGraph* g, int32_t module_idx, int32_t from, int32_t to) {
    return g && g->ctx ? gp_canvas_move_module_row(g->ctx, module_idx, from, to) : 0;
}
extern "C" int32_t nodus_headless_module_push_plugin_row(NodusHeadlessGraph* g, int32_t module_idx,
                                                         const char* plugin_id) {
    return g && g->ctx && plugin_id ? gp_canvas_module_push_plugin_row(g->ctx, module_idx, plugin_id) : -1;
}
extern "C" int32_t nodus_headless_find_edge(NodusHeadlessGraph* g, const GP_CanvasEdgeDesc* desc) {
    return g && g->ctx && desc ? gp_canvas_find_edge(g->ctx, desc) : -1;
}
extern "C" int32_t nodus_headless_set_module_io_types(NodusHeadlessGraph* g, int32_t module_idx,
                                                      const int32_t* input_types, int32_t input_count,
                                                      const int32_t* output_types, int32_t output_count) {
    return g && g->ctx ? gp_canvas_set_module_io_types(g->ctx, module_idx, input_types, input_count, output_types,
                                                       output_count)
                       : 0;
}
extern "C" int32_t nodus_headless_get_module_node_id(NodusHeadlessGraph* g, int32_t module_idx) {
    return g && g->ctx ? gp_canvas_get_module_node_id(g->ctx, module_idx) : -1;
}
extern "C" int32_t nodus_headless_set_debug_flags(NodusHeadlessGraph* g, uint32_t flags) {
    return g && g->ctx ? gp_canvas_set_debug_flags(g->ctx, flags) : 0;
}
extern "C" int32_t nodus_headless_get_debug_flags(NodusHeadlessGraph* g, uint32_t* out_flags) {
    return g && g->ctx && out_flags ? gp_canvas_get_debug_flags(g->ctx, out_flags) : 0;
}

extern "C" int32_t nodus_headless_add_edge(NodusHeadlessGraph* g, const GP_CanvasEdgeDesc* desc, int32_t type_id) {
    if (!g || !g->ctx || !desc) return -1;
    const WorkersStand still(g);
    int32_t canvas_edge_idx = gp_canvas_add_edge_with_type(g->ctx, desc, type_id);
    if (canvas_edge_idx < 0) return -1;
    return attach_edge_binding(g, *desc, canvas_edge_idx);
}

// The canvas operators (gp_canvas_module_action, gp_canvas_module_push_plugin_row): the UI's handlers, on this graph.
extern "C" int32_t nodus_headless_module_action(NodusHeadlessGraph* g, int32_t module_idx, int32_t action_id) {
    if (!g || !g->ctx) return -1;
    return gp_canvas_module_action(g->ctx, module_idx, action_id);
}

extern "C" int32_t nodus_headless_push_plugin_row(NodusHeadlessGraph* g, int32_t module_idx, const char* plugin_id) {
    if (!g || !g->ctx) return -1;
    return gp_canvas_module_push_plugin_row(g->ctx, module_idx, plugin_id);
}

// A port pair applied as the move (gp_canvas_resolve_port_pair), then added and bound as nodus_headless_add_edge is.
extern "C" int32_t nodus_headless_apply_port_pair(NodusHeadlessGraph* g, const char* pair, char* error, int32_t error_capacity) {
    if (!g || !g->ctx || !pair) return -1;
    GP_CanvasEdgeDesc desc{};
    if (!gp_canvas_resolve_port_pair(g->ctx, pair, &desc, error, error_capacity)) return -1;
    return nodus_headless_add_edge(g, &desc, 0);
}

static int32_t sync_ui_edges(NodusHeadlessGraph* g) {
    if (!g || !g->ctx || !g->table) return 0;
    gp_table_apply_pending_ops(g->table);
    const auto previous = g->edges;
    const int32_t count = gp_canvas_get_edge_count(g->ctx);
    if (count < 0) return 0;
    std::vector<EdgeBinding> current(static_cast<size_t>(count));
    for (int32_t i = 0; i < count; ++i) {
        GP_CanvasEdgeDesc desc{};
        int32_t type_id = 0;
        if (!gp_canvas_get_edge(g->ctx, i, &desc, &type_id)) return 0;
        const uint64_t a = (static_cast<uint64_t>(static_cast<uint32_t>(desc.a_module)) << 32) |
                           (static_cast<uint64_t>(static_cast<uint32_t>(desc.a_contact_idx)) << 16);
        const uint64_t b = (static_cast<uint64_t>(static_cast<uint32_t>(desc.b_module)) << 32) |
                           (static_cast<uint64_t>(static_cast<uint32_t>(desc.b_contact_idx)) << 16);
        int32_t table_index = -1;
        if (!gp_table_edge_index_for_pair(g->table, a, b, &table_index) || table_index < 0) return 0;
        const auto prior = std::find_if(previous.begin(), previous.end(), [&](const EdgeBinding& edge) {
            return edge.desc.a_module == desc.a_module && edge.desc.a_contact_idx == desc.a_contact_idx &&
                   edge.desc.b_module == desc.b_module && edge.desc.b_contact_idx == desc.b_contact_idx;
        });
        current[static_cast<size_t>(i)] = EdgeBinding{desc, table_index,
            prior == previous.end() ? 0 : prior->configured};
    }
    g->edges = std::move(current);
    for (int32_t i = 0; i < count; ++i) {
        if (g->edges[static_cast<size_t>(i)].configured) continue;
        NodusHeadlessFifoConfig config{};
        if (read_table_edge_config(g->table, g->edges[static_cast<size_t>(i)].table_edge_idx, &config)) {
            const auto& edge = g->edges[static_cast<size_t>(i)];
            if (!gp_table_edge_subscribe_ex(g->table, edge.table_edge_idx,
                scalar_reader_key(edge.desc.b_module, edge.desc.b_contact_idx), 1)) return 0;
            g->edges[static_cast<size_t>(i)].configured = 1;
        } else return 0;
    }
    return 1;
}

extern "C" int32_t nodus_headless_remove_edge(NodusHeadlessGraph* g, int32_t canvas_edge_idx) {
    if (!g || canvas_edge_idx < 0 || static_cast<size_t>(canvas_edge_idx) >= g->edges.size()) return 0;
    const WorkersStand still(g);
    const auto removed = g->edges[static_cast<size_t>(canvas_edge_idx)].table_edge_idx;
    if (removed < 0 || !gp_canvas_remove_edge(g->ctx,canvas_edge_idx)) return 0;
    for (auto* ports : {&g->input_ports,&g->output_ports}) {
        for (auto& [name,port] : *ports) {
            if (port.edge_idx > removed) --port.edge_idx;
        }
    }
    return sync_ui_edges(g);
}

extern "C" GP_CanvasContext* nodus_headless_canvas_context(NodusHeadlessGraph* g) {
    return g ? g->ctx : nullptr;
}

extern "C" int32_t nodus_headless_ui_viewport(NodusHeadlessGraph* g, int32_t width, int32_t height) {
    return g && g->ctx && width >= 64 && height >= 64 && width <= 4096 && height <= 4096
        ? gp_canvas_set_size(g->ctx, width, height) : 0;
}

extern "C" int32_t nodus_headless_ui_mouse(NodusHeadlessGraph* g, int32_t kind,
    float x, float y, float dx, float dy, int32_t button, float scroll) {
    if (!g || !g->ctx) return -1;
    int32_t handled = 0;
    switch (kind) {
        case 0: handled = gp_canvas_on_click(g->ctx, static_cast<int>(x), static_cast<int>(y)); break;
        case 1: handled = gp_canvas_on_mouse_down(g->ctx, x, y, dx, dy, button); break;
        case 2: handled = gp_canvas_on_mouse_up(g->ctx, x, y, dx, dy, button); break;
        case 3: handled = gp_canvas_on_mouse_move(g->ctx, x, y, dx, dy); break;
        case 4: handled = gp_canvas_on_mouse_scroll(g->ctx, x, y, dx, dy, scroll); break;
        default: return -1;
    }
    return sync_ui_edges(g) ? handled : -1;
}

extern "C" int32_t nodus_headless_ui_key(NodusHeadlessGraph* g,
    int32_t key, int32_t scancode, int32_t action, int32_t mods) {
    if (!g || !g->ctx) return -1;
    const int32_t handled = gp_canvas_on_key(g->ctx, key, scancode, action, mods);
    return sync_ui_edges(g) ? handled : -1;
}

extern "C" int32_t nodus_headless_get_edge_count(NodusHeadlessGraph* g) {
    if (!g || !g->ctx) return -1;
    return gp_canvas_get_edge_count(g->ctx);
}

extern "C" int32_t nodus_headless_get_edge(
    NodusHeadlessGraph* g, int32_t edge_idx,
    GP_CanvasEdgeDesc* out_desc, int32_t* out_type_id) {
    if (!g || !g->ctx) return 0;
    return gp_canvas_get_edge(g->ctx, edge_idx, out_desc, out_type_id);
}

extern "C" int32_t nodus_headless_attach_edge(
    NodusHeadlessGraph* g, const GP_CanvasEdgeDesc* desc) {
    if (!g || !g->ctx || !desc) return -1;
    const int32_t canvas_edge_idx = gp_canvas_find_edge(g->ctx, desc);
    if (canvas_edge_idx < 0) return -1;
    return attach_edge_binding(g, *desc, canvas_edge_idx);
}


extern "C" int32_t nodus_headless_configure_edge_fifo(
    NodusHeadlessGraph* g, int32_t canvas_edge_idx,
    const NodusHeadlessFifoConfig* config) {
    if (!g || !g->table || !config || canvas_edge_idx < 0 ||
        static_cast<size_t>(canvas_edge_idx) >= g->edges.size()) return 0;
    const WorkersStand still(g);
    auto& edge = g->edges[static_cast<size_t>(canvas_edge_idx)];
    if (!configure_table_edge(g, edge.table_edge_idx, *config)) return 0;
    // Tensor-spec configuration rebuilds FIFO storage, so subscribe only
    // after it succeeds.  Otherwise the producer can publish in topological
    // order before the consumer's first-tick start-at-head subscription and
    // the first inter-module token is skipped.
    const int32_t subscribed = gp_table_edge_subscribe_ex(
        g->table, edge.table_edge_idx,
        scalar_reader_key(edge.desc.b_module, edge.desc.b_contact_idx),
        /*start_at_head=*/1);
    if (subscribed) edge.configured = 1;
    return subscribed;
}

extern "C" int32_t nodus_headless_get_edge_fifo_config(
    NodusHeadlessGraph* g, int32_t canvas_edge_idx,
    NodusHeadlessFifoConfig* out_config) {
    if (!g || !g->table || !out_config || canvas_edge_idx < 0 ||
        static_cast<size_t>(canvas_edge_idx) >= g->edges.size()) return 0;
    const auto& edge = g->edges[static_cast<size_t>(canvas_edge_idx)];
    if (!edge.configured) return 0;
    return read_table_edge_config(g->table, edge.table_edge_idx, out_config);
}

extern "C" int32_t nodus_headless_publish_edge_token(
    NodusHeadlessGraph* g, int32_t index, const void* bytes, size_t len,
    NodusHeadlessPublishResult* result) {
    if(result) *result = {};
    if(!g || !g->table || !result || !bytes || len > INT32_MAX || index < 0 ||
       static_cast<size_t>(index) >= g->edges.size()) return 0;
    const auto& edge = g->edges[static_cast<size_t>(index)];
    if(!edge.configured) return 0;
    int32_t dropped = 0;
    result->accepted = gp_table_edge_publish(g->table, edge.table_edge_idx,
        scalar_reader_key(edge.desc.a_module, edge.desc.a_contact_idx), bytes,
        static_cast<int32_t>(len), &dropped);
    result->dropped = dropped;
    return 1;
}

extern "C" int32_t nodus_headless_consume_edge_token(
    NodusHeadlessGraph* g, int32_t index, void* bytes, size_t capacity,
    size_t* written) {
    if(written) *written = 0;
    if(!g || !g->table || !written || !bytes || capacity > INT32_MAX || index < 0 ||
       static_cast<size_t>(index) >= g->edges.size()) return 0;
    const auto& edge = g->edges[static_cast<size_t>(index)];
    if(!edge.configured) return 0;
    int32_t count = 0;
    int32_t consumed = gp_table_edge_consume(g->table, edge.table_edge_idx,
        scalar_reader_key(edge.desc.b_module, edge.desc.b_contact_idx), bytes,
        static_cast<int32_t>(capacity), &count);
    if(consumed && count >= 0) *written = static_cast<size_t>(count);
    return consumed;
}

extern "C" int32_t nodus_headless_consume_latest_edge_token(
    NodusHeadlessGraph* g, int32_t edge_idx, void* bytes, size_t capacity,
    size_t* written) {
    if (written) *written = 0;
    if (!bytes || !written || capacity > INT32_MAX) return 0;
    NodusHeadlessFifoConfig config{};
    if (!nodus_headless_get_edge_fifo_config(g, edge_idx, &config) ||
        capacity < static_cast<size_t>(config.token_bytes) ||
        config.type_id == nodus_headless_abstract_tensor_type_id() ||
        config.dtype == static_cast<int32_t>(nodus::tensors::TensorDType::Ptr)) return 0;

    int32_t unread = 0;
    if (!nodus_headless_get_edge_unread(g, edge_idx, &unread) || unread == 0) return 0;
    for (int32_t packet = 0; packet < unread; ++packet) {
        if (!nodus_headless_consume_edge_token(g, edge_idx, bytes, capacity, written) ||
            *written != static_cast<size_t>(config.token_bytes)) {
            *written = 0;
            return 0;
        }
    }
    return 1;
}

extern "C" int32_t nodus_headless_get_edge_unread(
    NodusHeadlessGraph* g, int32_t canvas_edge_idx, int32_t* out_unread) {
    if (!g || !g->table || !out_unread || canvas_edge_idx < 0 ||
        static_cast<size_t>(canvas_edge_idx) >= g->edges.size()) return 0;
    const auto& edge = g->edges[static_cast<size_t>(canvas_edge_idx)];
    if (!edge.configured) return 0;
    return gp_table_edge_unread(
        g->table, edge.table_edge_idx,
        scalar_reader_key(edge.desc.b_module, edge.desc.b_contact_idx), out_unread);
}

namespace {
GP_MetaGroup* find_meta_group(GP_TableContext* table, uint64_t id) {
    if (!table || !id) return nullptr;
    const int32_t n = gp_table_get_meta_group_count(table);
    for (int32_t i = 0; i < n; ++i) {
        GP_MetaGroup* mg = gp_table_get_meta_group(table, i);
        unsigned long long mid = 0;
        if (mg && gp_table_meta_get_id(table, mg, &mid) && mid == id) return mg;
    }
    return nullptr;
}
GP_TableContext* process_container_table() {
    GP_CanvasContext* cvs = gp_canvas_get_singleton();
    return cvs ? gp_canvas_get_container_table(cvs) : nullptr;
}
}  // namespace

extern "C" uint64_t nodus_headless_meta_create(NodusHeadlessGraph* g, const int32_t* canvas_edge_idx, int32_t count, int32_t channel_group) {
    if (!g || !g->table || !canvas_edge_idx || count <= 0) return 0;
    std::vector<int32_t> table_edges;
    for (int32_t i = 0; i < count; ++i) {
        const int32_t c = canvas_edge_idx[i];
        if (c < 0 || static_cast<size_t>(c) >= g->edges.size() || g->edges[static_cast<size_t>(c)].table_edge_idx < 0) return 0;
        table_edges.push_back(g->edges[static_cast<size_t>(c)].table_edge_idx);
    }
    GP_MetaGroup* mg = gp_table_meta_create_over_edges(g->table, table_edges.data(), count, channel_group);
    unsigned long long id = 0;
    if (!mg || !gp_table_meta_get_id(g->table, mg, &id)) return 0;
    return id;
}
extern "C" int32_t nodus_headless_meta_count(NodusHeadlessGraph* g) { return g && g->table ? gp_table_get_meta_group_count(g->table) : 0; }
extern "C" uint64_t nodus_headless_meta_id_at(NodusHeadlessGraph* g, int32_t ordinal) {
    if (!g || !g->table) return 0;
    GP_MetaGroup* mg = gp_table_get_meta_group(g->table, ordinal);
    unsigned long long id = 0;
    return mg && gp_table_meta_get_id(g->table, mg, &id) ? id : 0;
}
extern "C" int32_t nodus_headless_meta_set_channel_group(NodusHeadlessGraph* g, uint64_t group_id, int32_t channel_group) {
    GP_MetaGroup* mg = g ? find_meta_group(g->table, group_id) : nullptr;
    return mg ? gp_table_meta_set_channel_group(g->table, mg, channel_group) : 0;
}
extern "C" int32_t nodus_headless_meta_get_channel_group(NodusHeadlessGraph* g, uint64_t group_id, int32_t* out_channel_group) {
    GP_MetaGroup* mg = g ? find_meta_group(g->table, group_id) : nullptr;
    return mg && out_channel_group ? gp_table_meta_get_channel_group(g->table, mg, out_channel_group) : 0;
}
extern "C" int32_t nodus_headless_meta_destroy(NodusHeadlessGraph* g, uint64_t group_id) {
    GP_MetaGroup* mg = g ? find_meta_group(g->table, group_id) : nullptr;
    return mg ? gp_table_meta_destroy(g->table, mg) : 0;
}
extern "C" int32_t nodus_headless_meta_member_count(NodusHeadlessGraph* g, uint64_t group_id) {
    GP_MetaGroup* mg = g ? find_meta_group(g->table, group_id) : nullptr;
    return mg ? gp_table_meta_get_member_count(g->table, mg) : 0;
}
extern "C" int32_t nodus_headless_meta_member(NodusHeadlessGraph* g, uint64_t group_id, int32_t ordinal,
    int32_t* out_canvas_edge_idx, int32_t* out_table_edge_idx, uint64_t* out_rope_id) {
    GP_MetaGroup* mg = g ? find_meta_group(g->table, group_id) : nullptr;
    int32_t table_edge = -1; uint64_t rope = 0;
    if (!mg || !gp_table_meta_get_member(g->table, mg, ordinal, &table_edge, &rope)) return 0;
    if (out_table_edge_idx) *out_table_edge_idx = table_edge;
    if (out_rope_id) *out_rope_id = rope;
    if (out_canvas_edge_idx) {
        *out_canvas_edge_idx = -1;
        for (size_t i = 0; i < g->edges.size(); ++i)
            if (g->edges[i].table_edge_idx == table_edge) { *out_canvas_edge_idx = static_cast<int32_t>(i); break; }
    }
    return 1;
}
extern "C" int32_t nodus_headless_meta_snapshot(NodusHeadlessGraph* g, uint64_t group_id, uint64_t* out_words, int32_t capacity_words) {
    GP_MetaGroup* mg = g ? find_meta_group(g->table, group_id) : nullptr;
    return mg ? gp_table_meta_snapshot_u64(g->table, mg, out_words, capacity_words) : 0;
}
extern "C" int32_t nodus_headless_meta_read_records(NodusHeadlessGraph* g, uint64_t group_id, uint64_t from_seq,
    uint64_t* out_words, int32_t max_records, uint64_t* out_write_seq) {
    GP_MetaGroup* mg = g ? find_meta_group(g->table, group_id) : nullptr;
    return mg ? gp_table_meta_read_records(g->table, mg, from_seq, out_words, max_records, out_write_seq) : 0;
}
extern "C" int32_t nodus_headless_meta_append_records(NodusHeadlessGraph* g, uint64_t group_id, const uint64_t* words,
                                                     int32_t count) {
    GP_MetaGroup* mg = g ? find_meta_group(g->table, group_id) : nullptr;
    return mg ? gp_table_meta_append_records(g->table, mg, words, count) : 0;
}
extern "C" int32_t nodus_headless_meta_channel_records(int32_t channel, uint64_t* out_words, int32_t capacity_words) {
    GP_TableContext* table = process_container_table();
    if (!table || !out_words || capacity_words < GP_META_RECORD_WORDS) return 0;
    int32_t words = 0;
    const int32_t n = gp_table_get_meta_group_count(table);
    for (int32_t i = 0; i < n; ++i) {
        GP_MetaGroup* mg = gp_table_get_meta_group(table, i);
        int32_t ch = 0;
        if (!mg || !gp_table_meta_get_channel_group(table, mg, &ch) || ch != channel) continue;
        const int32_t room = (capacity_words - words) / GP_META_RECORD_WORDS;
        if (room <= 0) break;
        words += gp_table_meta_get_latest_records(table, mg, out_words + words, room) * GP_META_RECORD_WORDS;
    }
    return words;
}
extern "C" int32_t nodus_headless_meta_channel_floats(int32_t channel, int32_t ordinal, float* out, int32_t capacity) {
    GP_TableContext* table = process_container_table();
    if (!table || !out || capacity <= 0 || ordinal < 0) return 0;
    const int32_t n = gp_table_get_meta_group_count(table);
    int32_t seen = 0;
    for (int32_t i = 0; i < n; ++i) {
        GP_MetaGroup* mg = gp_table_get_meta_group(table, i);
        int32_t ch = 0;
        if (!mg || !gp_table_meta_get_channel_group(table, mg, &ch) || ch != channel) continue;
        if (seen++ == ordinal) return gp_table_meta_get_fifo_snapshot(table, mg, out, capacity);
    }
    return 0;
}

extern "C" int32_t nodus_headless_set_module_uuid(
    NodusHeadlessGraph* g, int32_t module_idx, uint64_t module_uuid) {
    if (!g || !g->ctx || module_uuid == 0) return 0;
    return gp_canvas_set_module_uuid(g->ctx, module_idx, module_uuid);
}

extern "C" uint64_t nodus_headless_get_module_uuid(
    NodusHeadlessGraph* g, int32_t module_idx) {
    if (!g || !g->ctx) return 0;
    return gp_canvas_get_module_uuid(g->ctx, module_idx);
}

extern "C" int32_t nodus_headless_find_module_by_uuid(
    NodusHeadlessGraph* g, uint64_t module_uuid) {
    if (!g || !g->ctx) return -1;
    return gp_canvas_find_module_by_uuid(g->ctx, module_uuid);
}

extern "C" int32_t nodus_headless_set_scheduler_mode(
    NodusHeadlessGraph* g, int32_t mode) {
    if (!g || !g->ctx || (mode != 0 && mode != 1)) return 0;
    return gp_canvas_set_thread_manager_mode(g->ctx, mode);
}

extern "C" int32_t nodus_headless_get_scheduler_mode(
    NodusHeadlessGraph* g, int32_t* out_mode) {
    if (!g || !g->ctx) return 0;
    return gp_canvas_get_thread_manager_mode(g->ctx, out_mode);
}

extern "C" int32_t nodus_headless_set_module_timing_enabled(NodusHeadlessGraph* g, int32_t enabled) {
    if (!g || !gp_canvas_set_module_timing_enabled(g->ctx, enabled != 0 || g->timing_on)) return 0;
    g->timing_asked = enabled != 0;
    return 1;
}

extern "C" int32_t nodus_headless_get_module_timing(NodusHeadlessGraph* g, int32_t module,
                                                   uint64_t* run_count, double* total_wall_seconds) {
    return g && gp_canvas_get_module_timing(g->ctx,module,run_count,total_wall_seconds);
}

extern "C" int32_t nodus_headless_set_persistent_workers(
    NodusHeadlessGraph* g, int32_t enabled) {
    if (!g || !g->ctx) return 0;
    return gp_canvas_set_persistent_workers(g->ctx, enabled);
}

extern "C" int32_t nodus_headless_get_persistent_workers(
    NodusHeadlessGraph* g, int32_t* out_enabled) {
    if (!g || !g->ctx) return 0;
    return gp_canvas_get_persistent_workers(g->ctx, out_enabled);
}

extern "C" int32_t nodus_headless_set_parallel_worker_limit(
    NodusHeadlessGraph* g, int32_t limit) {
    if (!g || !g->ctx) return 0;
    return gp_canvas_set_parallel_worker_limit(g->ctx, limit);
}

extern "C" int32_t nodus_headless_declare_input_port(NodusHeadlessGraph* g, const char* name, int32_t module_idx, int32_t row_idx, int32_t token_bytes) {
    auto config = default_fifo_config(token_bytes);
    return nodus_headless_declare_input_port_ex(g, name, module_idx, row_idx, &config);
}

extern "C" int32_t nodus_headless_declare_output_port(NodusHeadlessGraph* g, const char* name, int32_t module_idx, int32_t row_idx, int32_t token_bytes) {
    auto config = default_fifo_config(token_bytes);
    return nodus_headless_declare_output_port_ex(g, name, module_idx, row_idx, &config,
                                                  /*start_at_head=*/1);
}

extern "C" int32_t nodus_headless_declare_input_port_ex(
    NodusHeadlessGraph* g, const char* name, int32_t module_idx,
    int32_t contact_idx, const NodusHeadlessFifoConfig* config) {
    if (!g || !config) return 0;
    return declare_port(g, g->input_ports, name, module_idx, contact_idx,
                        *config, /*as_reader=*/false, /*start_at_head=*/1);
}

extern "C" int32_t nodus_headless_declare_output_port_ex(
    NodusHeadlessGraph* g, const char* name, int32_t module_idx,
    int32_t contact_idx, const NodusHeadlessFifoConfig* config,
    int32_t start_at_head) {
    if (!g || !config) return 0;
    return declare_port(g, g->output_ports, name, module_idx, contact_idx,
                        *config, /*as_reader=*/true, start_at_head);
}

extern "C" int32_t nodus_headless_push_token(NodusHeadlessGraph* g, const char* port_name, const void* bytes, size_t len) {
    NodusHeadlessPublishResult result{};
    return nodus_headless_push_token_ex(g, port_name, bytes, len, &result) && result.accepted;
}

extern "C" int32_t nodus_headless_push_token_ex(
    NodusHeadlessGraph* g, const char* port_name, const void* bytes, size_t len,
    NodusHeadlessPublishResult* out_result) {
    if (out_result) *out_result = NodusHeadlessPublishResult{};
    if (!g || !g->table || !port_name) return 0;
    auto it = g->input_ports.find(port_name);
    if (it == g->input_ports.end()) return 0;
    if (len != static_cast<size_t>(it->second.config.token_bytes)) return 0;
    int32_t dropped = 0;
    int32_t ok = gp_table_edge_publish(g->table, it->second.edge_idx, it->second.key, bytes, static_cast<int32_t>(len), &dropped);
    if (out_result) {
        out_result->accepted = ok ? 1 : 0;
        out_result->dropped = dropped ? 1 : 0;
    }
    if (dropped) {
        push_event(g, NODUS_EVT_OVERFLOW, it->second.module_idx, it->second.edge_idx);
    }
    return 1;
}

extern "C" int32_t nodus_headless_publish_output_token(
    NodusHeadlessGraph* g, const char* port_name, const void* bytes, size_t len,
    NodusHeadlessPublishResult* out_result) {
    if (out_result) *out_result = NodusHeadlessPublishResult{};
    if (!g || !g->table || !port_name || !bytes) return 0;
    auto it = g->output_ports.find(port_name);
    if (it == g->output_ports.end() || len != static_cast<size_t>(it->second.config.token_bytes)) return 0;
    int32_t dropped = 0;
    const int32_t ok = gp_table_edge_publish(g->table, it->second.edge_idx, it->second.key,
        bytes, static_cast<int32_t>(len), &dropped);
    if (out_result) { out_result->accepted = ok != 0; out_result->dropped = dropped != 0; }
    return 1;
}

extern "C" int32_t nodus_headless_pull_token(NodusHeadlessGraph* g, const char* port_name, void* out_bytes, size_t cap, size_t* out_written) {
    if (!g || !g->table || !port_name) return 0;
    auto it = g->output_ports.find(port_name);
    if (it == g->output_ports.end()) return 0;
    int32_t written = 0;
    int32_t ok = gp_table_edge_consume(g->table, it->second.edge_idx, kHostKey, out_bytes, static_cast<int32_t>(cap), &written);
    if (out_written) *out_written = static_cast<size_t>(written);
    return ok;
}

// ---- canvas ports: the canvas's own boundary (canvas_abi.h GP_CANVAS_PORT_*) --------------------------------------
extern "C" int32_t nodus_headless_declare_canvas_port(NodusHeadlessGraph* g, const char* name, int32_t direction,
                                                      int32_t up) {
    if (!g || !g->ctx) return -1;
    const WorkersStand still(g);
    return gp_canvas_declare_port(g->ctx, name, direction, up);
}

extern "C" int32_t nodus_headless_get_row_state(NodusHeadlessGraph* g, int32_t module_idx, int32_t row, uint8_t* out,
                                               size_t capacity, size_t* out_size) {
    if (out_size) *out_size = 0;
    if (!g || !g->ctx || capacity > static_cast<size_t>(INT32_MAX)) return 0;
    int size = 0;
    const int ok = gp_canvas_row_state_get(g->ctx, module_idx, row, out, static_cast<int>(capacity), &size);
    if (out_size) *out_size = static_cast<size_t>(size);
    return ok;
}

extern "C" int32_t nodus_headless_set_row_state(NodusHeadlessGraph* g, int32_t module_idx, int32_t row,
                                               const uint8_t* bytes, size_t size) {
    if (!g || !g->ctx || size > static_cast<size_t>(INT32_MAX)) return 0;
    return gp_canvas_row_state_set(g->ctx, module_idx, row, bytes, static_cast<int>(size));
}

extern "C" NodusHeadlessGraph* nodus_headless_row_canvas(NodusHeadlessGraph* g, int32_t module_idx, int32_t row) {
    if (!g || !g->ctx) return nullptr;
    auto* nested = static_cast<NodusHeadlessGraph*>(gp_canvas_row_nested_canvas(g->ctx, module_idx, row));
    if (nested && nested != g) {
        nested->parent = g;
        nested->parent_module = module_idx;
        nested->parent_row = row;
    }
    return nested;
}

extern "C" NodusHeadlessGraph* nodus_headless_canvas_parent(NodusHeadlessGraph* g, int32_t* out_module,
                                                            int32_t* out_row) {
    if (out_module) *out_module = g ? g->parent_module : -1;
    if (out_row) *out_row = g ? g->parent_row : -1;
    return g ? g->parent : nullptr;
}

// The key the scheduler gives a row port as writer or reader (thread_manager.cpp canvas_contact_key's composition).
static uint64_t tree_wire_key(int32_t module, int32_t contact) {
    return (static_cast<uint64_t>(static_cast<uint32_t>(module)) << 32) |
           (static_cast<uint64_t>(static_cast<uint32_t>(contact)) << 16);
}

extern "C" int32_t nodus_headless_connect_across(NodusHeadlessGraph* from, int32_t from_module, int32_t from_contact,
                                                 NodusHeadlessGraph* to, int32_t to_module, int32_t to_contact,
                                                 const char* name, const NodusHeadlessFifoConfig* fifo, char* error,
                                                 int32_t error_capacity) {
    const WorkersStand still_from(from), still_to(to);
    const auto fail = [&](const std::string& why) {
        if (error && error_capacity > 0) std::snprintf(error, static_cast<size_t>(error_capacity), "%s", why.c_str());
        return int32_t{-1};
    };
    (void)name;
    if (!from || !to || !from->ctx || !to->ctx) return fail("no canvas");
    if (!fifo || fifo->token_bytes <= 0 || fifo->slots <= 0 || fifo->top_k < 0 || fifo->top_k > fifo->slots ||
        fifo->backend_type != GP_MEM_BACKEND_CPU)
        return fail("a direct wire needs a CPU FIFO configuration");
    auto* top = from;
    while (top->parent) top = top->parent;
    auto* other = to;
    while (other->parent) other = other->parent;
    if (top != other) return fail("the canvases are not in one tree (a nested canvas learns its parent from row_canvas)");
    // The wire belongs to the top of the tree: one FIFO in its wire table, no canvas port on any canvas.
    if (!top->tree_wires) top->tree_wires = gp_table_create(nullptr);
    if (!top->tree_wires) return fail("cannot make the tree's wire table");
    const int32_t edge = gp_table_get_edge_count(top->tree_wires);
    if (!gp_table_add_edge(top->tree_wires, tree_wire_key(from_module, from_contact), tree_wire_key(to_module, to_contact)) ||
        gp_table_get_edge_count(top->tree_wires) != edge + 1)
        return fail("cannot add the wire's FIFO");
    GP_TableEdgeTensorSpecTyped spec{};
    spec.dims[0] = fifo->token_bytes;
    spec.dim_count = 1;
    spec.slots = fifo->slots;
    spec.top_k = fifo->top_k;
    spec.elem_size = 1;
    spec.type_id = fifo->type_id;
    spec.layout = fifo->layout;
    spec.dtype = fifo->dtype;
    if (!gp_table_edge_set_tensor_spec(top->tree_wires, edge, &spec)) return fail("cannot configure the wire's FIFO");
    // The destination owns a reader from the moment the wire is seated. A first subscription
    // on the receiving row's turn would start after a one-shot packet sent earlier in the tick.
    if (!gp_table_edge_subscribe_ex(top->tree_wires, edge, scalar_reader_key(to_module, to_contact), 1))
        return fail("cannot subscribe the wire's receiver");
    if (!gp_canvas_add_tree_wire(from->ctx, from_module, from_contact, 1, top->tree_wires, edge) ||
        !gp_canvas_add_tree_wire(to->ctx, to_module, to_contact, 0, top->tree_wires, edge))
        return fail("cannot bind the wire's ends");
    const auto wire = static_cast<int32_t>(top->tree_wire_ends.size());
    NodusHeadlessGraph::TreeWireEnds ends;
    ends.from = from; ends.from_module = from_module; ends.from_contact = from_contact;
    ends.to = to; ends.to_module = to_module; ends.to_contact = to_contact;
    ends.edge = edge;
    top->tree_wire_ends.push_back(ends);
    return wire;
}

static NodusHeadlessGraph* tree_top(NodusHeadlessGraph* g) {
    while (g && g->parent) g = g->parent;
    return g;
}

extern "C" int32_t nodus_headless_wire_plugged(NodusHeadlessGraph* tree, int32_t wire) {
    auto* top = tree_top(tree);
    if (!top || wire < 0 || static_cast<size_t>(wire) >= top->tree_wire_ends.size() ||
        !top->tree_wire_ends[static_cast<size_t>(wire)].from) return -1;
    return top->tree_wire_ends[static_cast<size_t>(wire)].plugged ? 1 : 0;
}

// The table and edge holding a wire's FIFO: the tree's wire table, or a joined wire's `from` table.
// A joined wire's cable in the table of its writing end (`from`) or of its reading end, as it stands now. A table numbers
// its cables by position, and the positions after a cable move down when that cable is taken out (a cable moved to a
// fused table, say). So the position kept when the wire was joined is not relied on: the cable is found by its key.
static int32_t joined_edge(const NodusHeadlessGraph::TreeWireEnds& w, bool from) {
    NodusHeadlessGraph* g = from ? w.from : w.to;
    int32_t edge = -1;
    if (g && g->table && gp_table_edge_index_for_key(g->table, resolve_row_key(g, from ? w.from_module : w.to_module, from ? w.from_contact : w.to_contact), &edge) && edge >= 0) return edge;
    return from ? w.from_edge : w.to_edge;
}
static GP_TableContext* wire_fifo(NodusHeadlessGraph* top, const NodusHeadlessGraph::TreeWireEnds& ends, int32_t* edge) {
    *edge = ends.joined ? joined_edge(ends, true) : ends.edge;
    return ends.joined ? ends.from->table : top->tree_wires;
}

// One end of a wire taken over by another port, or given back: a kit's root (kits.inl), or the port of the one table a
// group is fused into (move_wires). Owner, 2026-12-23: a wire from the common ancestor "already [is a root] relatively".
// So the wire is not moved and its FIFO is not replaced: (`table`, `contact`) of `canvas` holds that very FIFO from then
// on, and the table at the wire's other end is not touched.
// `output`: the end taken over is the wire's writer. The FIFO forgets its writer and takes the next to publish, so the
// far table goes on reading: what waited is still read. Otherwise the end is the wire's reader, and its place in the FIFO
// passes to the taker (gp_table_edge_pass_reader), so nothing waiting is lost and nothing is read twice; given back, the
// place passes to the wire's own reader again.
// A table's own Input or Output (contact 0 of a link's table) shares the FIFO as a joined wire's end does. A row's port
// is bound to a FIFO by table and position, as a direct wire's end is: to the wire's own cable in the tree's wire table,
// or for a joined wire, whose FIFO sits in a canvas's table where positions move, to a cable of the wire table that
// shares it. The wire table's cables are never taken out, so that binding stays good.
static bool wire_end_to(NodusHeadlessGraph* top, NodusHeadlessGraph* canvas, int32_t table, int32_t contact, int32_t wire, bool output, bool hand, uint32_t slots) {
    NodusCableContract contract{};
    if (!top || !canvas || wire < 0 || size_t(wire) >= top->tree_wire_ends.size() || !nodus_headless_get_wire_contract(top, wire, &contract)) return false;
    const auto& w = top->tree_wire_ends[size_t(wire)];
    int32_t fifo_edge = -1;
    GP_TableContext* fifo = wire_fifo(top, w, &fifo_edge);
    const auto taker = scalar_reader_key(table, contact), reader = scalar_reader_key(w.to_module, w.to_contact);
    const bool port = contact >= GP_CANVAS_ROW_PORT_CONTACT_BASE;
    GP_TableContext* own = w.joined ? w.to->table : fifo;              // where the wire's own reader reads
    const int32_t own_edge = w.joined ? joined_edge(w, false) : fifo_edge;
    GP_TableContext* at = canvas->table;                               // where the taker reads or writes
    int32_t edge = -1;
    if (!port) {
        const auto key = resolve_row_key(canvas, table, contact);
        if (!gp_table_edge_index_for_key(canvas->table, key, &edge) || edge < 0) {
            gp_table_add_edge(canvas->table, key, key);
            if (!gp_table_edge_index_for_key(canvas->table, key, &edge) || edge < 0) return false;
        }
    } else if (!hand) {
        int bound = -1;
        if (!gp_canvas_find_tree_wire(canvas->ctx, table, contact, output ? 1 : 0, &at, &bound) || !at) return false;
        edge = bound;
    } else if (!w.joined) {
        at = fifo; edge = fifo_edge;
    } else {
        if (!top->tree_wires) top->tree_wires = gp_table_create(nullptr);
        at = top->tree_wires;
        if (!at) return false;
        if (!top->tree_wire_spares.empty()) { edge = top->tree_wire_spares.back(); top->tree_wire_spares.pop_back(); }
        else {
            edge = gp_table_get_edge_count(at);
            const uint64_t key = (1ull << 63) | (uint64_t(edge) << 1);
            if (!gp_table_add_edge(at, key, key | 1) || gp_table_get_edge_count(at) != edge + 1) return false;
        }
    }
    if (hand) {
        if (port ? (w.joined && !gp_table_edge_share(at, edge, fifo, fifo_edge)) || !gp_canvas_add_tree_wire(canvas->ctx, table, contact, output ? 1 : 0, at, edge)
                 : !gp_table_edge_share(at, edge, fifo, fifo_edge)) return false;
        if (output) return gp_table_edge_release_writer(fifo, fifo_edge) != 0;
        if (!w.joined) gp_canvas_remove_tree_wire_end(w.to->ctx, w.to_module, w.to_contact, 0, fifo, fifo_edge);
        if (!port && slots) gp_canvas_set_module_batch(canvas->ctx, table, int32_t(slots));
        return gp_table_edge_pass_reader(own, own_edge, reader, at, edge, taker) || gp_table_edge_subscribe_ex(at, edge, taker, 1);
    }
    bool good = true;
    if (output) gp_table_edge_release_writer(fifo, fifo_edge);
    else {
        if (!w.joined) good = gp_canvas_add_tree_wire(w.to->ctx, w.to_module, w.to_contact, 0, fifo, fifo_edge) != 0;
        good = (gp_table_edge_pass_reader(at, edge, taker, own, own_edge, reader) || gp_table_edge_subscribe_ex(own, own_edge, reader, 1)) && good;
    }
    if (!port) return gp_table_edge_unshare(at, edge) && configure_table_edge(canvas, edge, contract.fifo) && good;
    gp_canvas_remove_tree_wire_end(canvas->ctx, table, contact, output ? 1 : 0, at, edge);
    if (w.joined) { good = gp_table_edge_unshare(at, edge) && good; top->tree_wire_spares.push_back(edge); }
    return good;
}
// A table's own Input or Output row reads or writes the cable it has at its contact before it looks for a wire bound
// there (thread_manager.cpp), and a link's table always has one: its declared port. So a direct wire seated on such a
// contact would never be used. Where the table has a cable of its own there, that cable holds the wire's FIFO too.
static bool wire_shares_own_cable(NodusHeadlessGraph* top, NodusHeadlessGraph* canvas, int32_t table, int32_t contact, int32_t wire) {
    if (!top || !canvas || wire < 0 || size_t(wire) >= top->tree_wire_ends.size() || contact >= GP_CANVAS_ROW_PORT_CONTACT_BASE) return false;
    int32_t fifo_edge = -1, own = -1;
    GP_TableContext* fifo = wire_fifo(top, top->tree_wire_ends[size_t(wire)], &fifo_edge);
    if (!fifo || !gp_table_edge_index_for_key(canvas->table, resolve_row_key(canvas, table, contact), &own) || own < 0) return fifo != nullptr;
    return gp_table_edge_share(canvas->table, own, fifo, fifo_edge) != 0;
}
extern "C" int32_t nodus_headless_set_wire_on_change(NodusHeadlessGraph* tree, int32_t wire, int32_t on) {
    auto* top = tree_top(tree);
    if (nodus_headless_wire_plugged(tree, wire) < 0 || (on != 0 && on != 1)) return 0;
    auto& ends = top->tree_wire_ends[static_cast<size_t>(wire)];
    int32_t fifo_edge = -1;
    GP_TableContext* fifo_table = wire_fifo(top, ends, &fifo_edge);
    if (!gp_table_edge_set_delta_mode(fifo_table, fifo_edge, on)) return 0;
    ends.on_change = on != 0;
    return 1;
}

extern "C" int32_t nodus_headless_set_wire_plugged(NodusHeadlessGraph* tree, int32_t wire, int32_t plugged) {
    auto* top = tree_top(tree);
    if (nodus_headless_wire_plugged(tree, wire) < 0) return 0;
    auto& ends = top->tree_wire_ends[static_cast<size_t>(wire)];
    if (ends.plugged == (plugged != 0)) return 1;
    const bool bulk = (ends.from_contact < GP_CANVAS_ROW_PORT_CONTACT_BASE && supercanvas_route_owner(ends.to, ends.to_module)) ||
                      (ends.to_contact < GP_CANVAS_ROW_PORT_CONTACT_BASE && supercanvas_route_owner(ends.from, ends.from_module));
    if (ends.joined || bulk) return 0;   // a shared named bulk port stays seated
    if (plugged) {
        // A cable pulled lost what was on it: reseated, the wire runs on a fresh FIFO with the same configuration
        // (a FIFO's configuration is fixed once it has carried a signal).
        GP_TableEdgeTensorSpecTyped spec{};
        if (!gp_table_edge_get_tensor_spec(top->tree_wires, ends.edge, &spec)) return 0;
        const int32_t fresh = gp_table_get_edge_count(top->tree_wires);
        const uint64_t generation = ++ends.generation & 0xFFFFu;
        if (!gp_table_add_edge(top->tree_wires, tree_wire_key(ends.from_module, ends.from_contact) | generation,
                               tree_wire_key(ends.to_module, ends.to_contact) | generation) ||
            gp_table_get_edge_count(top->tree_wires) != fresh + 1 ||
            !gp_table_edge_set_tensor_spec(top->tree_wires, fresh, &spec) ||
            (ends.on_change && !gp_table_edge_set_delta_mode(top->tree_wires, fresh, 1)) ||
            !gp_table_edge_set_delta_sparse_mode(top->tree_wires, fresh, ends.sparse, ends.sparse_accumulate,
                                                 ends.sparse_threshold) ||
            !gp_table_edge_set_order_mode(top->tree_wires, fresh, ends.order) ||
            !gp_table_edge_subscribe_ex(top->tree_wires, fresh, scalar_reader_key(ends.to_module, ends.to_contact), 1)) return 0;
        ends.edge = fresh;
        if (!gp_canvas_add_tree_wire(ends.from->ctx, ends.from_module, ends.from_contact, 1, top->tree_wires, fresh) ||
            !gp_canvas_add_tree_wire(ends.to->ctx, ends.to_module, ends.to_contact, 0, top->tree_wires, fresh)) return 0;
    } else {
        gp_canvas_remove_tree_wire(ends.from->ctx, top->tree_wires, ends.edge);
        gp_canvas_remove_tree_wire(ends.to->ctx, top->tree_wires, ends.edge);
    }
    ends.plugged = plugged != 0;
    return 1;
}

// ---- Cable contracts ----------------------------------------------------------------------------------------------
namespace {
bool same_fifo(const NodusHeadlessFifoConfig& a, const NodusHeadlessFifoConfig& b) {
    return a.token_bytes == b.token_bytes && a.slots == b.slots && a.top_k == b.top_k && a.type_id == b.type_id &&
           a.layout == b.layout && a.dtype == b.dtype && a.backend_type == b.backend_type;
}
void set_medium(char (&out)[32], const std::string& medium) {
    std::snprintf(out, sizeof(out), "%s", medium.c_str());
}
}

extern "C" int32_t nodus_headless_get_edge_contract(NodusHeadlessGraph* g, int32_t index, NodusCableContract* out) {
    if (!g || !g->table || !out || index < 0 || static_cast<size_t>(index) >= g->edges.size()) return 0;
    const auto& edge = g->edges[static_cast<size_t>(index)];
    NodusCableContract c{};
    if (!edge.configured || !read_table_edge_config(g->table, edge.table_edge_idx, &c.fifo) ||
        !nodus_headless_get_edge_delay(g, index, &c.delay) ||
        !gp_table_edge_get_modes(g->table, edge.table_edge_idx, &c.on_change, &c.sparse, &c.sparse_accumulate,
                                 &c.sparse_threshold, &c.order)) return 0;
    c.plugged = 1;
    set_medium(c.medium, edge.medium);
    int setting = 0;
    if (!gp_canvas_get_module_port_empty(g->ctx, edge.desc.b_module, edge.desc.b_contact_idx, &setting, nullptr)) return 0;
    c.empty = setting;
    *out = c;
    return 1;
}

// A cable's empty setting goes on the port it plugs into (port_empty.h). A hold port never holds a tensor handle.
static bool set_port_empty(GP_CanvasContext* ctx, int32_t module, int32_t contact, const NodusCableContract* c,
                           const NodusHeadlessFifoConfig&) {
    if (c->empty < 0 || c->empty > nodus::kPortEmptyAny) return false;
    if (c->empty == nodus::kPortEmptyHold && c->fifo.type_id >= 0 &&
        c->fifo.type_id == nodus_headless_abstract_tensor_type_id()) return false;
    int now = 0;
    if (!gp_canvas_get_module_port_empty(ctx, module, contact, &now, nullptr)) return false;
    return now == c->empty || gp_canvas_set_module_port_empty(ctx, module, contact, c->empty);
}

extern "C" int32_t nodus_headless_set_edge_contract(NodusHeadlessGraph* g, int32_t index, const NodusCableContract* c) {
    if (!g || !g->table || !c || index < 0 || static_cast<size_t>(index) >= g->edges.size() || c->plugged != 1 ||
        c->delay < 0 || c->sparse_threshold < 0.0f) return 0;
    NodusCableContract now{};
    const bool configured = nodus_headless_get_edge_contract(g, index, &now) != 0;
    // A different FIFO is a fresh one: configuring rebuilds it, and the modes go on after.
    if ((!configured || !same_fifo(now.fifo, c->fifo)) && !nodus_headless_configure_edge_fifo(g, index, &c->fifo)) return 0;
    auto& edge = g->edges[static_cast<size_t>(index)];
    if (!nodus_headless_set_edge_delay(g, index, c->delay) ||
        !gp_table_edge_set_delta_mode(g->table, edge.table_edge_idx, c->on_change ? 1 : 0) ||
        !gp_table_edge_set_delta_sparse_mode(g->table, edge.table_edge_idx, c->sparse ? 1 : 0,
                                             c->sparse_accumulate ? 1 : 0, c->sparse_threshold) ||
        !gp_table_edge_set_order_mode(g->table, edge.table_edge_idx, c->order) ||
        !set_port_empty(g->ctx, edge.desc.b_module, edge.desc.b_contact_idx, c, now.fifo)) return 0;
    edge.medium.assign(c->medium, strnlen(c->medium, sizeof(c->medium)));
    return 1;
}

extern "C" int32_t nodus_headless_wire_count(NodusHeadlessGraph* tree) {
    auto* top = tree_top(tree);
    return top ? static_cast<int32_t>(top->tree_wire_ends.size()) : 0;
}

extern "C" int32_t nodus_headless_wire_ends(NodusHeadlessGraph* tree, int32_t wire, NodusHeadlessGraph** from,
                                            int32_t* from_module, int32_t* from_contact, NodusHeadlessGraph** to,
                                            int32_t* to_module, int32_t* to_contact) {
    auto* top = tree_top(tree);
    if (nodus_headless_wire_plugged(tree, wire) < 0) return 0;
    const auto& e = top->tree_wire_ends[static_cast<size_t>(wire)];
    if (from) *from = e.from;
    if (from_module) *from_module = e.from_module;
    if (from_contact) *from_contact = e.from_contact;
    if (to) *to = e.to;
    if (to_module) *to_module = e.to_module;
    if (to_contact) *to_contact = e.to_contact;
    return 1;
}

extern "C" int32_t nodus_headless_get_wire_contract(NodusHeadlessGraph* tree, int32_t wire, NodusCableContract* out) {
    auto* top = tree_top(tree);
    if (!out || nodus_headless_wire_plugged(tree, wire) < 0) return 0;
    const auto& ends = top->tree_wire_ends[static_cast<size_t>(wire)];
    NodusCableContract c{};
    int32_t fifo_edge = -1;
    GP_TableContext* fifo_table = wire_fifo(top, ends, &fifo_edge);
    if (!read_table_edge_config(fifo_table, fifo_edge, &c.fifo) ||
        !gp_table_edge_get_modes(fifo_table, fifo_edge, &c.on_change, &c.sparse, &c.sparse_accumulate,
                                 &c.sparse_threshold, &c.order)) return 0;
    c.delay = 0;
    c.plugged = ends.plugged ? 1 : 0;
    set_medium(c.medium, ends.medium);
    int setting = 0;
    if (!gp_canvas_get_module_port_empty(ends.to->ctx, ends.to_module, ends.to_contact, &setting, nullptr)) return 0;
    c.empty = setting;
    *out = c;
    return 1;
}

static int32_t apply_path_policy(
    NodusHeadlessGraph* tree, const NodusPathSegmentPolicy* segments, int32_t count, bool at_boundary) {
    auto* top = tree_top(tree);
    if (!top || !segments || count <= 0 ||
        nodus_current_thread_runs_tables() ||
        (!at_boundary && top->clock_running.load(std::memory_order_acquire))) return 0;

    using Table = std::pair<NodusHeadlessGraph*, int32_t>;
    using Contact = std::tuple<NodusHeadlessGraph*, int32_t, int32_t>;
    using Fifo = std::pair<GP_TableContext*, int32_t>;
    std::map<Table, int32_t> modes;
    std::map<Contact, int32_t> inputs;
    std::map<Fifo, int32_t> retention;
    auto request = [](auto& settings, const auto& key, int32_t value) {
        auto [it, inserted] = settings.emplace(key, value);
        return inserted || it->second == value;
    };
    auto execution = [&](NodusHeadlessGraph* canvas, int32_t module, int32_t mode) {
        if (mode == -2) return true;
        int32_t previous = 0;
        return mode >= -1 && mode <= 3 &&
               nodus_headless_get_module_exec_mode(canvas, module, &previous) &&
               request(modes, Table{canvas, module}, mode);
    };
    for (int32_t i = 0; i < count; ++i) {
        const auto& segment = segments[i];
        auto* a = segment.canvas;
        auto* b = a;
        if (!a || tree_top(a) != top || segment.index < 0 ||
            segment.keep < -1 || segment.input_empty < -1 ||
            segment.input_empty > nodus::kPortEmptyAny ||
            (segment.wire != 0 && segment.wire != 1)) return 0;
        NodusCableContract contract{};
        GP_TableContext* table = nullptr;
        int32_t fifo = -1, am = -1, bm = -1, bc = -1;
        if (segment.wire) {
            if (a != top || !nodus_headless_get_wire_contract(top, segment.index, &contract)) return 0;
            const auto& ends = top->tree_wire_ends[static_cast<size_t>(segment.index)];
            a = ends.from;
            b = ends.to;
            am = ends.from_module;
            bm = ends.to_module;
            bc = ends.to_contact;
            table = wire_fifo(top, ends, &fifo);
        } else {
            if (!nodus_headless_get_edge_contract(a, segment.index, &contract)) return 0;
            const auto& edge = a->edges[static_cast<size_t>(segment.index)];
            am = edge.desc.a_module;
            bm = edge.desc.b_module;
            bc = edge.desc.b_contact_idx;
            table = a->table;
            fifo = edge.table_edge_idx;
            // A joined canvas endpoint and its tree wire share storage.
            // Canonicalize both names so contradictory retention requests
            // cannot reach the same underlying FIFO independently.
            for (const auto& ends : top->tree_wire_ends) {
                if (!ends.joined) continue;
                if ((ends.from == a && joined_edge(ends, true) == fifo) ||
                    (ends.to == a && joined_edge(ends, false) == fifo)) {
                    table = wire_fifo(top, ends, &fifo);
                    break;
                }
            }
        }
        if (!contract.plugged || !table || fifo < 0 ||
            !execution(a, am, segment.source_exec) ||
            !execution(b, bm, segment.target_exec)) return 0;
        if (segment.keep >= 0 &&
            (segment.keep > contract.fifo.slots ||
             !request(retention, Fifo{table, fifo}, segment.keep))) return 0;
        if (segment.input_empty >= 0) {
            int32_t previous = 0;
            if ((segment.input_empty == nodus::kPortEmptyHold &&
                 contract.fifo.type_id == nodus_headless_abstract_tensor_type_id()) ||
                !nodus_headless_get_port_empty(b, bm, bc, &previous, nullptr) ||
                !request(inputs, Contact{b, bm, bc}, segment.input_empty)) return 0;
        }
    }
    // The root may have persistent Free workers even between ticks.
    // Join parent workers before touching their child managers. Resume in
    // reverse order, without submitting a tick or resetting any FIFO.
    struct Suspended {
        std::vector<NodusHeadlessGraph*> canvases;
        bool add(NodusHeadlessGraph* canvas) {
            if (!gp_canvas_suspend_workers(canvas->ctx)) return false;
            canvases.push_back(canvas);
            for (int32_t m=0; m<nodus_headless_get_module_count(canvas); ++m)
                for (int32_t r=0; r<nodus_headless_get_module_row_count(canvas,m); ++r)
                    if (auto* child = nodus_headless_row_canvas(canvas,m,r); child && !add(child)) return false;
            return true;
        }
        ~Suspended() {
            for (auto it=canvases.rbegin(); it!=canvases.rend(); ++it)
                gp_canvas_resume_workers((*it)->ctx);
        }
    } suspended;
    if (!suspended.add(top)) return 0;
    for (const auto& [fifo, keep] : retention)
        if (!gp_table_edge_set_keep(fifo.first, fifo.second, keep)) return 0;
    for (const auto& [contact, setting] : inputs) {
        auto [canvas, module, pin] = contact;
        if (!nodus_headless_set_port_empty(canvas, module, pin, setting)) return 0;
    }
    for (const auto& [table, mode] : modes)
        if (!nodus_headless_set_module_exec_mode(table.first, table.second, mode)) return 0;
    return 1;
}

extern "C" int32_t nodus_headless_apply_path_policy(
    NodusHeadlessGraph* tree, const NodusPathSegmentPolicy* segments, int32_t count) {
    return apply_path_policy(tree, segments, count, false);
}

extern "C" int32_t nodus_headless_set_wire_contract(NodusHeadlessGraph* tree, int32_t wire, const NodusCableContract* c) {
    auto* top = tree_top(tree);
    NodusCableContract now{};
    if (!c || c->delay != 0 || (c->plugged != 0 && c->plugged != 1) || c->sparse_threshold < 0.0f ||
        !nodus_headless_get_wire_contract(tree, wire, &now)) return 0;
    auto& ends = top->tree_wire_ends[static_cast<size_t>(wire)];
    if (ends.joined && !same_fifo(now.fifo, c->fifo)) {
        // A joined wire's FIFO remade: both ends configured afresh and shared again.
        const int32_t from_edge = joined_edge(ends, true), to_edge = joined_edge(ends, false);
        if (c->plugged != 1 || !configure_table_edge(ends.from, from_edge, c->fifo) ||
            !configure_table_edge(ends.to, to_edge, c->fifo) ||
            !gp_table_edge_share(ends.to->table, to_edge, ends.from->table, from_edge) ||
            !gp_table_edge_subscribe_ex(ends.to->table, to_edge, scalar_reader_key(ends.to_module, ends.to_contact), 1))
            return 0;
    } else if (!same_fifo(now.fifo, c->fifo)) {
        const auto& f = c->fifo;
        if (f.token_bytes <= 0 || f.slots <= 0 || f.top_k < 0 || f.top_k > f.slots || f.backend_type != GP_MEM_BACKEND_CPU)
            return 0;
        // A different FIFO is a different cable: pulled, the wire gets a fresh FIFO of the new contract, and is
        // reseated if it was seated.
        const bool seated = ends.plugged;
        if (seated && !nodus_headless_set_wire_plugged(tree, wire, 0)) return 0;
        GP_TableEdgeTensorSpecTyped spec{};
        spec.dims[0] = f.token_bytes;
        spec.dim_count = 1;
        spec.slots = f.slots;
        spec.top_k = f.top_k;
        spec.elem_size = 1;
        spec.type_id = f.type_id;
        spec.layout = f.layout;
        spec.dtype = f.dtype;
        const int32_t fresh = gp_table_get_edge_count(top->tree_wires);
        const uint64_t generation = ++ends.generation & 0xFFFFu;
        if (!gp_table_add_edge(top->tree_wires, tree_wire_key(ends.from_module, ends.from_contact) | generation,
                               tree_wire_key(ends.to_module, ends.to_contact) | generation) ||
            gp_table_get_edge_count(top->tree_wires) != fresh + 1 ||
            !gp_table_edge_set_tensor_spec(top->tree_wires, fresh, &spec) ||
            !gp_table_edge_subscribe_ex(top->tree_wires, fresh, scalar_reader_key(ends.to_module, ends.to_contact), 1)) return 0;
        ends.edge = fresh;
        if (seated) {
            if (!gp_canvas_add_tree_wire(ends.from->ctx, ends.from_module, ends.from_contact, 1, top->tree_wires, fresh) ||
                !gp_canvas_add_tree_wire(ends.to->ctx, ends.to_module, ends.to_contact, 0, top->tree_wires, fresh)) return 0;
            ends.plugged = true;
        }
    }
    ends.on_change = c->on_change != 0;
    ends.sparse = c->sparse != 0;
    ends.sparse_accumulate = c->sparse != 0 && c->sparse_accumulate != 0;
    ends.sparse_threshold = c->sparse_threshold;
    ends.order = c->order;
    ends.medium.assign(c->medium, strnlen(c->medium, sizeof(c->medium)));
    int32_t fifo_edge = -1;
    GP_TableContext* fifo_table = wire_fifo(top, ends, &fifo_edge);
    if (!gp_table_edge_set_delta_mode(fifo_table, fifo_edge, ends.on_change ? 1 : 0) ||
        !gp_table_edge_set_delta_sparse_mode(fifo_table, fifo_edge, ends.sparse, ends.sparse_accumulate,
                                             ends.sparse_threshold) ||
        !gp_table_edge_set_order_mode(fifo_table, fifo_edge, ends.order) ||
        !set_port_empty(ends.to->ctx, ends.to_module, ends.to_contact, c, now.fifo)) return 0;
    if (ends.joined) return c->plugged == 1 ? 1 : 0;
    return nodus_headless_set_wire_plugged(tree, wire, c->plugged);
}

extern "C" int32_t nodus_cable_contract_format(const NodusCableContract* c, char* out, int32_t capacity) {
    if (!c || !out || capacity <= 0) return -1;
    const int n = std::snprintf(out, static_cast<size_t>(capacity),
        "bytes %d slots %d keep %d type %d layout %d dtype %d backend %s delay %d on_change %d sparse %d accumulate %d "
        "threshold %g order %d plugged %d medium %s empty %s",
        c->fifo.token_bytes, c->fifo.slots, c->fifo.top_k, c->fifo.type_id, c->fifo.layout, c->fifo.dtype,
        c->fifo.backend_type == GP_MEM_BACKEND_VULKAN ? "vulkan" : "cpu", c->delay, c->on_change, c->sparse,
        c->sparse_accumulate, static_cast<double>(c->sparse_threshold), c->order, c->plugged,
        c->medium[0] ? c->medium : "-",
        c->empty == 1 ? "zero" : c->empty == 2 ? "wait" : c->empty == 3 ? "hold" : c->empty == 4 ? "skip" : c->empty == 5 ? "any" : "table");
    return n < 0 || n >= capacity ? -1 : n;
}

extern "C" int32_t nodus_cable_contract_parse(const char* text, NodusCableContract* c, char* error, int32_t error_capacity) {
    const auto fail = [&](const std::string& why) {
        if (error && error_capacity > 0) std::snprintf(error, static_cast<size_t>(error_capacity), "%s", why.c_str());
        return int32_t{0};
    };
    if (!text || !c) return fail("no contract");
    NodusCableContract next = *c;
    std::istringstream in(text);
    for (std::string key; in >> key;) {
        std::string value;
        if (!(in >> value)) return fail("the setting " + key + " has no value");
        const auto integer = [&](int32_t low, int32_t high, int32_t& into, uint32_t bit) {
            char* end = nullptr;
            const long v = std::strtol(value.c_str(), &end, 10);
            if (!end || *end || v < low || v > high) return false;
            into = static_cast<int32_t>(v);
            next.given |= bit;
            return true;
        };
        bool ok = true;
        if (key == "bytes") ok = integer(1, INT32_MAX, next.fifo.token_bytes, NODUS_CABLE_BYTES);
        else if (key == "slots") ok = integer(1, INT32_MAX, next.fifo.slots, NODUS_CABLE_SLOTS);
        else if (key == "keep") ok = integer(0, INT32_MAX, next.fifo.top_k, NODUS_CABLE_KEEP);
        else if (key == "type" && value == "abstract-tensor") {   // a tensor handle wire, by name: its id is the run's
            next.fifo.type_id = nodus_headless_abstract_tensor_type_id();
            next.given |= NODUS_CABLE_TYPE;
        } else if (key == "type") ok = integer(-1, INT32_MAX, next.fifo.type_id, NODUS_CABLE_TYPE);
        else if (key == "layout") ok = integer(0, INT32_MAX, next.fifo.layout, NODUS_CABLE_LAYOUT);
        else if (key == "dtype") ok = integer(0, INT32_MAX, next.fifo.dtype, NODUS_CABLE_DTYPE);
        else if (key == "backend") {
            if (value == "cpu") next.fifo.backend_type = GP_MEM_BACKEND_CPU;
            else if (value == "vulkan") next.fifo.backend_type = GP_MEM_BACKEND_VULKAN;
            else ok = false;
            next.given |= NODUS_CABLE_BACKEND;
        }
        else if (key == "delay") ok = integer(0, INT32_MAX, next.delay, NODUS_CABLE_DELAY);
        else if (key == "on_change") ok = integer(0, 1, next.on_change, NODUS_CABLE_ON_CHANGE);
        else if (key == "sparse") ok = integer(0, 1, next.sparse, NODUS_CABLE_SPARSE);
        else if (key == "accumulate") ok = integer(0, 1, next.sparse_accumulate, NODUS_CABLE_ACCUMULATE);
        else if (key == "order") ok = integer(INT32_MIN, INT32_MAX, next.order, NODUS_CABLE_ORDER);
        else if (key == "plugged") ok = integer(0, 1, next.plugged, NODUS_CABLE_PLUGGED);
        else if (key == "threshold") {
            char* end = nullptr;
            const float v = std::strtof(value.c_str(), &end);
            ok = end && !*end && v >= 0.0f && std::isfinite(v);
            if (ok) next.sparse_threshold = v;
            next.given |= NODUS_CABLE_THRESHOLD;
        } else if (key == "empty") {
            static const char* const names[] = {"table", "zero", "wait", "hold", "skip", "any"};
            ok = false;
            for (int k = 0; k < 6; ++k)
                if (value == names[k]) { next.empty = k; ok = true; }
            next.given |= NODUS_CABLE_EMPTY;
        } else if (key == "medium") {
            ok = value.size() < sizeof(next.medium);
            if (ok) set_medium(next.medium, value == "-" ? std::string() : value);
            next.given |= NODUS_CABLE_MEDIUM;
        } else return fail("a cable contract has no setting " + key);
        if (!ok) return fail("the setting " + key + " cannot be " + value);
    }
    if (next.fifo.top_k > next.fifo.slots && (next.given & (NODUS_CABLE_KEEP | NODUS_CABLE_SLOTS)))
        return fail("keep above slots");
    *c = next;
    return 1;
}

extern "C" int32_t nodus_headless_canvas_root_module(NodusHeadlessGraph* g) {
    return (g && g->ctx) ? gp_canvas_root_module_of(g->ctx) : -1;
}

extern "C" int32_t nodus_headless_canvas_port_count(NodusHeadlessGraph* g) {
    return (g && g->ctx) ? gp_canvas_port_count(g->ctx) : -1;
}

extern "C" int32_t nodus_headless_canvas_port_at(NodusHeadlessGraph* g, int32_t ordinal, char* out_name,
                                                 int32_t out_name_capacity, int32_t* out_direction,
                                                 int32_t* out_contact, int32_t* out_up) {
    if (!g || !g->ctx) return 0;
    int direction = 0, contact = 0, up = 0;
    const int ok = gp_canvas_port_at(g->ctx, ordinal, out_name, out_name_capacity, &direction, &contact, &up);
    if (out_direction) *out_direction = direction;
    if (out_contact) *out_contact = contact;
    if (out_up) *out_up = up;
    return ok;
}

extern "C" int32_t nodus_headless_canvas_port_consume(NodusHeadlessGraph* g, const char* name, void* out_bytes,
                                                      size_t cap, size_t* out_written) {
    if (out_written) *out_written = 0;
    if (!g || !g->ctx) return 0;
    int written = 0;
    const int ok = gp_canvas_port_consume(g->ctx, name, out_bytes, static_cast<int>(cap), &written);
    if (out_written) *out_written = static_cast<size_t>(written);
    return ok;
}

extern "C" int32_t nodus_headless_canvas_port_carries_tensors(NodusHeadlessGraph* g, const char* name) {
    return (g && g->ctx) ? gp_canvas_port_carries_tensors(g->ctx, name) : -1;
}

extern "C" int32_t nodus_headless_canvas_port_publish(NodusHeadlessGraph* g, const char* name, const void* bytes,
                                                      size_t len) {
    if (!g || !g->ctx) return 0;
    return gp_canvas_port_publish(g->ctx, name, bytes, static_cast<int>(len));
}

extern "C" int32_t nodus_headless_get_port_fifo_config(
    NodusHeadlessGraph* g, const char* port_name, int32_t is_output,
    NodusHeadlessFifoConfig* out_config) {
    if (!g || !g->table || !port_name || !out_config) return 0;
    const auto& ports = is_output ? g->output_ports : g->input_ports;
    auto it = ports.find(port_name);
    if (it == ports.end()) return 0;
    return read_table_edge_config(g->table, it->second.edge_idx, out_config);
}

extern "C" int32_t nodus_headless_get_port_count(
    NodusHeadlessGraph* g, int32_t is_output) {
    if (!g) return -1;
    const auto& ports = is_output ? g->output_ports : g->input_ports;
    return static_cast<int32_t>(ports.size());
}

extern "C" int32_t nodus_headless_get_port_at(
    NodusHeadlessGraph* g, int32_t is_output, int32_t ordinal,
    char* out_name, int32_t out_name_capacity,
    int32_t* out_module_idx, int32_t* out_contact_idx,
    int32_t* out_start_at_head, NodusHeadlessFifoConfig* out_config) {
    if (!g || !g->table || ordinal < 0 || !out_name || out_name_capacity <= 0 ||
        !out_module_idx || !out_contact_idx || !out_start_at_head || !out_config) return 0;
    const auto& ports = is_output ? g->output_ports : g->input_ports;
    if (ordinal >= static_cast<int32_t>(ports.size())) return 0;
    std::vector<const std::pair<const std::string, PortBinding>*> ordered;
    ordered.reserve(ports.size());
    for (const auto& item : ports) ordered.push_back(&item);
    std::sort(ordered.begin(), ordered.end(), [](const auto* left, const auto* right) {
        return left->second.declaration_order < right->second.declaration_order;
    });
    const std::string& name = ordered[static_cast<size_t>(ordinal)]->first;
    const auto found = ports.find(name);
    if (found == ports.end()) return 0;
    const PortBinding& port = found->second;
    if (!read_table_edge_config(g->table, port.edge_idx, out_config)) return 0;
    const size_t n = std::min(name.size(), static_cast<size_t>(out_name_capacity - 1));
    std::memcpy(out_name, name.data(), n);
    out_name[n] = '\0';
    *out_module_idx = port.module_idx;
    *out_contact_idx = port.row_idx;
    *out_start_at_head = port.start_at_head;
    return 1;
}

extern "C" int32_t nodus_headless_get_port_unread(
    NodusHeadlessGraph* g, const char* port_name, int32_t is_output,
    int32_t* out_unread) {
    if (!g || !g->table || !port_name || !out_unread) return 0;
    const auto& ports = is_output ? g->output_ports : g->input_ports;
    auto it = ports.find(port_name);
    if (it == ports.end()) return 0;
    const unsigned long long reader = is_output
        ? kHostKey
        : scalar_reader_key(it->second.module_idx, it->second.row_idx);
    return gp_table_edge_unread(g->table, it->second.edge_idx, reader, out_unread);
}

extern "C" int32_t nodus_headless_get_stack_snapshot(
    NodusHeadlessGraph* g, int32_t module_idx, int32_t row_idx,
    float* out_values, int32_t capacity, int32_t* out_count) {
    if (!g || !g->ctx) return 0;
    return gp_canvas_get_module_stack_snapshot(
        g->ctx, module_idx, row_idx, out_values, capacity, out_count);
}

extern "C" int32_t nodus_headless_get_stack_snapshot_meta(
    NodusHeadlessGraph* g, int32_t module_idx, int32_t row_idx,
    int32_t* out_type_ids, int32_t* out_element_bytes,
    int32_t capacity, int32_t* out_count) {
    if (!g || !g->ctx) return 0;
    return gp_canvas_get_module_stack_snapshot_meta(
        g->ctx, module_idx, row_idx, out_type_ids, out_element_bytes,
        capacity, out_count);
}

extern "C" int32_t nodus_headless_get_stack_tail(
    NodusHeadlessGraph* g, int32_t module_idx,
    float* out_values, int32_t capacity, int32_t* out_count) {
    if (!g || !g->ctx) return 0;
    return gp_canvas_get_module_stack_tail(
        g->ctx, module_idx, out_values, capacity, out_count);
}

namespace {
// Compile hosts attached to a process-owned negotiator pair, keyed by prefix then
// host id. The Peer the negotiator holds is a thin wrapper over a slot (shared_ptr).
// Detach cancels + joins the host, empties the slot and REMOVES the host from the
// negotiator (ContractNegotiator::remove_host: a loan it held is re-offered), so no
// inert wrapper remains and the same id can be attached again. Every host is stopped
// (cancel + join) before its negotiator is released.
struct CompileHostSlot {
    std::unique_ptr<nodus::contracts::TuringCompileHost> host;
    nodus::contracts::Peer inner;
};
std::mutex g_compile_hosts_mu;
std::map<std::string, std::map<uint64_t, std::shared_ptr<CompileHostSlot>>> g_compile_hosts;

void detach_slot(CompileHostSlot& slot) {
    if (slot.host) slot.host->shutdown(); // cancels a running job, joins
    slot.host.reset();
    slot.inner = nodus::contracts::Peer{};
}
}

namespace {
// Cron tools, by prefix and engine id. A tool is destroyed only after its engine has
// been removed from the negotiator, so no Producer callback can outlive it.
std::mutex g_crons_mu;
std::map<std::string, std::map<uint64_t, std::shared_ptr<nodus::cron::CronTool>>> g_crons;
}

extern "C" int32_t nodus_headless_attach_cron(const char* prefix, uint64_t engine_id, const char* jobs_dir) {
    if (!prefix || !*prefix || !engine_id || !jobs_dir || !*jobs_dir) return 0;
    try {
        auto* negotiator = nodus::contracts::find(prefix);
        if (!negotiator) return 0;
        std::lock_guard<std::mutex> lock(g_crons_mu);
        auto& tools = g_crons[prefix];
        if (tools.count(engine_id)) return 0;
        nodus::cron::CronConfig cfg;
        cfg.jobs_dir = jobs_dir; cfg.engine_id = engine_id;
        const std::string key = prefix;
        cfg.retire = [key](uint64_t id) {
            auto* n = nodus::contracts::find(key);
            return n ? n->retire(id) : true;   // no negotiator left: nothing to retire
        };
        auto tool = std::make_shared<nodus::cron::CronTool>(std::move(cfg));
        std::string why;
        if (!tool->open(&why)) {
            std::ofstream log(std::filesystem::path(jobs_dir) / "cron.log", std::ios::binary | std::ios::app);
            if (log) log << "0 - attach refused: " << why << "\n";
            return 0;
        }
        if (!negotiator->add_engine(tool->producer())) return 0;
        tools[engine_id] = std::move(tool);
        return 1;
    } catch (...) {
        return 0;
    }
}

extern "C" int32_t nodus_headless_detach_cron(const char* prefix, uint64_t engine_id) {
    if (!prefix || !*prefix || !engine_id) return 0;
    try {
        std::lock_guard<std::mutex> lock(g_crons_mu);
        auto p = g_crons.find(prefix);
        if (p == g_crons.end()) return 0;
        auto t = p->second.find(engine_id);
        if (t == p->second.end()) return 0;
        if (auto* negotiator = nodus::contracts::find(prefix)) negotiator->remove_engine(engine_id);
        p->second.erase(t);
        return 1;
    } catch (...) {
        return 0;
    }
}

extern "C" int32_t nodus_headless_cron_stats(const char* prefix, uint64_t engine_id, uint64_t* out8) {
    if (!prefix || !*prefix || !engine_id || !out8) return 0;
    try {
        std::lock_guard<std::mutex> lock(g_crons_mu);
        auto p = g_crons.find(prefix);
        if (p == g_crons.end()) return 0;
        auto t = p->second.find(engine_id);
        if (t == p->second.end()) return 0;
        const auto s = t->second->stats();
        out8[0] = s.fired; out8[1] = s.finished; out8[2] = s.skipped; out8[3] = s.interrupted;
        out8[4] = s.tasks; out8[5] = static_cast<uint64_t>(s.gap_seconds);
        out8[6] = static_cast<uint64_t>(s.in_flight); out8[7] = s.last_status;
        return 1;
    } catch (...) {
        return 0;
    }
}

extern "C" int32_t nodus_headless_attach_compile_host(
    const char* prefix, uint64_t host_id, const char* python_executable, const char* nodus_root,
    const char* turing_root, const char* module_library_root, const char* jobs_dir, int32_t adopt) {
    auto empty = [](const char* s) { return !s || !*s; };
    if (empty(prefix) || !host_id || empty(python_executable) || empty(nodus_root) ||
        empty(turing_root) || empty(module_library_root) || empty(jobs_dir)) return 0;
    try {
        auto* negotiator = nodus::contracts::find(prefix);
        if (!negotiator) return 0;
        std::lock_guard<std::mutex> lock(g_compile_hosts_mu);
        auto& hosts = g_compile_hosts[prefix];
        auto found = hosts.find(host_id);
        if (found != hosts.end() && found->second->host) return 0;
        nodus::contracts::CompileHostConfig cfg;
        cfg.python_executable = python_executable; cfg.nodus_root = nodus_root;
        cfg.turing_root = turing_root; cfg.module_library_root = module_library_root;
        cfg.jobs_dir = jobs_dir; cfg.host_id = host_id; cfg.adopt = adopt != 0;
        auto host = std::make_unique<nodus::contracts::TuringCompileHost>(std::move(cfg));
        auto slot = std::make_shared<CompileHostSlot>();
        slot->inner = host->peer();
        slot->host = std::move(host);
        nodus::contracts::Peer wrapper;
        wrapper.id = host_id;
        wrapper.exchange = [slot](const nodus::contracts::Loan* offer) {
            return slot->host ? slot->inner.exchange(offer) : nodus::contracts::Exchange{};
        };
        wrapper.receipt = [slot](uint64_t generation, bool accepted) {
            if (slot->host && slot->inner.receipt) slot->inner.receipt(generation, accepted);
        };
        if (!negotiator->add_host(std::move(wrapper))) { detach_slot(*slot); return 0; }
        hosts[host_id] = slot;
        return 1;
    } catch (...) {
        return 0;
    }
}

extern "C" int32_t nodus_headless_detach_compile_host(const char* prefix, uint64_t host_id) {
    if (!prefix || !*prefix || !host_id) return 0;
    try {
        std::lock_guard<std::mutex> lock(g_compile_hosts_mu);
        auto p = g_compile_hosts.find(prefix);
        if (p == g_compile_hosts.end()) return 0;
        auto h = p->second.find(host_id);
        if (h == p->second.end() || !h->second->host) return 0;
        detach_slot(*h->second);
        if (auto* negotiator = nodus::contracts::find(prefix)) negotiator->remove_host(host_id);
        p->second.erase(h);
        return 1;
    } catch (...) {
        return 0;
    }
}

extern "C" int32_t nodus_headless_compile_host_stats(const char* prefix, uint64_t host_id, uint64_t* out5) {
    if (!prefix || !*prefix || !host_id || !out5) return 0;
    try {
        std::lock_guard<std::mutex> lock(g_compile_hosts_mu);
        auto p = g_compile_hosts.find(prefix);
        if (p == g_compile_hosts.end()) return 0;
        auto h = p->second.find(host_id);
        if (h == p->second.end() || !h->second->host) return 0;
        const auto s = h->second->host->stats();
        out5[0] = s.accepted; out5[1] = s.completed; out5[2] = s.refused;
        out5[3] = s.acknowledged; out5[4] = static_cast<uint64_t>(s.in_flight);
        return 1;
    } catch (...) {
        return 0;
    }
}

extern "C" int32_t nodus_headless_acquire_contract_pair(const char* prefix, int32_t capacity) {
    if (!prefix || !*prefix || capacity <= 0) return 0;
    try {
        nodus::contracts::acquire(prefix, static_cast<size_t>(capacity));
        return 1;
    } catch (...) {
        return 0;
    }
}

extern "C" int32_t nodus_headless_acquire_contract_pair_with_loan(const char* prefix, int32_t capacity,
                                                                  uint64_t loan_ticks) {
    if (!prefix || !*prefix || capacity <= 0 || loan_ticks == 0) return 0;
    try {
        nodus::contracts::acquire(prefix, static_cast<size_t>(capacity), loan_ticks);
        return 1;
    } catch (...) {
        return 0;
    }
}

extern "C" uint64_t nodus_headless_contract_pair_loan_ticks(const char* prefix) {
    if (!prefix || !*prefix) return 0;
    auto* n = nodus::contracts::find(prefix);
    return n ? n->loan_ticks() : 0;
}

extern "C" int32_t nodus_headless_release_contract_pair(const char* prefix) {
    if (!prefix || !*prefix) return 0;
    try {
        { // hosts end (cancel + join) before the negotiator they are registered with
            std::lock_guard<std::mutex> lock(g_compile_hosts_mu);
            auto p = g_compile_hosts.find(prefix);
            if (p != g_compile_hosts.end()) {
                auto* negotiator = nodus::contracts::find(prefix);
                for (auto& item : p->second) {
                    detach_slot(*item.second);
                    if (negotiator) negotiator->remove_host(item.first);
                }
                g_compile_hosts.erase(p);
            }
        }
        { // cron engines leave the negotiator before it is released
            std::lock_guard<std::mutex> lock(g_crons_mu);
            auto p = g_crons.find(prefix);
            if (p != g_crons.end()) {
                auto* negotiator = nodus::contracts::find(prefix);
                for (auto& item : p->second) if (negotiator) negotiator->remove_engine(item.first);
                g_crons.erase(p);
            }
        }
        return nodus::contracts::release(prefix) ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

extern "C" int32_t nodus_headless_declare_contract_port(
    NodusHeadlessGraph* g, const char* prefix, int32_t capacity, int32_t edge_id,
    int32_t listen_port) {
    if (!g || !g->ctx || !g->table || !prefix || !*prefix || capacity <= 0 ||
        listen_port < 0 || listen_port > 65535 || edge_id < 0 ||
        static_cast<size_t>(edge_id) >= g->edges.size() ||
        !g->edges[static_cast<size_t>(edge_id)].configured) return 0;
    if (!g->contract_ports.declare(g->ctx, prefix, static_cast<size_t>(capacity), edge_id,
                                   static_cast<uint16_t>(listen_port), nullptr)) return 0;
    nodus::contracts::CanvasContractPorts::PortInfo info;
    return g->contract_ports.lookup(prefix, &info) ? static_cast<int32_t>(info.listen_port) : 0;
}

extern "C" int32_t nodus_headless_get_contract_port(
    NodusHeadlessGraph* g, const char* prefix, int32_t* out_listen_port,
    int32_t* out_hosts, int32_t* out_engines) {
    if (!g || !prefix) return 0;
    nodus::contracts::CanvasContractPorts::PortInfo info;
    if (!g->contract_ports.lookup(prefix, &info)) return 0;
    if (out_listen_port) *out_listen_port = info.listen_port;
    if (out_hosts) *out_hosts = static_cast<int32_t>(info.hosts);
    if (out_engines) *out_engines = static_cast<int32_t>(info.engines);
    return 1;
}

extern "C" int32_t nodus_headless_get_contract_port_count(NodusHeadlessGraph* g) {
    return g ? static_cast<int32_t>(g->contract_ports.size()) : 0;
}

extern "C" int32_t nodus_headless_get_contract_port_at(
    NodusHeadlessGraph* g, int32_t ordinal, char* out_prefix, int32_t cap,
    int32_t* out_capacity, int32_t* out_edge_idx, int32_t* out_listen_port) {
    if (!g || ordinal < 0 || !out_prefix || cap <= 0 || !out_capacity || !out_edge_idx ||
        !out_listen_port) return 0;
    nodus::contracts::CanvasContractPorts::PortInfo cp;
    if (!g->contract_ports.info(static_cast<size_t>(ordinal), &cp)) return 0;
    const size_t n = std::min(cp.prefix.size(), static_cast<size_t>(cap - 1));
    std::memcpy(out_prefix, cp.prefix.data(), n);
    out_prefix[n] = '\0';
    *out_capacity = static_cast<int32_t>(cp.capacity);
    *out_edge_idx = cp.canvas_edge_idx;
    *out_listen_port = cp.listen_port;
    return 1;
}

namespace {
// Canvas hook ports (include/canvas_hook.h): after the tick, every waiting request is run on this canvas with the
// canvas operators, and its result goes out on the port's result edge (destroyed if that edge refuses it).
// The timing request is serviced here too. This observer reads the scheduler's existing, locked counters and
// the declared topology. It never waits on or advances the graph and its result is copied bytes.
// Canvases whose Free workers were stopped for a change or a look; they start again on the canvas's next tick.
struct PolicySuspension {
    std::vector<NodusHeadlessGraph*> canvases;
    bool ok = true;
    // A canvas's tables may be run by a Free table above it, so the workers above it stop first.
    void hold(NodusHeadlessGraph* g) {
        if (!g || !ok) return;
        hold(g->parent);
        if (!ok || !gp_canvas_free_workers_running(g->ctx)) return;
        if (gp_canvas_suspend_workers(g->ctx)) canvases.push_back(g);
        else ok = false;
    }
    ~PolicySuspension() {
        for (auto it = canvases.rbegin(); it != canvases.rend(); ++it) gp_canvas_resume_workers((*it)->ctx);
    }
};

// Whether a table's rows can be compiled into one row with others, as far as the table itself goes (plan_fuse looks at
// everything, its cables too). A library is asked once; at most `asks` new ones in a reading, so a reading stays short.
struct Joinable {
    int asks = 4;
    static std::map<std::string, bool>& known() { static std::map<std::string, bool> k; return k; }
    bool row(const std::string& id) {
        static std::mutex mutex;
        std::lock_guard lock(mutex);
        const auto laid = tool_registry_global().resolve(id);
        if (const auto at = known().find(laid); at != known().end()) return at->second;
        if (asks-- <= 0) return false;
        const auto* entry = tool_registry_global().find(laid);
        return known()[laid] = entry && !entry->library_path.empty() && !entry->source_path.empty() && row_cannot(entry->library_path).empty();
    }
};

void see_kits(NodusHeadlessGraph* top, const std::map<NodusHeadlessGraph*, int32_t>& ordinals, nodus::canvas_hook::TimingSnapshot& s);   // nodus_headless_kits.inl
void see_copies(NodusHeadlessGraph* top, nodus::canvas_hook::TimingSnapshot& s);   // nodus_headless_copy.inl
void see_units(NodusHeadlessGraph* top, const std::map<NodusHeadlessGraph*, int32_t>& ordinals, nodus::canvas_hook::TimingSnapshot& s, bool still);   // nodus_headless_fuse.inl
constexpr int32_t kLookTries = 8;       // boundaries a reading waits for canvases in the middle of a tick
constexpr int32_t kTimingLent = 900;    // ticks the tables are timed for after somebody asked for their times
int32_t run_copy_request(NodusHeadlessGraph* g, const nodus::canvas_hook::RequestHead& h, const std::string& text, std::string& said);
// A canvas joins the loan of its tree, or leaves it, between two of its own ticks: the caller has it (`stepping`), or it is
// the top at its boundary. With no loan nothing of the timing system is on in it.
void follow_loan(NodusHeadlessGraph* g) {
    auto* top = tree_top(g);
    const uint64_t meter = top->meter_loan.load(std::memory_order_acquire);
    const bool timing = meter || top->timing_ticks.load(std::memory_order_acquire) > 0;
    if (timing != g->timing_on) {
        g->timing_on = timing;
        gp_canvas_set_module_timing_enabled(g->ctx, timing || g->timing_asked);
    }
    if (meter == g->meter_on) return;
    if (g->meter_on) gp_table_meter_edges(g->table, 0);     // another loan counts from zero
    if (meter) gp_table_meter_edges(g->table, 1);
    g->meter_on = meter;
}

uint64_t steady_ns() {
    return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

struct TimingObservation {
    nodus::canvas_hook::TimingSnapshot snapshot;
    Joinable joinable;
    bool may_join(NodusHeadlessGraph* g, int32_t m, bool runs) {
        int32_t loops = 0, needed = 0;
        nodus_headless_get_module_stack_loopback(g, m, &loops);
        if (!runs || loops || (nodus_headless_get_module_class(g, m, nullptr, 0, &needed) && needed > 1)) return false;
        const int32_t rows = nodus_headless_get_module_row_count(g, m);
        int32_t tools = 0;
        char id[512];
        for (int32_t r = 0; r < rows; ++r) {
            GP_CanvasModuleRowInfo info{};
            id[0] = 0;
            if (gp_canvas_get_declared_module_row(g->ctx, m, r, &info, id, sizeof(id)) < 0) return false;
            if (info.kind == 0 || info.kind == 2) { if (info.attachment_count > 1) return false; continue; }
            // A row that holds a canvas cannot be inside another row. A new one holds none yet, so asking its library
            // (Joinable) does not show it: the row is known by what it is.
            if (info.kind != 1 || !id[0] || canvas_holder(id) || std::strncmp(id, "nodus.fused.", 12) == 0 || std::strncmp(id, "nodus.work.shift", 16) == 0 || !joinable.row(id)) return false;
            ++tools;
        }
        return tools > 0;
    }
    std::map<NodusHeadlessGraph*, int32_t> ordinals;   // temporary host-only map used to number wire endpoints
    uint64_t meter = 0;         // the edge meter's loan: copy each path's readings and settings. 0: it is off
    uint64_t asked_ns = 0;      // a canvas's own look from then on is as good as one taken now
    int32_t busy = 0;           // canvases in the middle of a tick: read as they last were, or not at all
    bool still = true;          // every canvas was read here and now
    std::map<GP_TableContext*, std::vector<GP_EdgeMeterTotals>> metered;   // each table's meter, read once

    static nodus::canvas_hook::PathReading reading(const std::vector<GP_EdgeMeterTotals>& totals, int32_t slot,
                                                   const NodusCableContract& now) {
        nodus::canvas_hook::PathReading r;
        r.keep = now.fifo.top_k; r.on_change = now.on_change; r.empty = now.empty; r.delay = now.delay;
        r.slots = uint32_t(now.fifo.slots);
        r.ssbo = now.fifo.backend_type == GP_MEM_BACKEND_VULKAN;
        if (slot < 0 || size_t(slot) >= totals.size()) return r;
        const auto& t = totals[size_t(slot)];
        if (!t.feeds || !(t.flags & GP_META_FLAG_CONFIGURED)) return r;     // not listened to yet
        r.feeds = t.feeds; r.writes = t.writes; r.reads = t.reads; r.bytes = t.bytes; r.refused = t.refused;
        r.dropped = t.dropped; r.occupancy_sum = t.occupancy_sum; r.full_ticks = t.full_ticks;
        r.occupancy = t.occupancy; r.slots = t.slots;
        r.turns = t.turns; r.several = t.several; r.left = t.left; r.found = t.found; r.taken = t.taken; r.most = t.most;
        r.metered = true; r.tensor = (t.flags & GP_EDGE_METER_TENSOR) != 0;
        r.unread = !(t.flags & GP_META_FLAG_READERS);
        return r;
    }
    static std::vector<GP_EdgeMeterTotals> totals(GP_TableContext* table) {
        // Again each time: edges added since the last look are listened to from here on.
        const int32_t n = table ? gp_table_meter_edges(table, 1) : 0;
        std::vector<GP_EdgeMeterTotals> out(size_t(std::max(n, 0)));
        if (n > 0) out.resize(size_t(gp_table_meter_read(table, out.data(), n)));
        return out;
    }

    void partial() { snapshot.header.flags |= nodus::canvas_hook::timing_topology_partial; }

    static bool canvas_holder(const std::string& id) {
        const auto base = id.substr(0, id.rfind("_ver_"));
        return base == nodus::canvas_row::kCanvasRowToolId;
    }

    // What a canvas said of itself and those below it, put in here where it hangs.
    inline void put(const CanvasLook& look, int32_t parent, int32_t owner, int32_t owner_row);
    // A canvas inside: read now if it stands between two ticks. One in the middle of a tick is not waited for: it is asked
    // to leave a reading at that tick's end, and is given as it last was, with the time it was so.
    inline void nested(NodusHeadlessGraph* g, NodusHeadlessGraph* child, int32_t parent, int32_t module, int32_t row, size_t holder);

    // The caller has `g` between two of its ticks.
    void canvas(NodusHeadlessGraph* g, int32_t parent = -1, int32_t owner = -1, int32_t owner_row = -1) {
        using namespace nodus::canvas_hook;
        if (!g || !g->ctx || ordinals.count(g) || ordinals.size() >= size_t(INT32_MAX)) { partial(); return; }
        const int32_t modules = nodus_headless_get_module_count(g);
        if (modules < 0) { partial(); return; }
        const int32_t index = static_cast<int32_t>(snapshot.canvases.size());
        ordinals.emplace(g, index);
        snapshot.canvases.push_back({parent, owner, owner_row, uint32_t(modules), steady_ns()});
        follow_loan(g);
        const size_t first_table = snapshot.tables.size();
        struct Child { NodusHeadlessGraph* graph; int32_t module, row; };
        std::vector<Child> children;
        for (int32_t m = 0; m < modules; ++m) {
            TimingTable table;
            auto& t = table.head;
            t.canvas = index; t.module = m;
            t.uuid = nodus_headless_get_module_uuid(g, m);
            nodus_headless_get_module_exec_mode(g, m, &t.mode);
            int32_t paused = 0;
            if (nodus_headless_get_module_paused(g, m, &paused) && paused) t.flags |= timing_table_paused;
            if (nodus_headless_get_module_timing(g, m, &t.runs, &t.wall_seconds))
                t.flags |= timing_table_measured;
            if (const auto name = g->module_identity.find(m); name != g->module_identity.end()) table.name = name->second;
            else if (GP_CanvasModuleDesc d{}; nodus_headless_get_module_desc(g, m, &d)) table.name.assign(d.label, strnlen(d.label, sizeof(d.label)));
            const int32_t rows = nodus_headless_get_module_row_count(g, m);
            if (rows < 0) partial();
            if (meter && may_join(g, m, !paused)) t.flags |= timing_table_joinable;
            for (int32_t r = 0; r < rows; ++r) {
                GP_CanvasModuleRowInfo info{};
                const int needed = gp_canvas_get_declared_module_row(g->ctx, m, r, &info, nullptr, 0);
                if (needed < 0 || needed == INT32_MAX) { partial(); continue; }
                TimingRow row;
                row.head.canvas = index; row.head.module = m; row.head.row = r;
                row.head.kind = info.kind; row.head.tool = info.tool; row.head.tool_origin = info.tool_origin;
                if (needed) {
                    row.name.resize(size_t(needed) + 1);
                    if (gp_canvas_get_declared_module_row(g->ctx, m, r, &info, row.name.data(), needed + 1) != needed) {
                        partial(); continue;
                    }
                    row.name.resize(size_t(needed));
                }
                if (info.kind == 1 && !row.name.empty()) {
                    const auto* tool = static_cast<const ITool*>(gp_canvas_module_row_tool(g->ctx, m, r));
                    auto& registry = tool_registry_global();
                    const auto* entry = registry.find(row.name);
                    ToolCaps caps = tool ? tool->caps() : ToolCaps::None;
                    if (entry) caps |= entry->caps;
                    if ((caps & ToolCaps::PythonInterpreter) != ToolCaps::None)
                        t.flags |= timing_table_python;
                    if ((caps & ToolCaps::PythonCallout) != ToolCaps::None)
                        t.flags |= timing_table_python_callout;
                    if ((caps & ToolCaps::GpuWork) != ToolCaps::None)
                        t.flags |= timing_table_gpu_work;
                    if ((caps & ToolCaps::Capsule) != ToolCaps::None)
                        t.flags |= timing_table_capsule;
                    if ((caps & ToolCaps::CapsuleDormant) != ToolCaps::None)
                        t.flags |= timing_table_capsule_dormant;
                    if ((caps & ToolCaps::CapsuleWaking) != ToolCaps::None)
                        t.flags |= timing_table_capsule_waking;
                    if ((caps & ToolCaps::CapsuleFailed) != ToolCaps::None)
                        t.flags |= timing_table_capsule_failed;
                }
                if (canvas_holder(row.name)) {
                    if (auto* nested = static_cast<NodusHeadlessGraph*>(gp_canvas_row_nested_canvas(g->ctx, m, r))) {
                        children.push_back({nested, m, r});
                    }
                }
                ++t.row_count;
                if (rows == 1 && canvas_holder(row.name) && table.name.starts_with(supercanvas_member)) {
                    t.flags |= timing_table_supercanvas_member;
                    table.name = "Instance " + table.name.substr(supercanvas_member.size());
                }
                snapshot.rows.push_back(std::move(row));
            }
            snapshot.tables.push_back(std::move(table));
        }
        static const std::vector<GP_EdgeMeterTotals> none;
        const auto& mine = meter ? metered.emplace(g->table, totals(g->table)).first->second : none;
        if (meter) {
            snapshot.canvas_meter_ns.resize(snapshot.canvases.size());
            snapshot.canvas_meter_ns[size_t(index)] = gp_table_meter_own_ns(g->table);
        }
        for (int32_t e = 0, count = nodus_headless_get_edge_count(g); e < count; ++e) {
            GP_CanvasEdgeDesc edge{};
            int32_t type = 0;
            if (!nodus_headless_get_edge(g, e, &edge, &type) ||
                edge.a_module < 0 || edge.a_module >= modules || edge.b_module < 0 || edge.b_module >= modules) {
                partial(); continue;
            }
            snapshot.edges.push_back({index, edge.a_module, edge.a_contact_idx, edge.b_module, edge.b_contact_idx, type});
            if (!meter) continue;
            NodusCableContract now{};
            nodus_headless_get_edge_contract(g, e, &now);
            snapshot.edge_readings.push_back(reading(mine, g->edges[size_t(e)].table_edge_idx, now));
        }
        for (const auto& child : children) nested(g, child.graph, index, child.module, child.row, first_table + size_t(child.module));
    }

    void wires(NodusHeadlessGraph* g) {
        const auto id = [&](NodusHeadlessGraph* canvas) {
            const auto at = ordinals.find(canvas);
            return at == ordinals.end() ? int32_t{-1} : at->second;
        };
        auto* top = tree_top(g);
        for (int32_t w = 0, count = nodus_headless_wire_count(g); w < count; ++w) {
            NodusHeadlessGraph *from = nullptr, *to = nullptr;
            int32_t fm = -1, fc = -1, tm = -1, tc = -1;
            if (!nodus_headless_wire_ends(g, w, &from, &fm, &fc, &to, &tm, &tc)) continue;
            const int32_t fi = id(from), ti = id(to);
            if (fi < 0 && ti < 0) continue; // neither end belongs to the observed subtree
            snapshot.wires.push_back({fi, fm, fc, ti, tm, tc, nodus_headless_wire_plugged(g, w)});
            if (!meter) continue;
            NodusCableContract now{};
            nodus_headless_get_wire_contract(g, w, &now);
            int32_t slot = -1;
            const auto& ends = top->tree_wire_ends[size_t(w)];
            GP_TableContext* fifo = wire_fifo(top, ends, &slot);
            // A joined wire's store is in its writing canvas's table, read with that canvas if it was reached.
            auto at = metered.find(fifo);
            if (at == metered.end()) at = metered.emplace(fifo, ends.joined ? std::vector<GP_EdgeMeterTotals>{} : totals(fifo)).first;
            snapshot.wire_readings.push_back(reading(at->second, slot, now));
            snapshot.wire_readings.back().joined = ends.joined;
        }
    }
};

}  // namespace

// What a canvas last said of itself and those below it, numbered from 0. `graphs` only names them.
struct CanvasLook {
    uint64_t taken_ns = 0, meter = 0;
    nodus::canvas_hook::TimingSnapshot snapshot;
    std::vector<NodusHeadlessGraph*> graphs;
    std::map<GP_TableContext*, std::vector<GP_EdgeMeterTotals>> metered;
};

namespace {

// By the canvas itself, between two of its ticks.
void leave_look(NodusHeadlessGraph* g, uint64_t asked_ns) noexcept try {
    const uint64_t now = steady_ns();
    TimingObservation own;
    own.asked_ns = asked_ns;
    own.meter = tree_top(g)->meter_loan.load(std::memory_order_acquire);
    own.canvas(g);
    auto look = std::make_shared<CanvasLook>();
    look->taken_ns = own.busy ? 0 : now;        // one below was busy itself: this will do, but a later one is better
    look->meter = own.meter;
    look->graphs.resize(own.snapshot.canvases.size());
    for (const auto& [graph, at] : own.ordinals) look->graphs[size_t(at)] = graph;
    look->snapshot = std::move(own.snapshot);
    look->metered = std::move(own.metered);
    std::lock_guard<std::mutex> lock(g->look_mu);
    g->look = std::move(look);
} catch (...) {}    // looking cannot fault the scheduler: the last one stays

void TimingObservation::put(const CanvasLook& look, int32_t parent, int32_t owner, int32_t owner_row) {
    const auto& from = look.snapshot;
    const int32_t base = int32_t(snapshot.canvases.size());
    for (const auto* graph : look.graphs) if (ordinals.count(const_cast<NodusHeadlessGraph*>(graph))) { partial(); return; }
    snapshot.header.flags |= from.header.flags & nodus::canvas_hook::timing_topology_partial;
    for (size_t i = 0; i < from.canvases.size(); ++i) {
        auto c = from.canvases[i];
        if (i) c.parent_canvas += base;
        else { c.parent_canvas = parent; c.parent_module = owner; c.parent_row = owner_row; }
        snapshot.canvases.push_back(c);
        ordinals.emplace(look.graphs[i], base + int32_t(i));
    }
    for (auto t : from.tables) { t.head.canvas += base; snapshot.tables.push_back(std::move(t)); }
    for (auto r : from.rows) { r.head.canvas += base; snapshot.rows.push_back(std::move(r)); }
    for (auto e : from.edges) { e.canvas += base; snapshot.edges.push_back(e); }
    snapshot.edge_readings.insert(snapshot.edge_readings.end(), from.edge_readings.begin(), from.edge_readings.end());
    if (meter) {
        snapshot.canvas_meter_ns.resize(snapshot.canvases.size());
        std::copy(from.canvas_meter_ns.begin(), from.canvas_meter_ns.end(), snapshot.canvas_meter_ns.begin() + base);
    }
    for (const auto& [table, read] : look.metered) metered.emplace(table, read);
}

void TimingObservation::nested(NodusHeadlessGraph* g, NodusHeadlessGraph* child, int32_t parent, int32_t module, int32_t row, size_t holder) {
    std::shared_ptr<const CanvasLook> look;
    if (std::unique_lock<std::mutex> between(child->stepping, std::try_to_lock); between) {
        nodus_headless_row_canvas(g, module, row);          // so that it knows whose loan it follows
        if (snapshot.tables[holder].head.mode != 3 && !gp_canvas_free_workers_running(g->ctx)) return canvas(child, parent, module, row);
        // Free workers step it at any time, so the next look may find it busy: it keeps this one, to be given then.
        leave_look(child, asked_ns);
        { std::lock_guard<std::mutex> lock(child->look_mu); look = child->look; }
        if (look && look->meter == meter && look->taken_ns) return put(*look, parent, module, row);
    }
    still = false;
    { std::lock_guard<std::mutex> lock(child->look_mu); look = child->look; }
    const bool counts = look && look->meter == meter;       // another loan's counts are not these
    if (!counts || look->taken_ns < asked_ns) {
        ++busy;
        child->look_wanted.store(asked_ns, std::memory_order_release);
    }
    if (counts) return put(*look, parent, module, row);
    snapshot.tables[holder].head.flags |= nodus::canvas_hook::timing_table_nested_unavailable;
    partial();
}

// What one call costs here: the quickest of a few short rounds, so a pause of the machine is not counted.
template<class Work> double nanoseconds_each(const Work& work) {
    double best = std::numeric_limits<double>::max();
    for (int round = 0; round < 5; ++round) {
        const auto a = std::chrono::steady_clock::now();
        for (int k = 0; k < 256; ++k) work();
        best = std::min(best, std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - a).count() / 256.);
    }
    return best;
}

// What the looking costs, put with the readings it took.
void observe_costs(NodusHeadlessGraph* g, TimingObservation& observed, std::chrono::steady_clock::time_point began) {
    static const double clock_ns = nanoseconds_each([] { (void)std::chrono::high_resolution_clock::now(); });
    observed.snapshot.clock_ns = clock_ns;
    if (observed.meter) {
        observed.snapshot.tensor_ns = g->meter_tensor_ns;
        if (g->tree_wires) observed.snapshot.wires_meter_ns = gp_table_meter_own_ns(g->tree_wires);
    }
    observed.snapshot.observe_ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - began).count());
}

// Connection topology comes from the live transport, even with nobody looking through that link.
void see_links(NodusHeadlessGraph* g, nodus::canvas_hook::TimingSnapshot& snapshot) {
    if (snapshot.canvases.empty()) return;
    for (const auto& id : g->registered_links) {
        const int32_t table = module_by_label(g, "link " + id + " bulk send");
        if (table < 0 || uint32_t(table) >= snapshot.canvases.front().module_count) continue;
        nodus::link::EndpointReport report;
        if (!nodus::link::link_endpoint_report(id, &report)) continue;
        if (g->graph_report && nodus::link::play_link_name(id) && report.role == nodus::link::Role::Host)
            g->graph_report->observe_play_seat(id, table, report.connection);
        if (report.state != nodus::link::EndpointState::Linked) continue;
        nodus::canvas_hook::TimingLink link{table, uint32_t(report.role), report.connection, {}};
        if (!nodus::canvas_hook::valid_timing_link(link, snapshot.canvases.front().module_count)) continue;
        uint64_t counters[16]{};
        nodus::link::link_report_counters(report, counters);
        std::copy_n(counters + 2, link.counts.size(), link.counts.begin());
        snapshot.links.push_back(link);
    }
}

// `force`: now, busy canvases as they last were. `begin`: from now on, as soon as all of them have been read.
void report_graph_checkpoint(NodusHeadlessGraph* g, std::chrono::steady_clock::time_point now,
                             bool force = false, bool begin = false) noexcept {
    auto* report = g->graph_report.get();
    if (begin) { g->report_asked_ns = steady_ns(); g->report_tries = 0; }
    if (!report || !report->due(now, force || g->report_asked_ns)) return;
    const auto began = std::chrono::steady_clock::now();
    try {
        // The report turns nothing on: it has the tables' times and the paths' counts while somebody has them lent.
        TimingObservation observed;
        if (force || !g->report_asked_ns) g->report_asked_ns = steady_ns();
        observed.asked_ns = g->report_asked_ns;
        observed.meter = g->meter_loan.load(std::memory_order_acquire);
        observed.snapshot.header.monotonic_ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
            now.time_since_epoch()).count());
        observed.canvas(g);
        if (observed.busy && !force && ++g->report_tries < kLookTries) return;     // at one of the next boundaries
        g->report_asked_ns = 0; g->report_tries = 0;
        if (g->timing_on || g->timing_asked) observed.snapshot.header.flags |= nodus::canvas_hook::timing_measurement_enabled;
        see_units(g, observed.ordinals, observed.snapshot, observed.still);
        see_kits(g, observed.ordinals, observed.snapshot);
        see_copies(g, observed.snapshot);
        see_links(g, observed.snapshot);
        observed.wires(g);
        observe_costs(g, observed, began);
        if (!observed.snapshot.canvases.empty())
            report->offer(std::move(observed.snapshot), now, g->tick_id);
    } catch (...) {
        // Optional diagnostics cannot fault the scheduler. The writer's last complete
        // checkpoint remains readable if this observation could not be copied.
        g->report_asked_ns = 0; g->report_tries = 0;
    }
}

// ---- graph policy (graph_policy.h): run modes and edge and port contracts as numbers, one change for the tree ----

// The canvases in the order a TimingSnapshot numbers them, and the fingerprint of everything an index can name.
struct PolicyTopology {
    std::vector<NodusHeadlessGraph*> canvases;
    uint64_t fingerprint = 1469598103934665603ull;
    // A joined canvas edge and its tree wire share one FIFO: the wire of each such edge.
    std::map<std::pair<const NodusHeadlessGraph*, int32_t>, int32_t> joined;
    void mix_words(const int32_t* words, int count) {
        for (int k = 0; k < count; ++k) {
            fingerprint ^= uint32_t(words[k]);
            fingerprint *= 1099511628211ull;
            fingerprint ^= fingerprint >> 29;
        }
    }
    void walk(NodusHeadlessGraph* g, int32_t parent, int32_t module, int32_t row, PolicySuspension& held) {
        const int32_t ordinal = int32_t(canvases.size());
        canvases.push_back(g);
        const int32_t modules = nodus_headless_get_module_count(g);
        const int32_t head[] = {parent, module, row, modules, int32_t(g->edges.size())};
        mix_words(head, 5);
        struct Child { NodusHeadlessGraph* graph; int32_t module, row; };
        std::vector<Child> children;
        for (int32_t m = 0; m < modules; ++m) {
            const int32_t rows = nodus_headless_get_module_row_count(g, m);
            // A running Free table's live rows are not looked at. One that holds a canvas may be stepping it, so its
            // canvas's workers stop first; one that holds none has nothing below it.
            int32_t mode = -1;
            if (gp_canvas_free_workers_running(g->ctx) && nodus_headless_get_module_exec_mode(g, m, &mode) && mode == 3) {
                bool holds = false;
                for (int32_t r = 0; r < rows && !holds; ++r) {
                    GP_CanvasModuleRowInfo info{};
                    char name[256] = {};
                    holds = gp_canvas_get_declared_module_row(g->ctx, m, r, &info, name, sizeof(name)) > 0 &&
                            TimingObservation::canvas_holder(name);
                }
                if (!holds) continue;
                held.hold(g);
                if (!held.ok) return;
            }
            for (int32_t r = 0; r < rows; ++r)
                if (auto* child = nodus_headless_row_canvas(g, m, r); child && child != g) children.push_back({child, m, r});
        }
        for (const auto& e : g->edges) {
            const int32_t ends[] = {e.desc.a_module, e.desc.a_contact_idx, e.desc.b_module, e.desc.b_contact_idx};
            mix_words(ends, 4);
        }
        for (const auto& c : children) {
            walk(c.graph, ordinal, c.module, c.row, held);
            if (!held.ok) return;
        }
    }
    PolicyTopology(NodusHeadlessGraph* top, PolicySuspension& held) {
        walk(top, -1, -1, -1, held);
        if (!held.ok) return;
        std::unordered_map<const NodusHeadlessGraph*, int32_t> ordinal;
        for (size_t i = 0; i < canvases.size(); ++i) ordinal.emplace(canvases[i], int32_t(i));
        const auto of = [&](const NodusHeadlessGraph* g) { const auto at = ordinal.find(g); return at == ordinal.end() ? -1 : at->second; };
        for (size_t i = 0; i < top->tree_wire_ends.size(); ++i) {
            const auto& w = top->tree_wire_ends[i];
            if (w.joined) {
                joined.emplace(std::make_pair(w.from, joined_edge(w, true)), int32_t(i));
                joined.emplace(std::make_pair(w.to, joined_edge(w, false)), int32_t(i));
            }
            const int32_t ends[] = {of(w.from), w.from_module, w.from_contact, of(w.to), w.to_module, w.to_contact, w.joined};
            mix_words(ends, 7);
        }
        if (!fingerprint) fingerprint = 1;   // 0 is a request's "unchecked"
    }
};

struct HeldTree {
    PolicySuspension held;
    PolicyTopology tree;
    explicit HeldTree(NodusHeadlessGraph* top) : tree(top, held) {}
};
// The whole tree between two ticks for as long as what is returned is kept, and its canvases; null if one could not be held.
}  // namespace
static std::shared_ptr<void> hold_tree(NodusHeadlessGraph* top, std::vector<NodusHeadlessGraph*>& canvases) {
    auto all = std::make_shared<HeldTree>(top);
    if (!all->held.ok) return nullptr;
    canvases = all->tree.canvases;
    return all;
}
namespace {

// The meter's loan begins, at the top's boundary, in every canvas that stands between two ticks; one in the middle of a tick
// joins by itself before its next, and counts here with the paths it last had. Returns the paths of `g` and those below it.
int32_t join_loan(NodusHeadlessGraph* g) {
    follow_loan(g);
    int64_t paths = int64_t(g->edges.size());
    for (int32_t m = 0, modules = nodus_headless_get_module_count(g); m < modules; ++m)
        for (int32_t r = 0, rows = nodus_headless_get_module_row_count(g, m); r < rows; ++r) {
            GP_CanvasModuleRowInfo info{};
            char name[256] = {};
            if (gp_canvas_get_declared_module_row(g->ctx, m, r, &info, name, sizeof(name)) <= 0 || !TimingObservation::canvas_holder(name)) continue;
            auto* child = static_cast<NodusHeadlessGraph*>(gp_canvas_row_nested_canvas(g->ctx, m, r));
            if (!child || child == g) continue;
            std::unique_lock<std::mutex> between(child->stepping, std::try_to_lock);
            if (between) nodus_headless_row_canvas(g, m, r);
            paths += between ? join_loan(child) : child->paths_below.load(std::memory_order_relaxed);
        }
    g->paths_below.store(int32_t(std::min<int64_t>(paths, INT32_MAX)), std::memory_order_relaxed);
    return g->paths_below.load(std::memory_order_relaxed);
}
int32_t wire_paths(NodusHeadlessGraph* top, bool on) { return top->tree_wires ? gp_table_meter_edges(top->tree_wires, on ? 1 : 0) : 0; }

// a tick count of 0 stops. A new name starts the readings and the page's window again from zero.
int32_t request_edge_meter(NodusHeadlessGraph* top, int32_t ticks, const std::string& name, int32_t every_ms = -1) {
    if (top->parent || ticks < 0 || name.size() > 200 || (every_ms != -1 && (every_ms < 500 || every_ms > 600000))) return -1;
    if (top->meter_until && (!ticks || (!name.empty() && name != top->meter_name))) {
        report_graph_checkpoint(top, std::chrono::steady_clock::now(), true);   // the window's last readings
        top->meter_until = 0;
        top->meter_loan.store(0, std::memory_order_release);
        follow_loan(top);                // the others before their next tick
        wire_paths(top, false);
        if (top->graph_report) top->graph_report->end_window();
    }
    if (!ticks) return 0;
    const bool fresh = !top->meter_until;
    const uint64_t already = fresh ? 0 : top->meter_until;
    if (fresh) top->meter_loan.store(++top->loans, std::memory_order_release);
    // Asked again, nothing is gone through: a canvas added since joins by itself.
    const int32_t paths = (fresh ? join_loan(top) : top->paths_below.load(std::memory_order_relaxed)) + wire_paths(top, true);
    top->meter_until = std::max(name.empty() ? already : 0, top->tick_id + uint64_t(ticks));
    if (fresh) {
        const uint64_t shape[1] = {1};
        const uint64_t sample = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
        NodusTensorDesc desc{};
        top->meter_tensor_ns = sample ? nanoseconds_each([&] { nodus_tensor_describe(sample, &desc); }) : 0.;
        if (sample) nodus_tensor_destroy(sample);
        top->meter_name = name;
        if (top->graph_report) top->graph_report->begin_window(name.empty() ? "edges" : name);
        report_graph_checkpoint(top, std::chrono::steady_clock::now(), false, true);   // where the window's times start
    }
    if (every_ms > 0 && top->graph_report) top->graph_report->window_every(std::chrono::milliseconds(every_ms));
    return paths;
}

// A linked instance's snapshot, for the report only. The decoder checks every count and index of the peer's bytes.
int32_t take_peer_graph(NodusHeadlessGraph* top, const nodus::canvas_hook::RequestHead& h, const std::string& name, const uint8_t* data) {
    if (!top->parent && h.a != 1) copy_seen(top, name);
    if (top->parent || !top->graph_report || name.empty() || name.size() > 200) return -1;
    if (h.a == 1) {     // passed on by the peer `name`: its own name for that one, and its own end of the link between them
        nodus::graph_peer::Peer passed;
        if (!nodus::graph_peer::decode_peer(data, h.data_bytes, passed) || passed.name.empty() || passed.name.size() > 200 || !passed.link.via.empty()) return -1;
        passed.link.via = name;
        const auto tables = int32_t(passed.snapshot.tables.size());
        return top->graph_report->offer_peer(passed.name, std::move(passed.snapshot), passed.link) ? tables : -1;
    }
    if (h.a == -1 && !h.data_bytes) { top->graph_report->drop_peer(name); return 0; }
    nodus::canvas_hook::Result result;
    nodus::canvas_hook::TimingSnapshot snapshot;
    if (!nodus::canvas_hook::decode_timing_snapshot(data, h.data_bytes, result, snapshot)) return -1;
    const auto tables = int32_t(snapshot.tables.size());
    // The link it came over: the one whose bulk send row stands in the table that hands this on.
    house_load::GraphPeerLink link;
    link.here = h.module;
    std::optional<nodus::link::LinkId> play;
    for (int32_t r = 0, n = nodus_headless_get_module_row_count(top, h.module); r < n; ++r) {
        GP_CanvasModuleRowInfo info{};
        char id[256] = {};
        if (!nodus_headless_get_module_row(top, h.module, r, &info, id, sizeof(id))) continue;
        const std::string row(id), suffix = ".bulk.send";
        if (row.size() <= suffix.size() || row.compare(row.size() - suffix.size(), suffix.size(), suffix)) continue;
        const auto endpoint = row.substr(0, row.size() - suffix.size());
        nodus::link::EndpointReport report;
        if (!nodus::link::link_endpoint_report(endpoint, &report)) continue;
        if (endpoint == name && nodus::link::play_link_name(endpoint) && report.role == nodus::link::Role::Host)
            play = report.connection;
        uint64_t c[16] = {};
        nodus::link::link_report_counters(report, c);
        link.counts = {c[2], c[3], c[4], c[5], c[6], c[7], c[8], c[9], c[10]};
    }
    return top->graph_report->offer_peer(name, std::move(snapshot), link, play) ? tables : -1;
}

// Somebody looks for so many ticks of a sixtieth of a second; 0 ends it. `until` is one of the top's watched_... times.
void see_watcher(uint64_t& until, int32_t ticks) {
    until = ticks > 0 ? std::max(until, steady_ns() + uint64_t(ticks) * uint64_t{1000000000} / 60) : 0;
}
// The page's viewers, by what each has on it: lines "all", "here" and "feed <name>".
void see_viewers(NodusHeadlessGraph* top, int32_t ticks, const std::string& text) {
    std::istringstream in(text);
    std::erase_if(top->watched_feeds, [now = steady_ns()](const auto& f) { return f.second < now; });
    for (std::string l; std::getline(in, l);) {
        if (l == "all") see_watcher(top->watched_all_ns, ticks);
        else if (l == "here") see_watcher(top->watched_here_ns, ticks);
        else if (l.rfind("feed ", 0) == 0 && l.size() <= 205 && top->watched_feeds.size() < 64) see_watcher(top->watched_feeds[l.substr(5)], ticks);
    }
}

// Op::Watched: the milliseconds, and in `said` the lines canvas_hook.h describes; -1 when it was not asked rightly.
int32_t run_watched(NodusHeadlessGraph* g, const nodus::canvas_hook::RequestHead& h, const std::string& text, const uint8_t* data, std::string& said) {
    if (g->parent || h.a < 0 || h.a > 2 || h.b < 0 || h.b > 1) return -1;
    const uint64_t now = steady_ns();
    const auto left = [&](uint64_t until) { return until > now ? int32_t(std::min<uint64_t>((until - now) / 1000000 + 1, INT32_MAX)) : 0; };
    if (h.b == 1) {
        if (h.a || h.data_bytes || text.rfind("feed ", 0) != 0) return -1;
        // A report that is written to a file is looked at by whoever opens it: that instance always looks at its linked ones.
        if (g->graph_report && g->graph_report->has_file()) return 1000;
        const auto at = g->watched_feeds.find(text.substr(5));
        return left(std::max(g->watched_all_ns, at == g->watched_feeds.end() ? 0 : at->second));
    }
    const auto each = [](const std::string& s, auto&& f) { std::istringstream in(s); for (std::string l; std::getline(in, l);) if (!l.empty()) f(l); };
    std::vector<std::string> rest, by, resting;
    bool good = true;
    each(text, [&](const std::string& l) { if (l.rfind("rest ", 0) == 0) rest.push_back(l.substr(5)); else if (l.rfind("by ", 0) == 0) by.push_back(l.substr(3)); else good = false; });
    each(std::string(reinterpret_cast<const char*>(data), size_t(h.data_bytes)), [&](const std::string& l) {
        const int32_t m = module_by_label(g, l);
        int32_t paused = 0;
        if (m < 0 || !nodus_headless_get_module_paused(g, m, &paused) || !paused) return;
        if (h.a == 2) nodus_headless_set_module_paused(g, m, 0); else resting.push_back(l);
    });
    if (!good) return -1;
    if (h.a == 1) for (const auto& l : rest) {
        const int32_t m = module_by_label(g, l);
        int32_t paused = 0;
        if (m >= 0 && nodus_headless_get_module_paused(g, m, &paused) && !paused && nodus_headless_set_module_paused(g, m, 1)) resting.push_back(l);
    }
    uint64_t moved = 0;
    for (const auto& l : by) if (const int32_t m = module_by_label(g, l); m >= 0)
        for (int32_t e = 0, n = nodus_headless_get_edge_count(g); e < n; ++e) {
            GP_CanvasEdgeDesc d{};
            if (nodus_headless_get_edge(g, e, &d, nullptr) && d.a_module == m) moved += gp_table_edge_sent(g->table, g->edges[size_t(e)].table_edge_idx);
        }
    for (const auto& l : by) if (const int32_t m = module_by_label(g, l); m >= 0)
        for (int32_t c = 0, n = nodus_headless_get_module_row_count(g, m) * GP_CANVAS_ROW_PORT_STRIDE; c < n; ++c) {
            GP_TableContext* wire = nullptr;                                  // and its wires to other canvases
            int at = -1;
            for (int k = 0; gp_canvas_tree_wire_at(g->ctx, m, GP_CANVAS_ROW_PORT_CONTACT_BASE + c, 1, k, &wire, &at); ++k) moved += gp_table_edge_sent(wire, at);
        }
    g->resting.store(!resting.empty(), std::memory_order_relaxed);
    said = "moved " + std::to_string(moved) + "\n";
    for (const auto& l : resting) said += "resting " + l + "\n";
    return left(std::max({g->watched_ns, g->watched_here_ns, g->watched_all_ns}));
}

// Each boundary of a tree with a loan: it runs out here, and the wires between canvases, in a table no scheduler steps,
// are fed.
void serve_edge_meter(NodusHeadlessGraph* top) {
    if (top->parent) return;
    if (top->timing_ticks.load(std::memory_order_relaxed) > 0 && top->timing_ticks.fetch_sub(1, std::memory_order_acq_rel) == 1) follow_loan(top);
    if (!top->meter_until) return;
    if (top->tick_id >= top->meter_until && steady_ns() >= top->watched_last()) { request_edge_meter(top, 0, ""); return; }
    // The last reading waits for nobody, so a canvas that is always busy is asked for its own a little before.
    if (top->graph_report && top->tick_id + kLookTries == top->meter_until)
        report_graph_checkpoint(top, std::chrono::steady_clock::now(), false, true);
    if (top->tree_wires) gp_table_meta_feed_tick(top->tree_wires, top->tick_id);
}

using PolicySetting = NodusHeadlessGraph::PolicySetting;

bool set_policy(NodusHeadlessGraph* top, const PolicySetting& s, int32_t value) {
    switch (s.kind) {
    case PolicySetting::keep:
    case PolicySetting::length: {
        const auto set = s.kind == PolicySetting::keep ? gp_table_edge_set_keep : gp_table_edge_set_length;
        if (!s.canvas) {   // a reseated wire has a fresh FIFO: the one it has now
            int32_t slot = -1;
            auto* fifo = wire_fifo(top, top->tree_wire_ends[size_t(s.a)], &slot);
            return set(fifo, slot, value) != 0;
        }
        return set(static_cast<GP_TableContext*>(const_cast<void*>(s.fifo)), s.slot, value) != 0;
    }
    case PolicySetting::on_change:
        return s.canvas ? gp_table_edge_set_delta_mode(static_cast<GP_TableContext*>(const_cast<void*>(s.fifo)), s.slot, value) != 0
                        : nodus_headless_set_wire_on_change(top, s.a, value) != 0;
    case PolicySetting::empty: return nodus_headless_set_port_empty(s.canvas, s.a, s.b, value) != 0;
    case PolicySetting::skip: return nodus_headless_set_module_exec_skip_count(s.canvas, s.a, value) != 0;
    case PolicySetting::clock: return nodus_headless_set_module_free_clock(s.canvas, s.a, value) != 0;
    case PolicySetting::guard: return gp_canvas_set_module_guard(s.canvas->ctx, s.a, value) != 0;
    case PolicySetting::workers: {
        auto* held = held_canvas(s.canvas, s.a);
        return held && gp_canvas_set_parallel_worker_limit(held->ctx, value) != 0;
    }
    case PolicySetting::batch: return gp_canvas_set_module_batch(s.canvas->ctx, s.a, value) != 0;
    case PolicySetting::level: case PolicySetting::budget: {        // one setting of the table's, two of the policy's
        int level = 0, budget = 0;
        if (!gp_canvas_get_module_stress(s.canvas->ctx, s.a, &level, &budget)) return false;
        (s.kind == PolicySetting::level ? level : budget) = value;
        return gp_canvas_set_module_stress(s.canvas->ctx, s.a, level, budget) != 0;
    }
    case PolicySetting::mode: return nodus_headless_set_module_exec_mode(s.canvas, s.a, value) != 0;
    case PolicySetting::paused: return nodus_headless_set_module_paused(s.canvas, s.a, value) != 0;
    case PolicySetting::plugged: return nodus_headless_set_wire_plugged(top, s.a, value) != 0;
    }
    return false;
}

// What a path record names: its FIFO, its reading port, and its settings now. An unused wire slot has no settings.
struct PolicyPath {
    NodusCableContract now{};
    NodusHeadlessGraph *from = nullptr, *to = nullptr;
    int32_t from_module = -1, from_contact = -1, to_module = -1, to_contact = -1, slot = -1, wire = -1;
    int32_t end_module = -1, end_contact = -1;   // the path's own last port; a joined one's reader may be this edge's end
    GP_TableContext* fifo = nullptr;
    bool joined = false;
};
bool policy_path(NodusHeadlessGraph* top, const PolicyTopology& t, int32_t canvas, int32_t index, PolicyPath& out) {
    if (index < 0) return false;
    if (canvas < 0) {
        if (canvas != -1 || !nodus_headless_get_wire_contract(top, index, &out.now)) return false;
        const auto& ends = top->tree_wire_ends[size_t(index)];
        out.from = ends.from; out.to = ends.to; out.to_module = ends.to_module; out.to_contact = ends.to_contact;
        out.from_module = ends.from_module; out.from_contact = ends.from_contact; out.end_module = ends.to_module; out.end_contact = ends.to_contact;
        out.fifo = wire_fifo(top, ends, &out.slot);
        out.wire = index; out.joined = ends.joined;
        return true;
    }
    if (size_t(canvas) >= t.canvases.size()) return false;
    auto* g = t.canvases[size_t(canvas)];
    if (size_t(index) >= g->edges.size() || !nodus_headless_get_edge_contract(g, index, &out.now)) return false;
    const auto& edge = g->edges[size_t(index)];
    out.from = out.to = g;
    out.to_module = out.end_module = edge.desc.b_module; out.to_contact = out.end_contact = edge.desc.b_contact_idx;
    out.from_module = edge.desc.a_module; out.from_contact = edge.desc.a_contact_idx;
    out.fifo = g->table; out.slot = edge.table_edge_idx;
    // A joined canvas endpoint and its tree wire share one FIFO: both names give the same store.
    // The reading port stays the one this edge ends at.
    if (const auto at = t.joined.find({g, out.slot}); at != t.joined.end()) {
        const auto& ends = top->tree_wire_ends[size_t(at->second)];
        out.fifo = wire_fifo(top, ends, &out.slot);
        out.from = ends.from; out.to = ends.to; out.wire = at->second; out.joined = true;
        out.from_module = ends.from_module; out.from_contact = ends.from_contact; out.end_module = ends.to_module; out.end_contact = ends.to_contact;
    }
    return true;
}

// The port of the fused table `unit` of `c` that stands for a contact of a table it was made of.
bool fused_port_of(NodusHeadlessGraph* c, int32_t unit, NodusHeadlessGraph* g, int32_t module, int32_t contact, int32_t& port) {
    int32_t paused = 1;
    FusedTable was;
    if (!nodus_headless_get_module_paused(c, unit, &paused) || paused || !read_fused(c, unit, false, was)) return false;
    for (size_t p = 0; p < was.ends.size(); ++p)
        if (const auto& e = was.ends[p]; (e.canvas ? e.canvas : c) == g && e.module == module && e.contact == contact) { port = kRowPorts + int32_t(p); return true; }
    return false;
}
std::string place_text(NodusHeadlessGraph* g, int32_t module) {
    char place[1024] = {};
    return g && nodus_headless_place_of(g, module, place, sizeof(place)) >= 0 ? place : "";
}
// A setting went from one value to another: what it was built with stays known until it is back.
void remember_built(NodusHeadlessGraph* top, const PolicySetting& s, int32_t was, int32_t now) {
    if (was == now) return;
    NodusHeadlessGraph::BuiltPlace at{s.kind, "", 0, "", 0};
    if (s.kind == PolicySetting::empty) at = {s.kind, "", 0, place_text(s.canvas, s.a), s.b};
    else if (s.from_module >= 0) at = {s.kind, place_text(s.from, s.from_module), s.from_contact, place_text(s.to, s.to_module), s.to_contact};
    else at = {s.kind, place_text(s.canvas, s.a), 0, "", 0};
    const auto [found, fresh] = top->policy_built.emplace(std::move(at), was);
    if (!fresh && found->second == now) top->policy_built.erase(found);
}

bool clock_followed(NodusHeadlessGraph* top, const std::vector<NodusHeadlessGraph*>& all, int32_t clock, nodus::ClockSource& out) {
    const auto at = size_t(-clock - NodusHeadlessGraph::kClockLink);
    if (at >= top->clock_links.size()) return false;
    const auto& link = top->clock_links[at];
    NodusHeadlessGraph* g = top;
    const int32_t module = link.place.empty() ? -1 : nodus_headless_find_place(top, link.place.c_str(), &g);
    if (module < 0 && !link.place.empty()) return false;
    if (link.contact < 0) {
        auto* held = link.place.empty() ? top : held_canvas(g, module);
        out.ticks = held ? gp_canvas_ticks(held->ctx) : nullptr;
        return out.ticks != nullptr;
    }
    const auto cable = [&](NodusHeadlessGraph* c, int32_t table, int32_t contact) {
        for (const auto& e : c->edges)
            if ((e.desc.b_module == table && e.desc.b_contact_idx == contact) || (e.desc.a_module == table && e.desc.a_contact_idx == contact)) {
                out.table = c->table; out.edge = e.table_edge_idx;
                return true;
            }
        for (const auto& w : top->tree_wire_ends)
            if ((w.to == c && w.to_module == table && w.to_contact == contact) || (w.from == c && w.from_module == table && w.from_contact == contact)) {
                int32_t slot = -1;
                out.table = wire_fifo(top, w, &slot); out.edge = slot;
                return out.table != nullptr && slot >= 0;
            }
        return false;
    };
    if (cable(g, module, link.contact)) return true;
    // The table stands in a fused one: its cable is on that one's port.
    for (auto* c : all) for (int32_t m = 0, n = nodus_headless_get_module_count(c); m < n; ++m) {
        int32_t port = -1;
        if (fused_port_of(c, m, g, module, link.contact, port) && cable(c, m, port)) return true;
    }
    return false;
}

// A linked clock's number (NodusHeadlessGraph::ClockLink) as a policy says it, or the frames of its own canvas when what it
// follows is not there now; and the other way round, 0 for no such canvas or path.
int32_t clock_as_policy(NodusHeadlessGraph* top, const PolicyTopology& topology, int32_t clock) {
    using namespace nodus::graph_policy;
    const auto at = size_t(-clock - NodusHeadlessGraph::kClockLink);
    if (at >= top->clock_links.size()) return 1;
    const auto& link = top->clock_links[at];
    NodusHeadlessGraph* g = top;
    const int32_t module = link.place.empty() ? -1 : nodus_headless_find_place(top, link.place.c_str(), &g);
    if (module < 0 && !link.place.empty()) return 1;
    if (link.contact < 0) {
        const auto* held = link.place.empty() ? top : held_canvas(g, module);
        for (size_t c = 0; c < topology.canvases.size(); ++c) if (topology.canvases[c] == held) return follow_tick(int32_t(c));
        return 1;
    }
    for (size_t c = 0; c < topology.canvases.size(); ++c) if (topology.canvases[c] == g)
        for (size_t e = 0; e < g->edges.size(); ++e) {
            const auto& d = g->edges[e].desc;
            if ((d.b_module == module && d.b_contact_idx == link.contact) || (d.a_module == module && d.a_contact_idx == link.contact)) return follow_path(int32_t(c), int32_t(e));
        }
    for (size_t w = 0; w < top->tree_wire_ends.size(); ++w) {
        const auto& e = top->tree_wire_ends[w];
        if ((e.to == g && e.to_module == module && e.to_contact == link.contact) || (e.from == g && e.from_module == module && e.from_contact == link.contact)) return follow_path(-1, int32_t(w));
    }
    return 1;
}
int32_t clock_from_policy(NodusHeadlessGraph* top, const PolicyTopology& topology, int32_t clock) {
    using namespace nodus::graph_policy;
    NodusHeadlessGraph::ClockLink link;
    const int32_t canvas = followed_canvas(clock);
    if (follows_path(clock)) {
        PolicyPath at;
        if (!policy_path(top, topology, canvas, followed_index(clock), at)) return 0;
        // The reading end, since one sender may feed several; its table is the one both names of a joined FIFO share.
        link = {place_text(at.to, at.end_module), at.end_contact};
        if (link.place.empty()) return 0;
    } else {
        if (canvas < 0 || size_t(canvas) >= topology.canvases.size()) return 0;
        auto* g = topology.canvases[size_t(canvas)];
        if (g != top && (link.place = place_text(g->parent, g->parent_module)).empty()) return 0;
    }
    auto& all = top->clock_links;
    auto found = std::find(all.begin(), all.end(), link);
    if (found == all.end()) found = all.insert(all.end(), std::move(link));
    return -(NodusHeadlessGraph::kClockLink + int32_t(found - all.begin()));
}

// The settings as the graph was built, over the present ones in `p`.
void built_policy(NodusHeadlessGraph* top, const PolicyTopology& topology, nodus::graph_policy::Policy& p) {
    if (top->policy_built.empty()) return;
    using At = std::tuple<const NodusHeadlessGraph*, int32_t, int32_t>;
    std::map<std::pair<const NodusHeadlessGraph*, int32_t>, size_t> tables;
    std::multimap<std::pair<At, At>, size_t> paths;
    std::multimap<At, size_t> readers;
    for (size_t i = 0; i < p.tables.size(); ++i) tables.emplace(std::make_pair(topology.canvases[size_t(p.tables[i].canvas)], p.tables[i].module), i);
    for (size_t i = 0; i < p.paths.size(); ++i) {
        PolicyPath at;
        if (!policy_path(top, topology, p.paths[i].canvas, p.paths[i].index, at)) continue;
        paths.emplace(std::make_pair(At{at.from, at.from_module, at.from_contact}, At{at.to, at.end_module, at.end_contact}), i);
        readers.emplace(At{p.paths[i].canvas >= 0 ? topology.canvases[size_t(p.paths[i].canvas)] : at.to, at.to_module, at.to_contact}, i);
    }
    for (const auto& [place, value] : top->policy_built) {
        const auto& [kind, from_place, from_contact, to_place, to_contact] = place;
        NodusHeadlessGraph *from = nullptr, *to = nullptr;
        const int32_t fm = from_place.empty() ? -1 : nodus_headless_find_place(top, from_place.c_str(), &from);
        const int32_t tm = to_place.empty() ? -1 : nodus_headless_find_place(top, to_place.c_str(), &to);
        if (kind == PolicySetting::empty) {
            const auto [first, last] = readers.equal_range(At{to, tm, to_contact});
            for (auto i = first; i != last; ++i) p.paths[i->second].empty = value;
        } else if (to_place.empty()) {
            const auto found = tables.find({from, fm});
            if (found == tables.end()) continue;
            auto& t = p.tables[found->second];
            if (kind == PolicySetting::clock && value < 0) { t.clock = clock_as_policy(top, topology, value); continue; }
            (kind == PolicySetting::mode ? t.mode : kind == PolicySetting::skip ? t.skip : kind == PolicySetting::clock ? t.clock : kind == PolicySetting::batch ? t.batch : kind == PolicySetting::level ? t.level : kind == PolicySetting::budget ? t.budget : kind == PolicySetting::workers ? t.workers : kind == PolicySetting::guard ? t.guard : t.paused) = value;
        } else {
            const auto [first, last] = paths.equal_range(std::make_pair(At{from, fm, from_contact}, At{to, tm, to_contact}));
            for (auto i = first; i != last; ++i) {
                auto& e = p.paths[i->second];
                (kind == PolicySetting::keep ? e.keep : kind == PolicySetting::on_change ? e.on_change : kind == PolicySetting::length ? e.length : e.plugged) = value;
            }
        }
    }
}

// Every setting of `settings` that differs, in order; on a failure the ones already set are put back.
bool change_policy(NodusHeadlessGraph* top, const std::vector<PolicySetting>& settings, bool undo) {
    for (size_t i = 0; i < settings.size(); ++i) {
        const auto& s = undo ? settings[settings.size() - 1 - i] : settings[i];
        if (set_policy(top, s, undo ? s.before : s.value)) {
            if (undo) remember_built(top, s, s.value, s.before);
            continue;
        }
        if (undo) continue;   // put back all that can be
        while (i-- > 0) set_policy(top, settings[i], settings[i].before);
        return false;
    }
    if (!undo) for (const auto& s : settings) remember_built(top, s, s.before, s.value);
    return true;
}

// Puts back the change on trial. Canvases removed since are gone with their settings.
bool revert_policy(NodusHeadlessGraph* top, const PolicyTopology& topology, PolicySuspension& held) {
    auto undo = std::move(top->policy_undo);
    top->policy_undo.clear();
    top->policy_trial = false;
    const std::unordered_set<const NodusHeadlessGraph*> live(topology.canvases.begin(), topology.canvases.end());
    std::erase_if(undo, [&](const PolicySetting& s) {
        if (s.canvas) return !live.count(s.canvas);
        return nodus_headless_wire_plugged(top, s.a) < 0;
    });
    for (const auto& s : undo) {
        if (live.count(s.from)) held.hold(s.from);
        if (live.count(s.to)) held.hold(s.to);
    }
    if (!held.ok) return false;
    change_policy(top, undo, true);
    ++top->policy_generation;
    return true;
}

nodus::graph_policy::Receipt run_graph_policy(NodusHeadlessGraph* top, const uint8_t* bytes, size_t length,
                                              nodus::graph_policy::Policy* current) {
    using namespace nodus::graph_policy;
    const auto start = std::chrono::steady_clock::now();
    Receipt receipt;
    PolicySuspension held;
    Policy policy;
    const auto finish = [&](Status status, int64_t record = -1) {
        receipt.status = int32_t(status);
        receipt.record = int32_t(record);
        receipt.generation = top->policy_generation;
        receipt.trials_expired = top->policy_expired;
        receipt.canvases_suspended = uint32_t(held.canvases.size());
        receipt.trial_ticks_left = top->policy_trial && top->policy_deadline > top->tick_id
            ? uint32_t(top->policy_deadline - top->tick_id) : 0;
        receipt.apply_ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - start).count());
        return receipt;
    };
    if (!decode(bytes, length, policy)) return finish(Status::malformed);
    const PolicyTopology topology(top, held);
    if (!held.ok) return finish(Status::failed);
    receipt.topology = topology.fingerprint;
    const auto command = Command(policy.head.command);
    if (policy.head.topology != topology.fingerprint && ((command != Command::current && command != Command::built) || policy.head.topology))
        return finish(Status::stale);

    if (command == Command::current || command == Command::built) {
        if (!current) return finish(Status::malformed);
        *current = {};
        current->head.topology = topology.fingerprint;
        for (size_t c = 0; c < topology.canvases.size(); ++c) {
            auto* g = topology.canvases[c];
            for (int32_t m = 0, n = nodus_headless_get_module_count(g); m < n; ++m) {
                Table t;
                t.canvas = int32_t(c); t.module = m;
                nodus_headless_get_module_exec_mode(g, m, &t.mode);
                nodus_headless_get_module_exec_skip_count(g, m, &t.skip);
                nodus_headless_get_module_paused(g, m, &t.paused);
                nodus_headless_get_module_free_clock(g, m, &t.clock);
                if (t.clock < 0) t.clock = clock_as_policy(top, topology, t.clock);
                gp_canvas_get_module_guard(g->ctx, m, &t.guard, nullptr);
                gp_canvas_get_module_batch(g->ctx, m, &t.batch);
                gp_canvas_get_module_stress(g->ctx, m, &t.level, &t.budget);
                t.workers = 0;
                if (auto* held = held_canvas(g, m)) gp_canvas_get_parallel_worker_limit(held->ctx, &t.workers);
                current->tables.push_back(t);
            }
        }
        const auto path = [&](int32_t canvas, int32_t index) {
            Path p;
            p.canvas = canvas; p.index = index;
            PolicyPath at;
            if (policy_path(top, topology, canvas, index, at)) {
                p.keep = at.now.fifo.top_k; p.on_change = at.now.on_change; p.empty = at.now.empty;
                p.plugged = at.now.plugged;
                if (at.now.fifo.slots > 0) p.length = at.now.fifo.slots;
            }
            current->paths.push_back(p);
        };
        for (size_t c = 0; c < topology.canvases.size(); ++c)
            for (size_t e = 0; e < topology.canvases[c]->edges.size(); ++e) path(int32_t(c), int32_t(e));
        for (size_t w = 0; w < top->tree_wire_ends.size(); ++w) path(-1, int32_t(w));
        if (command == Command::built) built_policy(top, topology, *current);
        return finish(Status::done);
    }
    if (command == Command::confirm || command == Command::revert) {
        if (!top->policy_trial) return finish(Status::no_trial);
        if (command == Command::revert) return finish(revert_policy(top, topology, held) ? Status::done : Status::failed);
        top->policy_undo.clear();
        top->policy_trial = false;
        return finish(Status::done);
    }
    // One change is judged at a time: undoing the first must not undo half of the second.
    if (top->policy_trial) return finish(Status::trial_open);
    // A table that stands in a fused one, or a cable inside it: that is taken apart, and whoever asked looks again.
    {
        std::vector<FusePlace> touched;
        for (const auto& t : policy.tables) if (t.canvas >= 0 && size_t(t.canvas) < topology.canvases.size()) touched.push_back({topology.canvases[size_t(t.canvas)], t.module});
        for (const auto& p : policy.paths) if (PolicyPath at; policy_path(top, topology, p.canvas, p.index, at)) touched.push_back({at.from, at.from_module});
        if (open_units(top, touched)) return finish(Status::stale);
    }

    // Every record is checked before anything is set.
    std::vector<PolicySetting> settings;
    settings.reserve(policy.tables.size() + policy.paths.size());
    const auto want = [&](PolicySetting::Kind kind, NodusHeadlessGraph* canvas, NodusHeadlessGraph* from,
                          NodusHeadlessGraph* to, int32_t a, int32_t b, const void* fifo, int32_t slot, int32_t value,
                          int32_t before, size_t record, const PolicyPath* path = nullptr) {
        if (value == kLeave) return;
        settings.push_back({kind, canvas, from, to, a, b, fifo, slot, value, before, uint32_t(record)});
        if (!path) return;
        auto& s = settings.back();
        s.from_module = path->from_module; s.from_contact = path->from_contact;
        s.to_module = path->end_module; s.to_contact = path->end_contact;
    };
    for (size_t i = 0; i < policy.tables.size(); ++i) {
        const auto& t = policy.tables[i];
        int32_t mode = 0, skip = 0, paused = 0, clock = 0, guard = 0, batch = 0, level = 0, budget = 0, workers = 0;
        if (!valid(t) || t.canvas < 0 || size_t(t.canvas) >= topology.canvases.size()) return finish(Status::out_of_range, i);
        auto* g = topology.canvases[size_t(t.canvas)];
        if (t.module < 0 || t.module >= nodus_headless_get_module_count(g) || !nodus_headless_get_module_exec_mode(g, t.module, &mode) ||
            !nodus_headless_get_module_exec_skip_count(g, t.module, &skip) ||
            !nodus_headless_get_module_paused(g, t.module, &paused) ||
            !nodus_headless_get_module_free_clock(g, t.module, &clock) || !gp_canvas_get_module_guard(g->ctx, t.module, &guard, nullptr) || !gp_canvas_get_module_batch(g->ctx, t.module, &batch) ||
            !gp_canvas_get_module_stress(g->ctx, t.module, &level, &budget) ||
            t.guard >= nodus::kGuardRow + nodus_headless_get_module_row_count(g, t.module)) return finish(Status::out_of_range, i);
        if (auto* held = t.workers == kLeave ? nullptr : held_canvas(g, t.module)) {
            gp_canvas_get_parallel_worker_limit(held->ctx, &workers);
            want(PolicySetting::workers, g, g, g, t.module, 0, nullptr, 0, t.workers, workers, i);
        } else if (t.workers > 0) return finish(Status::out_of_range, i);   // it holds no canvas
        want(PolicySetting::guard, g, g, g, t.module, 0, nullptr, 0, t.guard, guard, i);
        want(PolicySetting::batch, g, g, g, t.module, 0, nullptr, 0, t.batch, batch, i);
        want(PolicySetting::level, g, g, g, t.module, 0, nullptr, 0, t.level, level, i);
        want(PolicySetting::budget, g, g, g, t.module, 0, nullptr, 0, t.budget, budget, i);
        want(PolicySetting::skip, g, g, g, t.module, 0, nullptr, 0, t.skip, skip, i);
        int32_t follow = t.clock;
        if (follow <= kFollowTick && !(follow = clock_from_policy(top, topology, follow))) return finish(Status::out_of_range, i);
        want(PolicySetting::clock, g, g, g, t.module, 0, nullptr, 0, follow, clock, i);
        want(PolicySetting::mode, g, g, g, t.module, 0, nullptr, 0, t.mode, mode, i);
        want(PolicySetting::paused, g, g, g, t.module, 0, nullptr, 0, t.paused, paused, i);
    }
    for (size_t i = 0; i < policy.paths.size(); ++i) {
        const auto& p = policy.paths[i];
        const size_t record = policy.tables.size() + i;
        if (!valid(p)) return finish(Status::out_of_range, record);
        if (p.keep == kLeave && p.on_change == kLeave && p.empty == kLeave && p.plugged == kLeave && p.length == kLeave) continue;
        PolicyPath at;
        const bool named = policy_path(top, topology, p.canvas, p.index, at);
        const int32_t length = p.length == kLeave ? at.now.fifo.slots : p.length;
        if (!named || (p.keep == kLeave ? length != at.now.fifo.slots && at.now.fifo.top_k > length : p.keep > length) ||
            (length != at.now.fifo.slots && (length > kLongest || at.now.fifo.backend_type != GP_MEM_BACKEND_CPU ||
                                             int64_t(length) * at.now.fifo.token_bytes > kLargestRing)) ||
            (p.empty == nodus::kPortEmptyHold && at.now.empty != p.empty && at.now.fifo.type_id == nodus_headless_abstract_tensor_type_id()) ||
            (p.plugged != kLeave && p.plugged != at.now.plugged && (p.canvas >= 0 || at.joined)))
            return finish(Status::out_of_range, record);
        // A wire's own record keeps on_change for when it is seated again; an edge's setting is its FIFO's.
        auto* owner = at.wire >= 0 && !at.joined ? nullptr : at.from;
        const int32_t index = at.wire >= 0 ? at.wire : p.index;
        auto* reader = p.canvas >= 0 ? topology.canvases[size_t(p.canvas)] : at.to;
        want(PolicySetting::keep, owner, at.from, at.to, index, 0, at.fifo, at.slot, p.keep, at.now.fifo.top_k, record, &at);
        want(PolicySetting::length, owner, at.from, at.to, index, 0, at.fifo, at.slot, p.length, at.now.fifo.slots, record, &at);
        want(PolicySetting::on_change, owner, at.from, at.to, index, 0, at.fifo, at.slot, p.on_change, at.now.on_change, record, &at);
        want(PolicySetting::empty, reader, reader, reader, at.to_module, at.to_contact, nullptr, 0, p.empty, at.now.empty, record);
        if (p.canvas < 0 && !at.joined)
            want(PolicySetting::plugged, nullptr, at.from, at.to, index, 0, at.fifo, at.slot, p.plugged, at.now.plugged, record, &at);
    }
    // Two records asking one setting for different values: refused. The order is the one they are set in.
    const auto key = [](const PolicySetting& s) {
        const bool stored = s.kind == PolicySetting::keep || s.kind == PolicySetting::on_change || s.kind == PolicySetting::length;
        return std::make_tuple(int32_t(s.kind), stored ? uintptr_t(s.fifo) : uintptr_t(s.canvas),
                               stored ? s.slot : s.a, stored ? 0 : s.b);
    };
    std::sort(settings.begin(), settings.end(), [&](const auto& a, const auto& b) {
        return std::make_tuple(key(a), a.record) < std::make_tuple(key(b), b.record);
    });
    for (size_t i = 1; i < settings.size(); ++i)
        if (key(settings[i]) == key(settings[i - 1]) && settings[i].value != settings[i - 1].value)
            return finish(Status::conflict, settings[i].record);
    settings.erase(std::unique(settings.begin(), settings.end(), [&](const auto& a, const auto& b) { return key(a) == key(b); }),
                   settings.end());
    std::erase_if(settings, [](const PolicySetting& s) { return s.value == s.before; });
    if (settings.empty()) return finish(Status::done);
    // A queue grows before what it keeps is set and shrinks after; undone in the opposite order, both hold again.
    std::stable_partition(settings.begin(), settings.end(), [](const PolicySetting& s) {
        return s.kind == PolicySetting::length && s.value > s.before;
    });

    std::unordered_set<uint32_t> records;
    for (const auto& s : settings) {
        records.insert(s.record);
        held.hold(s.from);
        held.hold(s.to);
    }
    if (!held.ok || !change_policy(top, settings, false)) return finish(Status::failed);
    for (const auto r : records) ++(r < policy.tables.size() ? receipt.tables_changed : receipt.paths_changed);
    ++top->policy_generation;
    if (policy.head.trial_ticks) {
        top->policy_undo = std::move(settings);
        top->policy_deadline = top->tick_id + policy.head.trial_ticks;
        top->policy_until = std::chrono::steady_clock::now() +
            std::chrono::milliseconds(std::max<int64_t>(1000, int64_t(policy.head.trial_ticks) * 1000 / 60));
        top->policy_trial = true;
    }
    return finish(Status::done);
}

// Discrimination observes the current topology without applying a profile. An automatic selection rule can
// be added here when workloads have a way to identify the conditions a profile was measured under.
int32_t run_profile_request(NodusHeadlessGraph* top, const nodus::canvas_hook::RequestHead& h,
                            const std::string& name, const uint8_t* data, std::vector<uint8_t>& reply) {
    using namespace nodus::graph_policy;
    const auto refuse = [&](const char* why) {
        reply.assign(why, why + std::strlen(why));
        return -1;
    };
    if (top->parent) return refuse("ask the top canvas");
    const auto action = ProfileAction(h.a);
    if (action == ProfileAction::store) {
        Policy saved;
        if (!valid_profile_name(name) || !decode(data, h.data_bytes, saved) || !saved.head.topology ||
            saved.head.command != uint32_t(Command::current) || saved.head.trial_ticks ||
            !std::all_of(saved.tables.begin(), saved.tables.end(), [](const Table& t) { return valid(t); }) ||
            !std::all_of(saved.paths.begin(), saved.paths.end(), [](const Path& p) { return valid(p); }))
            return refuse("a named profile needs a complete graph policy");
        top->run_profiles.insert_or_assign(name, std::move(saved));
        return 1;
    }
    if (h.data_bytes) return refuse("no policy payload is used for this operation");
    const auto catalog = [&](uint64_t topology) {
        std::ostringstream out;
        int32_t matches = 0;
        for (const auto& [label, p] : top->run_profiles) if (!topology || topology == p.head.topology) {
            out << std::quoted(label) << ' ' << p.head.topology << '\n';
            ++matches;
        }
        const auto bytes = out.str();
        reply.assign(bytes.begin(), bytes.end());
        return matches;
    };
    if (action == ProfileAction::list && name.empty()) return catalog(0);
    if (action == ProfileAction::read) {
        const auto found = top->run_profiles.find(name);
        if (found == top->run_profiles.end()) return refuse("no such run profile");
        reply = encode(found->second);
        return 1;
    }
    if (action != ProfileAction::capture && action != ProfileAction::activate && action != ProfileAction::discriminate)
        return refuse("unknown run profile operation");
    if (action == ProfileAction::discriminate && (!name.empty() || h.b != kProfileAutomatic))
        return refuse("no such profile discriminator");
    if (action != ProfileAction::discriminate && !valid_profile_name(name)) return refuse("a run profile needs a name");
    if (action != ProfileAction::discriminate && top->policy_trial) return refuse("a graph policy is on trial");

    Policy current;
    const auto request = encode({});
    const auto observed = run_graph_policy(top, request.data(), request.size(), &current);
    if (Status(observed.status) != Status::done) return refuse("the current graph policy could not be read");
    if (action == ProfileAction::discriminate) return catalog(observed.topology);
    if (action == ProfileAction::capture) {
        top->run_profiles.insert_or_assign(name, std::move(current));
        return 1;
    }

    const auto found = top->run_profiles.find(name);
    if (found == top->run_profiles.end()) return refuse("no such run profile");
    const auto& target = found->second;
    if (target.head.topology != observed.topology) return refuse("restore the profile's graph topology before applying it");
    if (!std::equal(current.tables.begin(), current.tables.end(), target.tables.begin(), target.tables.end(),
                    [](const Table& a, const Table& b) { return a.canvas == b.canvas && a.module == b.module; }) ||
        !std::equal(current.paths.begin(), current.paths.end(), target.paths.begin(), target.paths.end(),
                    [](const Path& a, const Path& b) { return a.canvas == b.canvas && a.index == b.index; }))
        return refuse("the policy does not cover this graph");
    auto change = differing(current, target);
    change.head.command = uint32_t(Command::apply);
    change.head.topology = observed.topology;
    change.head.trial_ticks = uint32_t(std::max(0, h.b));
    const auto bytes = encode(std::move(change));
    const auto applied = run_graph_policy(top, bytes.data(), bytes.size(), nullptr);
    if (Status(applied.status) != Status::done) return refuse("the profile settings could not be applied");
    return 1;
}

// The boundary after a tick: a trial nobody confirmed ends.
void expire_policy_trial(NodusHeadlessGraph* g) {
    if (!g->policy_trial || (g->tick_id < g->policy_deadline && std::chrono::steady_clock::now() < g->policy_until)) return;
    PolicySuspension held;
    const PolicyTopology topology(g, held);
    if (held.ok && revert_policy(g, topology, held)) ++g->policy_expired;
}

bool end_policy_trial(NodusHeadlessGraph* g) {
    PolicySuspension held;
    const PolicyTopology topology(g, held);
    return held.ok && revert_policy(g, topology, held);
}

// ---- Replacing a kind of row with another version of itself, on the running tree (canvas_hook.h ReplaceRows) ----

struct RowPlace { NodusHeadlessGraph* canvas; int32_t module, row; std::string id; };
std::vector<RowPlace> rows_of(const PolicyTopology& topology, const std::string& base) {
    std::vector<RowPlace> out;
    for (auto* g : topology.canvases)
        for (int32_t m = 0, modules = nodus_headless_get_module_count(g); m < modules; ++m)
            for (int32_t r = 0, rows = nodus_headless_get_module_row_count(g, m); r < rows; ++r) {
                GP_CanvasModuleRowInfo info{};
                char name[512] = {};
                if (gp_canvas_get_declared_module_row(g->ctx, m, r, &info, name, sizeof(name)) > 0 && name[0] && row_base(name) == base)
                    out.push_back({g, m, r, name});
            }
    return out;
}

// Closes or opens the paths into the rows' tables; the packets still waiting on them. A path a table has to itself stays.
int32_t pinch_supply(NodusHeadlessGraph* top, const PolicyTopology& topology, const std::vector<RowPlace>& rows, bool closed) {
    std::set<std::pair<NodusHeadlessGraph*, int32_t>> tables;
    for (const auto& r : rows) tables.emplace(r.canvas, r.module);
    std::set<std::pair<const void*, int32_t>> done;
    int64_t left = 0;
    const auto path = [&](int32_t canvas, int32_t index) {
        PolicyPath p;
        if (!policy_path(top, topology, canvas, index, p) || !p.fifo || p.slot < 0) return;
        const bool reads = tables.count({canvas >= 0 ? topology.canvases[size_t(canvas)] : p.to, p.to_module}) || tables.count({p.to, p.end_module});
        if (!reads || tables.count({p.from, p.from_module}) || !done.emplace(p.fifo, p.slot).second) return;
        left += std::max(0, gp_table_edge_pinch(p.fifo, p.slot, closed ? 1 : 0));
    };
    for (size_t c = 0; c < topology.canvases.size(); ++c)
        for (size_t e = 0; e < topology.canvases[c]->edges.size(); ++e) path(int32_t(c), int32_t(e));
    for (size_t w = 0; w < top->tree_wire_ends.size(); ++w) path(-1, int32_t(w));
    return int32_t(std::min<int64_t>(left, INT32_MAX));
}

// The id a library's row is registered under, loading it when no copy is loaded yet.
std::string library_row(const std::string& library, const std::string& base, std::string& why) {
    std::error_code e;
    for (const auto& entry : tool_registry_global().entries())
        if (!entry.library_path.empty() && row_base(entry.id) == base && std::filesystem::equivalent(entry.library_path, library, e)) return entry.id;
    char id[1024] = {};
    if (!gp_plugin_load_from_path(library.c_str(), id, int(sizeof(id)))) { why = "the library did not load"; return {}; }
    if (row_base(id) != base) { why = "the library holds another row: " + row_base(id); return {}; }
    return id;
}

void replace_rows(const std::vector<RowPlace>& rows, NodusHeadlessGraph::Replacement& r, PolicySuspension& held,
                  const std::vector<std::shared_ptr<nodus::RowProcess>>& processes) {
    for (const auto& at : rows) held.hold(at.canvas);
    if (!held.ok) { r.why = "the graph's workers did not stop"; return; }
    if (r.apart && processes.size() < rows.size()) { r.why = "there are more of these rows than when it began"; return; }
    std::vector<bool> was_apart;
    for (const auto& at : rows) was_apart.push_back(gp_canvas_module_row_apart(at.canvas->ctx, at.module, at.row) != 0);
    const std::string before = tool_registry_global().resolve(rows.front().id), id = library_row(r.library, r.base, r.why);
    if (!id.empty()) {
        size_t i = 0;
        char why[256] = {};
        int fresh = 0;
        for (; i < rows.size(); ++i, r.fresh += fresh)
            if (!gp_canvas_replace_module_row(rows[i].canvas->ctx, rows[i].module, rows[i].row, id.c_str(), r.apart ? &processes[i] : nullptr, &fresh, why, int(sizeof(why)))) break;
        if (i == rows.size()) {
            tool_registry_global().register_alias(r.base, id);   // a row added from now on is this version too
            r.state = "done";
            return;
        }
        r.why = why;
        while (i-- > 0) {   // all or none
            std::string no;
            const auto* entry = was_apart[i] ? tool_registry_global().find(before) : nullptr;
            const auto process = entry ? nodus::start_row_process(entry->library_path, no) : nullptr;
            if (!gp_canvas_replace_module_row(rows[i].canvas->ctx, rows[i].module, rows[i].row, before.c_str(), process ? &process : nullptr, &fresh, why, int(sizeof(why))))
                r.why += "; one row could not be put back: " + std::string(why);
        }
    }
    if (!before.empty()) tool_registry_global().register_alias(r.base, before);   // loading had pointed it at the new one
}

// Whether a row's table was stopped by its guard, with which row did it.
int32_t failed_row(const RowPlace& at) {
    int32_t guard = 0, row = -1;
    return gp_canvas_get_module_guard(at.canvas->ctx, at.module, &guard, &row) ? row : -1;
}
// Puts these rows under guard, or takes the guards off their tables. A table with another row guarded already is guarded whole.
void guard_rows(NodusHeadlessGraph* top, const std::vector<RowPlace>& rows, bool on) {
    for (const auto& at : rows) {
        int32_t was = 0;
        if (!gp_canvas_get_module_guard(at.canvas->ctx, at.module, &was, nullptr)) continue;
        const int32_t one = nodus::kGuardRow + at.row, now = !on ? 0 : was && was != one ? nodus::kGuardAll : one;
        if (now != was && gp_canvas_set_module_guard(at.canvas->ctx, at.module, now))
            remember_built(top, {PolicySetting::guard, at.canvas, at.canvas, at.canvas, at.module, 0, nullptr, 0, now, was, 0}, was, now);
    }
}
// The boundary after a guarded row failed: its table is paused, as its own button would.
void serve_guards(NodusHeadlessGraph* top) {
    if (!nodus::row_guard_faults.load(std::memory_order_relaxed)) return;
    PolicySuspension held;
    const PolicyTopology topology(top, held);
    if (!held.ok) return;
    nodus::row_guard_faults.store(0, std::memory_order_relaxed);
    for (auto* g : topology.canvases)
        for (int32_t m = 0, n = nodus_headless_get_module_count(g); m < n; ++m) {
            int32_t guard = 0, row = -1, paused = 0;
            if (!gp_canvas_get_module_guard(g->ctx, m, &guard, &row) || row < 0 || !nodus_headless_get_module_paused(g, m, &paused) || paused) continue;
            nodus_headless_set_module_paused(g, m, 1);
            remember_built(top, {PolicySetting::paused, g, g, g, m, 0, nullptr, 0, 1, 0, 0}, 0, 1);
            std::fprintf(stderr, "[row guard] %s row %d failed; the table is paused\n", place_text(g, m).c_str(), row);
        }
}

// Each boundary while rows wait to be replaced: when their paths are empty, or the time is up, the change itself.
void serve_replacement(NodusHeadlessGraph* top) {
    auto& r = top->replacement;
    if (!r.waiting || (r.starting.valid() && r.starting.wait_for(std::chrono::seconds(0)) != std::future_status::ready) || (top->tick_id < r.deadline && (top->tick_id - r.begun) % 4)) return;
    PolicySuspension held;
    const PolicyTopology topology(top, held);
    if (!held.ok && top->tick_id < r.deadline) return;
    const auto rows = rows_of(topology, r.base);
    r.left = pinch_supply(top, topology, rows, true);
    const bool stopped = std::any_of(rows.begin(), rows.end(), [](const RowPlace& at) { return failed_row(at) >= 0; });
    if (r.left && top->tick_id < r.deadline && !stopped) return;   // a failed table uses nothing up
    r.state = "refused";
    const auto started = r.starting.valid() ? r.starting.get() : NodusHeadlessGraph::Replacement::Started{};
    if (!started.why.empty()) r.why = "its own process did not start: " + started.why;
    else if (r.left && r.must_drain && !stopped) r.why = "its inputs did not empty in time";
    else if (rows.empty()) r.why = "its rows are gone";
    else {
        if (r.guard) { for (const auto& at : rows) held.hold(at.canvas); if (held.ok) guard_rows(top, rows, true); }
        replace_rows(rows, r, held, started.processes);
        if (r.state == "done")
            for (const auto& at : rows)
                if (failed_row(at) >= 0 && nodus_headless_set_module_paused(at.canvas, at.module, 0))
                    remember_built(top, {PolicySetting::paused, at.canvas, at.canvas, at.canvas, at.module, 0, nullptr, 0, 0, 1, 0}, 1, 0);
    }
    pinch_supply(top, topology, rows, false);
    r.waiting = false;
    r.ended = top->tick_id;
}

int32_t begin_replacement(NodusHeadlessGraph* top, const std::string& text, int32_t ticks, int32_t how) {
    const auto at = text.find('\n');
    if (top->parent || top->replacement.waiting || at == std::string::npos || !at || ticks < 0 || ticks > 3600 || how < 0 || how > 7) return -1;
    std::error_code e;
    const std::filesystem::path library = text.substr(at + 1);
    if (!library.is_absolute() || !std::filesystem::is_regular_file(library, e)) return -1;
    PolicySuspension held;
    const PolicyTopology topology(top, held);
    const auto rows = held.ok ? rows_of(topology, text.substr(0, at)) : std::vector<RowPlace>{};
    constexpr size_t kMostApart = 32;   // processes for one change
    if (rows.empty() || ((how & 4) && rows.size() > kMostApart)) return -1;
    std::vector<FusePlace> tables;
    for (const auto& at : rows) tables.push_back({at.canvas, at.module});
    open_units(top, tables);
    ++top->fuse_epoch;
    auto& r = top->replacement = {};
    r.base = text.substr(0, at); r.library = library.string(); r.state = "waiting"; r.waiting = true;
    r.rows = int32_t(rows.size()); r.must_drain = (how & 1) != 0; r.apart = (how & 4) != 0; r.guard = r.apart || (how & 2) != 0;   // one apart is always guarded: its table stops when its process does
    if (r.apart)
        r.starting = std::async(std::launch::async, [library = r.library, n = rows.size()] {
            NodusHeadlessGraph::Replacement::Started out;
            while (out.processes.size() < n && out.why.empty())
                if (auto p = nodus::start_row_process(library, out.why)) out.processes.push_back(std::move(p));
            return out;
        });
    r.begun = top->tick_id; r.deadline = top->tick_id + uint64_t(ticks);
    if (ticks) r.left = pinch_supply(top, topology, rows, true);
    return r.rows;
}

std::string json_string(const std::string& s) {
    std::string out = "\"";
    for (const char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        out += static_cast<unsigned char>(c) < 0x20 ? ' ' : c;
    }
    return out + "\"";
}
int32_t row_version(NodusHeadlessGraph* top, const std::string& base, int32_t guard, std::string& out) {
    if (top->parent || base.empty() || guard < 0 || guard > 2) return -1;
    PolicySuspension held;
    const PolicyTopology topology(top, held);
    if (!held.ok) return -1;
    const auto rows = rows_of(topology, base);
    if (guard) {
        for (const auto& at : rows) held.hold(at.canvas);
        if (!held.ok) return -1;
        guard_rows(top, rows, guard == 1);
    }
    int32_t guarded = 0, failed = 0, apart = 0;
    for (const auto& at : rows) {
        apart += gp_canvas_module_row_apart(at.canvas->ctx, at.module, at.row);
        int32_t which = 0, row = -1;
        if (!gp_canvas_get_module_guard(at.canvas->ctx, at.module, &which, &row)) continue;
        guarded += which == nodus::kGuardAll || which == nodus::kGuardRow + at.row;
        failed += row == at.row;
    }
    const auto* entry = rows.empty() ? nullptr : tool_registry_global().find(rows.front().id);
    const auto& r = top->replacement;
    out = "{\"rows\":" + std::to_string(rows.size()) + ",\"library\":" + json_string(entry ? entry->library_path : "") +
          ",\"source\":" + json_string(entry ? entry->source_path : "") +
          ",\"guarded\":" + std::to_string(guarded) + ",\"failed\":" + std::to_string(failed) + ",\"apart\":" + std::to_string(apart);
    if (r.base == base)
        out += ",\"last\":{\"state\":" + json_string(r.state) + ",\"why\":" + json_string(r.why) + ",\"library\":" + json_string(r.library) +
               ",\"rows\":" + std::to_string(r.rows) + ",\"left\":" + std::to_string(r.left) + ",\"fresh\":" + std::to_string(r.fresh) +
               ",\"ticks\":" + std::to_string((r.waiting ? top->tick_id : r.ended) - r.begun) + "}";
    out += "}";
    return int32_t(rows.size());
}

} // namespace

// The work shift's route and lean (row_program.h WorkShiftSettings), written into the row's saved settings in place. The row
// sees the same stretch with two numbers changed and keeps what it has learned. Done with the canvas's workers held.
extern "C" int32_t nodus_headless_set_shift_route(NodusHeadlessGraph* g, int32_t shift_module, int32_t route, double lean,
                                                  char* error, int32_t error_capacity) {
    const auto fail = [&](const std::string& why) {
        if (error && error_capacity > 0) std::snprintf(error, static_cast<size_t>(error_capacity), "%s", why.c_str());
        return 0;
    };
    if (!g || !g->ctx || row_of(g, shift_module, "nodus.work.shift") != 0) return fail("that table is not a work shift");
    if (route != 0 && route != 1) return fail("route is 0 or 1");
    if (!std::isfinite(lean) || lean <= 0) return fail("lean is a number above 0");
    size_t n = 0;
    nodus_headless_get_row_state(g, shift_module, 0, nullptr, 0, &n);
    std::vector<uint8_t> b(n);
    if (!n || !nodus_headless_get_row_state(g, shift_module, 0, b.data(), n, &n)) return fail("the shift's settings cannot be read");
    nodus::work::WorkShiftSettings s;
    MemoryInputArchive in(b);
    if (!s.deserialize(in)) return fail("the shift's settings cannot be read");
    s.route = uint32_t(route); s.lean = lean;
    MemoryOutputArchive out;
    if (!s.serialize(out)) return fail("its settings could not be written");
    PolicySuspension held;
    held.hold(g);
    if (!held.ok) return fail("the canvas's workers did not stop");
    return nodus_headless_set_row_state(g, shift_module, 0, out.bytes.data(), out.bytes.size()) ? 1 : fail("the shift would not take the change");
}

#include "nodus_headless_kits.inl"
#include "nodus_headless_copy.inl"
#include "nodus_headless_tuning.inl"
#include "nodus_headless_policy.inl"
namespace {

int32_t patch_input(NodusHeadlessGraph* g, const nodus::canvas_hook::RequestHead& h,
                    const nodus::canvas_hook::PatchNormal& normal, const std::string& medium) {
    const auto fail = [&h](const char* why) {
        std::fprintf(stderr, "[canvas patch] %d.%d to %d.%d: %s\n", h.module, h.row, h.a, h.b, why);
        return -1;
    };
    NodusCableContract contract{};
    if (medium.empty() || medium.size() >= sizeof(contract.medium) || medium.find('\0') != std::string::npos ||
        h.row < 0 || h.b < 0 || (h.a == h.module && h.row == h.b)) return fail("invalid cable endpoints or medium");
    const GP_CanvasEdgeDesc cable{h.module, h.row, h.a, h.b};
    int32_t old = -1, idle = -1, type = 0, idle_type = 0;
    const GP_CanvasEdgeDesc termination{h.module, h.row, normal.terminator, normal.terminator_contact};
    NodusCableContract idle_contract{};
    for (int32_t i = 0, n = nodus_headless_get_edge_count(g); i < n; ++i) {
        GP_CanvasEdgeDesc edge{};
        int32_t candidate_type = 0;
        if (!nodus_headless_get_edge(g, i, &edge, &candidate_type)) return fail("could not inspect a local edge");
        if (edge.a_module == h.module && edge.a_contact_idx == h.row) {
            if (idle >= 0 || edge.b_module != termination.b_module || edge.b_contact_idx != termination.b_contact_idx ||
                !nodus_headless_get_edge_contract(g, i, &idle_contract)) return fail("the source has an unexpected local connection");
            idle = i;
            idle_type = candidate_type;
        }
        if (edge.b_module == h.a && edge.b_contact_idx == h.b) {
            if (old >= 0 || edge.a_module != normal.module || edge.a_contact_idx != normal.contact) return fail("the destination has an unexpected local connection");
            old = i;
            type = candidate_type;
        }
    }
    if (old < 0 || (normal.terminator >= 0 && idle < 0) ||
        !nodus_headless_get_edge_contract(g, old, &contract)) return fail("the expected normal or terminator is missing");
    for (int32_t i = 0, n = nodus_headless_wire_count(g); i < n; ++i) {
        NodusHeadlessGraph *from = nullptr, *to = nullptr;
        int32_t from_table = -1, from_contact = -1, to_table = -1, to_contact = -1;
        if (nodus_headless_wire_ends(g, i, &from, &from_table, &from_contact, &to, &to_table, &to_contact) &&
            nodus_headless_wire_plugged(g, i) == 1 &&
            ((from == g && from_table == h.module && from_contact == h.row) ||
             (to == g && to_table == h.a && to_contact == h.b))) return fail("a physical wire is already plugged in");
    }
    std::memset(contract.medium, 0, sizeof(contract.medium));
    std::memcpy(contract.medium, medium.data(), medium.size());
    const auto added = nodus_headless_add_edge(g, &cable, type);
    if (added < 0) return fail("could not add the patch edge");
    const GP_CanvasEdgeDesc normal_edge{normal.module, normal.contact, h.a, h.b};
    // The new cable takes over the input's existing FIFO.
    if (!nodus_headless_set_edge_contract(g, added, &contract) ||
        !gp_table_edge_share(g->table, g->edges[size_t(added)].table_edge_idx,
                             g->table, g->edges[size_t(old)].table_edge_idx) ||
        (idle >= 0 && !nodus_headless_remove_edge(g, idle)) ||
        !nodus_headless_remove_edge(g, gp_canvas_find_edge(g->ctx, &normal_edge))) {
        const auto at = gp_canvas_find_edge(g->ctx, &cable);
        if (at >= 0) nodus_headless_remove_edge(g, at);
        if (idle >= 0 && gp_canvas_find_edge(g->ctx, &termination) < 0) {
            const auto restored = nodus_headless_add_edge(g, &termination, idle_type);
            if (restored >= 0) nodus_headless_set_edge_contract(g, restored, &idle_contract);
        }
        return fail("could not configure the patch or retire its normals");
    }
    const auto patched = gp_canvas_find_edge(g->ctx, &cable);
    if (patched >= 0) gp_table_edge_release_writer(g->table, g->edges[size_t(patched)].table_edge_idx);
    return patched;
}

int32_t run_hook_request(NodusHeadlessGraph* g, const nodus::canvas_hook::RequestHead& h, const std::string& text,
                         const uint8_t* data) {
    using nodus::canvas_hook::Op;
    if (static_cast<Op>(h.op) == Op::SetPathPolicy) {
        // Cross-canvas mutations belong to the root scheduling boundary.
        if (g->parent || h.data_bytes) return -1;
        std::istringstream lines(text);
        std::vector<NodusPathSegmentPolicy> policy;
        for (std::string line; std::getline(lines, line);) {
            std::istringstream fields(line);
            std::string place;
            NodusPathSegmentPolicy segment{};
            segment.canvas = g;
            if (!(fields >> std::quoted(place) >> segment.index >> segment.wire >> segment.keep >>
                  segment.input_empty >> segment.source_exec >> segment.target_exec) ||
                !(fields >> std::ws).eof()) return -1;
            if (!place.empty() && nodus_headless_find_place(g, place.c_str(), &segment.canvas) < 0) return -1;
            policy.push_back(segment);
        }
        return apply_path_policy(g, policy.data(), static_cast<int32_t>(policy.size()), true) ? 1 : -1;
    }
    const int32_t modules = nodus_headless_get_module_count(g);
    if (static_cast<Op>(h.op) == Op::PatchInput) {
        nodus::canvas_hook::PatchNormal normal{};
        if (h.data_bytes != sizeof(normal) || h.module < 0 || h.module >= modules) {
            std::fprintf(stderr, "[canvas patch] invalid source table %d of %d or normal size %u\n",
                         h.module, modules, h.data_bytes);
            return -1;
        }
        std::memcpy(&normal, data, sizeof(normal));
        if (h.a < 0 || h.a >= modules || normal.module < 0 || normal.module >= modules || normal.contact < 0 ||
            normal.terminator < -1 || normal.terminator >= modules ||
            (normal.terminator >= 0 && normal.terminator_contact < 0)) {
            std::fprintf(stderr, "[canvas patch] destination %d.%d, normal %d.%d, terminator %d.%d in %d tables\n",
                         h.a, h.b, normal.module, normal.contact, normal.terminator, normal.terminator_contact, modules);
            return -1;
        }
        if (nodus_current_thread_runs_tables()) return -1;
        auto* top = g;
        while (top->parent) top = top->parent;
        std::vector<FusePlace> edited{{g, h.module}, {g, h.a}, {g, normal.module}};
        if (normal.terminator >= 0) edited.push_back({g, normal.terminator});
        open_units(top, edited);
        const auto edge = patch_input(g, h, normal, text);
        if (edge >= 0) ++top->fuse_epoch;
        return edge;
    }
    if (h.module < 0 || h.module >= modules) return -1;
    int32_t mode = -1;
    if (nodus_headless_get_module_exec_mode(g, h.module, &mode) && mode == 3) return -1;   // free-running: parked first
    if (const auto op = static_cast<Op>(h.op); op == Op::PushRow || op == Op::InsertRow || op == Op::RemoveRow || op == Op::AddEdge || op == Op::ModuleAction) {
        auto* top = g;
        while (top->parent) top = top->parent;
        open_units(top, op == Op::AddEdge ? std::vector<FusePlace>{{g, h.module}, {g, h.a}} : std::vector<FusePlace>{{g, h.module}});
        ++top->fuse_epoch;
    }
    switch (static_cast<Op>(h.op)) {
    case Op::PushRow: {
        const int32_t row = text.empty() ? -1 : nodus_headless_push_plugin_row(g, h.module, text.c_str());
        if (row >= 0 && h.data_bytes && !nodus_headless_set_row_state(g, h.module, row, data, h.data_bytes)) return -1;
        return row;
    }
    case Op::InsertRow: {
        const int32_t row = text.empty() ? -1 : nodus_headless_insert_row(g, h.module, h.row, text.c_str(), nullptr, 0);
        if (row >= 0 && h.data_bytes && !nodus_headless_set_row_state(g, h.module, row, data, h.data_bytes)) {
            nodus_headless_remove_row(g, h.module, row, nullptr, 0);
            return -1;
        }
        return row;
    }
    case Op::RemoveRow:
        return nodus_headless_remove_row(g, h.module, h.row, nullptr, 0) ? 1 : -1;
    case Op::SetRowState:
        return nodus_headless_set_row_state(g, h.module, h.row, data, h.data_bytes) ? 1 : -1;
    case Op::ModuleAction:
        return nodus_headless_module_action(g, h.module, h.a);
    case Op::AddEdge: {
        if (h.a < 0 || h.a >= modules) return -1;
        GP_CanvasEdgeDesc e{};
        e.a_module = h.module; e.a_contact_idx = h.row; e.b_module = h.a; e.b_contact_idx = h.b;
        const int32_t idx = nodus_headless_add_edge(g, &e, 0);
        if (idx >= 0 && h.data_bytes == sizeof(NodusHeadlessFifoConfig)) {
            NodusHeadlessFifoConfig fifo{};
            std::memcpy(&fifo, data, sizeof(fifo));
            if (!nodus_headless_configure_edge_fifo(g, idx, &fifo)) return -1;
        }
        return idx;
    }
    case Op::PatchInput: return -1; // handled above as a three-table edit
    case Op::SetEdgeContract: {
        GP_CanvasEdgeDesc e{};
        int32_t type = 0;
        if (h.data_bytes != sizeof(NodusCableContract) || !nodus_headless_get_edge(g, h.a, &e, &type) ||
            e.b_module != h.module)
            return -1;
        NodusCableContract contract{};
        std::memcpy(&contract, data, sizeof(contract));
        return nodus_headless_set_edge_contract(g, h.a, &contract) ? 1 : -1;
    }
    case Op::SetPortEmpty:
        return nodus_headless_set_port_empty(g, h.module, h.a, h.b) ? 1 : -1;
    case Op::SetLoopback: {
        if (h.data_bytes && h.data_bytes != sizeof(NodusHeadlessLoopbackPolicy)) return -1;
        if (!nodus_headless_set_module_stack_loopback(g, h.module, h.a ? 1 : 0)) return -1;
        if (!h.data_bytes) return 1;
        NodusHeadlessLoopbackPolicy policy{};
        std::memcpy(&policy, data, sizeof(policy));
        return nodus_headless_set_module_loopback_policy(g, h.module, &policy) ? 1 : -1;
    }
    case Op::SetSkipCount:
        return h.a >= 0 && nodus_headless_set_module_exec_skip_count(g, h.module, h.a) ? 1 : -1;
    case Op::SetPaused:
        return nodus_headless_set_module_paused(g, h.module, h.a ? 1 : 0) ? 1 : -1;
    case Op::TimingSnapshot:
        return -1;   // the byte-bearing, read-only result is handled by answer_hook_request
    case Op::SetPathPolicy:
        return -1;   // handled before the single-table operations
    case Op::SetGraphPolicy:
    case Op::RunProfile:
        return -1;   // answered by answer_hook_request
    case Op::ReplaceRows:
    case Op::RowVersion:
        return -1;   // the tree's own, answered by answer_hook_request
    case Op::PeerGraph:
        return take_peer_graph(g, h, text, data);
    case Op::LayKit:
    case Op::LiftKit:
    case Op::StandKit:
    case Op::Kit:
    case Op::CopyInstance:
    case Op::FuseGroup:
        return -1;   // answered with what there is to say by answer_hook_request
    case Op::InstanceKit:
    case Op::Hold:
        return -1;   // answered with what there is to say by answer_hook_request
    case Op::Findings:
        return -1;   // for the row that offers the tuning (tune_offer.cpp), not for the canvas
    case Op::EdgeSamples:
    case Op::GraphPage:
        return -1;   // answered with the reading by answer_hook_request
    case Op::Watched:
    case Op::InstancePolicy:
    case Op::PeerPolicy:
        return -1;   // answered with what it found by answer_hook_request
    case Op::MeterEdges: {
        const int32_t paths = h.data_bytes ? -1 : request_edge_meter(g, h.a, text, h.b);
        if (paths >= 0) see_watcher(h.row == 1 ? g->watched_ns : g->watched_all_ns, h.a);
        return paths;
    }
    }
    return -1;
}

// What the cables of a tree carry: the copies made since the last time, and the next ones asked for. The canvases are numbered as
// TimingObservation numbers them. One in the middle of a tick is not waited for; its cables come the next time.
void take_edge_samples(NodusHeadlessGraph* g, int32_t columns, nodus::edge_samples::Feed& feed, int32_t& ordinal, size_t& size) {
    const int32_t canvas = ordinal++;
    if (std::unique_lock<std::mutex> between(g->stepping, std::defer_lock); !g->parent || between.try_lock()) {
        for (int32_t e = 0, count = nodus_headless_get_edge_count(g); e < count; ++e) {
            nodus::edge_samples::Taken taken;
            if (!gp_table_take_edge_sample(g->table, g->edges[size_t(e)].table_edge_idx, &taken)) continue;
            size += sizeof(taken.head) + taken.bytes.size();
            if (size > nodus::edge_samples::kMostAnswer) { ++feed.left_out; continue; }
            taken.head.canvas = canvas; taken.head.edge = e;
            feed.samples.push_back(std::move(taken));
        }
        gp_table_sample_edges(g->table, columns);
    }
    for (int32_t m = 0, modules = nodus_headless_get_module_count(g); m < modules; ++m)
        for (int32_t r = 0, rows = nodus_headless_get_module_row_count(g, m); r < rows; ++r) {
            GP_CanvasModuleRowInfo info{};
            char name[256] = {};
            if (gp_canvas_get_declared_module_row(g->ctx, m, r, &info, name, sizeof(name)) <= 0 || !TimingObservation::canvas_holder(name)) continue;
            if (auto* child = static_cast<NodusHeadlessGraph*>(gp_canvas_row_nested_canvas(g->ctx, m, r)); child && child != g)
                take_edge_samples(child, columns, feed, ordinal, size);
        }
}

// Op::EdgeSamples. The columns wanted, or how many cables are in `said`; -1 when it was not asked rightly.
int32_t run_edge_samples(NodusHeadlessGraph* g, const nodus::canvas_hook::RequestHead& h, const std::string& name, const uint8_t* data, std::vector<uint8_t>& said) {
    namespace es = nodus::edge_samples;
    if (g->parent || h.b < 0 || h.b > 3) return -1;
    auto& desk = g->edge_samples;
    const uint64_t now = steady_ns();
    if (h.b == 2) {
        std::vector<es::Feed> feeds;
        if (name.empty() || name.size() > 200 || !es::decode(data, size_t(h.data_bytes), feeds) || feeds.size() != 1) return -1;
        if (desk.wanted(now) && (desk.peers.count(name) || desk.peers.size() < 32)) {
            feeds[0].name = name;
            // Cables that had nothing new keep what they last showed.
            auto& peer = desk.peers[name];
            peer.came_ns = now; peer.feed = std::move(feeds[0]);
        }
    }
    if (h.b >= 2) return desk.wanted(now);
    if (h.data_bytes || h.a < es::kLeast || h.a > es::kMost) return -1;
    es::Feed own;
    int32_t ordinal = 0;
    size_t size = 0;
    take_edge_samples(g, h.a, own, ordinal, size);
    int32_t cables = int32_t(own.samples.size());
    std::vector<es::Feed> feeds;
    feeds.push_back(std::move(own));
    if (h.b == 1) {
        desk.want(h.a, now);
        es::thin_pictures(feeds.back());
        for (auto& [peer, held] : desk.peers) if (now - held.came_ns < es::Desk::kStale) { cables += int32_t(held.feed.samples.size()); feeds.push_back(held.feed); }
    }
    if (h.b == 0) es::thin_pictures(feeds.back());
    said = es::encode(feeds);
    return cables;
}

// One request's bytes run on the canvas and its result put on the hook port's result edge (destroyed if refused).
// `waited`: a request for a reading that has waited for a busy canvas already. `here`: the answer goes there instead, and
// stays empty while a canvas is busy.
void answer_hook_request(NodusHeadlessGraph* g, const char* name, const std::vector<uint8_t>& bytes,
                         const NodusHeadlessGraph::LookWaiting* waited = nullptr, std::vector<uint8_t>* here = nullptr) {
    nodus::canvas_hook::Result result;
    nodus::canvas_hook::RequestHead h;
    std::string text;
    const uint8_t* data = nullptr;
    std::vector<uint8_t> payload;
    if (nodus::canvas_hook::parse(bytes.data(), bytes.size(), h, text, data)) {
        result.op = h.op;
        result.tag = h.tag;
        if (nodus::canvas_hook::is_timing_request(h)) {
            if (nodus::canvas_hook::valid_timing_request(h)) {
                const auto began = std::chrono::steady_clock::now();
                TimingObservation observed;
                auto* top = tree_top(g);
                if (h.a == 1) {          // lent until some while after the last who asked
                    for (int32_t now = top->timing_ticks.load(); now < kTimingLent && !top->timing_ticks.compare_exchange_weak(now, kTimingLent);) {}
                    observed.snapshot.header.flags |= nodus::canvas_hook::timing_measurement_enabled;
                }
                observed.asked_ns = waited ? waited->asked_ns : steady_ns();
                observed.meter = h.b == 1 && !g->parent ? g->meter_loan.load(std::memory_order_acquire) : 0;
                observed.snapshot.header.monotonic_ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count());
                observed.canvas(g);
                if (observed.busy && here) return;
                if (observed.busy && (!waited || waited->tries < kLookTries)) {     // request now, read later
                    g->looks_waiting.push_back({name, bytes, observed.asked_ns, waited ? waited->tries + 1 : 1});
                    return;
                }
                see_units(g, observed.ordinals, observed.snapshot, observed.still);
                see_kits(g, observed.ordinals, observed.snapshot);
                see_copies(g, observed.snapshot);
                if (h.tag & nodus::graph_peer::kLookLinkTopology) see_links(g, observed.snapshot);
                observed.wires(g);
                if (observed.meter) {
                    observe_costs(g, observed, began);
                    observed.snapshot.header.flags |= nodus::canvas_hook::timing_readings;
                }
                if (h.row == 1) {
                    observed.snapshot.header.flags |= nodus::canvas_hook::timing_clock;
                    observed.snapshot.ticks = g->tick_id;
                    observed.snapshot.asked_by = h.module;   // the table whose request this was (serve_hook_ports)
                }
                if (h.row == 2 && observed.meter) {
                    observed.snapshot.header.flags |= nodus::canvas_hook::timing_loan;
                    observed.snapshot.loan = observed.meter;
                }
                if (observed.snapshot.tables.size() <= size_t(INT32_MAX)) {
                    result.status = 1;
                    result.value = static_cast<int32_t>(observed.snapshot.tables.size());
                    if (!nodus::canvas_hook::encode_timing_snapshot(result, observed.snapshot, payload)) {
                        result.status = 0; result.value = -1;
                    }
                }
            }
        } else if (h.op == static_cast<uint32_t>(nodus::canvas_hook::Op::GraphPage)) {
            uint64_t has = 0;
            if (!g->parent && g->graph_report && h.data_bytes == sizeof(has) && h.a >= 500 && h.a <= 600000) {
                std::memcpy(&has, data, sizeof(has));
                // Lent for as long as a viewer's next question may take, at 60 ticks a second.
                const int32_t ticks = 900 + int32_t(int64_t(h.a) * 60 * 2 / 1000);
                request_edge_meter(g, ticks, "live page", h.a);
                see_viewers(g, ticks, text);
                const auto [version, entry] = g->graph_report->reading();
                result.status = 1;
                result.value = entry && version != has;
                payload.resize(sizeof(result) + (result.value ? sizeof(version) + entry->size() : 0));
                std::memcpy(payload.data(), &result, sizeof(result));
                if (result.value) {
                    std::memcpy(payload.data() + sizeof(result), &version, sizeof(version));
                    std::memcpy(payload.data() + sizeof(result) + sizeof(version), entry->data(), entry->size());
                }
            }
        } else if (h.op == static_cast<uint32_t>(nodus::canvas_hook::Op::EdgeSamples)) {
            std::vector<uint8_t> said;
            result.value = run_edge_samples(g, h, text, data, said);
            result.status = result.value >= 0 ? 1 : 0;
            payload.resize(sizeof(result) + said.size());
            std::memcpy(payload.data(), &result, sizeof(result));
            if (!said.empty()) std::memcpy(payload.data() + sizeof(result), said.data(), said.size());
        } else if (h.op == static_cast<uint32_t>(nodus::canvas_hook::Op::Watched) || h.op == static_cast<uint32_t>(nodus::canvas_hook::Op::InstancePolicy) ||
                   h.op == static_cast<uint32_t>(nodus::canvas_hook::Op::PeerPolicy)) {
            std::string said;
            result.value = h.op == static_cast<uint32_t>(nodus::canvas_hook::Op::Watched) ? run_watched(g, h, text, data, said) :
                           h.op == static_cast<uint32_t>(nodus::canvas_hook::Op::PeerPolicy) ? run_peer_policy(g, h, text, data, said) :
                           h.data_bytes ? -1 : run_instance_policy(g, text, said);
            result.status = result.value >= 0 ? 1 : 0;
            payload.resize(sizeof(result) + said.size());
            std::memcpy(payload.data(), &result, sizeof(result));
            if (!said.empty()) std::memcpy(payload.data() + sizeof(result), said.data(), said.size());
        } else if (h.op == static_cast<uint32_t>(nodus::canvas_hook::Op::SetGraphPolicy)) {
            if (!g->parent) {   // the tree's settings belong to the root's boundary
                nodus::graph_policy::Policy current;
                const auto receipt = run_graph_policy(g, data, size_t(h.data_bytes), &current);
                result.value = receipt.status;
                result.status = receipt.status == int32_t(nodus::graph_policy::Status::done) ? 1 : 0;
                const auto settings = current.head.topology ? nodus::graph_policy::encode(std::move(current)) : std::vector<uint8_t>{};
                payload.resize(sizeof(result) + sizeof(receipt) + settings.size());
                std::memcpy(payload.data(), &result, sizeof(result));
                std::memcpy(payload.data() + sizeof(result), &receipt, sizeof(receipt));
                if (!settings.empty()) std::memcpy(payload.data() + sizeof(result) + sizeof(receipt), settings.data(), settings.size());
            }
        } else if (h.op == static_cast<uint32_t>(nodus::canvas_hook::Op::RunProfile)) {
            std::vector<uint8_t> profile;
            result.value = run_profile_request(g, h, text, data, profile);
            result.status = result.value >= 0 ? 1 : 0;
            payload.resize(sizeof(result) + profile.size());
            std::memcpy(payload.data(), &result, sizeof(result));
            if (!profile.empty()) std::memcpy(payload.data() + sizeof(result), profile.data(), profile.size());
        } else if (h.op == static_cast<uint32_t>(nodus::canvas_hook::Op::ReplaceRows)) {
            result.value = h.data_bytes ? -1 : begin_replacement(g, text, h.a, h.b);
            result.status = result.value >= 0 ? 1 : 0;
        } else if (h.op == static_cast<uint32_t>(nodus::canvas_hook::Op::PeerGraph) && (h.a == -2 || h.a == -3)) {
            if (!g->parent && !h.data_bytes) {
                nodus::graph_peer::Peer peer;
                result.value = g->graph_report ? g->graph_report->peer(h.row, peer, h.a == -3 ? std::optional<int32_t>(h.module) : std::nullopt) : 0;
                result.status = 1;
                if (!(h.tag & nodus::graph_peer::kLookLinkTopology)) peer.snapshot.links.clear();
                if (h.row >= 0 && h.row < result.value && !nodus::graph_peer::encode_peer(result, peer, payload)) payload.clear();
            }
        } else if (h.op == static_cast<uint32_t>(nodus::canvas_hook::Op::InstanceKit) || h.op == static_cast<uint32_t>(nodus::canvas_hook::Op::Hold)) {
            std::string said;
            result.value = h.op == static_cast<uint32_t>(nodus::canvas_hook::Op::Hold) ? run_hold_request(g, h, text, said) : run_instance_kit_request(g, h, text, said);
            result.status = result.value >= 0 ? 1 : 0;
            payload.resize(sizeof(result) + said.size());
            std::memcpy(payload.data(), &result, sizeof(result));
            if (!said.empty()) std::memcpy(payload.data() + sizeof(result), said.data(), said.size());
        } else if (h.op == static_cast<uint32_t>(nodus::canvas_hook::Op::RowVersion)) {
            std::string said;
            result.value = row_version(g, text, std::max(h.a, 0), said);
            result.status = result.value >= 0 ? 1 : 0;
            payload.resize(sizeof(result) + said.size());
            std::memcpy(payload.data(), &result, sizeof(result));
            if (!said.empty()) std::memcpy(payload.data() + sizeof(result), said.data(), said.size());
        } else if (h.op == static_cast<uint32_t>(nodus::canvas_hook::Op::LayKit) || h.op == static_cast<uint32_t>(nodus::canvas_hook::Op::LiftKit) ||
                   h.op == static_cast<uint32_t>(nodus::canvas_hook::Op::StandKit) || h.op == static_cast<uint32_t>(nodus::canvas_hook::Op::Kit) ||
                   h.op == static_cast<uint32_t>(nodus::canvas_hook::Op::CopyInstance) || h.op == static_cast<uint32_t>(nodus::canvas_hook::Op::FuseGroup)) {
            std::string said;
            std::vector<NodusHeadlessGraph*> tree;
            if (h.op == static_cast<uint32_t>(nodus::canvas_hook::Op::FuseGroup) && h.b != 4) { PolicySuspension held; tree = PolicyTopology(g, held).canvases; }
            result.value = h.op == static_cast<uint32_t>(nodus::canvas_hook::Op::FuseGroup) ? run_fuse_request(g, tree, h, text, data, said) :
                           h.op == static_cast<uint32_t>(nodus::canvas_hook::Op::CopyInstance) ? run_copy_request(g, h, text, said) : run_kit_request(g, name, h, text, data, said);
            result.status = result.value >= 0 ? 1 : 0;
            payload.resize(sizeof(result) + said.size());
            std::memcpy(payload.data(), &result, sizeof(result));
            if (!said.empty()) std::memcpy(payload.data() + sizeof(result), said.data(), said.size());
        } else {
            result.value = run_hook_request(g, h, text, data);
            result.status = result.value >= 0 ? 1 : 0;
        }
    }
    const void* output_bytes = payload.empty() ? static_cast<const void*>(&result) : payload.data();
    const uint64_t output_size = payload.empty() ? sizeof(result) : payload.size();
    if (here) {
        const auto* first = static_cast<const uint8_t*>(output_bytes);
        here->assign(first, first + output_size);
        return;
    }
    const uint64_t shape[1] = {output_size};
    const uint64_t out = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
    if (!out) return;
    if (nodus_tensor_write(out, 0, output_bytes, output_size) != static_cast<int64_t>(output_size) ||
        !gp_canvas_hook_publish(g->ctx, name, &out, sizeof(out)))
        nodus_tensor_destroy(out);
}

// Gives each linked clock what it follows as the graph stands now. One whose canvas or cable is not there goes by the frames
// of its own canvas until it is.
void serve_linked_clocks(NodusHeadlessGraph* top) {
    if (top->parent || top->clock_links.empty()) return;
    const uint64_t epoch = (top->fuse_epoch + top->units_laid) * 1000003ull + top->policy_generation * 31ull + top->clock_links.size() + gp_canvas_tree_wire_revision(top->ctx) * 7919ull;
    if (epoch == top->linked_epoch) return;
    top->linked_epoch = epoch;
    std::vector<NodusHeadlessGraph*> all;
    canvases_of(top, all);
    for (auto* c : all) for (int32_t m = 0, n = nodus_headless_get_module_count(c); m < n; ++m) {
        int32_t clock = 0;
        if (!nodus_headless_get_module_free_clock(c, m, &clock) || clock >= 0) continue;
        nodus::ClockSource source;
        const bool there = clock_followed(top, all, clock, source);
        gp_canvas_set_clock_source(c->ctx, m, there ? &source : nullptr);
        if (!there) std::fprintf(stderr, "[clock] %s: what it follows is not there; it goes by its own canvas's ticks\n", place_text(c, m).c_str());
    }
}

void serve_hook_patches(NodusHeadlessGraph* top) {
    if (top->parent || nodus_current_thread_runs_tables()) return;
    std::vector<NodusHeadlessGraph::HookPatch> pending;
    {
        std::lock_guard lock(top->hook_patch_mutex);
        pending.swap(top->hook_patches);
    }
    if (pending.empty()) return;
    std::vector<NodusHeadlessGraph*> canvases;
    canvases_of(top, canvases);
    for (const auto& patch : pending)
        if (std::find(canvases.begin(), canvases.end(), patch.canvas) != canvases.end())
            answer_hook_request(patch.canvas, patch.port.c_str(), patch.bytes);
}

void serve_hook_ports(NodusHeadlessGraph* g) {
    if (g->policy_trial) expire_policy_trial(g);
    serve_linked_clocks(g);
    serve_edge_meter(g);
    serve_guards(g);
    serve_replacement(g);
    if (!g->link_offers_waiting.empty())      // offers a load left for when their link is there
        std::erase_if(g->link_offers_waiting, [&](const auto& r) {
            if (!offer_recorded_link(r)) return false;
            std::erase_if(g->link_offers, [&](const auto& o) { return o.id == r.id; });
            g->link_offers.push_back(r);
            std::fprintf(stderr, "[link] %s offered on hub %s\n", r.id.c_str(), r.hub.c_str());
            return true;
        });
    serve_kits(g);
    serve_copies(g);
    serve_tuning_hold(g);
    if (!g->looks_waiting.empty()) {
        const auto waiting = std::move(g->looks_waiting);
        g->looks_waiting.clear();
        for (const auto& w : waiting) answer_hook_request(g, w.port.c_str(), w.bytes, &w);
    }
    // The requests parked for tables that were Free: those tables ran this tick Sequential, so they are quiescent now.
    if (!g->hook_parked.empty()) {
        auto parked = std::move(g->hook_parked);
        g->hook_parked.clear();
        for (const auto& [name, bytes] : parked) answer_hook_request(g, name.c_str(), bytes);
        for (int32_t m : g->hook_refree) nodus_headless_set_module_exec_mode(g, m, 3);
        g->hook_refree.clear();
    }
    const int32_t ports = gp_canvas_port_count(g->ctx);
    for (int32_t i = 0; i < ports; ++i) {
        char name[128] = {};
        int direction = 0, contact = 0, up = 0;
        if (!gp_canvas_port_at(g->ctx, i, name, sizeof(name), &direction, &contact, &up) || direction != GP_CANVAS_PORT_HOOK)
            continue;
        for (;;) {
            uint64_t handle = 0;
            int written = 0, from = -1;
            if (!gp_canvas_hook_consume_from(g->ctx, name, &handle, sizeof(handle), &written, &from) ||
                written != sizeof(handle))
                break;
            std::vector<uint8_t> bytes;
            NodusTensorDesc d{};
            if (handle && nodus_tensor_describe(handle, &d) == NODUS_OK && d.dtype == NODUS_DTYPE_U8 && d.rank == 1) {
                bytes.resize(static_cast<size_t>(d.shape[0]));
                if (nodus_tensor_read(handle, 0, bytes.data(), bytes.size()) != static_cast<int64_t>(bytes.size()))
                    bytes.clear();
            }
            if (handle) nodus_tensor_destroy(handle);
            // Table -1 is the table that sent the request (canvas_hook.h).
            if (bytes.size() >= sizeof(nodus::canvas_hook::RequestHead) && from >= 0) {
                int32_t module = 0;
                std::memcpy(&module, bytes.data() + offsetof(nodus::canvas_hook::RequestHead, module), sizeof(module));
                if (module == -1) std::memcpy(bytes.data() + offsetof(nodus::canvas_hook::RequestHead, module), &from,
                                              sizeof(from));
            }
            // A request for a Free table: switch the table to Sequential and park the request for the next boundary.
            nodus::canvas_hook::RequestHead h;
            std::string text;
            const uint8_t* data = nullptr;
            int32_t mode = -1;
            const bool parsed = nodus::canvas_hook::parse(bytes.data(), bytes.size(), h, text, data);
            if (parsed && h.op == static_cast<uint32_t>(nodus::canvas_hook::Op::PatchInput)) {
                // Apply the edge operations at the host boundary, outside the canvas rows.
                auto* top = tree_top(g);
                std::lock_guard lock(top->hook_patch_mutex);
                top->hook_patches.push_back({g, name, std::move(bytes)});
                continue;
            }
            if (parsed &&
                !nodus::canvas_hook::is_timing_request(h) &&
                h.op != static_cast<uint32_t>(nodus::canvas_hook::Op::SetPathPolicy) &&
                h.op != static_cast<uint32_t>(nodus::canvas_hook::Op::SetGraphPolicy) &&
                h.op != static_cast<uint32_t>(nodus::canvas_hook::Op::MeterEdges) &&
                h.op != static_cast<uint32_t>(nodus::canvas_hook::Op::PeerGraph) &&
                h.op != static_cast<uint32_t>(nodus::canvas_hook::Op::GraphPage) &&
                h.op != static_cast<uint32_t>(nodus::canvas_hook::Op::EdgeSamples) &&
                h.op != static_cast<uint32_t>(nodus::canvas_hook::Op::Watched) &&
                h.op != static_cast<uint32_t>(nodus::canvas_hook::Op::InstancePolicy) &&
                h.op != static_cast<uint32_t>(nodus::canvas_hook::Op::PeerPolicy) &&
                h.op != static_cast<uint32_t>(nodus::canvas_hook::Op::ReplaceRows) &&
                h.op != static_cast<uint32_t>(nodus::canvas_hook::Op::RowVersion) &&
                h.op != static_cast<uint32_t>(nodus::canvas_hook::Op::LayKit) && h.op != static_cast<uint32_t>(nodus::canvas_hook::Op::LiftKit) &&
                h.op != static_cast<uint32_t>(nodus::canvas_hook::Op::StandKit) &&
                h.op != static_cast<uint32_t>(nodus::canvas_hook::Op::Kit) && h.op != static_cast<uint32_t>(nodus::canvas_hook::Op::CopyInstance) &&
                h.op != static_cast<uint32_t>(nodus::canvas_hook::Op::FuseGroup) && h.module >= 0 &&
                h.module < nodus_headless_get_module_count(g) && nodus_headless_get_module_exec_mode(g, h.module, &mode) &&
                mode == 3) {
                nodus_headless_set_module_exec_mode(g, h.module, 0);
                g->hook_refree.push_back(h.module);
                g->hook_parked.emplace_back(name, std::move(bytes));
                continue;
            }
            answer_hook_request(g, name, bytes);
        }
    }
    serve_hook_patches(g);
}
} // namespace

namespace {
std::atomic<uint64_t> g_step_calls{0}, g_step_in_rows{0};
std::atomic<double> g_step_dt{0.0};
int step_guard_level() {
    static const int level = [] {
        const char* v = std::getenv("NODUS_STEP_GUARD");
        return v ? std::atoi(v) : 0;
    }();
    return level;
}
}  // namespace

extern "C" int64_t nodus_headless_graph_policy(NodusHeadlessGraph* tree, const void* policy, int64_t bytes, void* out,
                                              int64_t capacity) {
    using namespace nodus::graph_policy;
    auto* top = tree_top(tree);
    if (!top || !policy || bytes <= 0 || !out || capacity < int64_t(sizeof(Receipt)) || nodus_current_thread_runs_tables() ||
        top->clock_running.load(std::memory_order_acquire) || !gp_canvas_wait_for_thread_manager(top->ctx)) return 0;
    Policy current;
    const auto receipt = run_graph_policy(top, static_cast<const uint8_t*>(policy), size_t(bytes), &current);
    std::memcpy(out, &receipt, sizeof(receipt));
    if (!current.head.topology) return sizeof(receipt);
    const auto settings = encode(std::move(current));
    const auto size = int64_t(sizeof(receipt) + settings.size());
    if (size <= capacity) std::memcpy(static_cast<uint8_t*>(out) + sizeof(receipt), settings.data(), settings.size());
    return size;
}

extern "C" int64_t nodus_headless_timing_reading(NodusHeadlessGraph* top, void* out, int64_t capacity) {
    if (!top || !top->ctx || top->parent || capacity < 0 || (capacity && !out) || nodus_current_thread_runs_tables() ||
        top->clock_running.load(std::memory_order_acquire) || !gp_canvas_wait_for_thread_manager(top->ctx)) return 0;
    std::vector<uint8_t> bytes;
    answer_hook_request(top, "", nodus::canvas_hook::timing_request(1, false, true), nullptr, &bytes);
    if (!bytes.empty()) std::memcpy(out, bytes.data(), size_t(std::min<int64_t>(capacity, int64_t(bytes.size()))));
    return int64_t(bytes.size());
}

extern "C" void nodus_headless_step_census(NodusHeadlessStepCensus* out) {
    if (!out) return;
    out->calls = g_step_calls.load(std::memory_order_relaxed);
    out->dt_sum = g_step_dt.load(std::memory_order_relaxed);
    out->in_rows = g_step_in_rows.load(std::memory_order_relaxed);
    out->runtimes_live = nodus_graph_runtimes_live();
    out->runtimes_made = nodus_graph_runtimes_made();
}

extern "C" int32_t nodus_headless_step(NodusHeadlessGraph* g, double dt) {
    if (!g || !g->ctx) return 0;
    g_step_calls.fetch_add(1, std::memory_order_relaxed);
    { double cur = g_step_dt.load(std::memory_order_relaxed);
      while (!g_step_dt.compare_exchange_weak(cur, cur + dt, std::memory_order_relaxed)) {} }
    const bool in_row = nodus_current_thread_runs_tables(), forwarded = in_row && nodus_current_thread_forwards_tick(g,dt);
    if (in_row && !forwarded) {
        const uint64_t n = g_step_in_rows.fetch_add(1, std::memory_order_relaxed) + 1;
        const int level = step_guard_level();
        if (level >= 1 && (n <= 8 || (n & (n - 1)) == 0))
            std::fprintf(stderr, "[nodus step guard] step #%llu taken from inside a running row (dt=%g)\n",
                         static_cast<unsigned long long>(n), dt);
        if (level >= 2) std::abort();
    }
    if (g->clock_running.load(std::memory_order_acquire)) return 0;   // the graph's own clock advances it
    std::unique_lock<std::mutex> stepping;
    if (g->parent || forwarded) {              // a nested canvas: whoever looks at it finds it busy until this has run
        stepping = std::unique_lock<std::mutex>(g->stepping);
        follow_loan(g);
    }
    if (g->graph_report) {
        const auto now = std::chrono::steady_clock::now();
        if (g->graph_report->start_clock(now, g->tick_id))
            report_graph_checkpoint(g, now, true);
    }
    g->contract_ports.pre_step();
    if (!g->parent && g->meter_until && g->tree_wires) gp_table_meter_begin_tick(g->tree_wires);   // the wires between canvases; each table feeds its own
    int32_t rc = gp_canvas_step(g->ctx, static_cast<float>(dt));
    // gp_canvas_step intentionally remains asynchronous for the interactive
    // UI.  A headless step is an observation boundary: Python/native callers
    // must be able to pull values produced by this tick when it returns.
    if (rc) rc = gp_canvas_wait_for_thread_manager(g->ctx);
    if (rc) ++g->tick_id;
    if (rc) serve_hook_ports(g);      // the quiescent boundary: the tick has run, the next has not begun
    g->contract_ports.post_step();
    if (rc && g->graph_report) report_graph_checkpoint(g, std::chrono::steady_clock::now());
    if (stepping.owns_lock())
        if (const uint64_t asked = g->look_wanted.exchange(0, std::memory_order_acq_rel)) leave_look(g, asked);
    return rc;
}

extern "C" int32_t nodus_headless_is_quiescent(const NodusHeadlessGraph* g) {
    if (!g || !g->table) return 0;
    for (const auto& kv : g->output_ports) {
        int32_t unread = 0;
        if (gp_table_edge_unread(g->table, kv.second.edge_idx, kHostKey, &unread) && unread > 0) {
            return 0;
        }
    }
    for (const auto& kv : g->input_ports) {
        int32_t unread = 0;
        // Input consumption identity depends on the bound row/tool contract;
        // the headless boundary does not have one generic reader key for all
        // plugin and builtin tools. Keep this explicitly best-effort rather
        // than misreporting scalar-row identity as universal.
        if (gp_table_edge_unread(g->table, kv.second.edge_idx, kHostKey, &unread) && unread > 0) {
            return 0;
        }
    }
    return 1;
}

#ifdef _WIN32
// The clock's period is a few milliseconds; Windows' default timer wait is ~15.6 ms. The clock thread asks for 1 ms
// for as long as it runs (the full version's frame loop gets the same from its presentation).
extern "C" __declspec(dllimport) unsigned int __stdcall timeBeginPeriod(unsigned int);
extern "C" __declspec(dllimport) unsigned int __stdcall timeEndPeriod(unsigned int);
#ifdef _MSC_VER
#pragma comment(lib, "winmm.lib")
#endif
namespace { struct ClockTimerPeriod { ClockTimerPeriod() { timeBeginPeriod(1); } ~ClockTimerPeriod() { timeEndPeriod(1); } }; }
#define NODUS_CLOCK_TIMER_PERIOD ClockTimerPeriod clock_timer_period;
#else
#define NODUS_CLOCK_TIMER_PERIOD
#endif

extern "C" int32_t nodus_headless_clock_start(NodusHeadlessGraph* g, double period_s, double max_dt_s) {
    if (!g || !g->ctx || g->parent || !(period_s > 0.0) || !(max_dt_s >= period_s)) return 0;
    if (g->clock_running.exchange(true, std::memory_order_acq_rel)) return 0;
    // Whatever was submitted before the clock is finished first, so its first boundary starts clean.
    gp_canvas_wait_for_thread_manager(g->ctx);
    {
        std::lock_guard<std::mutex> lk(g->clock_mu);
        g->clock_stop = false;
    }
    g->clock_ticks.store(0, std::memory_order_relaxed);
    g->clock = std::thread([g, period_s, max_dt_s] {
        NODUS_CLOCK_TIMER_PERIOD
        using clock = std::chrono::steady_clock;
        const auto period = std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(period_s));
        auto last = clock::now();
        if (g->graph_report) {
            g->graph_report->start_clock(last, g->tick_id);
            report_graph_checkpoint(g, last, true);
            last = clock::now();
        }
        auto next = last + period;
        bool submitted = false;
        std::unique_lock<std::mutex> lk(g->clock_mu);
        while (!g->clock_stop) {
            lk.unlock();
            if (gp_canvas_ticks_in_flight(g->ctx) == 0) {
                if (submitted) {
                    // The boundary between ticks: the one submitted has run, the next has not begun.
                    ++g->tick_id;
                    g->clock_ticks.fetch_add(1, std::memory_order_relaxed);
                    serve_hook_ports(g);
                    g->contract_ports.post_step();
                    report_graph_checkpoint(g, clock::now());
                }
                const auto now = clock::now();
                const double dt = std::min(std::chrono::duration<double>(now - last).count(), max_dt_s);
                last = now;
                g->contract_ports.pre_step();
                if (g->meter_until && g->tree_wires) gp_table_meter_begin_tick(g->tree_wires);
                submitted = gp_canvas_step(g->ctx, static_cast<float>(dt)) != 0;
                if (!submitted) g->contract_ports.post_step();
            }
            lk.lock();
            // Until the next period; a tick still running is looked at again then, its dt growing meanwhile.
            g->clock_cv.wait_until(lk, next, [g] { return g->clock_stop; });
            next = std::max(next + period, clock::now());
        }
        lk.unlock();
        if (submitted) {
            gp_canvas_wait_for_thread_manager(g->ctx);
            ++g->tick_id;
            g->clock_ticks.fetch_add(1, std::memory_order_relaxed);
            serve_hook_ports(g);
            g->contract_ports.post_step();
        }
        report_graph_checkpoint(g, clock::now(), true);
    });
    return 1;
}

extern "C" int32_t nodus_headless_clock_stop(NodusHeadlessGraph* g) {
    if (!g || !g->clock.joinable()) return 0;
    {
        std::lock_guard<std::mutex> lk(g->clock_mu);
        g->clock_stop = true;
    }
    g->clock_cv.notify_all();
    g->clock.join();
    g->clock_running.store(false, std::memory_order_release);
    return 1;
}

extern "C" uint64_t nodus_headless_clock_ticks(const NodusHeadlessGraph* g) {
    return g ? g->clock_ticks.load(std::memory_order_relaxed) : 0;
}

extern "C" int32_t nodus_headless_run_start(NodusHeadlessGraph* g, double rate_hz) {
    if (!g || !(rate_hz > 0.0)) return 0;
    const double period = 1.0 / rate_hz;
    return nodus_headless_clock_start(g, period, std::max(4.0 * period, 0.05));
}

extern "C" int32_t nodus_headless_run_stop(NodusHeadlessGraph* g) {
    return nodus_headless_clock_stop(g) ? 1 : 0;
}

extern "C" int32_t nodus_headless_graph_report_begin(NodusHeadlessGraph* g, const char* path,
                                                     const char* run_id, const char* label) {
    if (!g || !g->ctx || g->parent || g->graph_report || g->clock_running.load(std::memory_order_acquire) ||
        !path || !*path) return 0;
    try {
        // Play supplies its unique launch id. A direct shell invocation can still request a run
        // page, with an identity distinct from its previous launch's.
        const auto timestamp = std::chrono::system_clock::now().time_since_epoch().count();
        const std::string id = run_id && *run_id ? run_id : "interactive-" + std::to_string(timestamp);
        g->graph_report = std::make_unique<nodus::diagnostics::GraphRunReport>(
            path, id, label && *label ? label : "Interactive " + house_load::graph_report_time());
        return 1;
    } catch (...) { return 0; }
}

extern "C" int32_t nodus_headless_graph_report_finish(NodusHeadlessGraph* g, int32_t complete) {
    if (!g || !g->graph_report || g->clock_running.load(std::memory_order_acquire)) return 0;
    if (g->graph_report->started())
        report_graph_checkpoint(g, g->graph_report->boundary(), true);
    g->graph_report->finish(complete != 0);
    g->graph_report.reset();
    return 1;
}

extern "C" int32_t nodus_headless_meter_edges(NodusHeadlessGraph* top, int32_t ticks, const char* name) {
    if (!top || !top->ctx || top->clock_running.load(std::memory_order_acquire)) return -1;
    return request_edge_meter(top, ticks, name ? name : "");
}

extern "C" int32_t nodus_headless_running(NodusHeadlessGraph* g) {
    return g && g->clock_running.load(std::memory_order_acquire) ? 1 : 0;
}

extern "C" int32_t nodus_headless_run_to_quiescence(NodusHeadlessGraph* g, double dt, int32_t max_ticks) {
    if (!g || !g->ctx) return 0;
    for (int32_t i = 0; i < max_ticks; ++i) {
        if (!nodus_headless_step(g, dt)) return 0;
        if (nodus_headless_is_quiescent(g)) {
            push_event(g, NODUS_EVT_QUIESCENT, -1, -1);
            return 1;
        }
    }
    return 0;
}

extern "C" int32_t nodus_headless_poll_events(NodusHeadlessGraph* g, NodusHeadlessEvent* out, int32_t capacity) {
    if (!g || !out || capacity <= 0) return 0;
    std::lock_guard<std::mutex> lock(g->events_mu);
    int32_t n = 0;
    while (n < capacity && !g->events.empty()) {
        out[n++] = g->events.front();
        g->events.pop_front();
    }
    return n;
}

// ---- The canvas mint (include/canvas_mint.h) -------------------------------------------------------------------------
namespace {
constexpr int32_t kMintRowPortBase = 20000, kMintRowPortStride = 64;   // canvas_abi.h GP_CANVAS_ROW_PORT_*
constexpr int32_t kMintBlankPorts = 8, kMintPassedPort = 9;           // tensor_mint.cpp: blank0..7 on ports 1..8

int32_t mint_row_contact(int32_t row, int32_t port) { return kMintRowPortBase + row * kMintRowPortStride + port; }

NodusHeadlessFifoConfig mint_tensor_fifo(int32_t slots) {
    return NodusHeadlessFifoConfig{8, slots, 0, nodus_headless_abstract_tensor_type_id(), 2, 16, 0};
}

int32_t mint_edge(NodusHeadlessGraph* g, int32_t a, int32_t ac, int32_t b, int32_t bc, int32_t slots) {
    GP_CanvasEdgeDesc e{};
    e.a_module = a; e.a_contact_idx = ac; e.b_module = b; e.b_contact_idx = bc;
    const int32_t idx = nodus_headless_add_edge(g, &e, 0);
    const NodusHeadlessFifoConfig fifo = mint_tensor_fifo(slots);
    if (idx < 0 || !nodus_headless_configure_edge_fifo(g, idx, &fifo)) return -1;
    return idx;
}

bool mint_edge_leaves(NodusHeadlessGraph* g, int32_t module, int32_t contact) {
    const int32_t n = nodus_headless_get_edge_count(g);
    for (int32_t i = 0; i < n; ++i) {
        GP_CanvasEdgeDesc e{};
        int32_t type = 0;
        if (nodus_headless_get_edge(g, i, &e, &type) && e.a_module == module && e.a_contact_idx == contact) return true;
    }
    return false;
}

int process_number() {
#ifdef _WIN32
    return _getpid();
#else
    return static_cast<int>(getpid());
#endif
}

// The nested canvas's frame, made in a graph of its own and handed to the canvas row as its saved state ("NCR1" v1: the
// canvas file), the way any canvas row receives a canvas: the class tables (tensor-handle stack, stack loopback) and the
// "returned" port. Its rows are pushed afterwards, live, by the Plugin-menu operator (nodus_headless_canvas_mint).
bool mint_canvas_state(std::vector<uint8_t>& state) {
    using namespace nodus::canvas_mint;
    NodusHeadlessGraph* child = nodus_headless_create();
    if (!child) return false;
    bool ok = true;
    for (int k = 0; ok && k < kSizeClassCount; ++k) {
        GP_CanvasModuleDesc d{};
        d.x = k * 460; d.y = 0; d.w = 420; d.h = 480;
        std::snprintf(d.label, sizeof(d.label), "%s%d", kClassLabelPrefix, k);
        const int32_t t = nodus_headless_add_module(child, &d);
        ok = t >= 0 && nodus_headless_set_module_stack_contract(child, t, 1) &&
             nodus_headless_set_module_stack_loopback(child, t, 1);
    }
    ok = ok && nodus_headless_declare_canvas_port(child, kReturnedPort, 1, 1) >= 0;
    std::error_code ec;
    const auto path = std::filesystem::temp_directory_path(ec) /
                      ("nodus_canvas_mint_" + std::to_string(process_number()) + "_" + std::to_string(reinterpret_cast<uintptr_t>(child)) + ".nodus.txt");
    ok = ok && !ec && nodus_headless_save_file(child, path.string().c_str());
    nodus_headless_destroy(child);
    std::vector<uint8_t> canvas;
    if (ok) {
        std::ifstream in(path, std::ios::binary);
        canvas.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        ok = !canvas.empty();
    }
    std::filesystem::remove(path, ec);
    std::filesystem::remove_all(std::filesystem::path(path.string() + ".modules"), ec);
    if (!ok) return false;
    const uint32_t head[2] = {0x3152434E, 1};   // "NCR1" v1
    const uint64_t size = canvas.size();
    state.assign(reinterpret_cast<const uint8_t*>(head), reinterpret_cast<const uint8_t*>(head) + 8);
    state.insert(state.end(), reinterpret_cast<const uint8_t*>(&size), reinterpret_cast<const uint8_t*>(&size) + 8);
    state.insert(state.end(), canvas.begin(), canvas.end());
    return true;
}

// A nested canvas port's ordinal (canvas_port_at), its contact, and its row port on the mint table's row 0: the
// canvas row's ports are the nested canvas's ports less its hook ports, in declaration order.
struct MintPort { int32_t ordinal = -1, contact = -1, row_port = -1; };
MintPort mint_port(NodusHeadlessGraph* child, const char* name) {
    MintPort out;
    const int32_t n = nodus_headless_canvas_port_count(child);
    int32_t row_ports = 0;
    for (int32_t i = 0; i < n; ++i) {
        char got[128] = {};
        int32_t direction = 0, contact = 0, up = 0;
        if (!nodus_headless_canvas_port_at(child, i, got, sizeof(got), &direction, &contact, &up)) continue;
        if (std::strcmp(got, name) == 0) {
            out.ordinal = i;
            out.contact = contact;
            out.row_port = direction == GP_CANVAS_PORT_HOOK ? -1 : row_ports;
            return out;
        }
        if (direction != GP_CANVAS_PORT_HOOK) ++row_ports;
    }
    return out;
}
} // namespace

extern "C" int32_t nodus_headless_canvas_mint(NodusHeadlessGraph* g, const char* canvas_row_id, const char* mint_id,
                                              const char* learner_id) {
    using namespace nodus::canvas_mint;
    if (!g || !g->ctx || !canvas_row_id || !mint_id) return -1;
    int32_t m = module_by_label(g, kMintLabel);
    if (m >= 0) return nodus_headless_row_canvas(g, m, 0) ? m : -1;
    std::vector<uint8_t> state;
    if (!mint_canvas_state(state)) return -1;
    GP_CanvasModuleDesc d{};
    d.x = 0; d.y = -560; d.w = 420; d.h = 160;
    std::snprintf(d.label, sizeof(d.label), "%s", kMintLabel);
    m = nodus_headless_add_module(g, &d);
    const GP_CanvasModuleRowDesc rows[] = {{1, 0, 0, 1, canvas_row_id}};
    if (m < 0 || !nodus_headless_set_module_rows(g, m, rows, 1) ||
        !nodus_headless_set_row_state(g, m, 0, state.data(), state.size()))
        return -1;
    // Each class table's gate, a mint with no size, pushed by the Plugin-menu operator; then the gates chained:
    // "returned" -> gate 0, gate k "passed" -> gate k+1 "returned".
    NodusHeadlessGraph* child = nodus_headless_row_canvas(g, m, 0);
    const int32_t root = child ? nodus_headless_canvas_root_module(child) : -1;
    const MintPort returned = child ? mint_port(child, kReturnedPort) : MintPort{};
    if (root < 0 || returned.contact < 0) return -1;
    int32_t table[kSizeClassCount] = {}, gate[kSizeClassCount] = {};
    for (int k = 0; k < kSizeClassCount; ++k) {
        table[k] = module_by_label(child, std::string(kClassLabelPrefix) + std::to_string(k));
        gate[k] = table[k] >= 0 ? nodus_headless_push_plugin_row(child, table[k], mint_id) : -1;
        if (gate[k] < 0) return -1;
    }
    if (mint_edge(child, root, returned.contact, table[0], mint_row_contact(gate[0], 0), kReturnedSlots) < 0) return -1;
    for (int k = 0; k + 1 < kSizeClassCount; ++k)
        if (mint_edge(child, table[k], mint_row_contact(gate[k], kMintPassedPort), table[k + 1],
                      mint_row_contact(gate[k + 1], 0), kReturnedSlots) < 0) return -1;
    // The learner (mint_learner.cpp), in a table of its own: the last gate hands on to its "unknown"; its "hooks" end
    // at the nested canvas's hook port, whose results come back on its "results"; its "passed" goes to the first gate.
    if (learner_id && *learner_id) {
        constexpr int32_t kUnknown = 0, kHooks = 1, kResults = 2, kPassed = 3;   // mint_learner.cpp's row ports
        GP_CanvasModuleDesc ld{};
        ld.x = kSizeClassCount * 460; ld.y = 0; ld.w = 420; ld.h = 240;
        std::snprintf(ld.label, sizeof(ld.label), "%s", kLearnerLabel);
        const int32_t lt = nodus_headless_add_module(child, &ld);
        const int32_t hook = nodus_headless_declare_canvas_port(child, kHookPort, GP_CANVAS_PORT_HOOK, 0);
        const int32_t lr = lt >= 0 ? nodus_headless_push_plugin_row(child, lt, learner_id) : -1;
        const std::vector<uint8_t> ls = learner_state(table, mint_id);
        if (hook < 0 || lr < 0 || !nodus_headless_set_row_state(child, lt, lr, ls.data(), ls.size()) ||
            mint_edge(child, table[kSizeClassCount - 1], mint_row_contact(gate[kSizeClassCount - 1], kMintPassedPort), lt,
                      mint_row_contact(lr, kUnknown), kReturnedSlots) < 0 ||
            mint_edge(child, lt, mint_row_contact(lr, kHooks), root, hook, kReturnedSlots) < 0 ||
            mint_edge(child, root, hook, lt, mint_row_contact(lr, kResults), kReturnedSlots) < 0 ||
            mint_edge(child, lt, mint_row_contact(lr, kPassed), table[0], mint_row_contact(gate[0], 0), kReturnedSlots) < 0)
            return -1;
    }
    return nodus_headless_row_canvas(g, m, 0) ? m : -1;
}

extern "C" int32_t nodus_headless_canvas_mint_supply(NodusHeadlessGraph* g, const char* canvas_row_id,
                                                     const char* mint_id, const char* learner_id, int32_t module,
                                                     int32_t contact, int32_t dtype, uint32_t rank, const uint64_t* shape) {
    using namespace nodus::canvas_mint;
    if (rank == 0 || rank > 4 || !shape) return -1;
    const int32_t m = nodus_headless_canvas_mint(g, canvas_row_id, mint_id, learner_id);
    NodusHeadlessGraph* child = m >= 0 ? nodus_headless_row_canvas(g, m, 0) : nullptr;
    if (!child) return -1;
    uint64_t bytes = nodus_tensor_dtype_size(dtype);
    for (uint32_t a = 0; a < rank; ++a) bytes *= shape[a];
    if (!bytes) return -1;
    const int k = class_of(bytes);
    const int32_t bin = module_by_label(child, std::string(kClassLabelPrefix) + std::to_string(k));
    if (bin < 0) return -1;
    // The mint row of this size with a blank port not yet lent; or a new one, pushed by the Plugin-menu operator.
    int32_t row = -1, port = -1;
    const int32_t rows = nodus_headless_get_module_row_count(child, bin);
    for (int32_t r = 0; r < rows && row < 0; ++r) {
        uint8_t got[kMintStateBytes + 8] = {};
        size_t size = 0;
        if (!nodus_headless_get_row_state(child, bin, r, got, sizeof(got), &size) ||
            !mint_state_is_size(got, size, dtype, rank, shape)) continue;
        for (int32_t b = 0; b < kMintBlankPorts; ++b)
            if (!mint_edge_leaves(child, bin, mint_row_contact(r, 1 + b))) { row = r; port = 1 + b; break; }
    }
    if (row < 0) {
        row = nodus_headless_push_plugin_row(child, bin, mint_id);
        const std::vector<uint8_t> state = mint_size_state(dtype, rank, shape, kSizeClasses[k].depth);
        if (row < 0 || !nodus_headless_set_row_state(child, bin, row, state.data(), state.size())) return -1;
        port = 1;
    }
    // A nested canvas port for this stream, fed by that blank port; the canvas row takes it up as its next row port.
    const std::string name = std::string(kSupplyPortPrefix) + std::to_string(nodus_headless_canvas_port_count(child));
    const int32_t out = nodus_headless_declare_canvas_port(child, name.c_str(), 0, 1);
    const int32_t root = nodus_headless_canvas_root_module(child);
    if (out < 0 || root < 0 || mint_edge(child, bin, mint_row_contact(row, port), root, out, kSizeClasses[k].slots) < 0)
        return -1;
    if (!nodus_headless_row_canvas(g, m, 0)) return -1;
    const MintPort supply = mint_port(child, name.c_str());
    if (supply.row_port < 0) return -1;
    return mint_edge(g, m, mint_row_contact(0, supply.row_port), module, contact, kSizeClasses[k].slots);
}

extern "C" int32_t nodus_headless_canvas_mint_drain(NodusHeadlessGraph* g, const char* canvas_row_id,
                                                    const char* mint_id, const char* learner_id, int32_t module,
                                                    int32_t contact) {
    using namespace nodus::canvas_mint;
    const int32_t m = nodus_headless_canvas_mint(g, canvas_row_id, mint_id, learner_id);
    NodusHeadlessGraph* child = m >= 0 ? nodus_headless_row_canvas(g, m, 0) : nullptr;
    const MintPort returned = child ? mint_port(child, kReturnedPort) : MintPort{};
    if (returned.row_port < 0) return -1;
    return mint_edge(g, module, contact, m, mint_row_contact(0, returned.row_port), kReturnedSlots);
}

extern "C" int32_t nodus_headless_join(NodusHeadlessGraph* from, int32_t from_module, int32_t from_contact,
                                       NodusHeadlessGraph* to, int32_t to_module, int32_t to_contact,
                                       const NodusHeadlessFifoConfig* config) {
    if (!from || !to || !from->table || !to->table || !config || from == to) return 0;
    const auto end = [&](NodusHeadlessGraph* g, int32_t module, int32_t contact) -> int32_t {
        const auto key = resolve_row_key(g, module, contact);
        int32_t edge = -1;
        if (!gp_table_edge_index_for_key(g->table, key, &edge) || edge < 0) {
            gp_table_add_edge(g->table, key, key);
            if (!gp_table_edge_index_for_key(g->table, key, &edge)) edge = -1;
        }
        return edge >= 0 && configure_table_edge(g, edge, *config) ? edge : -1;
    };
    const int32_t a = end(from, from_module, from_contact);
    const int32_t b = end(to, to_module, to_contact);
    if (a < 0 || b < 0 || !gp_table_edge_share(to->table, b, from->table, a)) return 0;
    if (!gp_table_edge_subscribe_ex(to->table, b, scalar_reader_key(to_module, to_contact), /*start_at_head=*/1)) return 0;
    // Kept as a wire of the tree, so its contract can be read and put like a direct wire's.
    auto* top = tree_top(from);
    if (top != tree_top(to)) return 1;
    NodusHeadlessGraph::TreeWireEnds ends;
    ends.from = from; ends.from_module = from_module; ends.from_contact = from_contact;
    ends.to = to; ends.to_module = to_module; ends.to_contact = to_contact;
    ends.joined = true;
    ends.from_edge = a;
    ends.to_edge = b;
    top->tree_wire_ends.push_back(ends);
    return 1;
}

extern "C" int32_t nodus_headless_join_wire(NodusHeadlessGraph* from, int32_t from_module, int32_t from_contact,
                                            NodusHeadlessGraph* to, int32_t to_module, int32_t to_contact,
                                            const NodusHeadlessFifoConfig* config) {
    auto* top = tree_top(from);
    if (!top || top != tree_top(to)) return -1;
    const WorkersStand still_from(from), still_to(to);
    const auto before = top->tree_wire_ends.size();
    if (!nodus_headless_join(from, from_module, from_contact, to, to_module, to_contact, config) ||
        top->tree_wire_ends.size() != before + 1) return -1;
    return static_cast<int32_t>(before);
}

// ---- Declared cables (nodus_headless_lay_cable) ----

static int32_t module_labelled(NodusHeadlessGraph* g, const std::string& label) {
    const int32_t count = gp_canvas_get_module_count(g->ctx);
    int32_t found = -1;
    for (int32_t m = 0; m < count; ++m) {
        GP_CanvasModuleDesc desc{};
        if (!gp_canvas_get_module_desc(g->ctx, m, &desc)) continue;
        if (label == desc.label) {
            if (found >= 0) return -2;   // two tables answer to one name: the place is ambiguous
            found = m;
        }
    }
    return found;
}

// One segment of a place below its first: "@<identity>" is the table of this canvas with that identity, anything else
// a label. A label is held in 63 characters (GP_CanvasModuleDesc), and two tables of one canvas can share those; an
// identity is whole, and one canvas holds it once. -1 none, -2 two tables of that label.
static int32_t module_named(NodusHeadlessGraph* g, const std::string& segment) {
    if (segment.size() < 2 || segment[0] != '@') return module_labelled(g, segment);
    const std::string id = segment.substr(1);
    const auto found = g->identity_module.find(nodus::name_hash(id));
    if (found == g->identity_module.end()) return -1;
    const auto name = g->module_identity.find(found->second);
    return name != g->module_identity.end() && name->second == id ? found->second : -1;
}

static NodusHeadlessGraph* held_canvas(NodusHeadlessGraph* g, int32_t module) {
    const int32_t rows = nodus_headless_get_module_row_count(g, module);
    for (int32_t r = 0; r < rows; ++r)
        if (auto* held = nodus_headless_row_canvas(g, module, r); held && held != g) return held;
    return nullptr;
}

// Every canvas of the tree below `g` (and g), depth first.
static void canvases_of(NodusHeadlessGraph* g, std::vector<NodusHeadlessGraph*>& out) {
    out.push_back(g);
    const int32_t modules = nodus_headless_get_module_count(g);
    for (int32_t m = 0; m < modules; ++m) {
        const int32_t rows = nodus_headless_get_module_row_count(g, m);
        for (int32_t r = 0; r < rows; ++r)
            if (auto* held = nodus_headless_row_canvas(g, m, r); held && held != g) canvases_of(held, out);
    }
}

extern "C" int32_t nodus_headless_remove_last_module(NodusHeadlessGraph* g, char* error, int32_t error_capacity) {
    const auto fail = [&](const std::string& why) {
        if (error && error_capacity > 0) std::snprintf(error, static_cast<size_t>(error_capacity), "%s", why.c_str());
        return 0;
    };
    if (!g || !g->ctx) return fail("no canvas");
    const int32_t module = nodus_headless_get_module_count(g) - 1;
    if (module < 0) return fail("the canvas has no table");
    auto* top = tree_top(g);
    // Every canvas under the table goes with it. Their workers stop here and are not started again.
    std::vector<NodusHeadlessGraph*> below;
    for (int32_t r = 0, rows = nodus_headless_get_module_row_count(g, module); r < rows; ++r)
        if (auto* held = nodus_headless_row_canvas(g, module, r); held && held != g) canvases_of(held, below);
    const WorkersStand still(g);
    for (auto* c : below) if (c->ctx && gp_canvas_free_workers_running(c->ctx)) gp_canvas_suspend_workers(c->ctx);
    const std::set<const NodusHeadlessGraph*> under(below.begin(), below.end());
    // Wires of the tree that reach the table or anything under it: taken off both ends while both still stand.
    const auto gone = [&](const NodusHeadlessGraph::TreeWireEnds& w) {
        return under.count(w.from) || under.count(w.to) || (w.from == g && w.from_module == module) || (w.to == g && w.to_module == module);
    };
    for (const auto& w : top->tree_wire_ends) {
        if (!w.from || !w.to || !gone(w)) continue;
        if (w.joined) { if (w.to->table && w.to_edge >= 0) gp_table_edge_unshare(w.to->table, w.to_edge); }
        else if (top->tree_wires && w.edge >= 0)
            for (auto* end : {w.from, w.to}) if (end->ctx) gp_canvas_remove_tree_wire(end->ctx, top->tree_wires, w.edge);
    }
    std::erase_if(top->tree_wire_ends, gone);
    // Cables plugged into it, last first.
    for (int32_t e = static_cast<int32_t>(g->edges.size()) - 1; e >= 0; --e) {
        const auto& d = g->edges[static_cast<size_t>(e)].desc;
        if ((d.a_module == module || d.b_module == module) && !nodus_headless_remove_edge(g, e)) return fail("a cable at the table would not come out");
    }
    for (auto* ports : {&g->input_ports, &g->output_ports})
        std::erase_if(*ports, [&](const auto& p) { return p.second.module_idx == module; });
    g->module_identity.erase(module);
    std::erase_if(g->identity_module, [&](const auto& i) { return i.second == module; });
    g->row_address_set.erase(module);
    std::erase(g->hook_refree, module);
    if (!gp_canvas_remove_last_module(g->ctx)) return fail("the canvas would not let its last table go");
    sync_ui_edges(g);
    return 1;
}

extern "C" int32_t nodus_headless_set_module_identity(NodusHeadlessGraph* g, int32_t module, const char* identity) {
    if (!g || !g->ctx || !identity || !*identity || module < 0 || module >= gp_canvas_get_module_count(g->ctx)) return 0;
    const std::string id = identity;
    if (id.find_first_of("|>:@") != std::string::npos) return 0;
    const std::uint64_t h = nodus::name_hash(id);
    if (const auto taken = g->identity_module.find(h); taken != g->identity_module.end() && taken->second != module)
        return 0;   // another table's identity, or a hash collision with it: refused either way
    if (const auto old = g->module_identity.find(module); old != g->module_identity.end())
        g->identity_module.erase(nodus::name_hash(old->second));
    g->module_identity[module] = id;
    g->identity_module[h] = module;
    return refresh_row_addresses(g, module);   // an addressed table's rows answer by its place
}

extern "C" int32_t nodus_headless_claim_module_identity(NodusHeadlessGraph* g, int32_t module, const char* identity,
                                                        char* out, int32_t capacity) {
    if (!g || !g->ctx || !identity || !*identity || module < 0 || module >= gp_canvas_get_module_count(g->ctx)) return 0;
    const std::string wanted = identity;
    if (wanted.find_first_of("|>:@") != std::string::npos) return 0;
    NodusHeadlessGraph* top = g;
    while (top->parent) top = top->parent;
    std::vector<NodusHeadlessGraph*> all;
    canvases_of(top, all);
    if (std::find(all.begin(), all.end(), g) == all.end()) all.push_back(g);   // a canvas not yet held by its row
    const auto taken = [&](const std::string& id) {
        const std::uint64_t h = nodus::name_hash(id);
        for (auto* canvas : all) {
            const auto found = canvas->identity_module.find(h);
            if (found == canvas->identity_module.end() || (canvas == g && found->second == module)) continue;
            if (const auto name = canvas->module_identity.find(found->second);
                name != canvas->module_identity.end() && name->second == id)
                return true;
        }
        return false;
    };
    std::string given = wanted;
    for (int n = 2; taken(given); ++n) given = wanted + "#" + std::to_string(n);
    if (!nodus_headless_set_module_identity(g, module, given.c_str())) return 0;
    if (out && capacity > 0) std::snprintf(out, static_cast<size_t>(capacity), "%s", given.c_str());
    return static_cast<int32_t>(given.size());
}

extern "C" int32_t nodus_headless_module_identity(NodusHeadlessGraph* g, int32_t module, char* out, int32_t capacity) {
    if (!g) return -1;
    const auto found = g->module_identity.find(module);
    if (found == g->module_identity.end()) return -1;
    if (out && capacity > 0) std::snprintf(out, static_cast<size_t>(capacity), "%s", found->second.c_str());
    return static_cast<int32_t>(found->second.size());
}

// The one table of the tree with this identity, or -1 (none, or two: the tree then has no single place by it).
static int32_t identified(NodusHeadlessGraph* tree, const std::string& id, NodusHeadlessGraph** out_canvas) {
    std::vector<NodusHeadlessGraph*> all;
    canvases_of(tree, all);
    NodusHeadlessGraph* at = nullptr;
    int32_t module = -1;
    const std::uint64_t h = nodus::name_hash(id);
    for (auto* canvas : all) {
        const auto found = canvas->identity_module.find(h);
        if (found == canvas->identity_module.end()) continue;
        if (const auto name = canvas->module_identity.find(found->second);
            name == canvas->module_identity.end() || name->second != id)
            continue;
        if (at) return -1;
        at = canvas;
        module = found->second;
    }
    if (out_canvas) *out_canvas = at;
    return module;
}

extern "C" int32_t nodus_headless_find_place(NodusHeadlessGraph* tree, const char* place, NodusHeadlessGraph** out_canvas) {
    if (out_canvas) *out_canvas = nullptr;
    if (!tree || !tree->ctx || !place || !*place) return -1;
    std::string path = place;
    auto bar = path.find('|');
    if (place[0] == '@') {   // the one table of the tree with that identity; with bars after it, the path goes on below
        const int32_t whole = identified(tree, place + 1, out_canvas);
        if (whole >= 0 || bar == std::string::npos) return whole;
    }
    std::string segment = path.substr(0, bar);
    NodusHeadlessGraph* g = tree;
    int32_t module = segment[0] == '@' ? identified(tree, segment.substr(1), &g) : module_labelled(g, segment);
    if (segment[0] == '@' && module < 0) return -1;
    if (module == -1) {   // not on the tree's own canvas: the one table of that name anywhere below
        std::vector<NodusHeadlessGraph*> all;
        canvases_of(tree, all);
        g = nullptr;
        for (auto* canvas : all) {
            const int32_t at = module_labelled(canvas, segment);
            if (at == -2 || (at >= 0 && g)) return -1;
            if (at >= 0) { g = canvas; module = at; }
        }
        if (!g) return -1;
    }
    if (module < 0) return -1;
    while (bar != std::string::npos) {
        g = held_canvas(g, module);
        if (!g) return -1;
        path = path.substr(bar + 1);
        bar = path.find('|');
        module = module_named(g, path.substr(0, bar));
        if (module < 0) return -1;
    }
    if (out_canvas) *out_canvas = g;
    return module;
}

extern "C" int32_t nodus_headless_place_of(NodusHeadlessGraph* g, int32_t module, char* out, int32_t capacity) {
    if (!g || !g->ctx || module < 0) return -1;
    bool scoped = false;
    for (auto* child = g; child->parent; child = child->parent) {
        const auto identity = child->parent->module_identity.find(child->parent_module);
        if (identity != child->parent->module_identity.end() && identity->second.starts_with(supercanvas_member)) {
            scoped = true;
            break;
        }
    }
    if (!scoped) {
        const auto found = g->module_identity.find(module);
        if (found != g->module_identity.end()) {
            const std::string place = "@" + found->second;
            if (out && capacity > 0) std::snprintf(out, static_cast<size_t>(capacity), "%s", place.c_str());
            return static_cast<int32_t>(place.size());
        }
    }
    const auto label = [scoped](NodusHeadlessGraph* canvas, int32_t m, std::string& text) {
        if (scoped) {
            const auto name = canvas->module_identity.find(m);
            if (name != canvas->module_identity.end()) { text = "@" + name->second; return true; }
        }
        GP_CanvasModuleDesc desc{};
        if (!gp_canvas_get_module_desc(canvas->ctx, m, &desc)) return false;
        text = desc.label;
        return true;
    };
    std::string place;
    if (!label(g, module, place)) return -1;
    for (NodusHeadlessGraph* canvas = g;;) {
        int32_t holder = -1;
        NodusHeadlessGraph* parent = nodus_headless_canvas_parent(canvas, &holder, nullptr);
        if (!parent) break;
        std::string above;
        if (!label(parent, holder, above)) return -1;
        place = above + "|" + place;
        canvas = parent;
    }
    if (out && capacity > 0) std::snprintf(out, static_cast<size_t>(capacity), "%s", place.c_str());
    return static_cast<int32_t>(place.size());
}

// One end "<place>.<row>:<port>": its canvas, table and contact.
static bool cable_end(NodusHeadlessGraph* tree, const std::string& end, bool producer, NodusHeadlessGraph*& canvas,
                      int32_t& module, int32_t& contact, std::string& why) {
    std::string text = end;
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.erase(text.begin());
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.pop_back();
    const auto colon = text.rfind(':');
    const auto dot = colon == std::string::npos ? std::string::npos : text.rfind('.', colon);
    if (dot == std::string::npos) { why = "'" + text + "' is not '<place>.<row>:<port>'"; return false; }
    const std::string place = text.substr(0, dot);
    NodusHeadlessGraph* at = nullptr;
    const int32_t table = nodus_headless_find_place(tree, place.c_str(), &at);
    if (table < 0) { why = "no single table at " + place; return false; }
    const auto last = place.rfind('|');
    const std::string local = "#" + std::to_string(table) + text.substr(dot);
    (void)last;
    char error[256]{};
    int module_out = -1, contact_out = -1;
    if (!gp_canvas_resolve_port_ref(at->ctx, local.c_str(), producer ? 1 : 0, &module_out, &contact_out, error,
                                    sizeof(error))) {
        why = place + ": " + error;
        return false;
    }
    canvas = at;
    module = module_out;
    contact = contact_out;
    return true;
}

extern "C" int32_t nodus_headless_cross_records_at(NodusHeadlessGraph* g, const char* link_id, const char* place, int32_t outward,
                                                   int32_t bytes, int32_t slots, char* why, int32_t why_capacity) {
    NodusHeadlessGraph* canvas = nullptr;
    int32_t module = -1, contact = -1;
    std::string refused;
    if (!g || !place) refused = "no place";
    else if (cable_end(g, place, outward != 0, canvas, module, contact, refused) && canvas != g) refused = std::string(place) + " is not in the top canvas";
    else if (refused.empty() && !nodus_headless_cross_records(g, link_id, module, contact, outward, bytes, slots)) refused = "link " + std::string(link_id ? link_id : "") + " takes no cable at " + place;
    if (why && why_capacity > 0) std::snprintf(why, size_t(why_capacity), "%s", refused.c_str());
    return refused.empty() ? 1 : 0;
}

extern "C" int32_t nodus_headless_lay_cable(NodusHeadlessGraph* tree, const char* pair, const char* contract_text,
                                           int32_t* out_kind, char* error, int32_t error_capacity) {
    const auto fail = [&](const std::string& why) {
        if (error && error_capacity > 0) std::snprintf(error, static_cast<size_t>(error_capacity), "%s", why.c_str());
        return int32_t{-1};
    };
    if (out_kind) *out_kind = -1;
    if (!tree || !pair || !contract_text) return fail("a cable needs its tree, its pair and its contract");
    const std::string text = pair;
    const auto gt = text.find('>');
    if (gt == std::string::npos || text.find('>', gt + 1) != std::string::npos)
        return fail("a cable is '<place>.<row>:<port> > <place>.<row>:<port>'");
    NodusCableContract contract{};
    contract.fifo.type_id = -1;
    contract.fifo.layout = 2;
    contract.fifo.backend_type = GP_MEM_BACKEND_CPU;
    contract.plugged = 1;
    char why[256]{};
    if (!nodus_cable_contract_parse(contract_text, &contract, why, sizeof(why)))
        return fail(std::string("the cable's contract: ") + why);
    NodusHeadlessGraph *a = nullptr, *b = nullptr;
    int32_t from_module = -1, from_contact = -1, to_module = -1, to_contact = -1;
    std::string reason;
    if (!cable_end(tree, text.substr(0, gt), true, a, from_module, from_contact, reason) ||
        !cable_end(tree, text.substr(gt + 1), false, b, to_module, to_contact, reason))
        return fail(reason);
    // A stack cable: the stack itself, from one table's stack out to the next's stack in. It invokes no FIFO and lays
    // nothing: the stack already runs that way. (A stack in a topology other than the tables' own order is for the flow
    // resolver, from the tables' flow and Input and Output rows; until it exists, no stack cable lays a FIFO.)
    const bool stack_out = from_contact < 0, stack_in = to_contact < 0;
    if (std::string(contract.medium) == "stack" || stack_out || stack_in) {
        if (std::string(contract.medium) != "stack" || !stack_out || !stack_in)
            return fail("a stack cable runs from a stack's 'out' to a stack's 'in', and its contract is 'medium stack'");
        if (out_kind) *out_kind = 2;
        return 0;
    }
    if (!(contract.given & NODUS_CABLE_SLOTS)) return fail("the cable's contract names no slots");
    if (!(contract.given & NODUS_CABLE_BYTES)) {
        // No bytes in the contract: the byte FIFO is sized by its ends' rows' declared port bytes, the producer's
        // else the consumer's; two that differ lay no cable.
        const int sent = gp_canvas_row_port_token_bytes(a->ctx, from_module, from_contact);
        const int taken = gp_canvas_row_port_token_bytes(b->ctx, to_module, to_contact);
        if (sent > 0 && taken > 0 && sent != taken)
            return fail("its ends declare " + std::to_string(sent) + " and " + std::to_string(taken) + " bytes");
        contract.fifo.token_bytes = sent > 0 ? sent : taken;
        if (contract.fifo.token_bytes <= 0) return fail("the cable's contract names no bytes, and its ends declare none");
    }
    if (a == b) {
        const GP_CanvasEdgeDesc ends{from_module, from_contact, to_module, to_contact};
        const int32_t edge = nodus_headless_add_edge(a, &ends, 0);
        if (edge < 0) return fail("cannot add the cable's edge");
        if (!nodus_headless_configure_edge_fifo(a, edge, &contract.fifo) || !nodus_headless_set_edge_contract(a, edge, &contract))
            return fail("cannot put the contract on the cable's edge");
        if (out_kind) *out_kind = 0;
        return edge;
    }
    if (contract.delay) return fail("a cable between canvases has no delay");
    const int32_t wire = nodus_headless_connect_across(a, from_module, from_contact, b, to_module, to_contact, pair,
                                                       &contract.fifo, why, sizeof(why));
    if (wire < 0) return fail(std::string("cannot lay the cable: ") + why);
    if (!nodus_headless_set_wire_contract(a, wire, &contract)) return fail("cannot put the contract on the cable");
    if (out_kind) *out_kind = 1;
    return wire;
}
