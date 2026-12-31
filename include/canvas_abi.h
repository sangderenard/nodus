#ifndef NODUS_CANVAS_ABI_H
#define NODUS_CANVAS_ABI_H
// Minimal canvas API for placing modules and drawing droopy rope edges between contacts
#pragma once

#include <stddef.h>
#include <stdint.h>

// Expose module/frame constants used across compilation units.
// Declarations only; definitions live in canvas_abi.cpp.
extern const int kModuleExtraLedCount;
extern const int kModuleExtraLedRows;
extern const int kModuleFrameContactBase;

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GP_CanvasContext GP_CanvasContext;
typedef struct GP_TableContext GP_TableContext; // forward from table_abi
typedef struct GP_TableHitBox GP_TableHitBox; // forward

// Pointer-mode event payload published into root table FIFOs for bound
// canvas actions. Consumers should cast pointer to this layout and free
// contents when handled.
typedef struct EventPayload { void* pending; int src_module; int frame_idx; } EventPayload;

// Module background rasterizer hook.
typedef void(*GP_CanvasModuleBgFn)(void* user, int module_idx, int width, int height, uint8_t* out_rgba, int32_t out_pitch);

// Lasso event callback: event_type is 1=start, 2=sample, 3=end (finalized).
// `points` is a contiguous XY float array (2*count) in canvas/world coords.
typedef void(*GP_CanvasLassoFn)(void* user, int event_type, const float* points, int count);

// Click-drag event callback: event_type is 1=start, 2=move, 3=end.
// `sx,sy` are the drag start in canvas/world coords, `ex,ey` are the current/end coords.
typedef void(*GP_CanvasClickDragFn)(void* user, int event_type, float sx, float sy, float ex, float ey);

// Overlay button callback: invoked when an overlay's mode button is clicked.
// Returns 1 if the event was handled (no further action), 0 to let canvas
// perform the default sim-only toggle. `button_id` identifies which button
// inside the overlay was clicked (0 = mode 'R' button).
typedef int(*GP_CanvasOverlayButtonFn)(void* user, unsigned long long overlay_key_a, unsigned long long overlay_key_b, int rope_idx, int button_id);

// Register an overlay button callback for this canvas. Passing NULL clears.
int gp_canvas_set_overlay_button_callback(GP_CanvasContext* ctx, GP_CanvasOverlayButtonFn cb, void* user);

// Register a click-drag event callback for this canvas. Passing NULL clears.
int gp_canvas_set_click_drag_callback(GP_CanvasContext* ctx, GP_CanvasClickDragFn cb, void* user);

// Register a lasso event callback for this canvas. Passing NULL clears.
int gp_canvas_set_lasso_callback(GP_CanvasContext* ctx, GP_CanvasLassoFn cb, void* user);

// Module descriptor
typedef struct {
    int32_t x, y; // top-left
    int32_t w, h;
    char label[64];
} GP_CanvasModuleDesc;

// Edge reference: module index and contact index (0..n-1)
typedef struct {
    int32_t a_module;
    int32_t a_contact_idx; // 0 = topmost
    int32_t b_module;
    int32_t b_contact_idx;
} GP_CanvasEdgeDesc;

GP_CanvasContext* gp_canvas_create(int width, int height);
void gp_canvas_destroy(GP_CanvasContext* ctx);

// add module, returns module index or -1
int gp_canvas_add_module(GP_CanvasContext* ctx, const GP_CanvasModuleDesc* desc);
// Read the concrete module records owned by the canvas.  These are inspection
// calls over the existing canvas storage, not a parallel graph model.
int gp_canvas_get_module_count(GP_CanvasContext* ctx);
int gp_canvas_get_module_desc(GP_CanvasContext* ctx, int module_idx,
                              GP_CanvasModuleDesc* out_desc);
int gp_canvas_set_module_desc(GP_CanvasContext* ctx, int module_idx,
                              const GP_CanvasModuleDesc* desc);
// move module
int gp_canvas_move_module(GP_CanvasContext* ctx, int module_idx, int x, int y);

// add edge, returns edge index or -1
int gp_canvas_add_edge(GP_CanvasContext* ctx, const GP_CanvasEdgeDesc* desc);
// Remove a connected cable and its table FIFO at a graph-edit boundary.
int gp_canvas_remove_edge(GP_CanvasContext* ctx, int edge_idx);
// Inspect restored topology without inventing a second graph representation.
int gp_canvas_get_edge_count(GP_CanvasContext* ctx);
int gp_canvas_find_edge(GP_CanvasContext* ctx, const GP_CanvasEdgeDesc* desc);
int gp_canvas_get_edge(GP_CanvasContext* ctx, int edge_idx,
                       GP_CanvasEdgeDesc* out_desc, int* out_type_id);
// Read scheduler-produced stack inspection state after a completed tick.
// A null output with capacity zero queries the required count. Snapshot rows
// are populated by the native StackDisplay tool; the tail is the final stack.
int gp_canvas_get_module_stack_snapshot(
    GP_CanvasContext* ctx, int module_idx, int row_idx,
    float* out_values, int capacity, int* out_count);
int gp_canvas_get_module_stack_snapshot_meta(
    GP_CanvasContext* ctx, int module_idx, int row_idx,
    int* out_type_ids, int* out_element_bytes, int capacity, int* out_count);
int gp_canvas_get_module_stack_tail(
    GP_CanvasContext* ctx, int module_idx,
    float* out_values, int capacity, int* out_count);
// Apply scheduler inspection values to a read-only mirror of this canvas.
int gp_canvas_set_module_stack_tail(
    GP_CanvasContext* ctx, int module_idx, const float* values, int count);
// Copy a completed rank-2 F64 stack tensor for the module preview. Empty
// dimensions clear the image. The canvas owns the copy across UI ticks.
int gp_canvas_set_module_tensor_preview(
    GP_CanvasContext* ctx, int module_idx, const double* values, int width, int height);

// rasterize into RGBA buffer sized width*height*4; returns 1 on success
int gp_canvas_raster_rgba(GP_CanvasContext* ctx, uint8_t* out_rgba, int32_t out_len_bytes);

// Set cable rendering style for this canvas (jacket radius and inner border)
int gp_canvas_set_cable_style(GP_CanvasContext* ctx, int jacket_px, int jacket_border);

// Set global hue array for colored core rendering. `hues` is an array of float in [0..1].
// The function copies the hue data internally. Passing nullptr clears hues.
int gp_canvas_set_edge_hues(GP_CanvasContext* ctx, const float* hues, int hue_count, float hue_intensity);

// Update subgroup toolbar LED colors. `rgba` is a float array in stride-of-4 RGBA values.
int gp_canvas_set_subgroup_toolbar_rgba(GP_CanvasContext* ctx, const float* rgba, int value_count);
// Set a single subgroup toolbar RGBA color at index `idx` (rgba = 4 floats)
int gp_canvas_set_subgroup_toolbar_rgba_at(GP_CanvasContext* ctx, int idx, const float* rgba);

// Debug flags for simple render/sim control (all disabled by default).
typedef enum GP_CanvasDebugFlags {
    GP_CANVAS_DEBUG_SIMPLE_RENDER = 1u << 0,
    GP_CANVAS_DEBUG_SEGMENTS_1 = 1u << 1,
    GP_CANVAS_DEBUG_NO_LIGHTING = 1u << 2,
    GP_CANVAS_DEBUG_NO_GRAVITY = 1u << 3,
    GP_CANVAS_DEBUG_NO_SPRINGS = 1u << 4,
    GP_CANVAS_DEBUG_RING_STATIC = 1u << 5,
    GP_CANVAS_DEBUG_NORENDER_MODE = (GP_CANVAS_DEBUG_SIMPLE_RENDER |
                                     GP_CANVAS_DEBUG_SEGMENTS_1 |
                                     GP_CANVAS_DEBUG_NO_LIGHTING |
                                     GP_CANVAS_DEBUG_NO_GRAVITY |
                                     GP_CANVAS_DEBUG_NO_SPRINGS |
                                     GP_CANVAS_DEBUG_RING_STATIC)
} GP_CanvasDebugFlags;

int gp_canvas_set_debug_flags(GP_CanvasContext* ctx, uint32_t flags);
int gp_canvas_get_debug_flags(GP_CanvasContext* ctx, uint32_t* out_flags);

// Click-listen mode: when enabled, root-table click actions will be captured
// instead of acted upon. Use `gp_canvas_bind_pending_action_to_module` to
// bind the retained action pointer into a module's frame receive slot.
int gp_canvas_set_click_listen_mode(GP_CanvasContext* ctx, int enable);
int gp_canvas_get_click_listen_mode(GP_CanvasContext* ctx, int* out_enabled);
// Bind retained action (if any) to the most-left unused receive frame ptr of module.
int gp_canvas_bind_pending_action_to_module(GP_CanvasContext* ctx, int module_idx);
// Query a module frame ptr previously set via gp_canvas_set_module_frame_ptr.
void* gp_canvas_get_module_frame_ptr(GP_CanvasContext* ctx, int module_idx, int is_send, int led_idx);
// Return the bound module-frame pointer for a given module contact id.
// `contact_idx` should be in the frame contact range (kModuleFrameContactBase..).
void* gp_canvas_get_module_frame_ptr_for_contact(GP_CanvasContext* ctx, int module_idx, int contact_idx);
// Free a pending action pointer that was previously created by click-listen
// and bound into a module frame. Returns 1 on success.
int gp_canvas_free_pending_action(GP_CanvasContext* ctx, void* pending_ptr);
// Invoke a bound pending action pointer (as stored in module-frame ptrs).
// The pointer should be a `GP_CanvasContextImpl::PendingAction*` previously
// created by click-listen capture and bound into a module frame slot. This
// function will execute the action semantics on the canvas (same as a root
// table action). Returns 1 on success.
int gp_canvas_invoke_pending_action(GP_CanvasContext* ctx, void* pending_ptr);

// Note: the queued pending-action pop API was removed. Canvas bindings now
// publish pointer-mode EventPayloads into root table FIFOs using
// `gp_edge_publish_ptr`; the manager consumes them via normal FIFO APIs.

// Action subscriber callback. Return 1 if the subscriber handled the action
// (suppressing default canvas dispatch), 0 to allow further processing.
typedef int(*GP_CanvasActionSubscriberFn)(void* user, GP_CanvasContext* ctx, int32_t action_id, const GP_TableHitBox* hit);

// Subscribe/unsubscribe to canvas actions. `action_id` is the numeric
// action identifier (e.g., GP_TABLE_ACTION_* or application-defined ids).
// Returns 1 on success, 0 on failure.
int gp_canvas_subscribe_action(GP_CanvasContext* ctx, int32_t action_id, GP_CanvasActionSubscriberFn cb, void* user);
int gp_canvas_unsubscribe_action(GP_CanvasContext* ctx, int32_t action_id, GP_CanvasActionSubscriberFn cb, void* user);

// Return pointer to singleton canvas (may be null)
GP_CanvasContext* gp_canvas_get_singleton();

// Return the synthetic root-reflection module index, or -1 if none
int gp_canvas_get_root_module_idx();

// Forward a mouse click (canvas-local coords). Returns 1 if handled.
int gp_canvas_on_click(GP_CanvasContext* ctx, int x, int y);

// Mouse drag handlers to support click-and-dragging modules.
// Mouse event APIs now use floating-point coordinates and deltas (SDL3 provides
// higher-precision mouse values). Each event supplies local canvas coords and
// motion deltas (dx, dy).
int gp_canvas_on_mouse_down(GP_CanvasContext* ctx, float x, float y, float dx, float dy, int button);
int gp_canvas_on_mouse_move(GP_CanvasContext* ctx, float x, float y, float dx, float dy);
int gp_canvas_on_mouse_up(GP_CanvasContext* ctx, float x, float y, float dx, float dy, int button);
// Scroll events: `scroll` positive for up, negative for down.
int gp_canvas_on_mouse_scroll(GP_CanvasContext* ctx, float x, float y, float dx, float dy, float scroll);
// Deliver a keyboard event to the canvas host. Returns 1 if handled.
int gp_canvas_on_key(GP_CanvasContext* ctx, int key, int scancode, int action, int mods);
// Set/get the canvas viewport offset (world origin mapped to local (0,0)).
// Offsets are expressed in canvas-space pixels and can be updated by user
// panning or by a containing table.
int gp_canvas_set_offset(GP_CanvasContext* ctx, int offx, int offy);
int gp_canvas_get_offset(GP_CanvasContext* ctx, int* out_offx, int* out_offy);
// Query whether content overflows the viewport (useful for drawing scrollbars).
int gp_canvas_get_scroll_flags(GP_CanvasContext* ctx, int* out_has_h, int* out_has_v);

// Set the canvas logical pixel size (background/work area). This updates
// internal viewport sizes used by rasterization and scroll calculations.
int gp_canvas_set_size(GP_CanvasContext* ctx, int width, int height);
// The canvas's raster size (what gp_canvas_raster_rgba draws: width * height * 4 bytes). 1, or 0 without a canvas.
int gp_canvas_get_size(GP_CanvasContext* ctx, int* out_width, int* out_height);

// Create/destroy a canvas-owned table attached to module. The created table
// will be owned by the canvas and destroyed when detached or when canvas
// is destroyed. Returns 1 on success.
int gp_canvas_create_table(GP_CanvasContext* ctx, int module_idx);
int gp_canvas_destroy_table(GP_CanvasContext* ctx, int module_idx);

// Step the canvas' internal simulation by dt seconds. Returns 1 on success.
int gp_canvas_step(GP_CanvasContext* ctx, float dt);

// Return the RopeSim pointer used by the canvas' root/container table (or NULL if none).
// Useful to attach table contexts to the shared simulator so tables defer
// simulation to the root table. The returned pointer is an opaque `RopeSim*`.
void* gp_canvas_get_rope_sim(GP_CanvasContext* ctx);

// Create a custom overlay rectangle with two LED contact positions. Returns
// two 64-bit keys in `out_key_a` and `out_key_b` that can be used with
// canvas/edge APIs. Keys follow internal sentinel encoding and are valid for
// the lifetime of the canvas. Returns 1 on success.
int gp_canvas_create_overlay_with_leds(GP_CanvasContext* ctx, float x1, float y1, float x2, float y2, unsigned long long* out_key_a, unsigned long long* out_key_b);
int gp_canvas_set_overlay_meta(GP_CanvasContext* ctx, unsigned long long key_a, unsigned long long key_b, GP_TableContext* table, void* meta_mg);
// Register an overlay using persisted overlay keys during table deserialization.
// Creates the overlay entry only if the keys are not already known. Returns 1 on success.
// Register an overlay using persisted overlay keys during table deserialization.
// `port_uuid_a` and `port_uuid_b` are optional persisted per-port UUIDs; pass 0 to let canvas
// assign deterministic UUIDs. Creates the overlay entry only if the keys are not already known.
// Returns 1 on success.
int gp_canvas_register_table_overlay(GP_CanvasContext* ctx, unsigned long long key_a, unsigned long long key_b, uint64_t port_uuid_a, uint64_t port_uuid_b);

// Retrieve the persisted/runtime port UUIDs for an overlay identified by keys.
// Returns 1 and fills out_port_a/out_port_b on success, 0 on failure.
int gp_canvas_get_overlay_port_uuids(GP_CanvasContext* ctx, unsigned long long key_a, unsigned long long key_b, uint64_t* out_port_a, uint64_t* out_port_b);

// Attach an existing rope index to an overlay by supplying the two overlay
// keys and the rope index. This creates a canvas edge record that links the
// rope to the overlay so rendering and interaction bind to the rope.
int gp_canvas_attach_rope_to_overlay(GP_CanvasContext* ctx, unsigned long long key_a, unsigned long long key_b, int rope_idx);
// Variant that attaches an overlay's rope to a specified module/contact indices
// instead of the canvas root module. Returns edge index on success or -1.
int gp_canvas_attach_rope_to_overlay_with_module(GP_CanvasContext* ctx, unsigned long long key_a, unsigned long long key_b, int rope_idx, int module_idx, int a_contact_idx, int b_contact_idx);
// Resolve an overlay key into canvas pixel coordinates. Returns 1 on success.
int gp_canvas_resolve_overlay_key(GP_CanvasContext* ctx, unsigned long long key, int* out_x, int* out_y);
// Resolve a canonical root key (packed as (module<<32)|(col<<16)|led) to
// overlay pixel coords if it maps to an overlay. Returns 1 on success.
int gp_canvas_resolve_canonical_key(GP_CanvasContext* ctx, unsigned long long key, int* out_x, int* out_y);

// Attach a `GP_TableContext` to a canvas module so the canvas will render
// the table inside the module rectangle and forward clicks. `take_ownership`
// indicates whether the canvas should destroy the table when the module is
// removed/destroyed (1 = canvas destroys it). Returns 1 on success.
int gp_canvas_attach_table(GP_CanvasContext* ctx, int module_idx, GP_TableContext* table, int take_ownership);

// Detach any table from the given module. If the canvas owned the table,
// it will destroy it. Returns 1 on success.
int gp_canvas_detach_table(GP_CanvasContext* ctx, int module_idx);

// Attach a pointer to a module-frame LED cell (send row if is_send!=0, receive row otherwise).
int gp_canvas_set_module_frame_ptr(GP_CanvasContext* ctx, int module_idx, int is_send, int led_idx, void* ptr);

// Module and module-port UUID management
// Generate a new stable module UUID (monotonic 64-bit id).
uint64_t gp_canvas_generate_module_uuid(GP_CanvasContext* ctx);
// Central ID generator (pluggable): returns a non-zero stable id.
uint64_t gp_canvas_generate_id(GP_CanvasContext* ctx, uint64_t hint);
// Set/get a module's stable UUID. Returns 1 on success for setter.
int gp_canvas_set_module_uuid(GP_CanvasContext* ctx, int module_idx, uint64_t module_uuid);
uint64_t gp_canvas_get_module_uuid(GP_CanvasContext* ctx, int module_idx);
// Resolve a stable UUID back to the current (load-local) module index.
int gp_canvas_find_module_by_uuid(GP_CanvasContext* ctx, uint64_t module_uuid);
// Set/get a module frame port's stable UUID. `is_send` selects send(1)/receive(0),
// `col` selects left(0)/right(1) column pair, `led_idx` selects the LED index.
int gp_canvas_set_module_frame_port_uuid(GP_CanvasContext* ctx, int module_idx, int is_send, int col, int led_idx, uint64_t port_uuid);
uint64_t gp_canvas_get_module_frame_port_uuid(GP_CanvasContext* ctx, int module_idx, int is_send, int col, int led_idx);

// Register module UUID and frame-port UUIDs using a table pointer. These
// convenience APIs let table deserialization register persistent UUIDs
// without needing the module index. The canvas will map the table to its
// module_idx internally. Returns 1 on success, 0 on failure.
int gp_canvas_register_table_module_uuid(GP_CanvasContext* ctx, GP_TableContext* table, uint64_t module_uuid);
int gp_canvas_register_table_frame_port_uuid(GP_CanvasContext* ctx, GP_TableContext* table, int row, int col_idx, uint64_t port_uuid);

// Rope metadata exposure: query rope ownership and participation for dense ring/spring networks.
int gp_canvas_get_rope_meta_owner(GP_CanvasContext* ctx, GP_TableContext* table, int rope_idx);
int gp_canvas_get_rope_rings(GP_CanvasContext* ctx, GP_TableContext* table, int rope_idx, int* out_ids, int max_count);
int gp_canvas_get_rope_meta_groups(GP_CanvasContext* ctx, GP_TableContext* table, int rope_idx, int* out_groups, int max_count);
int gp_canvas_is_meta_rope(GP_CanvasContext* ctx, GP_TableContext* table, int rope_idx);
int gp_canvas_get_meta_vertices(GP_CanvasContext* ctx, GP_TableContext* table, int rope_idx, int* out_vertices, int max_count);

// Create a retained pending-action object from a numeric action id. Returned
// pointer has ownership transferred to caller and may be bound into a
// module frame with `gp_canvas_bind_action_ptr_to_module_port` or freed via
// `gp_canvas_free_pending_action`.
void* gp_canvas_create_action_from_enum(GP_CanvasContext* ctx, int32_t action_id);

// Bind a previously-created pending-action pointer into a specific module
// frame port. `is_send` selects send(1)/receive(0); `col` selects the
// left(0)/right(1) pair within the frame; `led_idx` is 0..kModuleExtraLedCount-1.
// The function will set the internal frame ptr and update the module's
// attached table LED glow so the port appears illuminated. Returns 1 on
// success.
int gp_canvas_bind_action_ptr_to_module_port(GP_CanvasContext* ctx, int module_idx, int is_send, int col, int led_idx, void* pending_ptr);

// Convenience: create-and-bind in one call from an action enum id.
int gp_canvas_bind_action_enum_to_module_port(GP_CanvasContext* ctx, int module_idx, int is_send, int col, int led_idx, int32_t action_id);

// Convenience: unbind a previously-bound action from a module frame port.
// This will clear the frame ptr, clear visual LED glow, remove the
// action->port binding, and free the pending action pointer. Returns 1
// on success, 0 on failure.
int gp_canvas_unbind_action_from_module_port(GP_CanvasContext* ctx, int module_idx, int is_send, int col, int led_idx);
// Pop a managed event payload previously stashed by the manager for a
// delivered action. Returns the payload pointer or NULL if none. Caller
// is responsible for freeing the returned payload as appropriate for its
// type.
void* gp_canvas_pop_managed_event_payload(GP_CanvasContext* ctx, int module_idx, int led_idx);
// Stash a managed event payload pointer for later popping by the tool.
int gp_canvas_stash_managed_event_payload(GP_CanvasContext* ctx, int module_idx, int led_idx, void* payload);
// Per-module background rasterizer hook. Returns 1 on success.
int gp_canvas_set_module_bg_callback(GP_CanvasContext* ctx, int module_idx, GP_CanvasModuleBgFn cb, void* user);
int gp_canvas_clear_module_bg_callback(GP_CanvasContext* ctx, int module_idx);
// Background mode: 0=none (solid fill), 1=raytrace (input LED lights).
int gp_canvas_set_module_bg_mode(GP_CanvasContext* ctx, int module_idx, int mode);
int gp_canvas_get_module_bg_mode(GP_CanvasContext* ctx, int module_idx, int* out_mode);
// Configure raytrace parameters for background mode.
int gp_canvas_set_module_raytrace_params(GP_CanvasContext* ctx, int module_idx, int ray_count, int max_reflections, float blur_sigma);
// Configure raytrace tuning: bounce decay, distance decay, and exposure scale.
int gp_canvas_set_module_raytrace_tuning(GP_CanvasContext* ctx, int module_idx, float bounce_decay, float distance_decay, float exposure);
// Set per-module table alpha (0..1). When raytrace mode is active, alpha is
// clamped to `raytrace_alpha`.
int gp_canvas_set_module_table_alpha(GP_CanvasContext* ctx, int module_idx, float alpha, float raytrace_alpha);

// Standard mouse event action ids usable by bindings/subscribers.
#define CANVAS_ACT_MOUSE_DOWN (3001)
#define CANVAS_ACT_MOUSE_UP (3002)
#define CANVAS_ACT_MOUSE_MOVE (3003)
// Mouse wheel actions
#define CANVAS_ACT_MOUSE_SCROLL_UP (3004)
#define CANVAS_ACT_MOUSE_SCROLL_DOWN (3005)

// Action IDs for module-side event bindings: text render and tensor allocation
// These are published as pointer-mode EventPayloads into the root table FIFO
// so module-frame bound ports can observe and react to them.
#define CANVAS_ACT_TEXT_RENDER (3101)
#define CANVAS_ACT_TENSOR_ALLOC (3102)

// Register a host window pointer with the canvas so the canvas can retain
// references to windows it will handle (opaque pointer). Returns 1 on success.
int gp_canvas_register_window(GP_CanvasContext* ctx, void* window_ptr);
int gp_canvas_unregister_window(GP_CanvasContext* ctx, void* window_ptr);

// Get the backing graph node id for a registered window pointer, or -1 if none.
int gp_canvas_get_window_node_id(GP_CanvasContext* ctx, void* window_ptr);

// Typed-edge API: add an edge with an explicit type id (0 == untyped/wildcard).
int gp_canvas_add_edge_with_type(GP_CanvasContext* ctx, const GP_CanvasEdgeDesc* desc, int type_id);
// Port pairs (research case 075069677cb74e3f9794914c9009cec5): "<table>.<row>:<port> > <table>.<row>:<port>", producer
// first; <table> is a module label or #<index>, <row> the row's index in its module, <port> a port the row declares
// (ToolRowPort name or index). resolve fills the edge descriptor (1, or 0 with a reason in error); apply is the move:
// it resolves and adds the edge, whose rope the canvas lays between the two ports' LEDs (edge index, or -1).
// A row's own port is the contact GP_CANVAS_ROW_PORT_CONTACT_BASE + row x GP_CANVAS_ROW_PORT_STRIDE + port, where row
// is the row's index in its module and port the row's declared port index.
#define GP_CANVAS_ROW_PORT_CONTACT_BASE 20000
#define GP_CANVAS_ROW_PORT_STRIDE 64
// The last row of a table may have more ports than that: they run on past its block, where no row follows to be numbered
// there (a whole graph as one row has many hundreds). A row before the last has at most GP_CANVAS_ROW_PORT_STRIDE.
// How many of its `declared` ports row `row` of `rows` has contacts for, up to the last contact there can be:
static inline int gp_canvas_row_port_span(int row, int rows, int declared) {
    const int most = row + 1 == rows ? 65536 - GP_CANVAS_ROW_PORT_CONTACT_BASE - row * GP_CANVAS_ROW_PORT_STRIDE : GP_CANVAS_ROW_PORT_STRIDE;
    return declared < most ? declared : most;
}
// A row port contact of a table of `rows` rows: its row and port. 0 when it is no row port's.
static inline int gp_canvas_row_port_of(int contact, int rows, int* row, int* port) {
    if (contact < GP_CANVAS_ROW_PORT_CONTACT_BASE || rows < 1) return 0;
    const int at = contact - GP_CANVAS_ROW_PORT_CONTACT_BASE;
    *row = at / GP_CANVAS_ROW_PORT_STRIDE < rows ? at / GP_CANVAS_ROW_PORT_STRIDE : rows - 1;
    *port = at - *row * GP_CANVAS_ROW_PORT_STRIDE;
    return 1;
}

// Canvas ports (docs/MESH_CANVAS_UP_PORTS_2026-11-21.md, stage 1): named contacts on the canvas's ROOT module, the
// canvas's own boundary in the top tools area. Port i is the ROOT contact GP_CANVAS_PORT_CONTACT_BASE + i (clear of the
// frame LEDs 10000-10079 and the row ports 20000+, and below 65536: a contact sits at bits 16+ of an edge key).
//   OUT: an edge inside the canvas ENDS at the port; whoever is above (an upper layer; the host until there is one)
//        reads it with gp_canvas_port_consume. A full port refuses its writer, as every lossless edge does.
//   IN:  whoever is above writes it with gp_canvas_port_publish; an edge inside the canvas STARTS at the port.
// `up` marks a port that the canvas carries to its upper layer (stage 2). Declaring the first port makes the ROOT
// module, also on a headless canvas. Ports are saved with the canvas (CANVAS_PORT records).
#define GP_CANVAS_PORT_CONTACT_BASE 12000
#define GP_CANVAS_PORT_MAX 256
#define GP_CANVAS_PORT_OUT 0
#define GP_CANVAS_PORT_IN 1
// HOOK: the canvas is the port's reader and writer (include/canvas_hook.h). Edges inside the canvas END at it carrying
// operator requests, and the edge that STARTS at it carries their results. The host serves it after each tick, at the
// quiescent boundary, with the canvas operators (the UI's own handlers). A row wired to it can change this canvas.
#define GP_CANVAS_PORT_HOOK 2
// The contact of the port (>= GP_CANVAS_PORT_CONTACT_BASE), or -1. Declaring an existing name again updates `up` and
// returns its contact; a different direction for an existing name is refused. Names: 1-63 bytes, no whitespace.
int gp_canvas_declare_port(GP_CanvasContext* ctx, const char* name, int direction, int up);
int gp_canvas_port_count(GP_CanvasContext* ctx);
int gp_canvas_port_at(GP_CanvasContext* ctx, int ordinal, char* out_name, int out_name_capacity, int* out_direction,
                      int* out_contact, int* out_up);
// Tree wires: a row port (module, contact) of this canvas bound directly to edge `edge` of `table`, a FIFO the top of
// the canvas tree owns, as its writer (writer 1) or reader (0). The scheduler's row port access finds it when the
// canvas has no edge at that contact. Set at a quiescent boundary. add returns 1; find returns 1 and the binding.
int gp_canvas_add_tree_wire(GP_CanvasContext* ctx, int module, int contact, int writer, GP_TableContext* table, int edge);
int gp_canvas_find_tree_wire(GP_CanvasContext* ctx, int module, int contact, int writer, GP_TableContext** out_table,
                             int* out_edge);
// Multiple direct writers may feed one tool input. Each has its own FIFO.
int gp_canvas_tree_wire_at(GP_CanvasContext* ctx, int module, int contact, int writer, int ordinal,
                           GP_TableContext** out_table, int* out_edge);
uint64_t gp_canvas_tree_wire_revision(GP_CanvasContext* ctx);
// Unbind this canvas's end of the tree wire on (table, edge); 1 if it had one.
int gp_canvas_remove_tree_wire(GP_CanvasContext* ctx, GP_TableContext* table, int edge);
// Unbind one port's end only (another port of this canvas may be bound to the same FIFO); 1 if it was bound.
int gp_canvas_remove_tree_wire_end(GP_CanvasContext* ctx, int module, int contact, int writer, GP_TableContext* table, int edge);
// This canvas's ROOT module index (the context-taking form of gp_canvas_get_root_module_idx), or -1.
int gp_canvas_root_module_of(GP_CanvasContext* ctx);
// A row's saved state (ITool::serialize / deserialize), the bytes a ROW_STATE record carries; set it at a quiescent
// boundary. get reports the size in *out_size and returns 0 when `capacity` is too small. 1 on success.
int gp_canvas_row_state_get(GP_CanvasContext* ctx, int module_idx, int row, uint8_t* out, int capacity, int* out_size);
// The same state, saved once and handed to `take`: for a state that is costly to make (a canvas row's is a save of the
// whole canvas it holds), where asking for the size first would make it twice.
int gp_canvas_row_state_take(GP_CanvasContext* ctx, int module_idx, int row, void (*take)(void* user, const uint8_t* bytes, size_t size), void* user);
int gp_canvas_row_state_set(GP_CanvasContext* ctx, int module_idx, int row, const uint8_t* bytes, int size);
// The canvas a row holds (ITool::nested_canvas, a NodusHeadlessGraph*), or null; at a quiescent boundary. Call again
// after changing it: the row takes up the canvas ports declared since.
void* gp_canvas_row_nested_canvas(GP_CanvasContext* ctx, int module_idx, int row);
// OUT port: take the next sample of the edge that ends at it. 1 and *out_written > 0 when one was taken.
int gp_canvas_port_consume(GP_CanvasContext* ctx, const char* name, void* out_bytes, int capacity, int* out_written);
// IN port: write one sample onto the edge that starts at it. 1 when accepted; 0 when full or unconnected.
int gp_canvas_port_publish(GP_CanvasContext* ctx, const char* name, const void* bytes, int len);
// 1 when the port's edge carries AbstractTensor handles, 0 raw tokens, -1 no such port or edge.
int gp_canvas_port_carries_tensors(GP_CanvasContext* ctx, const char* name);
// HOOK port: take the next request from any edge that ends at it (1 and *out_written > 0 when one was taken), and write
// one result onto the edge that starts at it (1 when accepted; 0 when full or unconnected).
int gp_canvas_hook_consume(GP_CanvasContext* ctx, const char* name, void* out_bytes, int capacity, int* out_written);
// The same, also giving the table whose edge carried the request (*out_from_module), so a request can name "my table".
int gp_canvas_hook_consume_from(GP_CanvasContext* ctx, const char* name, void* out_bytes, int capacity,
                                int* out_written, int* out_from_module);
int gp_canvas_hook_publish(GP_CanvasContext* ctx, const char* name, const void* bytes, int len);
int gp_canvas_resolve_port_pair(GP_CanvasContext* ctx, const char* pair, GP_CanvasEdgeDesc* out_desc, char* error, int error_capacity);
// One end of a pair, "<table>.<row>:<port>": the table and the row port's contact. producer 1: the port must be out of
// its row; 0: into it. 1, or 0 with the reason in error.
// The bytes per token a row's port declares (ToolRowPort::token_bytes) at a contact of a table, or 0 (none declared,
// or not a row's own port).
int gp_canvas_row_port_token_bytes(GP_CanvasContext* ctx, int module, int contact);
int gp_canvas_resolve_port_ref(GP_CanvasContext* ctx, const char* end, int producer, int* out_module, int* out_contact,
                               char* error, int error_capacity);
// Canvas operators (owner, 2026-12-04): code acts on a table through the handlers the UI's buttons run, so live
// optimization and a person at the canvas take one path. module_action focuses the table and dispatches a root action;
// it returns the focused table afterwards (for a clone, the new one), or -1. A clone carries its rows' saved state.
// push_plugin_row is the Plugin menu's action: one more row of that plugin on the table; it returns the row, or -1.
#define GP_CANVAS_ACTION_MODULE_CLONE 2073
// The module buttons select an override. Selecting an already active override clears it.
#define GP_CANVAS_ACTION_MODULE_EXEC_SEQUENTIAL 2095
#define GP_CANVAS_ACTION_MODULE_EXEC_POOLED 2096
#define GP_CANVAS_ACTION_MODULE_EXEC_SLIP 2097
#define GP_CANVAS_ACTION_MODULE_EXEC_FREE 2098
int gp_canvas_module_action(GP_CanvasContext* ctx, int module_idx, int action_id);
int gp_canvas_module_push_plugin_row(GP_CanvasContext* ctx, int module_idx, const char* plugin_id);
int gp_canvas_apply_port_pair(GP_CanvasContext* ctx, const char* pair, char* error, int error_capacity);

// Set the module's supported input/output type lists. Each type id is an int.
int gp_canvas_set_module_io_types(GP_CanvasContext* ctx, int module_idx, const int* input_types, int input_count, const int* output_types, int output_count);

// Return the backing graph node id for a module, or -1 if none.
int gp_canvas_get_module_node_id(GP_CanvasContext* ctx, int module_idx);

// Clear and remove all overlays and meta-groups. This will unbind overlays
// from any tables and destroy table-side meta-groups (and their rings).
// Returns 1 on success.
int gp_canvas_clear_meta_and_overlays(GP_CanvasContext* ctx);
// Register per-table rope UIDs with the canvas so the canvas can map
// persistent rope UIDs to runtime rope indices for deterministic restore.
int gp_canvas_register_table_rope_ids_from_array(GP_CanvasContext* ctx, GP_TableContext* table, const uint64_t* ids, int count);
// Add a meta-group vertex by persistent rope id. Returns 1 on success, 0 on failure.
int gp_canvas_table_meta_add_vertex_by_id(GP_CanvasContext* ctx, GP_TableContext* table, void* meta_mg, uint64_t rope_id, int vertex_idx);
// Resolve a persisted rope id to the runtime rope index for a given table.
// Returns >=0 rope index on success, -1 if not found.
int gp_canvas_resolve_rope_id_to_index(GP_CanvasContext* ctx, GP_TableContext* table, uint64_t rope_id);
// Mark the canvas rope-id map dirty so callers can trigger a re-resolution pass.
void gp_canvas_mark_rope_map_dirty(GP_CanvasContext* ctx);
// Find a persistent rope id for a runtime rope index on a table.
// Lookup order: local table -> container/root -> breadth-first across modules.
uint64_t gp_canvas_find_persistent_rope_id(GP_CanvasContext* ctx, GP_TableContext* table, int sim_idx);
// Generate a new stable port UUID for the canvas (monotonic 64-bit id).
uint64_t gp_canvas_generate_port_uuid(GP_CanvasContext* ctx);
// Get or lazily create a stable per-tool-row id for (module_idx, contact_idx).
// This id is generated via `gp_canvas_generate_id` and is persisted in the
// canvas' binding id map. Returns 0 on failure.
uint64_t gp_canvas_get_tool_row_id(GP_CanvasContext* ctx, int module_idx, int contact_idx);
// Query canvas for edges that belong entirely to `table` (both endpoints' modules map to the same table).
// If `out_edges` or `out_rope_ids` are NULL, the function returns the required count without writing.
// Returns the number of entries written (or required).
int gp_canvas_get_table_local_edges_and_rope_ids(GP_CanvasContext* ctx, GP_TableContext* table, GP_CanvasEdgeDesc* out_edges, uint64_t* out_rope_ids, int max_entries);
// Persist/restore canvas state to a simple text file. Returns 1 on success.
int gp_canvas_save_to_file(GP_CanvasContext* ctx, const char* path);
int gp_canvas_load_from_file(GP_CanvasContext* ctx, const char* path);
// Unite a canvas file into this canvas: its modules are added after the ones here (every module index it names
// shifted by their number), its edges, rows, row state and nodes with them; nothing here is cleared. The united
// canvas is an independent subgraph of this one, scheduled with it. A file that declares a root module, canvas ports
// or canvas overlay groups is refused (those are the top canvas's). Returns 1 on success.
int gp_canvas_union_from_file(GP_CanvasContext* ctx, const char* path);
// Export a module library serialization with tool/source references. Returns 1 on success.
int gp_canvas_export_module_library(GP_CanvasContext* ctx, const char* path);

// Actualize the current canvas into an output root directory (create
// module_library/{serialized,source} placeholders and tool sources).
// Returns 1 on success.
int gp_canvas_actualize_to_root(GP_CanvasContext* ctx, const char* output_root);
// Export a single module's serialized blob to the given output root.
// If output_root is NULL, uses the context's module-library root (see below),
// falling back to the cwd-relative default `module_library` root.
int gp_canvas_export_module_to_root(GP_CanvasContext* ctx, int module_idx, const char* output_root);
// Per-context root for the serialized module tables (<root>/serialized/*.gpmod)
// that gp_canvas_save_to_file writes and gp_canvas_load_from_file reads. NULL or
// "" clears it, restoring the legacy cwd-relative `module_library` behaviour (one
// stderr warning the first time a save/load falls back to it). The getter copies
// the root into out (NUL-terminated, truncated to capacity) and returns its full
// length; out may be NULL to query the length.
int gp_canvas_set_module_library_root(GP_CanvasContext* ctx, const char* root);
int gp_canvas_get_module_library_root(GP_CanvasContext* ctx, char* out, int capacity);

// Templates directory: set a global library directory for templates (used by
// table template APIs if they are invoked with dir==NULL).
int gp_canvas_set_templates_dir(const char* dir);
int gp_canvas_get_templates_dir(char* out_buf, int out_len);

// Optional containment: attach a GP_TableContext that will act as the root table
// for canvas actions and will mirror the canvas' scroll fractions (both axes).
// Ownership is controlled by `take_ownership`.
int gp_canvas_set_container_table(GP_CanvasContext* ctx, GP_TableContext* table, int take_ownership);
GP_TableContext* gp_canvas_get_container_table(GP_CanvasContext* ctx);

// Per-canvas autosave: set autosave path and interval in seconds. If path is
// NULL or empty, autosave is disabled. Autosave will trigger during
// `gp_canvas_step` when enough time has accumulated.
int gp_canvas_set_autosave(GP_CanvasContext* ctx, const char* path, double interval_s);
int gp_canvas_get_autosave(GP_CanvasContext* ctx, char* out_path, int out_len, double* out_interval_s);
// Control autosave policy: 0=disabled,1=timer,2=action-listener
int gp_canvas_set_autosave_policy(GP_CanvasContext* ctx, int policy);
int gp_canvas_get_autosave_policy(GP_CanvasContext* ctx, int* out_policy);
// Update the in-memory last-save signature from current canvas state.
int gp_canvas_update_last_save_signature(GP_CanvasContext* ctx);
// Configure action-list autosave: whitelist actions and timing (delay before acting, cooldown between saves)
int gp_canvas_set_autosave_action_whitelist(GP_CanvasContext* ctx, const int* action_ids, int count);
int gp_canvas_set_autosave_action_timing(GP_CanvasContext* ctx, double delay_s, double cooldown_s);

// Table tool number control (tool menu). Value is clamped to 0..99.
int gp_canvas_set_table_tool_number(GP_CanvasContext* ctx, int value);
int gp_canvas_get_table_tool_number(GP_CanvasContext* ctx, int* out_value);

// Auto-bind helpers for event-driven tools/plugins. They bind up to
// `max_ports` receive-side frame ports that are currently unbound.
// Returns how many ports were bound.
int gp_canvas_autobind_actions(GP_CanvasContext* ctx, int module_idx, const int32_t* action_ids, int action_count, int max_ports);
int gp_canvas_autobind_mouse_ports(GP_CanvasContext* ctx, int module_idx, int max_ports);

// Programmatic tool binding, factored out of the interactive tool-menu path
// (which only ever operates on the UI's "focused module" via simulated
// clicks). These take an explicit module_idx so a headless caller can build
// a tool graph without any menu/window state. Both always append a new Tool
// row to the module and return its row index, or -1 on failure. `tool_kind`
// is a ModuleToolKind (thread_manager.h) value.
int gp_canvas_bind_builtin_tool(GP_CanvasContext* ctx, int module_idx, int tool_kind);
int gp_canvas_bind_plugin_tool(GP_CanvasContext* ctx, int module_idx, const char* plugin_id);

// Replace a module's complete ordered Input/Tool/Output row program.  This is
// the programmatic counterpart of loading a CANVAS V4 ROWS record.  Contacts
// remain one unified index space: inputs first, then outputs.  `plugin_id` is
// read only for Plugin-origin Tool rows and is copied during the call.
typedef struct GP_CanvasModuleRowDesc {
    int32_t kind;              // ModuleRowKind
    int32_t tool;              // ModuleToolKind
    int32_t attachment_count;
    int32_t tool_origin;       // ModuleToolOrigin
    const char* plugin_id;
} GP_CanvasModuleRowDesc;
// Move one Tool row of a table from `from` to `to` (row indices), keeping every row's instance (a canvas row keeps its
// canvas): the rows between shift by one. The table's stack follows the new order by itself. Its rows' own ports are
// numbered by row, so this moves no cable: the caller re-lays what was plugged into a shifted row's ports
// (nodus_headless_move_row does). Input and Output rows are not moved, and no row passes one. 1 on success.
int gp_canvas_move_module_row(GP_CanvasContext* ctx, int module_idx, int from, int to);
// The same, and with through_io a Tool row may pass Input and Output rows (a rack placing a new machine ahead of its
// RING OUT; an Input or Output row itself never moves).
int gp_canvas_move_module_row_ex(GP_CanvasContext* ctx, int module_idx, int from, int to, int through_io);
// Remove Tool row `row` of a table with its instance (destroyed): the rows after it shift up by one, each keeping its
// instance (a canvas row keeps its canvas), and the stack runs without it. Moves no cable: the caller unplugs the
// row's own and re-lays the shifted rows' (nodus_headless_remove_row does). Input and Output rows are not removed.
int gp_canvas_remove_module_row(GP_CanvasContext* ctx, int module_idx, int row);
// The canvas's last table taken out, with its rows (a canvas row's canvas with it), its own table and every record kept
// for it. Only the last: a table's place is part of its rows' keys and of its readers' keys, so taking one out of the
// middle would move every table after it out from under its cables. Its cables are the caller's to remove first (0 while
// one is plugged into it); nodus_headless_remove_last_module does that. 1, or 0.
int gp_canvas_remove_last_module(GP_CanvasContext* ctx);
// A plugin row made again as `plugin_id` (another version of it) where it stands, at a quiescent boundary: its cables and
// what waits on them stay, and the new row takes the old one's saved state (serialize / deserialize); what a row does not
// save starts afresh (out_fresh = 1 when it saves nothing). Refused with the old row left as it was when the row holds a
// canvas, the new one's ports differ, or it does not take the state. 1, or 0 with a reason.
// `process` null: it runs here. Else a const std::shared_ptr<nodus::RowProcess>* started from plugin_id's library: it runs
// there (row_process.h), refused when it is a row that cannot.
int gp_canvas_replace_module_row(GP_CanvasContext* ctx, int module_idx, int row, const char* plugin_id, const void* process,
                                 int* out_fresh, char* error, int error_capacity);
// A plugin row's live self changes hands (fused_rows.h): `other` is a std::unique_ptr<ITool, std::function<void(ITool*)>>*.
// take: the row goes to `other`; in its place stands another of the kind, set as it is and shut down, so that the table is
// still what it was to whoever reads or saves it. give: `other` is put back in its place. At a quiescent boundary. 1, or 0
// with nothing changed (a row that holds a canvas, runs in a process of its own, or is not a plugin's).
int gp_canvas_take_module_row(GP_CanvasContext* ctx, int module_idx, int row, void* other);
int gp_canvas_give_module_row(GP_CanvasContext* ctx, int module_idx, int row, void* other);
// A table of one plugin row encapsidated (row_capsule.h): the row goes on as a console program of its own, slower as traffic
// drops, ended when idle and started by input. `policy`: a const nodus::instance_policy::CapsulePolicy*; for one that is
// encapsidated already, its new setting; null: it runs here again, from where it was. At a quiescent boundary. 1, or 0 with why.
int gp_canvas_set_module_capsule(GP_CanvasContext* ctx, int module_idx, const void* policy, char* error, int error_capacity);
int gp_canvas_get_module_capsule(GP_CanvasContext* ctx, int module_idx, void* policy);   // 1 when it is encapsidated
int gp_canvas_module_may_be_capsule(GP_CanvasContext* ctx, int module_idx);              // 1 when it is not, and could be
// The row itself (an ITool*), or null.
void* gp_canvas_module_row_tool(GP_CanvasContext* ctx, int module_idx, int row);
// A stopped table's plugin rows let go of what there can be only one of, a listening port or a graphics context: each is
// shut down where it stands. At a quiescent boundary.
void gp_canvas_rest_module_rows(GP_CanvasContext* ctx, int module_idx);
// How many ports of its own the row declares (0: none, or no such row).
int gp_canvas_module_row_port_count(GP_CanvasContext* ctx, int module_idx, int row);
// 1 when the row runs in a process of its own.
int gp_canvas_module_row_apart(GP_CanvasContext* ctx, int module_idx, int row);
int gp_canvas_set_module_rows(GP_CanvasContext* ctx, int module_idx,
                              const GP_CanvasModuleRowDesc* rows, int row_count);
// Read one materialized semantic row.  Plugin stack effects are obtained from
// the live ITool port contract, so callers do not have to reconstruct them
// from a separately maintained manifest.  `plugin_id` may be NULL when its
// capacity is zero; the function then still returns all scalar fields.
typedef struct GP_CanvasModuleRowInfo {
    int32_t kind;
    int32_t tool;
    int32_t attachment_count;
    int32_t tool_origin;
    int32_t contact_idx;
    int32_t consumes;
    int32_t produces;
} GP_CanvasModuleRowInfo;
int gp_canvas_get_module_row_count(GP_CanvasContext* ctx, int module_idx);
int gp_canvas_get_module_row(GP_CanvasContext* ctx, int module_idx, int row_idx,
                             GP_CanvasModuleRowInfo* out_info,
                             char* plugin_id, int plugin_id_capacity);
// Copy the declared row, without consulting its live tool instance (including a Free table's).
// Consumes/produces are not computed. Returns the required plugin-id length, or -1 for an invalid row.
int gp_canvas_get_declared_module_row(GP_CanvasContext* ctx, int module_idx, int row_idx,
                                      GP_CanvasModuleRowInfo* out_info,
                                      char* plugin_id, int plugin_id_capacity);
// Select the module row-stack currency independently of edge FIFO type ids.
// `contract` is ModuleStackContract (thread_manager.h).
int gp_canvas_set_module_stack_contract(GP_CanvasContext* ctx, int module_idx, int contract);
int gp_canvas_get_module_stack_contract(GP_CanvasContext* ctx, int module_idx, int* out_contract);
// Stack loopback: 1 = the table keeps its stack from tick to tick (a refused tensor stays on it), 0 = reset each tick.
int gp_canvas_set_module_stack_loopback(GP_CanvasContext* ctx, int module_idx, int on);
int gp_canvas_get_module_stack_loopback(GP_CanvasContext* ctx, int module_idx, int* out_on);
// Row addressing (stack_address.h): count < 0 turns it off; else the rows answer to `addresses`. The getter returns
// the address count or -1 when off, and with `report` (4 values) delivered, skipped, broadcast, unclaimed.
// Stack loopback options (stack_loopback.h): order 0 carried under new, 1 new under carried; wait 1 = no input until
// the carried stack is empty; an item carried more than expire_ticks ticks or expire_seconds of dt is dropped (0 never).
int gp_canvas_set_module_loopback_policy(GP_CanvasContext* ctx, int module_idx, int order, int wait,
                                         unsigned expire_ticks, double expire_seconds);
int gp_canvas_get_module_loopback_policy(GP_CanvasContext* ctx, int module_idx, int* order, int* wait,
                                         unsigned* expire_ticks, double* expire_seconds, uint64_t* report);
int gp_canvas_set_module_row_addresses(GP_CanvasContext* ctx, int module_idx, const uint64_t* addresses, int count);
int gp_canvas_get_module_row_addresses(GP_CanvasContext* ctx, int module_idx, uint64_t* out, int capacity,
                                       uint64_t* report);
// Empty-input policy in a scheduled tick: 0 = an Input row with no packet on its edge reads zero (default),
// 1 = the table waits (does not run this tick) until every Input row's edge holds a packet.
int gp_canvas_set_module_empty_input(GP_CanvasContext* ctx, int module_idx, int policy);
int gp_canvas_get_module_empty_input(GP_CanvasContext* ctx, int module_idx, int* out_policy);
// An Input port's own empty setting (port_empty.h: 0 table, 1 zero, 2 wait, 3 hold, 4 skip, 5 any); report: holds, skips, waits.
int gp_canvas_set_module_port_empty(GP_CanvasContext* ctx, int module_idx, int contact, int setting);
int gp_canvas_get_module_port_empty(GP_CanvasContext* ctx, int module_idx, int contact, int* setting, uint64_t* report);
int gp_canvas_list_module_port_empty(GP_CanvasContext* ctx, int module_idx, int* contacts, int* settings, int capacity);
// An edge's declared delay in packets (the seed packets it starts with): a scheduled tick orders its tables without
// the edge, so a cycle breaks at its delayed edges. 0 (default) = an ordinary edge.
int gp_canvas_set_edge_delay(GP_CanvasContext* ctx, int edge_idx, int frames);
// On-change (the edge tool's "Edge On-Change"): the edge's FIFO advances only when a write differs from the last
// one it took; on an edge of tensor handles, by dtype, shape and payload. Returns 1 on success.
int gp_canvas_set_edge_on_change(GP_CanvasContext* ctx, int edge_idx, int on);
int gp_canvas_get_edge_delay(GP_CanvasContext* ctx, int edge_idx, int* out_frames);
// A stateful table (include/table_object.h): give the table a representative class (a nodus.table-class.v1 document)
// and it holds one object of it, whose fields all its rows share. The same class again keeps the object and its
// values; another class makes a new, zeroed object; null or "" leaves the table with no class. 0 on a refused class.
int gp_canvas_set_module_class(GP_CanvasContext* ctx, int module_idx, const char* class_text);
// The table's class document into out (capacity bytes, NUL-terminated); *out_needed is its size with the NUL, 1 for a
// table with no class. 0 when out is too small (and *out_needed says how large).
int gp_canvas_get_module_class(GP_CanvasContext* ctx, int module_idx, char* out, int capacity, int* out_needed);
// A field of the table's object, as the host sees it (its own memory, never a copy); null for no such field or class.
void* gp_canvas_module_object_field(GP_CanvasContext* ctx, int module_idx, const char* name,
                                    unsigned long long* out_count, const char** out_storage);
// Per-module execution mode: -1 inherits the canvas choice, 0 sequential,
// 1 pooled, 2 slip, 3 independent Free table worker. Set before stepping or
// at a quiescent graph-edit boundary.
int gp_canvas_set_module_exec_mode(GP_CanvasContext* ctx, int module_idx, int mode);
int gp_canvas_get_module_exec_mode(GP_CanvasContext* ctx, int module_idx, int* out_mode);
// Number of execution opportunities skipped between runs of this table. Zero runs every time.
// A Free table's clock. 0 (the default): it runs as its ports allow, with the last tick's dt. 1: once per frame (tick)
// of the canvas once its ports allow, with the time of every frame since its last run, so no frame's dt is lost or
// counted twice. 100..10000000: its own period in microseconds, with the time passed since its last run. Negative: it is
// linked, and follows what gp_canvas_set_clock_source last gave it (clock_source.h): another canvas's ticks, or the
// packets of a FIFO. Its skip count makes it every few of them. A clocked
// table sleeps between runs. No effect in the other modes.
int gp_canvas_set_module_free_clock(GP_CanvasContext* ctx, int module_idx, int clock);
int gp_canvas_get_module_free_clock(GP_CanvasContext* ctx, int module_idx, int* out_clock);
int gp_canvas_set_module_exec_skip_count(GP_CanvasContext* ctx, int module_idx, int count);
int gp_canvas_get_module_exec_skip_count(GP_CanvasContext* ctx, int module_idx, int* out_count);
// An optional guard round a table's rows (row_guard.h): 0 none, 1 every row, 2 + r row r alone. A guarded row that fails
// pauses its table instead of stopping the process. Saved. The row that failed, or -1.
int gp_canvas_set_module_guard(GP_CanvasContext* ctx, int module_idx, int guard);
int gp_canvas_get_module_guard(GP_CanvasContext* ctx, int module_idx, int* out_guard, int* out_failed_row);
// How much of what waits the table may take in one run (row_batch.h): 0 as its rows are built, else up to that. Saved.
int gp_canvas_set_module_batch(GP_CanvasContext* ctx, int module_idx, int batch);
// A table held up on purpose, by `us` more in every run (0 none, up to 100000): what the graph loses by it says whether
// the graph waits for that table. For a copy that is being measured; never saved and never copied.
int gp_canvas_set_module_drag(GP_CanvasContext* ctx, int module_idx, int us);
int gp_canvas_get_module_batch(GP_CanvasContext* ctx, int module_idx, int* out_batch);
// How the jobs a table hands out may be cut under stress: the level they are stripped to (0 whole, up to 64) and the time in
// us one should be back in (0 none, up to 2000000000). Its rows ask for both (ToolRowPortAccess::stress). Saved.
int gp_canvas_set_module_stress(GP_CanvasContext* ctx, int module_idx, int level, int budget);
int gp_canvas_get_module_stress(GP_CanvasContext* ctx, int module_idx, int* out_level, int* out_budget);
// A paused table does no work at all on any tick (the table's pause button: its module skip flag). Saved.
int gp_canvas_set_module_paused(GP_CanvasContext* ctx, int module_idx, int paused);
int gp_canvas_get_module_paused(GP_CanvasContext* ctx, int module_idx, int* out_paused);
int gp_canvas_autobind_keyboard_ports(GP_CanvasContext* ctx, int module_idx, int max_ports);

// Thread manager / scheduler mode (0 = free-spinning, 1 = scheduled).
// gp_canvas_step submits asynchronously for the interactive UI.  API callers
// that need an observation barrier may wait for all ticks submitted before the
// call to gp_canvas_wait_for_thread_manager.
int gp_canvas_set_thread_manager_mode(GP_CanvasContext* ctx, int mode);
int gp_canvas_get_thread_manager_mode(GP_CanvasContext* ctx, int* out_mode);
// Debug switch: 1 keeps pooled worker entities alive across ticks (default),
// 0 creates and joins parallel workers on each tick.
int gp_canvas_set_persistent_workers(GP_CanvasContext* ctx, int enabled);
int gp_canvas_get_persistent_workers(GP_CanvasContext* ctx, int* out_enabled);
// Maximum number of persistent parallel lanes; 0 restores automatic sizing.
int gp_canvas_set_parallel_worker_limit(GP_CanvasContext* ctx, int limit);
int gp_canvas_get_parallel_worker_limit(GP_CanvasContext* ctx, int* out_limit);
int gp_canvas_wait_for_thread_manager(GP_CanvasContext* ctx);
// Host-only scheduler boundary operations. They do not advance simulation time.
// 1 while this canvas's Free tables have workers running between ticks.
int gp_canvas_free_workers_running(GP_CanvasContext* ctx);
int gp_canvas_suspend_workers(GP_CanvasContext* ctx);
int gp_canvas_resume_workers(GP_CanvasContext* ctx);
// Ticks submitted to the canvas's runtime and not yet completed (0: the runtime is between ticks). Never waits.
int64_t gp_canvas_ticks_in_flight(GP_CanvasContext* ctx);
// Optional per-canvas timing. Reading a sample does not step the graph.
int gp_canvas_set_module_timing_enabled(GP_CanvasContext* ctx, int enabled);
int gp_canvas_get_module_timing(GP_CanvasContext* ctx, int module, uint64_t* run_count,
                                double* total_wall_seconds);
int gp_canvas_get_thread_manager_paused(GP_CanvasContext* ctx, int* out_paused);
int gp_canvas_set_thread_manager_paused(GP_CanvasContext* ctx, int paused);

#ifdef __cplusplus
}
#endif

#endif // NODUS_CANVAS_ABI_H
