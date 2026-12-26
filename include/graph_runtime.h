#pragma once
// GraphRuntime owns nodus tool-graph state that is not, in itself, a
// rendering concern: which tool/plugin is bound to each module row, the
// module tool-kind stack, per-module IO/exec-policy counts, graph node
// contracts, and the ThreadManager instance that schedules all of it.
//
// This is Phase B.1 of separating "canvas" (the pixel rasterizer) from
// nodus's own graph-runtime complexity: GP_CanvasContextImpl still exists
// and still owns rendering state (module positions, rope/cable visuals, LED
// grids, click hit-testing, menus), but the fields relocated here move
// ownership to GraphRuntime, and ThreadManager talks to its owning
// GraphRuntime directly instead of reaching into a process-global canvas
// singleton. GP_CanvasContextImpl keeps reference-member aliases to this
// same storage so existing canvas-side code (rendering, which genuinely
// needs to read tool-binding data to lay out pixels -- see
// sync_module_table_io_layout) continues to compile and behave unchanged.
//
// Deliberately NOT relocated in this phase (see the plan's roadmap for why):
// edges/EdgeInfo (fuses topology with rope-rendering state -- splitting
// that is Phase B.3), module_frame_links (bundles event-routing pointers
// with port UUIDs in one struct -- splitting it is deferred alongside
// EdgeInfo for the same reason), and module_input_state/module_stack_tail/
// module_stack_snapshot* (live GUI input/display-feedback plumbing for the
// MouseListener/KeyboardListener/StackDisplay tool kinds -- meaningful only
// with a live canvas, not a graph-execution concern in the headless sense).

#include "clock_source.h"
#include "row_guard.h"
#include "row_batch.h"
#include "row_process.h"
#include <functional>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "stack_address.h"
#include "stack_loopback.h"
#include "port_empty.h"
#include "table_object.h"
#include "thread_manager.h"
#include "tool_api.h"

// Every GraphRuntime is a whole scheduler (its own ThreadManager and threads). Counted process-wide.
uint64_t nodus_graph_runtimes_live();
uint64_t nodus_graph_runtimes_made();

class GraphRuntime {
public:
    GraphRuntime();
    ~GraphRuntime();

    GraphRuntime(const GraphRuntime&) = delete;
    GraphRuntime& operator=(const GraphRuntime&) = delete;

    // The scheduler this GraphRuntime owns 1:1. Constructed and bound
    // (via ThreadManager::set_graph_runtime) in the GraphRuntime constructor.
    std::unique_ptr<ThreadManager> thread_mgr;

    // Tool-binding state: which tool/plugin is bound to each module row.
    std::vector<std::vector<ModuleIORow>> module_io_rows;
    // Parallel to module_io_rows: instantiated plugin tool objects for
    // plugin-origin rows; null entries indicate no instance.
    std::vector<std::vector<std::unique_ptr<ITool, std::function<void(ITool*)>>>> module_plugin_instances;
    // Ordered tool-kind stack per module.
    std::vector<std::vector<ModuleToolKind>> module_tool_stack;

    // Stable per-(module,contact) binding id map, backing the FIFO
    // reader/writer key resolution used on essentially every edge
    // publish/consume during a tick.
    // The first of it by any table's worker writes, so every use takes the lock: shared to look, whole to add.
    std::unordered_map<uint64_t, uint64_t> module_binding_id_map;
    std::shared_mutex module_binding_mu;

    // Event payloads stashed mid-delivery to a module frame port. Keyed by
    // (module_idx<<32)|led_idx.
    std::unordered_map<uint64_t, void*> managed_event_payloads;

    // Per module, the AbstractTensor handles its Borrower rows used up and its Returns row has not yet handed on to
    // the mint table (ITool::tensor_role, research case 6393486c). Kept only for modules that have a Returns row; a
    // module touches only its own entry, the map itself is guarded by the mutex.
    std::mutex module_returns_mu;
    std::unordered_map<int, std::vector<uint64_t>> module_pending_returns;

    // Per-module IO arity and execution policy -- feeds
    // ThreadManager::ModuleContract directly.
    std::vector<int> module_io_in_count;
    std::vector<int> module_io_out_count;
    std::vector<int> module_sim_enabled;
    std::vector<int> module_skip;
    std::vector<int> module_exec_skip_count;
    std::vector<int> module_exec_mode;
    std::vector<int> module_free_clock;   // when a Free table runs: 0 as its ports allow, 1 each frame, a period in us, or linked when negative
    std::vector<std::shared_ptr<const nodus::ClockSource>> module_clock_source;   // what a linked one follows now; null: its own canvas's frames
    // Explicit row-stack/FIFO transfer policy. FIFO type metadata never
    // selects this policy implicitly.
    std::vector<ModuleStackContract> module_stack_contract;
    // Stack loopback (owner design, 2026-11-19): a table set in stack loopback keeps its stack from tick to tick; a
    // refused tensor stays on the stack. 0 = the stack is reset every tick (the default), 1 = stack loopback.
    std::vector<uint8_t> module_stack_loopback;
    // Row addressing (stack_address.h): null = off (the default), else the table's row addresses and counts.
    std::vector<std::shared_ptr<nodus::StackAddressing>> module_addressing;
    // Stack loopback options (stack_loopback.h): null = the plain loopback (the default).
    std::vector<std::shared_ptr<nodus::StackLoopbackState>> module_loopback;
    std::vector<std::shared_ptr<nodus::RowGuard>> module_guard;   // null = none (row_guard.h)
    std::vector<std::pair<int32_t, int32_t>> module_stress;        // level and budget of the jobs it hands out (graph_policy.h Table), 0 and 0 without one
    std::vector<std::shared_ptr<nodus::RowBatch>> module_batch;   // null = as its rows are built (row_batch.h)
    std::vector<int32_t> module_drag;                             // microseconds more in every run, for measuring; not saved
    std::vector<std::shared_ptr<nodus::PortEmptyState>> module_port_empty;   // per port empty settings (port_empty.h)
    // A table's empty-input policy in a scheduled tick (owner, 2026-12-11): 0 = an Input row whose edge holds no
    // packet reads zero and the table runs (the default), 1 = the table waits: it does not run this tick until every
    // Input row's edge holds a packet. A free table always waits on its inputs.
    std::vector<uint8_t> module_empty_input;
    // A stateful table (owner design, 2026-12-10): the table's object, an instance of its representative class, whose
    // fields every row of the table shares (include/table_object.h). Null for a table with no class.
    std::vector<std::shared_ptr<nodus::TableObject>> module_object;

    // Graph node/contract representation.
    struct NodeContract {
        int node_id = -1;
        int module_idx = -1;
        std::vector<int> input_types;
        std::vector<int> output_types;
    };
    std::vector<NodeContract> nodes;
    int next_node_id = 1;
    std::vector<int> module_node_id;
};
