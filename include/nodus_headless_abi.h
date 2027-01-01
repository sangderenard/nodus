#pragma once
// Headless (no window/renderer) nodus graph runtime C ABI.
//
// Wraps a GP_CanvasContext purely as an in-process graph container and tool
// dispatch mechanism: nothing here ever calls gp_canvas_raster_rgba or any
// other rendering entry point, and no window or GL rendering context is created by this graph API. Optional
// audio tool rows may own SDL audio-device handles.
// This is the "Prong 1" headless entry point: build or load a tool graph,
// run ThreadManager's real scheduler to quiescence, and exchange data at a
// small set of named external ports, all from a plain console process (or
// from Python via ctypes).
//
// Scope note: a GP_CanvasContext still exists in-process because tool
// dispatch (ThreadManager::run_scheduled_tick) currently reads tool/plugin
// bindings through a process-global canvas singleton rather than through
// TickRequest itself. Decoupling that is tracked as later work, not part of
// this ABI. "Headless" here means: no window, no renderer, no GUI, and the
// caller never needs to know internal topology -- not "zero canvas object
// in the process."
//
// Quiescence note: nodus_headless_run_to_quiescence reports quiescence when
// all declared external ports have zero unread samples after a tick -- i.e.
// no pending work at the black-box boundary this ABI exposes. It is not a
// whole-graph idle proof; process-level quiescence accounting beyond
// per-edge unread counts is not yet implemented anywhere in nodus.

#include <stddef.h>
#include <stdint.h>

#include "canvas_abi.h"
#include "python_row_workflow.h"
#include "turing_product_adopter.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "regex_request.h"

// NODUS_HEADLESS_STATIC: these sources compiled into one image with the canvas library (the native host,
// frontend_shell; docs/NODUS_NATIVE_HOST_PLAN_2026-11-23.md), so nothing is exported or imported.
#if defined(NODUS_HEADLESS_STATIC)
#  define NODUS_HEADLESS_API
#elif defined(_WIN32)
#  if defined(NODUS_HEADLESS_BUILD)
#    define NODUS_HEADLESS_API __declspec(dllexport)
#  else
#    define NODUS_HEADLESS_API __declspec(dllimport)
#  endif
#else
#  define NODUS_HEADLESS_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NodusHeadlessGraph NodusHeadlessGraph;

// Execute one caller-owned regex packet. A malformed envelope returns 0
// untouched. Regex errors and empty results are completed packets (1).
NODUS_HEADLESS_API int32_t nodus_regex_request(void* packet, uint64_t bytes,
                                              uint32_t default_action, uint32_t default_flags);

// NODUS_EVT_QUIESCENT and NODUS_EVT_OVERFLOW are fired by this Phase A
// implementation (see src/headless/nodus_headless_abi.cpp). NODUS_EVT_
// NODE_COMPLETE and NODUS_EVT_REJECTED_TXN are reserved in this enum for API
// stability but are not fired yet: per-tool completion has no generic
// signal to hook today, and rejected/rolled-back transactions depend on the
// quiescent-transaction snapshot/restore machinery (gp_table_edge_
// transaction_snapshot_*), which nothing in this ABI drives yet. Both are
// real future work, not silently-dropped features.
typedef enum NodusHeadlessEventKind {
    NODUS_EVT_QUIESCENT = 0,
    NODUS_EVT_NODE_COMPLETE = 1,
    NODUS_EVT_OVERFLOW = 2,
    NODUS_EVT_REJECTED_TXN = 3,
} NodusHeadlessEventKind;

// Fixed, trivially-copyable event record. Never crosses back into C++/STL --
// the ABI boundary stays POD-only so callers (including Python via ctypes)
// never need to understand nodus's internal types.
typedef struct NodusHeadlessEvent {
    int32_t kind;        // NodusHeadlessEventKind
    int32_t module_idx;  // -1 if not applicable
    int32_t edge_idx;    // -1 if not applicable
    uint64_t tick_id;
    int32_t code;        // reserved (drop reason, rejection reason, ...)
} NodusHeadlessEvent;

typedef struct NodusHeadlessFifoConfig {
    int32_t token_bytes;
    int32_t slots;
    int32_t top_k;
    int32_t type_id;
    int32_t layout;
    int32_t dtype;
    int32_t backend_type; // GP_MemBackendType; CPU or Vulkan in graph-definition v1
} NodusHeadlessFifoConfig;

// A cable's contract: every setting of the wire it is, in one record. A canvas edge and a direct wire both have one.
//   fifo      the FIFO: packet bytes, slots, keep (top_k: 0 lossless with backpressure, k > 0 the newest k), type id
//             (as text a number, or abstract-tensor for a tensor handle wire),
//             layout, dtype, backend (CPU or Vulkan; a direct wire is CPU)
//   delay     packets of silence the edge starts with, so a loop breaks there (a canvas edge; a direct wire has none)
//   on_change the wire advances only on a packet that differs from the last it took
//   sparse    sparse delta: only the changed elements travel; accumulate folds them; threshold is the least change
//   order     the order mode of a float wire (gp_table_edge_set_order_mode)
//   plugged   1 seated, 0 pulled (a direct wire; a canvas edge is always seated)
//   medium    what carries it: a label (fiber, ribbon, ethernet, bluetooth...)
//   empty     what its reading port does when it holds nothing (port_empty.h): table, zero, wait, hold, skip or any;
//             it is the reading port's setting, so it goes with the port the cable plugs into
// given: which settings a parsed contract named (NODUS_CABLE_* bits); set and get ignore it.
enum {
    NODUS_CABLE_BYTES = 1u << 0, NODUS_CABLE_SLOTS = 1u << 1, NODUS_CABLE_KEEP = 1u << 2, NODUS_CABLE_TYPE = 1u << 3,
    NODUS_CABLE_LAYOUT = 1u << 4, NODUS_CABLE_DTYPE = 1u << 5, NODUS_CABLE_BACKEND = 1u << 6,
    NODUS_CABLE_DELAY = 1u << 7, NODUS_CABLE_ON_CHANGE = 1u << 8, NODUS_CABLE_SPARSE = 1u << 9,
    NODUS_CABLE_ACCUMULATE = 1u << 10, NODUS_CABLE_THRESHOLD = 1u << 11, NODUS_CABLE_ORDER = 1u << 12,
    NODUS_CABLE_PLUGGED = 1u << 13, NODUS_CABLE_MEDIUM = 1u << 14, NODUS_CABLE_EMPTY = 1u << 15
};
typedef struct NodusCableContract {
    NodusHeadlessFifoConfig fifo;
    int32_t delay;
    int32_t on_change;
    int32_t sparse, sparse_accumulate;
    float sparse_threshold;
    int32_t order;
    int32_t plugged;
    char medium[32];
    uint32_t given;
    int32_t empty;      // 0 table, 1 zero, 2 wait, 3 hold, 4 skip, 5 any (port_empty.h)
} NodusCableContract;

typedef struct NodusHeadlessPublishResult {
    int32_t accepted;
    int32_t dropped;
} NodusHeadlessPublishResult;

NODUS_HEADLESS_API NodusHeadlessGraph* nodus_headless_create(void);
NODUS_HEADLESS_API void nodus_headless_destroy(NodusHeadlessGraph* g);

// Load/save the full graph topology (modules, tool/plugin bindings, edges)
// using nodus's existing canvas save format -- no new format is introduced.
// The per-module serialized tables (.gpmod) travel beside the canvas file in
// the directory "<path>.modules" (created on save): both calls point the
// canvas module-library root there for the duration of the call and restore
// the previous root afterward, so nothing is written to or read from the cwd.
NODUS_HEADLESS_API int32_t nodus_headless_load_file(NodusHeadlessGraph* g, const char* path);
// Build a supercanvas in an empty graph, before its clock starts. Each copy of
// the saved program is held by its own table. Set that table's exec mode to
// change how the parent schedules its child. Host links belong to the parent.
NODUS_HEADLESS_API int32_t nodus_headless_load_supercanvas(
    NodusHeadlessGraph* g, const char* path, int32_t copies, int32_t mode,
    char* error, int32_t error_capacity);
// Connect one declared tensor port on a member to a root-owned bulk link.
// One receive link has one recipient. Use its existing routed link identities
// for distinct recipients rather than copying a received tensor between them.
NODUS_HEADLESS_API int32_t nodus_headless_supercanvas_link(
    NodusHeadlessGraph* g, int32_t member, const char* port, const char* link, int32_t slots);
// Attach one addressed concentrator to the root's registered bulk link to one peer.
// The peer must declare reciprocal addresses. Each member supplies its named
// tensor boundary ports, with a null or empty port disabling that direction.
typedef struct NodusSupercanvasLobe {
    int32_t member;
    const char* send_port;
    const char* receive_port;
    uint64_t local_address;
    uint64_t remote_address;
} NodusSupercanvasLobe;
NODUS_HEADLESS_API int32_t nodus_headless_supercanvas_trunk(
    NodusHeadlessGraph* g, const char* link, const NodusSupercanvasLobe* lobes, int32_t count, int32_t slots);
// Unite a saved canvas into this graph's canvas (gp_canvas_union_from_file): its modules are added after the ones
// here and everything it names (edges, rows, row state, nodes, and the trailer's EDGE_FIFO, PORT, MODULE_POLICY,
// MODULE_STACK_LOOPBACK, MODULE_CLASS and CONTRACT_PORT records) is shifted to follow them; nothing here is dropped.
// It becomes an independent subgraph of this canvas, scheduled with it; each of its tables keeps its own exec mode.
// A file with a root module, canvas ports or canvas overlay groups is refused. Returns 1 on success.
NODUS_HEADLESS_API int32_t nodus_headless_union_file(NodusHeadlessGraph* g, const char* path);
// Load a tools-only NODUSPKG into this headless image's registry before loading its canvas.
// Each tool must be a prebuilt library for this platform. Its package is unloaded after the graph.
NODUS_HEADLESS_API int32_t nodus_headless_ingest_prebuilt_tools(NodusHeadlessGraph* g, const char* path);
NODUS_HEADLESS_API int32_t nodus_headless_save_file(NodusHeadlessGraph* g, const char* path);
// Export one module's concrete table serialization under
// <output_root>/serialized/module_<index>.gpmod.
NODUS_HEADLESS_API int32_t nodus_headless_export_module_to_root(
    NodusHeadlessGraph* g, int32_t module_idx, const char* output_root);

// Programmatic graph construction, for building a graph in-process instead
// of authoring a save file. Returns the new index, or -1 on failure.
NODUS_HEADLESS_API int32_t nodus_headless_add_module(NodusHeadlessGraph* g, const GP_CanvasModuleDesc* desc);
NODUS_HEADLESS_API int32_t nodus_headless_get_module_count(NodusHeadlessGraph* g);
NODUS_HEADLESS_API int32_t nodus_headless_get_module_desc(
    NodusHeadlessGraph* g, int32_t module_idx, GP_CanvasModuleDesc* out_desc);
NODUS_HEADLESS_API int32_t nodus_headless_set_module_desc(
    NodusHeadlessGraph* g, int32_t module_idx, const GP_CanvasModuleDesc* desc);
NODUS_HEADLESS_API int32_t nodus_headless_bind_builtin_tool(NodusHeadlessGraph* g, int32_t module_idx, int32_t tool_kind);
NODUS_HEADLESS_API int32_t nodus_headless_bind_plugin_tool(NodusHeadlessGraph* g, int32_t module_idx, const char* plugin_id);
// Admit one native TCP byte-stream row into this graph's registry. The host
// then binds its id with nodus_headless_bind_plugin_tool and connects its
// Argument/Return contacts to ordinary typed FIFOs. The port is explicit so
// a saved graph and its host contract can name the same loopback endpoint.
// The row is unregistered after graph destruction.
NODUS_HEADLESS_API int32_t nodus_headless_register_tcp_byte_stream(
    NodusHeadlessGraph* g, const char* tool_id, uint16_t port,
    uint64_t maximum_frame_bytes, uint32_t pending_frames);
// One-input, best-effort fan-out. Slow readers lose stale queued frames;
// the independent table never waits for a reader or replays an old frame.
NODUS_HEADLESS_API int32_t nodus_headless_register_tcp_broadcast(
    NodusHeadlessGraph* g, const char* tool_id, uint16_t port,
    uint64_t maximum_frame_bytes, uint32_t max_readers);
// Nodus link (include/nodus_link_rows.h; research case 98d49cb8520e44d092c5d134c37c3c32): admits two rows,
// <tool_id>.control.send/.receive and <tool_id>.bulk.send/.receive (one duty each), sharing one endpoint; bind them
// with nodus_headless_bind_plugin_tool.
// Host: a 127.0.0.1 listener on `port` (0 = ephemeral) for /ws/link/<prefix>/{control,bulk}; tickets are checked
// with the 32-byte key. Returns the bound port, 0 on refusal. maximum_bulk_bytes 0 = 256 MiB.
NODUS_HEADLESS_API int32_t nodus_headless_register_link_host(
    NodusHeadlessGraph* g, const char* tool_id, const char* prefix, uint16_t port,
    const uint8_t* key32, uint64_t maximum_bulk_bytes);
// Dialer: numeric IPv4 `host`:`port`, the two 128-byte tickets the issuing service gave. 1 on success.
NODUS_HEADLESS_API int32_t nodus_headless_register_link_dialer(
    NodusHeadlessGraph* g, const char* tool_id, const char* host, uint16_t port, const char* prefix,
    const uint8_t* control_ticket128, const uint8_t* bulk_ticket128, int32_t timeout_ms,
    uint64_t maximum_bulk_bytes);
// Renew a terminal dialer already owned by this graph. Rows and target stay bound.
NODUS_HEADLESS_API int32_t nodus_headless_renew_link_dialer(
    NodusHeadlessGraph* g, const char* tool_id, const uint8_t* control_ticket128, const uint8_t* bulk_ticket128);
// The same for a link registered with a UDP rendezvous (nodus_headless_register_link_udp_dialer): the next rendezvous,
// issued for the same prefix and role. 0 while the link still waits or is linked, for a link that renews itself (one kept
// with a key, one a hub introduced), and for one this graph does not own.
NODUS_HEADLESS_API int32_t nodus_headless_renew_link_udp_dialer(
    NodusHeadlessGraph* g, const char* tool_id, const uint8_t* link_id16, uint64_t expires_at, const uint8_t* key32);
// Dialer through WinHTTP (stage 4): `host` is a name or an address, `path_base` the public path before the prefix
// (null = "/ws/link/"), secure 1 = wss:// (0 = ws://). pin32: SHA-256 of the server certificate's DER, or null for
// Windows certificate validation. Nothing blocks; the rows advance the dial. 1 on success.
// A link that meets its peer at a UDP broker (rendezvous from POST /api/link/rendezvous/<prefix>) and then runs directly
// over UDP (include/nodus_link_udp.h). role 1 host, 2 dialer; link_id16 and key32 are the rendezvous's.
// Links declared in the canvas (stage C of docs/NODUS_NATIVE_HOST_PLAN_2026-11-23.md). A hosted link is a record of the
// canvas file, "LINK_HOST <id> <name> <port> <flags> <key file>": a load registers it before the canvas body, so the
// link's rows resolve as the canvas loads, and a save writes it. The key stays in its file; port 0 lets the system pick.
// flags: NODUS_LINK_ROUTE (the row <id>.route keeps the link's line in the front's route map, nodus_headless_set_link_
// route_map) and NODUS_LINK_METRICS (the row <id>.metrics). A dialed link is not recorded: its tickets are short-lived
// secrets, so it is opened again by its holder; its tables are saved with the canvas and bind again when it is.
#define NODUS_LINK_ROUTE 1
#define NODUS_LINK_METRICS 2
// The front's route map this process's routed links write their lines into ("" = none). 1.
NODUS_HEADLESS_API int32_t nodus_headless_set_link_route_map(const char* path);
// Hosts a link (registration as nodus_headless_register_link_host, with its 32-byte key read from `key_file`), composes
// its tables (nodus_headless_compose_link_tables) and records it for the next save. Returns the bound port, 0 on refusal.
NODUS_HEADLESS_API int32_t nodus_headless_open_link_host(NodusHeadlessGraph* g, const char* tool_id, const char* name,
    uint16_t port, int32_t flags, const char* key_file);
// Admit one portal-selected seat on a routed, graph-view-only host. First admission composes
// the listener and view. Renewal and release require the original connection. No lease is saved.
NODUS_HEADLESS_API int32_t nodus_headless_arm_play_link(NodusHeadlessGraph* g, const char* id, const char* key_file,
    const uint8_t* link_id16, uint64_t account, uint64_t expires_at, int32_t renew);
// The same for any leased link name (nodus_link_rows.h leased_link_name: a Play seat or a run). `name`, when given, is
// what the graph reader shows for the peer (at most 200 bytes, one line); null shows the link id.
NODUS_HEADLESS_API int32_t nodus_headless_arm_leased_link(NodusHeadlessGraph* g, const char* id, const char* key_file,
    const uint8_t* link_id16, uint64_t account, uint64_t expires_at, int32_t renew, const char* name);
// Release a leased link (a Play seat or a run) with its original connection.
NODUS_HEADLESS_API int32_t nodus_headless_disarm_play_link(NodusHeadlessGraph* g, const char* id, const uint8_t* link_id16);
// Keeps a link open from this side with the link's own key (32 bytes in key_file), and dials again whenever it closes.
// transport "wss" or "ws": a web socket at host:port (host's side: nodus_headless_open_link_host, directly or behind a
// front); "udp-host" or "udp-dialer": the two sides meet at the UDP broker at host:port, whose key this is, and then talk
// directly. Neither side of a UDP link has to accept incoming connections. Its tables are composed, and the canvas file
// records it, "LINK_DIAL <id> <transport> <host> <port> <name> <key file>", so a load opens it again. 1, or 0 refused.
NODUS_HEADLESS_API int32_t nodus_headless_open_link_dial(NodusHeadlessGraph* g, const char* tool_id, const char* transport,
    const char* host, uint16_t port, const char* name, const char* key_file);
// Hubs: every cable between two instances that is a link of its own is introduced over a link they already have, on the
// control pair between their top canvases (module_library/source/tools/link_hub.cpp).
// link_hub gives link `link_id` its hub row; the two calls below do so themselves.
// hub_offer: the peer of `hub` may have link `link_id`, which this instance hosts (open_link_host) or keeps at a UDP broker
//   as "udp-host". The peer dials it at host:port: transport "ws" or "wss" (the host or its front), or "udp" (the broker).
//   Each time it asks it gets what opens one connection and expires in two minutes, never the link's key.
// hub_cable: link `link_id` here is the one the peer offers as `offered`. No address and no key: both come over the hub,
//   again whenever the cable closes. Its tables are composed; cable tables to it as to any link (cross_cable).
// Both are saved with the canvas: "LINK_OFFER <hub> <id> <transport> <host> <port>", "LINK_CABLE <hub> <id> <offered>".
// Whoever can read the hub's link can use what an introduction opens: a hub link that leaves the machine uses wss or UDP.
NODUS_HEADLESS_API int32_t nodus_headless_link_hub(NodusHeadlessGraph* g, const char* link_id);
NODUS_HEADLESS_API int32_t nodus_headless_hub_offer(NodusHeadlessGraph* g, const char* hub, const char* link_id,
    const char* transport, const char* host, uint16_t port);
NODUS_HEADLESS_API int32_t nodus_headless_hub_cable(NodusHeadlessGraph* g, const char* hub, const char* link_id, const char* offered);
// Ends a link this canvas opened (open_link_host, open_link_dial, hub_cable), for good: its connection is closed, nothing
// listens or dials for it, its offer is withdrawn from its hub, and it is forgotten, so a save does not bring it back.
// Its tables are stopped and kept, with their cables: a canvas has no way to take a table out, and a link opened again
// by the same name finds them by their labels and starts them. What waits on their cables stays there. 0 if this canvas
// holds no such link.
NODUS_HEADLESS_API int32_t nodus_headless_close_link(NodusHeadlessGraph* g, const char* link_id);
// How the other end of a hub's cable stands, as it last said over the hub: state (0 waiting, 1 linked, 2 closed, 3 failed),
// bytes held out and in, pauses sent and received, tensors sent, received, refused, dropped. 0 if it has said nothing yet.
NODUS_HEADLESS_API int32_t nodus_headless_hub_peer(const char* link_id, uint64_t* out9);
// The tables a registered link's rows live in, one duty each, every one in stack loopback; made once, found again by
// label and given their rows again (so a link registered after its saved tables loaded binds them):
//   "link <id> bulk send"        Input (declared input port <id>.send) | <id>.bulk.send | nodus.link.returns
//   "link <id> bulk receive"     <id>.bulk.receive | Output (declared output port <id>.received)
//   "link <id> control send"     Input (port <id>.control) | <id>.control.send | nodus.link.returns
//   "link <id> control receive"  <id>.control.receive | Output (port <id>.control.received)
//   "link <id> bulk trash", "link <id> control trash"   nodus.link.trash: each send table's returns row hands every
//                                sent tensor to its trash (a mint with no size), which frees it
//   "link <id> metrics"          <id>.metrics             (flags & NODUS_LINK_METRICS)
//   "link <id> route"            <id>.route               (flags & NODUS_LINK_ROUTE)
// The ports carry 8-byte AbstractTensor handles, 4 slots, lossless. 1, or 0 on refusal.
NODUS_HEADLESS_API int32_t nodus_headless_compose_link_tables(NodusHeadlessGraph* g, const char* tool_id, int32_t flags);
// A cable that leaves this instance. Each such cable is a link of its own (hosted or dialed, over any of the link's
// transports: TCP, web socket, UDP) with its tables composed, so what it carries shares no connection with other cables.
// This joins the table contact to that link's tables: outward 1 sends what the contact writes, 0 delivers what arrives.
// The tokens are tensor handles; slots is the queue on this side. Saved with the canvas; asking again is harmless.
NODUS_HEADLESS_API int32_t nodus_headless_cross_cable(NodusHeadlessGraph* g, const char* link_id, int32_t module, int32_t contact,
                                                      int32_t outward, int32_t slots);
// The same for a cable of plain records of `bytes` each, such as a walker's orders: a link carries tensors only, so each record crosses
// as a tensor of its bytes (bytes_as_tensor), made and taken apart by a table beside the link's. 1, or 0 on refusal.
NODUS_HEADLESS_API int32_t nodus_headless_cross_records(NodusHeadlessGraph* g, const char* link_id, int32_t module, int32_t contact,
                                                        int32_t outward, int32_t bytes, int32_t slots);
// The same at a port named as a cable names it, "@table.row:port", of a table of the top canvas. `why` (may be null) says what was refused.
NODUS_HEADLESS_API int32_t nodus_headless_cross_records_at(NodusHeadlessGraph* g, const char* link_id, const char* place,
                                                           int32_t outward, int32_t bytes, int32_t slots, char* why, int32_t why_capacity);
// A link's own buffer: the most bytes of tensors it holds each way, 64 KiB to 16 GiB, 64 MiB unless set. It keeps a
// sustained flow moving between ticks. When the receiving side is three quarters full it asks its peer to pause, and to go
// on once it is down to half. Only what is held takes memory. The second call reads it: the two sizes, what is held out
// and in, and the pauses asked for and received. 1, or 0 for no such link.
NODUS_HEADLESS_API int32_t nodus_headless_set_link_buffer(const char* link_id, uint64_t out_bytes, uint64_t in_bytes);
NODUS_HEADLESS_API int32_t nodus_headless_link_buffer(const char* link_id, uint64_t* out6);
// What a link does to what it carries, on any transport; -1 does as the peer does.
//   pack    1: tensors go smaller, lossless, where that is worth it (include/nodus_link_pack.h); 0 never. It starts once the
//           peer is known to read them: after its first tensor, or its first word over a hub.
//   repair  n: one repair datagram for every n (1..64), so a lost one is made again on arrival; 0 none. Only a UDP link can
//           lose any; a web socket runs on TCP, which hides loss, so there it changes nothing.
//   seal    1: a web socket is encrypted from end to end from its next connection on (UDP always is). Both ends set it, or
//           the side that offers the link over a hub does.
// Saved with the canvas, with the link's buffer sizes. The second call reads them (out3).
NODUS_HEADLESS_API int32_t nodus_headless_set_link_options(const char* link_id, int32_t pack, int32_t repair, int32_t seal);
NODUS_HEADLESS_API int32_t nodus_headless_link_options(const char* link_id, int32_t* out3);
// What the link has carried: tensor bytes out before packing and as sent, us spent packing; the same three for what came in;
// datagrams sent, sent again, repaired here, and the round trip in us (0 for these four on a web socket).
NODUS_HEADLESS_API int32_t nodus_headless_link_traffic(const char* link_id, uint64_t* out10);
// Offers this instance's processors to the peer of that link: a law worker (include/law_worker.h, whose saved settings
// these are) on a table of its own, cabled to the link both ways. The peer can run only the laws the settings name.
NODUS_HEADLESS_API int32_t nodus_headless_offer_worker(NodusHeadlessGraph* g, const char* link_id, const uint8_t* settings, size_t bytes);
// Offers this instance's processors for ROWS the peer of that link sends (row_worker.cpp): their source, which is compiled
// here by `builder` (the nodus_row_build program) and kept in `folder`. This lets the peer run its own code here. threads 0:
// one for each processor. Saved with the canvas, laid once however often it is asked for.
NODUS_HEADLESS_API int32_t nodus_headless_offer_rows(NodusHeadlessGraph* g, const char* link_id, const char* folder,
                                                     const char* builder, int32_t threads);
// Hands table `module` over to a work shift (work_shift.cpp) with the row worker at the far end of that link. The table is
// one Input, plugin rows that work on the stack alone, one Output; a new table runs those rows, same settings and versions,
// and moves the costly ones out bit by bit. Its two cables are plugged into the new table and the old one is paused, kept as
// it was. `repo`: the checkout whose Git holds the rows' versions. The new table's index, or -1 with why.
// nodus_headless_unshift_table takes that index: the cables go back, the old table runs, the new one is left unplugged,
// from the link too. A link's answers go to one asker at a time: a shift or a kit planter (below) is refused while another
// table takes what comes in on that link.
NODUS_HEADLESS_API int32_t nodus_headless_shift_table(NodusHeadlessGraph* g, int32_t module, const char* link_id, const char* repo,
                                                      char* error, int32_t error_capacity);
NODUS_HEADLESS_API int32_t nodus_headless_unshift_table(NodusHeadlessGraph* g, int32_t shift, int32_t module);
// Which items of a shift go away, on a live shift table (the index nodus_headless_shift_table gave). route 0: one goes whenever
// there is room away. route 1: by expected wait: with n items of the run already kept here ahead of it, an item goes away when
// (n + 1) * what the stretch costs here * lean is more than what an answer takes; lean above 1 sends sooner, below 1 keeps work
// here longer (0 excluded). Saved with the row. The shift keeps its stretch, window and measurements. 1, or 0 with why.
NODUS_HEADLESS_API int32_t nodus_headless_set_shift_route(NodusHeadlessGraph* g, int32_t shift_module, int32_t route, double lean,
                                                          char* error, int32_t error_capacity);
// Several tables of one canvas as ONE row (include/fused_rows.h): their rows' own sources, written into one source under
// <repo>/module_library/source/fused and built like any row, versions and all. The cables among them become queues inside;
// the cables that leave the group move to the new table's ports, contracts and all. The old tables are paused and kept, so
// nodus_headless_unfuse_tables puts everything back. `library`: null builds it here, which takes as long as a compile; or
// a library of the same group built beforehand, from the source nodus_headless_fuse_source wrote.
// What a table or a cable does beyond carrying is stitched into the one row. A group that would not behave the same is
// refused with why: a row that holds a canvas or runs in a process of its own, a cable that thins out by a rule the one
// row has no words for, tables of different run settings, a source that is no longer what the running row was built from.
NODUS_HEADLESS_API int32_t nodus_headless_fuse_source(NodusHeadlessGraph* g, const int32_t* modules, int32_t count, const char* repo,
                                                      char* out_source, int32_t capacity, char* error, int32_t error_capacity);
NODUS_HEADLESS_API int32_t nodus_headless_fuse_tables(NodusHeadlessGraph* g, const int32_t* modules, int32_t count, const char* repo,
                                                      const char* library, char* error, int32_t error_capacity);
NODUS_HEADLESS_API int32_t nodus_headless_unfuse_tables(NodusHeadlessGraph* g, int32_t fused);
// The same for tables of `g` and of the canvases its rows hold: modules[i] of canvases[i] (canvases null: all of `g`), or,
// with count 0, every table from `g` down. The canvases' tables stand still while it is done, and what waits in the cables
// goes with them, in and, when they are taken apart, out again. flags: 1 force, tables whose run settings, guards or
// thinned-out cables differ are taken as the one row runs them; 2 fit, a table that cannot be in one is left out and runs
// on, and `said` names each and why, a line each. A canvas row all of whose tables went is stopped with them. One row runs
// by one run setting, the commonest; flags >> 8 (0 to 255) asks for the next commonest, and so on.
// fuse_group_source: how many tables are in the source it wrote, 0 with why. fuse_group: the new table's index, -1 with why.
NODUS_HEADLESS_API int32_t nodus_headless_fuse_group_source(NodusHeadlessGraph* g, NodusHeadlessGraph* const* canvases, const int32_t* modules,
                                                            int32_t count, const char* repo, int32_t flags, char* out_source, int32_t capacity,
                                                            char* said, int32_t said_capacity);
NODUS_HEADLESS_API int32_t nodus_headless_fuse_group(NodusHeadlessGraph* g, NodusHeadlessGraph* const* canvases, const int32_t* modules, int32_t count,
                                                     const char* repo, const char* library, int32_t flags, char* error, int32_t error_capacity);
// The canvas serves its graph's page, with every linked instance it looks at, on `port` of this machine, view only
// (module_library/source/tools/graph_page.cpp): the table's index, -1 with why. Before its clock starts.
// Tables of the top canvas (their names, a line each) that rest while nobody looks at this graph, on its page or over a link, and go
// on when somebody does (module_library/source/tools/graph_rest.cpp). Packets from the tables in `by` count as somebody; `by` may
// be null. Its table's index, -1 with why.
// nodus_headless_resting: 1 while such tables rest; whoever steps the graph may then step it slowly.
NODUS_HEADLESS_API int32_t nodus_headless_resting(NodusHeadlessGraph* top);
// nodus_headless_tell_viewer: `place`, an input port as a cable names one, is told of a viewer on the page or a link: `come` when
// one is there and those tables send nothing, `gone` when nobody looks any more. After rest_unwatched. 1, or 0 with why.
NODUS_HEADLESS_API int32_t nodus_headless_tell_viewer(NodusHeadlessGraph* top, const char* place, const void* come, const void* gone, int32_t bytes,
                                                      char* error, int32_t error_capacity);
NODUS_HEADLESS_API int32_t nodus_headless_rest_unwatched(NodusHeadlessGraph* top, const char* tables, const char* by, char* error, int32_t error_capacity);
NODUS_HEADLESS_API int32_t nodus_headless_serve_graph(NodusHeadlessGraph* g, int32_t port, char* error, int32_t error_capacity);
// The canvas compiles itself and rests as few rows (module_library/source/tools/fuse_keeper.cpp): lays the table that does it,
// or leaves the one that is there as it was saved. The table's index, -1 with why.
// `hold`: a line for each kind of table that stands still while it times a group, by how its name begins; null for none.
// How many tables in this instance now run as one row in place of others (a save made after fusing starts with them).
NODUS_HEADLESS_API int32_t nodus_headless_fused_units(NodusHeadlessGraph* g);
NODUS_HEADLESS_API int32_t nodus_headless_fuse_itself(NodusHeadlessGraph* g, const char* repo, const char* builder, const char* hold, char* error, int32_t error_capacity);
// Kits (include/kit_records.h): a group of tables of one canvas, compiled as one row as above, that the instance at the far
// end of `link_id` lays and runs as a table of its own. `link_id` is a link this instance offers over a hub, whose far end
// is cabled to a row worker (nodus_headless_offer_rows): the kit's source travels there and is built for that processor.
// plant_kit keeps the kit in a planter table "kits to <link>" beside that link, and opens one link for each cable the group
// has with the rest of its canvas, held and offered the way `link_id` is, standing in the group's canvas. Nothing of the
// group changes: it runs here as before. `library`: built from the source nodus_headless_fuse_source wrote. The planter's
// table and the kit's key, or -1 with why. Planting the same group again is harmless.
// With no link (null or empty) the kit's place is this instance: its table, the group's one row, is laid at once in the
// group's own canvas beside the group, cabled to nothing, and the kit is kept in a planter table "kits here". Nothing of the
// group changes. No root is opened (so the cables need not be tensors), and kit_count, kit_state and hand_kit take "" for it.
NODUS_HEADLESS_API int32_t nodus_headless_plant_kit(NodusHeadlessGraph* g, const int32_t* modules, int32_t count, const char* repo,
                                                    const char* library, const char* link_id, uint64_t* out_key,
                                                    char* error, int32_t error_capacity);
// A kit carried whole: table `module` of `g` as it stands, with the canvas its canvas row holds (and the canvases under
// that one). Nothing is compiled together, so nothing inside it runs any differently there: its rows, its cables and its
// tables' settings are the canvas's own. The other side builds each row library the canvases use from its version
// record (a row with none is refused, and named), lays the same table, and sets its rows as they are here now.
// Each cable at the table gets a root, as a kit compiled as one row has. A wire that reaches a table inside the canvas
// straight from another canvas of the tree (nodus_headless_join, nodus_headless_connect_across) is a root already: at
// the hand-over the root's link takes the wire's own FIFO at this end, so the table at the wire's other end is not
// touched and nothing waiting on an outgoing wire is lost, and there the root is joined to the same table and contact.
// A cable at the table must carry tensors. A wire of bytes crosses as tensors of those bytes (row bytes_as_tensor, one
// table at each end of its root), token for token. Kept, counted, handed over, taken back and lifted as any kit of the link.
NODUS_HEADLESS_API int32_t nodus_headless_plant_canvas_kit(NodusHeadlessGraph* g, int32_t module, const char* repo, const char* link_id,
                                                           uint64_t* out_key, char* error, int32_t error_capacity);
// The kits planted for a link, and how kit `index` really stands: out6 = its stage (kit_records.h KitStage: 0 planned,
// 1 asked, 2 source sent, 3 built there, 4 laid there, 5 refused, 6 lifted), its roots, how many of them are linked,
// hand state (0 apart, 1 handed over, 2 waiting to be handed over, 3 waiting to be taken back: nodus_headless_hand_kit), asked
// to be lifted (1), its tables. `said`: why it was refused, or what a waiting change waits for, or why the last one was refused.
// A kit of this instance has no roots (0, 0) and is laid (4) as soon as it is planted, or lifted (6).
NODUS_HEADLESS_API int32_t nodus_headless_kit_count(NodusHeadlessGraph* g, const char* link_id);
// A copy of this whole instance, as a process of its own (kit_records.h CopyStage). Each library its rows come from is
// built again under `folder` from its recorded source in `repo` with `row_builder` (nodus_row_build); one with no
// version record is carried as the library it is here. When they are ready, at a boundary, its canvas is written as it
// stands then, without this instance's links, hub offers and contract ports, and with it start.args: the arguments, one
// a line, that start it with a host program. It meets this instance over a link "copy.<name>" hosted here on loopback,
// whose key is in its folder, and its graph is looked at under `name`.
// child = 1: `host_program` is started with those arguments as a child of this process, and ends with it.
// child = 0: nothing is started; whoever runs a host program with start.args has an independent process that dials in.
// child + 2: the libraries are used as they are built here, none built again (the same computer only).
// child = 6: of the state alone, with the libraries as they are here. No link and no key; asked for again under the same
// name, it is written anew.
// The fixed ports its rows listen on are moved by 1000 for the first copy, 2000 for the second (the host's --port-shift).
// `host_arguments`: more arguments for the host, one a line ("--rate\n200"). Returns at once: 1, or 0 with why.
// nodus_headless_copy_state fills name and 8 numbers: stage, libraries, libraries done, libraries built from source,
// child, its process id (a child's, once it has said it), the link's port here, graph seen. `said`: why it was refused.
NODUS_HEADLESS_API int32_t nodus_headless_copy_instance(NodusHeadlessGraph* g, const char* name, const char* folder, const char* host_program,
    const char* repo, const char* row_builder, int32_t child, const char* host_arguments, char* error, int32_t error_capacity);
NODUS_HEADLESS_API int32_t nodus_headless_copy_count(NodusHeadlessGraph* g);
NODUS_HEADLESS_API int32_t nodus_headless_copy_state(NodusHeadlessGraph* g, int32_t index, char* name, int32_t name_capacity, int32_t* out8,
    char* said, int32_t said_capacity);
// Loads a row library and registers its row; the id it is registered under. A host does this before it loads a canvas
// whose rows are to come from that library and not from where the canvas says they came from.
NODUS_HEADLESS_API int32_t nodus_headless_load_row_library(const char* path, char* out_id, int32_t out_id_capacity);
NODUS_HEADLESS_API int32_t nodus_headless_kit_state(NodusHeadlessGraph* g, const char* link_id, int32_t index, uint64_t* out_key,
                                                    int32_t* out6, char* said, int32_t said_capacity);
// hand = 1: the group's cables are plugged into the kit's roots and its tables stopped, so the far instance's table does
// the group's work, under that instance's own scheduling. Only once the kit is laid there and every root is linked.
// hand = 0: the cables go back and the group runs here again. hand = 2: as 0, and the kit's table is stopped over there.
// What waited on the moved cables is lost, so it changes hands only when the cables that move are empty (a moved cable
// starts empty). Returns 1 when it has changed hands (at once, when they are empty already), 0 with why when it is refused,
// 2 when tensors wait on them: the request is recorded and the supply to those cables pinched, and at the first boundary
// after they are empty (the next ticks of the tree's top, which this never steps) the cables move, the tables stop or
// start, and the pinch is let go; after 600 ticks it is refused instead, the pinch let go, and nodus_headless_kit_state
// says why. `error` says what it waits for. Asking the same again keeps the wait; the other way withdraws it.
// A kit taken back is waited for only as far as this instance sees: the home ends of its roots. What is still inside the
// other instance, or on its way to or from it, is not seen, and is lost with the cables' move.
// The group may be in any canvas of the tree (its Kit.place); its roots stand in that canvas. The planter and the link's
// hub offers are the top canvas's.
// A kit handed over is run by the other instance only while every one of its roots is linked: when one loses its link the
// kit comes home by itself at the next boundary (its cables back on the group, its tables running), and
// nodus_headless_kit_state says so; what was on its way there or back is lost. hand = 3 hands it over to stay instead:
// it is left as it is when a root is lost. A kit saved while handed over comes home when its canvas is loaded.
// A kit of this instance (link ""): hand = 1 plugs the group's cables into its table's ports and stops the group's tables; 0 puts
// them back, and the table stays laid, ready; 2 is 0, and its table is stopped.
// hand = 4 forgets a lifted kit: its record leaves the planter, with the sources and the state it held.
// hand = 5 clears a lifted kit from the other instance: its table there is taken out of that canvas with everything under
// it and the tables of its roots (nodus_headless_remove_last_module there; a table laid after it keeps it standing,
// stopped). The kit stays planted here, lifted: handed over again, it is laid there again from nothing.
// Duty (docs/TWIN_DUTY.md), for a kit carried whole that is laid on the other instance and not handed over. The tables
// named (each of a canvas under the kit's table; one that holds a canvas stands for every table under it) are what the
// other instance is to run; every other table of the kit stands stopped there. None: the whole kit stands stopped there.
// Nothing changes here yet. Returns which change of the kit's duty this is (1, 2, ...), or -1 with why.
// The other side answers over the link, some ticks later. nodus_headless_settle_kit_duty then stops here the tables it
// runs and starts the ones it no longer does: 1, or 0 while it has not answered (error: what it said), or -1.
// When the link is lost, or after a load, every table stopped here for duty runs here again and the duty is none.
NODUS_HEADLESS_API int32_t nodus_headless_kit_duty(NodusHeadlessGraph* g, const char* link_id, uint64_t key, NodusHeadlessGraph* const* canvases,
                                                   const int32_t* modules, int32_t count, char* error, int32_t error_capacity);
NODUS_HEADLESS_API int32_t nodus_headless_settle_kit_duty(NodusHeadlessGraph* g, const char* link_id, uint64_t key, char* error, int32_t error_capacity);
NODUS_HEADLESS_API int32_t nodus_headless_hand_kit(NodusHeadlessGraph* g, const char* link_id, uint64_t key, int32_t hand,
                                                   char* error, int32_t error_capacity);
// Linked instances looking at each other's graphs (include/graph_peer.h), on a link whose tables are composed. Sharing is
// this canvas's own consent: it lets the peer of that link read this graph's shape, names and readings, and change
// nothing. Without it nothing is answered. Both are ordinary rows and cables, saved with the canvas; asking again is
// harmless. `name` is what this instance calls the other in its graph report; period_ms 500 to 600000. 1, or 0 refused.
NODUS_HEADLESS_API int32_t nodus_headless_share_graph(NodusHeadlessGraph* g, const char* link_id);
// The same, and whether that peer may also see what this graph's cables carry (edge_samples.h): the start of their newest packets,
// copied while it looks. That slows this graph and shows its data, so sharing alone does not allow it.
NODUS_HEADLESS_API int32_t nodus_headless_share_samples(NodusHeadlessGraph* g, const char* link_id, int32_t on);
// The same, and whether that peer may also say how this instance fuses and encapsidates itself (include/instance_policy.h).
// That is all it may change, and no order names a file or a program. Sharing alone does not allow it.
NODUS_HEADLESS_API int32_t nodus_headless_share_control(NodusHeadlessGraph* g, const char* link_id, int32_t on);
// An order to this instance, between two ticks, and in `out` the answer or why not (instance_policy.h). "at NAME" on the first line:
// the rest is for the linked instance this one calls NAME; the answer then says "asked N", and "at NAME", "answer N" asks later how
// that one stands. Nothing waits. 1, or 0 refused.
NODUS_HEADLESS_API int32_t nodus_headless_instance_policy(NodusHeadlessGraph* g, const char* order, char* out, int32_t capacity);
// How many orders changed something so far: for a host, which then saves its canvas.
NODUS_HEADLESS_API uint64_t nodus_headless_policy_told(NodusHeadlessGraph* g);
// 1 once an order said "stop". Whoever steps this graph ends when it sees that, after a moment in which the answer leaves.
NODUS_HEADLESS_API int32_t nodus_headless_stop_asked(NodusHeadlessGraph* g);
// The Nodus checkout and the nodus_row_build it would fuse itself with, once told to. It starts nothing.
NODUS_HEADLESS_API int32_t nodus_headless_may_fuse(NodusHeadlessGraph* g, const char* repo, const char* builder);
NODUS_HEADLESS_API int32_t nodus_headless_view_graph(NodusHeadlessGraph* g, const char* link_id, const char* name, int32_t period_ms);
// Lets the peer of that link tune this graph (include/graph_tuning.h), on a link that is for this alone: one row on a table of its
// own, "link <id> tuning", which hands on only what tuning needs. folder: where this instance writes its state on the way to the
// tuner. may_hold: 0 the graph is never made to stand still, 1 whenever the tuner asks, 2 when the program in it says so: U8 1 or
// 0 on the canvas port "<id>.may_hold" (with 1, a 0 there takes the word back). most_seconds: how long it stands still at most
// before it has gone on for as long. "<id>.held" says when it does. keep: 1 lets what proved better stay; 0 only reports it.
// The findings come out of "<id>.findings" and stay with the row: the second call reads them (their length, -1 for no such row).
// Saved with the canvas; asking again sets it anew. 1, or 0 refused.
NODUS_HEADLESS_API int32_t nodus_headless_offer_tuning(NodusHeadlessGraph* g, const char* link_id, const char* folder,
                                                       int32_t may_hold, int32_t keep, int32_t most_seconds);
NODUS_HEADLESS_API int64_t nodus_headless_tuning_findings(NodusHeadlessGraph* g, const char* link_id, char* out, int64_t capacity);
// Why a link endpoint failed (empty while it has not); the reason's length, or -1 for an unknown id.
NODUS_HEADLESS_API int32_t nodus_headless_link_reason(const char* tool_id, char* out, int32_t capacity);
NODUS_HEADLESS_API int32_t nodus_headless_register_link_udp_dialer(
    NodusHeadlessGraph* g, const char* tool_id, const char* broker_host, uint16_t broker_port, const char* prefix,
    int32_t role, const uint8_t* link_id16, uint64_t expires_at, const uint8_t* key32, uint64_t account,
    int32_t timeout_ms, uint64_t maximum_bulk_bytes);
NODUS_HEADLESS_API int32_t nodus_headless_register_link_wss_dialer(
    NodusHeadlessGraph* g, const char* tool_id, const char* host, uint16_t port, const char* path_base,
    const char* prefix, int32_t secure, const uint8_t* pin32, const uint8_t* control_ticket128,
    const uint8_t* bulk_ticket128, int32_t timeout_ms, uint64_t maximum_bulk_bytes);
// State (0 waiting, 1 linked, 2 closed, 3 failed) and 16 counters, in this order: listen_port, account,
// control_sent, control_received, bulk_bytes_sent, bulk_bytes_received, bulk_tensors_sent, bulk_tensors_received,
// control_refused, bulk_refused, bulk_dropped, peers_refused, control_read_stalls, bulk_read_stalls,
// protocol_violations, refused_full (control + bulk). 1 when the endpoint is registered.
// The meta-edge channel group the next "<tool_id>.metrics" row of that link starts with (0 = none); see nodus_link_rows.h.
NODUS_HEADLESS_API int32_t nodus_headless_set_link_metrics_channel(const char* tool_id, int32_t channel);
NODUS_HEADLESS_API int32_t nodus_headless_link_report(const char* tool_id, int32_t* state, uint64_t* out16);
NODUS_HEADLESS_API int32_t nodus_headless_set_module_rows(
    NodusHeadlessGraph* g, int32_t module_idx,
    const GP_CanvasModuleRowDesc* rows, int32_t row_count);
NODUS_HEADLESS_API int32_t nodus_headless_get_module_row_count(
    NodusHeadlessGraph* g, int32_t module_idx);
NODUS_HEADLESS_API int32_t nodus_headless_get_module_row(
    NodusHeadlessGraph* g, int32_t module_idx, int32_t row_idx,
    GP_CanvasModuleRowInfo* out_info, char* plugin_id,
    int32_t plugin_id_capacity);
NODUS_HEADLESS_API int32_t nodus_headless_set_module_stack_contract(
    NodusHeadlessGraph* g, int32_t module_idx, int32_t contract);
NODUS_HEADLESS_API int32_t nodus_headless_get_module_stack_contract(
    NodusHeadlessGraph* g, int32_t module_idx, int32_t* out_contract);
// Stack loopback (1) or the per-tick stack reset (0, the default); saved with the canvas (MODULE_STACK_LOOPBACK).
// A table's empty-input policy in a scheduled tick: 0 = an Input row whose edge holds no packet reads zero (the
// default), 1 = the table waits, running only when every Input row's edge holds a packet. Saved with the canvas.
NODUS_HEADLESS_API int32_t nodus_headless_set_module_empty_input(NodusHeadlessGraph* g, int32_t module_idx, int32_t policy);
NODUS_HEADLESS_API int32_t nodus_headless_get_module_empty_input(NodusHeadlessGraph* g, int32_t module_idx, int32_t* out_policy);
// An Input port's own empty setting (port_empty.h: 0 table, 1 zero, 2 wait, 3 hold, 4 skip, 5 any), saved with the canvas. A
// cable's contract ("empty ...") sets the port it plugs into. report3: the table's holds, skips and waits.
// A rack (owner, 2026-12-18: "a rack so of course it has the ibm ring machine by default, and it's going to auto wire
// the stack"): one table whose rows are RING IN (an Input row, contact 0), stack_unpack, one canvas row per machine in
// stack order, stack_pack, RING OUT (an Output row, contact 1). Its stack runs straight down its machines: each machine
// is a canvas row, and a machine whose canvas declares ring_in and ring_out takes the stack through its own canvas
// (module_library/source/tools/canvas_row.cpp). RING IN pushes nothing when nothing arrives (port_empty.h skip). The
// rows' tool ids are the caller's registered ones. Returns the table; machine k is row k + 2 (fill it with
// nodus_headless_set_row_state, reach it with nodus_headless_row_canvas), or -1.
// A machine taken out and put back elsewhere in its rack (owner, 2026-12-18: "upon reinstallation ... the IBM cables
// would self organize to go from the machine above to the new, and from it to the one below"): Tool row `from` of the
// table moves to `to` with its instance, and the stack runs in the new order. Every cable plugged into a shifted row's
// own ports is re-laid to the same port at its new row with the same contract; what was waiting on it is lost, as a
// cable unplugged. A direct wire to another canvas on a shifted row's port is refused (error says which): unplug it
// first. Row addresses are taken again. 1, or 0 with a reason.
NODUS_HEADLESS_API int32_t nodus_headless_move_row(NodusHeadlessGraph* g, int32_t module, int32_t from, int32_t to,
                                                   char* error, int32_t error_capacity);
// A part put into a machine: a new plugin row at `row` of the table (its row count puts it last). It is laid at the end
// and moved there as nodus_headless_move_row moves one, past Input and Output rows too; if it cannot be moved it is taken
// out again. The new row's place, or -1 with a reason.
NODUS_HEADLESS_API int32_t nodus_headless_insert_row(NodusHeadlessGraph* g, int32_t module, int32_t row,
                                                     const char* plugin_id, char* error, int32_t error_capacity);
// A part taken out of a machine: Tool row `row` of the table is removed with its instance. Every cable and direct wire
// plugged into its own ports is unplugged (what was waiting on it is lost); every one plugged into a later row's ports
// is re-laid to the same port one row up with the same contract. Row addresses are taken again. 1, or 0 with a reason.
// A table taken out of its canvas: the canvas's last table leaves with its rows, every canvas its rows hold, every
// cable plugged into it and every wire that reaches it or anything under it (a wire's number is its place in the tree's
// list, so later wires move up). Only the last table: see gp_canvas_remove_last_module. At a boundary. 1, or 0 with why.
NODUS_HEADLESS_API int32_t nodus_headless_remove_last_module(NodusHeadlessGraph* g, char* error, int32_t error_capacity);
NODUS_HEADLESS_API int32_t nodus_headless_remove_row(NodusHeadlessGraph* g, int32_t module, int32_t row,
                                                     char* error, int32_t error_capacity);
// When the row ring_controller is registered, the rack also has its ring controller (module_library ring_controller.cpp)
// after its machines and before the pack: the table is addressed, and the controller's hooks go to this canvas's hook
// port "<identity>.hooks", its results back. A machine's ring card (ring_card.cpp) addressed to the controller's row
// (nodus_headless_row_address) puts its requests on the ring, and the canvas applies them.
// One more machine in a rack made by nodus_headless_add_rack: a canvas row (canvas_row_id) after the rack's last
// machine, ahead of its ring controller and pack. Returns the new machine's row, or -1 with a reason.
NODUS_HEADLESS_API int32_t nodus_headless_add_rack_machine(NodusHeadlessGraph* g, int32_t rack, const char* canvas_row_id,
                                                           char* error, int32_t error_capacity);
NODUS_HEADLESS_API int32_t nodus_headless_add_rack(NodusHeadlessGraph* g, const char* identity, int32_t machines,
                                                   const char* unpack_id, const char* canvas_row_id, const char* pack_id);
NODUS_HEADLESS_API int32_t nodus_headless_set_port_empty(NodusHeadlessGraph* g, int32_t module, int32_t contact, int32_t setting);
NODUS_HEADLESS_API int32_t nodus_headless_get_port_empty(NodusHeadlessGraph* g, int32_t module, int32_t contact,
                                                         int32_t* setting, uint64_t* report3);
// An edge's declared delay in packets (its seed packets): a scheduled tick orders its tables without this edge, so a
// cycle breaks at its delayed edges. 0 = an ordinary edge (the default). Saved with the canvas.
NODUS_HEADLESS_API int32_t nodus_headless_set_edge_delay(NodusHeadlessGraph* g, int32_t canvas_edge_idx, int32_t frames);
NODUS_HEADLESS_API int32_t nodus_headless_get_edge_delay(NodusHeadlessGraph* g, int32_t canvas_edge_idx, int32_t* out_frames);
// On-change: the edge advances only when a write differs from the last one it took (for tensor handles, by dtype,
// shape and payload). Set it after configuring the edge's FIFO.
NODUS_HEADLESS_API int32_t nodus_headless_set_edge_on_change(NodusHeadlessGraph* g, int32_t canvas_edge_idx, int32_t on);
NODUS_HEADLESS_API int32_t nodus_headless_set_module_stack_loopback(
    NodusHeadlessGraph* g, int32_t module_idx, int32_t on);
NODUS_HEADLESS_API int32_t nodus_headless_get_module_stack_loopback(
    NodusHeadlessGraph* g, int32_t module_idx, int32_t* out_on);
// Stack loopback options (include/stack_loopback.h), for a table in stack loopback: how a tick takes its carried
// stack with what comes in. order 0 = carried under new (the default), 1 = new under carried; wait 1 = no input until
// the carried stack is empty; an item carried more than expire_ticks ticks, or longer than expire_seconds of its ticks'
// dt, is dropped at the start of a tick (0 = never). All zero is the plain loopback. Saved with the canvas
// (MODULE_LOOPBACK_POLICY).
typedef struct NodusHeadlessLoopbackPolicy {
    int32_t order;
    int32_t wait;
    uint32_t expire_ticks;
    double expire_seconds;
} NodusHeadlessLoopbackPolicy;
NODUS_HEADLESS_API int32_t nodus_headless_set_module_loopback_policy(NodusHeadlessGraph* g, int32_t module,
                                                                     const NodusHeadlessLoopbackPolicy* policy);
NODUS_HEADLESS_API int32_t nodus_headless_get_module_loopback_policy(NodusHeadlessGraph* g, int32_t module,
                                                                     NodusHeadlessLoopbackPolicy* out_policy);
// Its counts since the policy was set: [0] items expired, [1] ticks whose Input rows waited.
NODUS_HEADLESS_API int32_t nodus_headless_module_loopback_report(NodusHeadlessGraph* g, int32_t module, uint64_t* out2);
// Row addressing (include/stack_address.h): an addressed table's rows each answer to an address, and an item of type
// row_address (nodus_headless_row_address_type_id, 8 bytes) on top of its stack goes to the row it names: that row
// runs on what is under it, the rows above it do not run, and the broadcast address (~0) reaches every row. Off (the
// default) costs nothing. A row's address comes from its table's place (nodus_headless_place_of) and its row, unless
// set by hand; it follows the table's rows and identity. Saved with the canvas (MODULE_STACK_ADDRESSED,
// MODULE_ROW_ADDRESS).
NODUS_HEADLESS_API int32_t nodus_headless_set_module_stack_addressed(NodusHeadlessGraph* g, int32_t module, int32_t on);
NODUS_HEADLESS_API int32_t nodus_headless_get_module_stack_addressed(NodusHeadlessGraph* g, int32_t module, int32_t* out_on);
// A row's address set by hand on an addressed table (0 returns it to the one from its place). Not broadcast.
NODUS_HEADLESS_API int32_t nodus_headless_set_row_address(NodusHeadlessGraph* g, int32_t module, int32_t row, uint64_t address);
// The address a row answers to, or 0 (addressing off, or no such row).
NODUS_HEADLESS_API uint64_t nodus_headless_row_address(NodusHeadlessGraph* g, int32_t module, int32_t row);
// An addressed table's counts since its addresses were last set: delivered, skipped, broadcast, unclaimed (at its
// Output rows). Returns 0 when addressing is off.
NODUS_HEADLESS_API int32_t nodus_headless_module_address_report(NodusHeadlessGraph* g, int32_t module, uint64_t* out4);
NODUS_HEADLESS_API int32_t nodus_headless_row_address_type_id(void);
// A stateful table (include/table_object.h): its representative class, a nodus.table-class.v1 document; the table
// then holds one object whose fields all its rows share. Saved with the canvas (MODULE_CLASS, MODULE_CLASS_FIELD).
// null or "" leaves the table with no class. See gp_canvas_set_module_class / gp_canvas_get_module_class.
NODUS_HEADLESS_API int32_t nodus_headless_set_module_class(
    NodusHeadlessGraph* g, int32_t module_idx, const char* class_text);
NODUS_HEADLESS_API int32_t nodus_headless_get_module_class(
    NodusHeadlessGraph* g, int32_t module_idx, char* out, int32_t capacity, int32_t* out_needed);
// A field of the table's object, the host's own access to it (the object's memory, never a copy); null for none.
NODUS_HEADLESS_API void* nodus_headless_module_object_field(
    NodusHeadlessGraph* g, int32_t module_idx, const char* name, uint64_t* out_count, const char** out_storage);
NODUS_HEADLESS_API int32_t nodus_headless_set_module_exec_mode(
    NodusHeadlessGraph* g, int32_t module_idx, int32_t mode);
NODUS_HEADLESS_API int32_t nodus_headless_get_module_exec_mode(
    NodusHeadlessGraph* g, int32_t module_idx, int32_t* out_mode);
// The rest of the canvas's own table and runtime settings (canvas_abi.h), the same calls the full canvas has. A canvas
// with a GUI also has drawing, mouse, overlay and window calls; those are the Nodus GUI's and have no headless form.
// Ticks skipped between runs of the table: the scheduler runs it once every count + 1 ticks (0 = every tick). Saved.
// A Free table's clock: 0 as its ports allow, 1 once per frame with every frame's dt, 100..10000000 its own period in
// microseconds (canvas_abi.h). Saved with the canvas (MODULE_FREE_CLOCK).
NODUS_HEADLESS_API int32_t nodus_headless_set_module_free_clock(NodusHeadlessGraph* g, int32_t module_idx, int32_t clock);
NODUS_HEADLESS_API int32_t nodus_headless_get_module_free_clock(NodusHeadlessGraph* g, int32_t module_idx, int32_t* out_clock);
// Holds a table up by `us` microseconds more in every run (0 none): what the graph loses by it says whether it waits for
// that table. For a copy that is being measured; never saved (canvas_abi.h).
NODUS_HEADLESS_API int32_t nodus_headless_set_module_drag(NodusHeadlessGraph* g, int32_t module_idx, int32_t us);
NODUS_HEADLESS_API int32_t nodus_headless_set_module_exec_skip_count(NodusHeadlessGraph* g, int32_t module_idx,
                                                                     int32_t count);
NODUS_HEADLESS_API int32_t nodus_headless_get_module_exec_skip_count(NodusHeadlessGraph* g, int32_t module_idx,
                                                                     int32_t* out_count);
// Pausing a table also stops the Free tables of every canvas under it (they get no tick while it is paused); they
// start again with their canvas's next tick once it runs.
NODUS_HEADLESS_API int32_t nodus_headless_set_module_paused(NodusHeadlessGraph* g, int32_t module_idx, int32_t paused);
// 1 while this canvas's own Free tables are running on their workers.
NODUS_HEADLESS_API int32_t nodus_headless_free_workers_running(NodusHeadlessGraph* g);
NODUS_HEADLESS_API int32_t nodus_headless_get_module_paused(NodusHeadlessGraph* g, int32_t module_idx,
                                                            int32_t* out_paused);
NODUS_HEADLESS_API int32_t nodus_headless_set_thread_manager_paused(NodusHeadlessGraph* g, int32_t paused);
NODUS_HEADLESS_API int32_t nodus_headless_get_thread_manager_paused(NodusHeadlessGraph* g, int32_t* out_paused);
NODUS_HEADLESS_API int32_t nodus_headless_get_parallel_worker_limit(NodusHeadlessGraph* g, int32_t* out_limit);
NODUS_HEADLESS_API int32_t nodus_headless_set_module_row_addresses(NodusHeadlessGraph* g, int32_t module_idx,
                                                                   const uint64_t* addresses, int32_t count);
NODUS_HEADLESS_API int32_t nodus_headless_get_module_row_addresses(NodusHeadlessGraph* g, int32_t module_idx,
                                                                   uint64_t* out, int32_t capacity, uint64_t* report);
NODUS_HEADLESS_API int32_t nodus_headless_list_port_empty(NodusHeadlessGraph* g, int32_t module_idx, int32_t* contacts,
                                                          int32_t* settings, int32_t capacity);
NODUS_HEADLESS_API int32_t nodus_headless_move_module(NodusHeadlessGraph* g, int32_t module_idx, int32_t x, int32_t y);
NODUS_HEADLESS_API int32_t nodus_headless_move_module_row(NodusHeadlessGraph* g, int32_t module_idx, int32_t from,
                                                          int32_t to);
NODUS_HEADLESS_API int32_t nodus_headless_module_push_plugin_row(NodusHeadlessGraph* g, int32_t module_idx,
                                                                 const char* plugin_id);
NODUS_HEADLESS_API int32_t nodus_headless_find_edge(NodusHeadlessGraph* g, const GP_CanvasEdgeDesc* desc);
NODUS_HEADLESS_API int32_t nodus_headless_set_module_io_types(NodusHeadlessGraph* g, int32_t module_idx,
                                                              const int32_t* input_types, int32_t input_count,
                                                              const int32_t* output_types, int32_t output_count);
NODUS_HEADLESS_API int32_t nodus_headless_get_module_node_id(NodusHeadlessGraph* g, int32_t module_idx);
NODUS_HEADLESS_API int32_t nodus_headless_set_debug_flags(NodusHeadlessGraph* g, uint32_t flags);
NODUS_HEADLESS_API int32_t nodus_headless_get_debug_flags(NodusHeadlessGraph* g, uint32_t* out_flags);

// Register the native Radio source and UDP broadcast rows. Configure before
// binding either row. Both rows belong to one Opaque Free table, in that
// order. The source reuses the native WASAPI/fftfree scope named here.
NODUS_HEADLESS_API int32_t nodus_headless_radio_configure(
    const wchar_t* scope_dll, const wchar_t* fftfree_dll,
    const char* destination_host, uint16_t destination_port,
    uint32_t fft_size, uint32_t overlap, uint32_t band_count,
    float min_hz, float max_hz);
  // Configure band edges before capture starts: 0 logarithmic (default), 1 linear Hz.
  NODUS_HEADLESS_API int32_t nodus_headless_radio_band_scale(int32_t linear);
typedef struct NodusRadioStatus {
    uint64_t captured_frames;
    uint64_t emitted_packets;
    uint64_t dropped_packets;
    uint32_t sample_rate;
    int32_t capture_running;
} NodusRadioStatus;
// Select WAV playback before constructing/launching the Radio table. No loopback capture.
NODUS_HEADLESS_API int32_t nodus_headless_radio_file_source(const wchar_t* wav_path, int32_t loop);
// Record finite-file NRAD levels through the same fftfree/Radio rows without
// SDL playback pacing. The output path must not exist. Requires the declared
// NODUS_RADIO_DECODER, a non-looping file, and no PCM/HLS rows.
NODUS_HEADLESS_API int32_t nodus_headless_radio_analysis_file(const wchar_t* path);
// Opt-in private PCM RTP sender; configure before binding rows, then bind its
// canonical canvas output FIFO before launching. Requires file source, hop 256.
// Hold source advancement until a trusted receiver has pinned the announced stream.
NODUS_HEADLESS_API int32_t nodus_headless_radio_hold(int32_t held);
NODUS_HEADLESS_API int32_t nodus_headless_radio_pcm_configure(uint16_t loopback_port);
NODUS_HEADLESS_API int32_t nodus_headless_radio_pcm_status(uint64_t* emitted, uint64_t* dropped);
NODUS_HEADLESS_API int32_t nodus_headless_radio_pcm_bind(NodusHeadlessGraph* graph, int32_t module_idx);
// Same canonical PCM output FIFO, attached to the RTP row's actual index when
// a stack conversion row is inserted before the spectrum/RTP exits.
NODUS_HEADLESS_API int32_t nodus_headless_radio_pcm_bind_at(
    NodusHeadlessGraph* graph, int32_t module_idx, int32_t row_idx);
NODUS_HEADLESS_API int32_t nodus_headless_radio_status(NodusRadioStatus* out_status);
// Absolute PCM frames lost when the live capture ring outruns Radio's cursor.
NODUS_HEADLESS_API int32_t nodus_headless_radio_capture_overruns(uint64_t* lost_frames);
NODUS_HEADLESS_API int32_t nodus_headless_add_edge(NodusHeadlessGraph* g, const GP_CanvasEdgeDesc* desc, int32_t type_id);
// Remove the connected cable at a quiescent graph-edit boundary, like cutting it in the canvas UI.
NODUS_HEADLESS_API int32_t nodus_headless_remove_edge(NodusHeadlessGraph* g, int32_t canvas_edge_idx);
// A port pair "<table>.<row>:<port> > <table>.<row>:<port>" (gp_canvas_resolve_port_pair), applied as the move: the
// edge between two ports the rows declare, bound as nodus_headless_add_edge binds it. Edge index, or -1 (error says why).
NODUS_HEADLESS_API int32_t nodus_headless_apply_port_pair(NodusHeadlessGraph* g, const char* pair, char* error, int32_t error_capacity);
// Canvas operators (canvas_abi.h gp_canvas_module_action): the UI's own handlers, called by code. module_action focuses
// the table and dispatches a root action (GP_CANVAS_ACTION_MODULE_CLONE 2073: a clone carrying its rows' saved state);
// it returns the focused table afterwards, or -1. push_plugin_row adds one row of that plugin (the Plugin menu's
// action); it returns the row, or -1.
NODUS_HEADLESS_API int32_t nodus_headless_module_action(NodusHeadlessGraph* g, int32_t module_idx, int32_t action_id);
NODUS_HEADLESS_API int32_t nodus_headless_push_plugin_row(NodusHeadlessGraph* g, int32_t module_idx, const char* plugin_id);
// Drive the same canvas UI handlers used by the GUI, on the graph's owning
// thread. Mouse kinds: 0 click, 1 down, 2 up, 3 move, 4 scroll.
NODUS_HEADLESS_API int32_t nodus_headless_ui_viewport(NodusHeadlessGraph* g, int32_t width, int32_t height);
// The graph's canvas, for a host that holds these sources and the canvas library in ONE image (the native host,
// NODUS_HEADLESS_STATIC): it rasterizes it (gp_canvas_raster_rgba) and gives it input. Through the DLL the pointer
// belongs to the DLL's own copy of the canvas library and is only for passing back to this ABI.
NODUS_HEADLESS_API GP_CanvasContext* nodus_headless_canvas_context(NodusHeadlessGraph* g);
NODUS_HEADLESS_API int32_t nodus_headless_ui_mouse(NodusHeadlessGraph* g, int32_t kind,
    float x, float y, float dx, float dy, int32_t button, float scroll);
NODUS_HEADLESS_API int32_t nodus_headless_ui_key(NodusHeadlessGraph* g,
    int32_t key, int32_t scancode, int32_t action, int32_t mods);
// Configured edge FIFOs and named ports are persisted by
// nodus_headless_save_file as EDGE_FIFO / PORT trailer records appended after
// the CANVAS V4 body, and restored by nodus_headless_load_file (load returns 0
// if a record cannot be re-attached). CANVAS V4 itself does not carry them, so
// gp_canvas_load_from_file alone (as frontend_shell uses it) restores topology
// only. Live samples are never serialized.
NODUS_HEADLESS_API int32_t nodus_headless_get_edge_count(NodusHeadlessGraph* g);
NODUS_HEADLESS_API int32_t nodus_headless_get_edge(
    NodusHeadlessGraph* g, int32_t edge_idx,
    GP_CanvasEdgeDesc* out_desc, int32_t* out_type_id);
NODUS_HEADLESS_API int32_t nodus_headless_attach_edge(
    NodusHeadlessGraph* g, const GP_CanvasEdgeDesc* desc);
NODUS_HEADLESS_API int32_t nodus_headless_configure_edge_fifo(
    NodusHeadlessGraph* g, int32_t canvas_edge_idx,
    const NodusHeadlessFifoConfig* config);
NODUS_HEADLESS_API int32_t nodus_headless_get_edge_fifo_config(
    NodusHeadlessGraph* g, int32_t canvas_edge_idx,
    NodusHeadlessFifoConfig* out_config);
// Custom native tools can exchange bytes on their configured declared edge.
// Uses the same producer/consumer contact identity as ordinary scheduled rows.
// Call from ordered tool rows or at a completed-step boundary, not concurrently.
NODUS_HEADLESS_API int32_t nodus_headless_publish_edge_token(
    NodusHeadlessGraph* g, int32_t edge_idx, const void* bytes, size_t len,
    NodusHeadlessPublishResult* result);
NODUS_HEADLESS_API int32_t nodus_headless_consume_edge_token(
    NodusHeadlessGraph* g, int32_t edge_idx, void* bytes, size_t capacity,
    size_t* written);
// Drain the destination's queued inline values and return the last delivered value.
// A full-size destination is required. Returns 0 with *written == 0 for an empty
// edge. Excludes pointer and tensor-handle edges, whose consumers own cleanup.
// Like consume_edge_token, call from an ordered row or completed-step boundary.
NODUS_HEADLESS_API int32_t nodus_headless_consume_latest_edge_token(
    NodusHeadlessGraph* g, int32_t edge_idx, void* bytes, size_t capacity,
    size_t* written);
// ---- Meta edges: listening groups over edges (table_abi.h "Meta edges listen to their member edges") --------------
// A meta group is made over canvas edges (the indices nodus_headless_add_edge returns) with a channel group. Every
// scheduler tick it appends one fixed-size observation record per member edge to its own FIFO (GP_MetaRecordWord); it
// observes, never copies tokens, never changes a member. Groups live in the table blob, so nodus_headless_save_file and
// nodus_headless_load_file carry them (ids, members, channel group); live observations are not saved. Group ids are
// stable and non-zero. Call these between steps, as nodus_headless_publish_edge_token.
NODUS_HEADLESS_API uint64_t nodus_headless_meta_create(NodusHeadlessGraph* g, const int32_t* canvas_edge_idx, int32_t count, int32_t channel_group);
NODUS_HEADLESS_API int32_t nodus_headless_meta_count(NodusHeadlessGraph* g);
NODUS_HEADLESS_API uint64_t nodus_headless_meta_id_at(NodusHeadlessGraph* g, int32_t ordinal);
NODUS_HEADLESS_API int32_t nodus_headless_meta_set_channel_group(NodusHeadlessGraph* g, uint64_t group_id, int32_t channel_group);
NODUS_HEADLESS_API int32_t nodus_headless_meta_get_channel_group(NodusHeadlessGraph* g, uint64_t group_id, int32_t* out_channel_group);
NODUS_HEADLESS_API int32_t nodus_headless_meta_destroy(NodusHeadlessGraph* g, uint64_t group_id);
NODUS_HEADLESS_API int32_t nodus_headless_meta_member_count(NodusHeadlessGraph* g, uint64_t group_id);
// Member `ordinal`: its canvas edge index (-1 when it is not a canvas edge of this graph), table edge index (-1 when gone), rope id.
NODUS_HEADLESS_API int32_t nodus_headless_meta_member(NodusHeadlessGraph* g, uint64_t group_id, int32_t ordinal,
    int32_t* out_canvas_edge_idx, int32_t* out_table_edge_idx, uint64_t* out_rope_id);
// The group snapshot as uint64 words: GP_META_SNAPSHOT_HEADER_WORDS then a GP_META_RECORD_WORDS record per member.
// Returns words written, 0 on error.
NODUS_HEADLESS_API int32_t nodus_headless_meta_snapshot(NodusHeadlessGraph* g, uint64_t group_id, uint64_t* out_words, int32_t capacity_words);
// Records still in the group FIFO with sequence >= from_seq, oldest first; *out_write_seq is the next sequence.
NODUS_HEADLESS_API int32_t nodus_headless_meta_read_records(NodusHeadlessGraph* g, uint64_t group_id, uint64_t from_seq,
    uint64_t* out_words, int32_t max_records, uint64_t* out_write_seq);
// A replica's records: another node's records of this group's members (GP_META_RECORD_WORDS words each), appended as
// they were taken. Returns records appended.
NODUS_HEADLESS_API int32_t nodus_headless_meta_append_records(NodusHeadlessGraph* g, uint64_t group_id, const uint64_t* words,
                                                             int32_t count);
// Process-wide readers for rows (a row has no graph handle; they read the canvas of this process): the latest record of
// every member of every group whose channel group is `channel`, groups then members in order. Returns words written.
NODUS_HEADLESS_API int32_t nodus_headless_meta_channel_records(int32_t channel, uint64_t* out_words, int32_t capacity_words);
// The edge_introspect float snapshot (gp_table_meta_get_fifo_snapshot) of the `ordinal`-th group of `channel`; 0 when none.
NODUS_HEADLESS_API int32_t nodus_headless_meta_channel_floats(int32_t channel, int32_t ordinal, float* out, int32_t capacity);
NODUS_HEADLESS_API int32_t nodus_headless_get_edge_unread(
    NodusHeadlessGraph* g, int32_t canvas_edge_idx, int32_t* out_unread);
NODUS_HEADLESS_API int32_t nodus_headless_set_module_uuid(
    NodusHeadlessGraph* g, int32_t module_idx, uint64_t module_uuid);
NODUS_HEADLESS_API uint64_t nodus_headless_get_module_uuid(
    NodusHeadlessGraph* g, int32_t module_idx);
NODUS_HEADLESS_API int32_t nodus_headless_find_module_by_uuid(
    NodusHeadlessGraph* g, uint64_t module_uuid);
NODUS_HEADLESS_API int32_t nodus_headless_set_scheduler_mode(
    NodusHeadlessGraph* g, int32_t mode);
NODUS_HEADLESS_API int32_t nodus_headless_get_scheduler_mode(
    NodusHeadlessGraph* g, int32_t* out_mode);
NODUS_HEADLESS_API int32_t nodus_headless_set_persistent_workers(
    NodusHeadlessGraph* g, int32_t enabled);
NODUS_HEADLESS_API int32_t nodus_headless_get_persistent_workers(
    NodusHeadlessGraph* g, int32_t* out_enabled);
NODUS_HEADLESS_API int32_t nodus_headless_set_parallel_worker_limit(
    NodusHeadlessGraph* g, int32_t limit);

// Compiler/tool and tensor services exposed by this same runtime image. This
// keeps plugin registration and ValueType ids in the registry instance used
// by the graph scheduler rather than asking a foreign caller to load another
// copy of those process-local authorities.
NODUS_HEADLESS_API int32_t nodus_headless_abstract_tensor_type_id(void);
NODUS_HEADLESS_API int32_t nodus_headless_deploy_python_row(
    const char* descriptor_path, const char* target,
    const char* python_executable, const char* turing_root,
    const char* extraction_contract, const char* product_dir,
    const char* nodus_root, const char* module_library_root,
    GP_PythonRowDeploymentReport* report,
    char* out_tool_id, int32_t out_tool_id_cap,
    char* out_retained_python, int32_t out_retained_python_cap,
    char* out_staged_wrapper, int32_t out_staged_wrapper_cap);
NODUS_HEADLESS_API int32_t nodus_headless_unload_plugin(const char* tool_id);
// Build and load one already-generated ordinary Nodus plugin source.  This is
// Builds those of these row sources that no build is kept of, all beside each other (gp_plugin_prepare_modules): whoever
// will ask for many rows one after another says so first. How many were built.
NODUS_HEADLESS_API int32_t nodus_headless_prepare_plugin_sources(const char* const* source_paths, int32_t count, const char* nodus_root);
// the narrow native half used by strict product adopters: product validation
// and source generation happen before this call; registration still goes
// through the same PluginLoader/ToolRegistry authority as every other row.
NODUS_HEADLESS_API int32_t nodus_headless_build_plugin_source(
    const char* source_path, const char* nodus_root,
    const char* module_library_root,
    char* out_tool_id, int32_t out_tool_id_cap);
// Generate the ordinary row wrapper for a NODUS BUFFER ABI descriptor and its native library (the artifact importer's
// gp_artifact_import_buffer_abi, the same call the Turing product adopter makes). The wrapper is written to
// <module_library_root>/source/tools/<stem>.cpp and its path returned; nodus_headless_build_plugin_source then builds
// and loads it. A compiled table (its rows' LLVM joined into one library, research case 6393486c) is adopted this way.
NODUS_HEADLESS_API int32_t nodus_headless_import_buffer_abi(
    const char* descriptor_path, const char* artifact_path,
    const char* module_library_root,
    char* out_wrapper_path, int32_t out_wrapper_path_cap);
NODUS_HEADLESS_API int32_t nodus_headless_compile_turing_row(
    const char* python_executable, const char* request_json,
    const char* turing_root, const char* product_dir,
    const char* nodus_root, const char* module_library_root,
    GP_TuringProductAdoptionReport* report,
    char* out_tool_id, int32_t out_tool_id_cap,
    char* out_staged_source, int32_t out_staged_source_cap);
NODUS_HEADLESS_API uint64_t nodus_headless_tensor_create(
    int32_t dtype, int32_t rank, const uint64_t* shape);
NODUS_HEADLESS_API int64_t nodus_headless_tensor_write(
    uint64_t handle, uint64_t byte_offset, const void* src, uint64_t byte_count);
NODUS_HEADLESS_API int64_t nodus_headless_tensor_read(
    uint64_t handle, uint64_t byte_offset, void* dst, uint64_t byte_count);
NODUS_HEADLESS_API int32_t nodus_headless_tensor_describe(
    uint64_t handle, NodusTensorDesc* out_desc);
NODUS_HEADLESS_API void nodus_headless_tensor_destroy(uint64_t handle);

// Named external ports: the opaque black-box boundary. Each port is bound to
// one module's tool row and rides the same table-edge transport
// (gp_table_edge_publish/consume) that real graph edges use internally --
// declaring a port creates (or reuses) a table edge for that row, configures
// it as a `token_bytes`-byte-per-sample opaque FIFO (nodus's edge transport
// is fixed-shape and typed, configured once before use -- every push/pull on
// this port must be exactly `token_bytes` bytes), and registers this runtime
// as a reader/writer on it. Returns 1 on success.
NODUS_HEADLESS_API int32_t nodus_headless_declare_input_port(NodusHeadlessGraph* g, const char* name, int32_t module_idx, int32_t row_idx, int32_t token_bytes);
NODUS_HEADLESS_API int32_t nodus_headless_declare_output_port(NodusHeadlessGraph* g, const char* name, int32_t module_idx, int32_t row_idx, int32_t token_bytes);
NODUS_HEADLESS_API int32_t nodus_headless_declare_input_port_ex(
    NodusHeadlessGraph* g, const char* name, int32_t module_idx,
    int32_t contact_idx, const NodusHeadlessFifoConfig* config);
NODUS_HEADLESS_API int32_t nodus_headless_declare_output_port_ex(
    NodusHeadlessGraph* g, const char* name, int32_t module_idx,
    int32_t contact_idx, const NodusHeadlessFifoConfig* config,
    int32_t start_at_head);
NODUS_HEADLESS_API int32_t nodus_headless_push_token(NodusHeadlessGraph* g, const char* port_name, const void* bytes, size_t len);
NODUS_HEADLESS_API int32_t nodus_headless_push_token_ex(
    NodusHeadlessGraph* g, const char* port_name, const void* bytes, size_t len,
    NodusHeadlessPublishResult* out_result);
// Native source rows may publish onto a declared output using the same edge
// Explicit process-owned PA consumer. Blocking raw stereo s16le/48000 stdin
// until EOF; starts a device only when invoked. Run in its own process because
// the current headless scheduler has process-global canvas ownership.
// device_id=0 selects SDL's default playback device. No network listener.
NODUS_HEADLESS_API int32_t nodus_headless_pcm_playback_stdin(uint32_t device_id);

// Native source rows may publish onto a declared output using the same edge
// transport. Declare/configure all ports before launching persistent workers.
NODUS_HEADLESS_API int32_t nodus_headless_publish_output_token(
    NodusHeadlessGraph* g, const char* port_name, const void* bytes, size_t len,
    NodusHeadlessPublishResult* out_result);
NODUS_HEADLESS_API int32_t nodus_headless_pull_token(NodusHeadlessGraph* g, const char* port_name, void* out_bytes, size_t cap, size_t* out_written);
// Canvas ports (canvas_abi.h GP_CANVAS_PORT_*): the canvas's own boundary, contacts of its ROOT module, saved with the
// canvas. declare returns the port's ROOT contact (draw an edge to or from (root module, contact)), or -1.
// direction 0 = OUT (an inside edge ends there; consume reads it), 1 = IN (publish writes it; an inside edge starts there),
// 2 = HOOK (include/canvas_hook.h: requests on the edges that end there, results on the edge that starts there, served by
// nodus_headless_step after each tick with the canvas operators).
NODUS_HEADLESS_API int32_t nodus_headless_declare_canvas_port(NodusHeadlessGraph* g, const char* name, int32_t direction,
                                                               int32_t up);
NODUS_HEADLESS_API int32_t nodus_headless_canvas_root_module(NodusHeadlessGraph* g);
NODUS_HEADLESS_API int32_t nodus_headless_canvas_port_count(NodusHeadlessGraph* g);
// A row's saved state (ITool::serialize / deserialize; the canvas file's ROW_STATE record), at a quiescent boundary. A
// canvas row's (module_library/source/tools/canvas_row.cpp) is the canvas it holds. get reports the size in *out_size
// and returns 0 when `capacity` is too small.
NODUS_HEADLESS_API int32_t nodus_headless_get_row_state(NodusHeadlessGraph* g, int32_t module_idx, int32_t row,
                                                        uint8_t* out, size_t capacity, size_t* out_size);
NODUS_HEADLESS_API int32_t nodus_headless_set_row_state(NodusHeadlessGraph* g, int32_t module_idx, int32_t row,
                                                        const uint8_t* bytes, size_t size);
// The canvas mint (include/canvas_mint.h; owner 2026-12-04): every canvas's multisize tensor mint, made on first use.
// The ids are the canvas row's and tensor_mint's plugin ids, already registered. canvas_mint returns its table ("canvas
// mint"), making it the first time. supply lends blanks of exactly one size: in that size's class table it finds the
// mint row of the size (or pushes one, sized by the class defaults) and a blank port of it not yet lent, declares a
// nested canvas port "supply<n>" fed by it, and draws the edge from the mint table's row port to (module, contact).
// drain draws the edge from (module, contact) to the mint's "returned" port, which takes any size. Both return the
// edge's index, or -1. At a quiescent boundary. learner_id (mint_learner's plugin id, or null for none) is used when the
// mint is made: the learner then takes the sizes no class holds and asks, through the nested canvas's hook port
// "hooks", for a mint row of each.
NODUS_HEADLESS_API int32_t nodus_headless_canvas_mint(NodusHeadlessGraph* g, const char* canvas_row_id, const char* mint_id,
                                                      const char* learner_id);
NODUS_HEADLESS_API int32_t nodus_headless_canvas_mint_supply(NodusHeadlessGraph* g, const char* canvas_row_id,
                                                             const char* mint_id, const char* learner_id, int32_t module,
                                                             int32_t contact, int32_t dtype, uint32_t rank,
                                                             const uint64_t* shape);
NODUS_HEADLESS_API int32_t nodus_headless_canvas_mint_drain(NodusHeadlessGraph* g, const char* canvas_row_id,
                                                            const char* mint_id, const char* learner_id, int32_t module,
                                                            int32_t contact);
// The canvas a row holds (a canvas row's; gp_canvas_row_nested_canvas), owned by the row, or null. At a quiescent
// boundary; call again after changing it, and the row takes up the canvas ports declared since.
NODUS_HEADLESS_API NodusHeadlessGraph* nodus_headless_row_canvas(NodusHeadlessGraph* g, int32_t module_idx, int32_t row);
// A canvas knows its place in the tree once its holder hands it out (nodus_headless_row_canvas): its parent canvas and
// the row holding it. A canvas with no parent is the top of its tree. parent returns null at the top; module and row
// may be null.
NODUS_HEADLESS_API NodusHeadlessGraph* nodus_headless_canvas_parent(NodusHeadlessGraph* g, int32_t* out_module,
                                                                     int32_t* out_row);
// One direct wire between row ports on two canvases of the same tree: `from` (module, contact) writes, `to` (module,
// contact) reads, both straight on one FIFO that the top of the tree owns. No canvas port is declared and no holder
// row relays it; the canvases between them never see it. *fifo configures it (CPU only). `name` is unused. At a
// quiescent boundary. Row ports only (a plugin row's or a canvas row's), not Input/Output rows. Not saved with the
// canvas: whoever builds the tree wires it again. Returns the wire's number in its tree (for the wire calls below), or -1 (error says
// why).
// A direct wire unplugged and plugged back (a cable pulled and reseated): unplugging unbinds both ends, so the writer's
// port is no longer connected and the reader reads nothing; plugged back, the wire starts empty. `tree` is any canvas of the
// tree. 1 on success; connected is 1 when plugged, 0 unplugged, -1 no such wire.
NODUS_HEADLESS_API int32_t nodus_headless_set_wire_plugged(NodusHeadlessGraph* tree, int32_t wire, int32_t plugged);
NODUS_HEADLESS_API int32_t nodus_headless_wire_plugged(NodusHeadlessGraph* tree, int32_t wire);
// Edge On-Change for a direct wire (as nodus_headless_set_edge_on_change for a canvas edge): an unchanged send does not
// advance it. 1 on success.
NODUS_HEADLESS_API int32_t nodus_headless_set_wire_on_change(NodusHeadlessGraph* tree, int32_t wire, int32_t on);
// A cable's whole contract (NodusCableContract), read from or put on a canvas edge or a direct wire. Putting a contract
// whose FIFO differs from the wire's makes a fresh FIFO (what was on the old one is lost, as a cable swapped): at a
// quiescent boundary. A canvas edge refuses plugged 0; a direct wire refuses a delay. 1 on success.
NODUS_HEADLESS_API int32_t nodus_headless_get_edge_contract(NodusHeadlessGraph* g, int32_t canvas_edge_idx,
                                                            NodusCableContract* out_contract);
NODUS_HEADLESS_API int32_t nodus_headless_set_edge_contract(NodusHeadlessGraph* g, int32_t canvas_edge_idx,
                                                            const NodusCableContract* contract);
// The tree's wires between canvases (direct and joined), for finding a cable by its ends: how many, and one's ends
// (canvas, table, contact each). Any out may be null. 1 on success.
NODUS_HEADLESS_API int32_t nodus_headless_wire_count(NodusHeadlessGraph* tree);
NODUS_HEADLESS_API int32_t nodus_headless_wire_ends(NodusHeadlessGraph* tree, int32_t wire, NodusHeadlessGraph** out_from,
                                                    int32_t* out_from_module, int32_t* out_from_contact,
                                                    NodusHeadlessGraph** out_to, int32_t* out_to_module,
                                                    int32_t* out_to_contact);
NODUS_HEADLESS_API int32_t nodus_headless_get_wire_contract(NodusHeadlessGraph* tree, int32_t wire,
                                                            NodusCableContract* out_contract);
NODUS_HEADLESS_API int32_t nodus_headless_set_wire_contract(NodusHeadlessGraph* tree, int32_t wire,
                                                            const NodusCableContract* contract);
// A logical path is an explicit set of directed cable segments, including
// branches, nested canvas edges and direct cross-canvas wires. For a wire,
// canvas is the tree root; for an edge it is the owning canvas.
// -2 leaves an execution mode alone; -1 restores the inherited mode.
// -1 leaves keep or input_empty alone. No payload schema changes.
typedef struct NodusPathSegmentPolicy {
    NodusHeadlessGraph* canvas;
    int32_t index;
    int32_t wire;
    int32_t keep;
    int32_t input_empty;
    int32_t source_exec;
    int32_t target_exec;
} NodusPathSegmentPolicy;
// Apply at a quiescent graph boundary, before starting workers or after
// they have joined. The caller selects the route and can supply another
// policy for the same segments to switch modes. Conflicting requests and
// invalid segments are refused before any changes. Tensor wheels require
// the usual Returns row at their receiving table.
// The whole tree's run modes and edge and port contracts as one numeric record (graph_policy.h): read, set, put on
// trial, confirm or undo. The same record a SetGraphPolicy hook request carries, for a host between ticks. The answer is
// a Receipt, and for `current` the policy record after it. Returns the answer's bytes, 0 when it cannot run here (from a
// row, or while the graph's own clock runs). `out` must hold a Receipt; a larger answer than `capacity` is not written
// past it: call again with the returned size.
NODUS_HEADLESS_API int64_t nodus_headless_graph_policy(NodusHeadlessGraph* tree, const void* policy, int64_t bytes,
                                                       void* out, int64_t capacity);
NODUS_HEADLESS_API int32_t nodus_headless_apply_path_policy(
    NodusHeadlessGraph* tree, const NodusPathSegmentPolicy* segments, int32_t count);
// A contract as text, every setting named: "bytes 8 slots 4 keep 0 type 3 layout 2 dtype 16 backend cpu delay 0
// on_change 0 sparse 0 accumulate 0 threshold 0 order 0 plugged 1 medium fiber". Returns the characters written (without
// the terminator), or -1 when `capacity` is short.
NODUS_HEADLESS_API int32_t nodus_cable_contract_format(const NodusCableContract* contract, char* out, int32_t capacity);
// Read named settings into *contract (the rest stay as they were), marking each in `given`. A name it does not know, a
// value out of range or keep above slots is refused, with the reason in `error`. 1 on success.
NODUS_HEADLESS_API int32_t nodus_cable_contract_parse(const char* text, NodusCableContract* contract, char* error,
                                                      int32_t error_capacity);
NODUS_HEADLESS_API int32_t nodus_headless_connect_across(NodusHeadlessGraph* from, int32_t from_module,
                                                          int32_t from_contact, NodusHeadlessGraph* to,
                                                          int32_t to_module, int32_t to_contact, const char* name,
                                                          const NodusHeadlessFifoConfig* fifo, char* error,
                                                          int32_t error_capacity);
NODUS_HEADLESS_API int32_t nodus_headless_canvas_port_at(NodusHeadlessGraph* g, int32_t ordinal, char* out_name,
                                                          int32_t out_name_capacity, int32_t* out_direction,
                                                          int32_t* out_contact, int32_t* out_up);
NODUS_HEADLESS_API int32_t nodus_headless_canvas_port_consume(NodusHeadlessGraph* g, const char* name, void* out_bytes,
                                                               size_t cap, size_t* out_written);
// 1 when the canvas port's edge carries AbstractTensor handles, 0 raw tokens (scalars), -1 no such port or edge.
NODUS_HEADLESS_API int32_t nodus_headless_canvas_port_carries_tensors(NodusHeadlessGraph* g, const char* name);
NODUS_HEADLESS_API int32_t nodus_headless_canvas_port_publish(NodusHeadlessGraph* g, const char* name, const void* bytes,
                                                               size_t len);
NODUS_HEADLESS_API int32_t nodus_headless_get_port_fifo_config(
    NodusHeadlessGraph* g, const char* port_name, int32_t is_output,
    NodusHeadlessFifoConfig* out_config);
// Deterministic name-sorted enumeration of process-local named ports. The
// endpoint and start policy come from the same binding used for transport;
// FIFO values are read from the live table edge.
NODUS_HEADLESS_API int32_t nodus_headless_get_port_count(
    NodusHeadlessGraph* g, int32_t is_output);
NODUS_HEADLESS_API int32_t nodus_headless_get_port_at(
    NodusHeadlessGraph* g, int32_t is_output, int32_t ordinal,
    char* out_name, int32_t out_name_capacity,
    int32_t* out_module_idx, int32_t* out_contact_idx,
    int32_t* out_start_at_head, NodusHeadlessFifoConfig* out_config);
NODUS_HEADLESS_API int32_t nodus_headless_get_port_unread(
    NodusHeadlessGraph* g, const char* port_name, int32_t is_output,
    int32_t* out_unread);

// Contract ports: a canvas-owned loopback-socket transport for a contract
// negotiator pair. The negotiator and its `<prefix>.market` / `<prefix>.worker`
// plugin rows are process-owned (contract_negotiator_registry.h); the canvas
// owns the result edge between the rows and a 127.0.0.1 listener. Hosts
// (Hello role 1) and engines (Hello role 2) that connect and say Hello are
// bound to that negotiator inside nodus_headless_step. Persisted by
// nodus_headless_save_file (CONTRACT_PORT trailer record) and re-declared live
// by nodus_headless_load_file. A peer whose socket closed is removed from the
// negotiator at the next step (ContractNegotiator::remove_engine/remove_host), so
// its id can connect again.
//
// Create the process-owned pair (market/worker rows) so a caller that cannot
// reach the C++ registry (e.g. Python) can bind plugin rows by prefix.
// Idempotent; returns 1 on success.
NODUS_HEADLESS_API int32_t nodus_headless_acquire_contract_pair(const char* prefix, int32_t capacity);
// Same, with the loan length in market turns (>0; the plain function uses 60). A
// loan that outlives its length is re-offered, so a prefix carrying a compile host
// needs loan_ticks >= market rate x the longest compile it accepts. Acquiring an
// existing prefix with a DIFFERENT loan length returns 0 (the same length is the
// normal shared acquire).
NODUS_HEADLESS_API int32_t nodus_headless_acquire_contract_pair_with_loan(const char* prefix, int32_t capacity, uint64_t loan_ticks);
// Loan length of an acquired pair; 0 if the prefix is unknown.
NODUS_HEADLESS_API uint64_t nodus_headless_contract_pair_loan_ticks(const char* prefix);
// Detaches every compile host of the prefix first, then unregister and destroy the process-owned pair; 1 if it existed. Only call
// after every graph that bound its rows or declared a contract port on it has
// been destroyed (a reload in the same process needs this, because a
// negotiator that already holds contracts refuses a new result transport).
NODUS_HEADLESS_API int32_t nodus_headless_release_contract_pair(const char* prefix);
// Compile host (include/turing_compile_host_tool.h) attached to the negotiator
// of an acquired pair; its Peer is added to that negotiator, so the existing
// `<prefix>.market` row drives it on the lane that steps the canvas. Only the
// compile wait runs on the host's single worker thread. Returns 1 on success; 0
// (the ABI reports failure by return value only) when the prefix has no acquired
// pair, host_id is 0, a host with that id is already attached to the prefix, or
// any string argument is NULL/empty. After a detach the same id may be attached
// again. adopt != 0 adopts the product on the lane after a compile.
NODUS_HEADLESS_API int32_t nodus_headless_attach_compile_host(
    const char* prefix, uint64_t host_id, const char* python_executable,
    const char* nodus_root, const char* turing_root, const char* module_library_root,
    const char* jobs_dir, int32_t adopt);
// Cancels a running job (the host's cancel path), joins its thread, destroys the
// host before returning. 1 if a host was attached.
NODUS_HEADLESS_API int32_t nodus_headless_detach_compile_host(const char* prefix, uint64_t host_id);
// out5 = {accepted, completed, refused, acknowledged, in_flight}; 0 if not attached.
NODUS_HEADLESS_API int32_t nodus_headless_compile_host_stats(
    const char* prefix, uint64_t host_id, uint64_t* out5);
// Cron tool (include/cron_tool.h) attached to the negotiator of an acquired pair as an
// ENGINE: its Producer is added to that negotiator, so the existing `<prefix>.worker`
// row asks it for due work on the lane that steps the canvas, and any host on the
// prefix performs the task. jobs_dir holds cron.table (the schedule, read here),
// cron.ledger, cron.log and one <contract id>.request.json per run. Returns 1 on
// success; 0 when the prefix has no acquired pair, engine_id is 0 or already an engine
// of the prefix, jobs_dir is NULL/empty, or the table is missing or malformed (the
// reason is then the last line of <jobs_dir>/cron.log when that file can be written).
NODUS_HEADLESS_API int32_t nodus_headless_attach_cron(
    const char* prefix, uint64_t engine_id, const char* jobs_dir);
// Removes the engine from the negotiator and destroys the tool. A run that is out
// stays recorded as started in the ledger and is reasoned about at the next attach.
NODUS_HEADLESS_API int32_t nodus_headless_detach_cron(const char* prefix, uint64_t engine_id);
// out8 = {fired, finished, skipped, interrupted, tasks, gap_seconds, in_flight, last_status}.
NODUS_HEADLESS_API int32_t nodus_headless_cron_stats(
    const char* prefix, uint64_t engine_id, uint64_t* out8);
// Declare a contract port on a configured result edge (token_bytes ==
// sizeof(Result), type 0x534A5231, layout 2, dtype 8, top_k 0). listen_port 0
// picks an ephemeral loopback port. Returns the bound port (>0), or 0 when the
// prefix is empty/contains whitespace, capacity <= 0, the edge is not attached
// and configured, the prefix or edge is already declared, the transport cannot
// be bound, or listening fails.
NODUS_HEADLESS_API int32_t nodus_headless_declare_contract_port(
    NodusHeadlessGraph* g, const char* prefix, int32_t capacity,
    int32_t edge_id, int32_t listen_port);
// Returns 1 if `prefix` is declared; any out pointer may be NULL.
NODUS_HEADLESS_API int32_t nodus_headless_get_contract_port(
    NodusHeadlessGraph* g, const char* prefix, int32_t* out_listen_port,
    int32_t* out_hosts, int32_t* out_engines);
// Declaration-order enumeration of contract ports.
NODUS_HEADLESS_API int32_t nodus_headless_get_contract_port_count(NodusHeadlessGraph* g);
NODUS_HEADLESS_API int32_t nodus_headless_get_contract_port_at(
    NodusHeadlessGraph* g, int32_t ordinal, char* out_prefix, int32_t cap,
    int32_t* out_capacity, int32_t* out_edge_idx, int32_t* out_listen_port);

// Scheduler-produced scalar stack inspection. Snapshot rows exist for native
// StackDisplay rows. These calls are read-only and must follow a completed
// headless step; they do not persist or restore runtime stack state.
NODUS_HEADLESS_API int32_t nodus_headless_get_stack_snapshot(
    NodusHeadlessGraph* g, int32_t module_idx, int32_t row_idx,
    float* out_values, int32_t capacity, int32_t* out_count);
NODUS_HEADLESS_API int32_t nodus_headless_get_stack_snapshot_meta(
    NodusHeadlessGraph* g, int32_t module_idx, int32_t row_idx,
    int32_t* out_type_ids, int32_t* out_element_bytes,
    int32_t capacity, int32_t* out_count);
NODUS_HEADLESS_API int32_t nodus_headless_get_stack_tail(
    NodusHeadlessGraph* g, int32_t module_idx,
    float* out_values, int32_t capacity, int32_t* out_count);

// Scheduling. Both drive the real ThreadManager frontier via gp_canvas_step
// -- never a hand-written per-tool tick loop.
NODUS_HEADLESS_API int32_t nodus_headless_step(NodusHeadlessGraph* g, double dt);
// Wall-time counters remain disabled until enabled for this canvas.
NODUS_HEADLESS_API int32_t nodus_headless_set_module_timing_enabled(NodusHeadlessGraph* g, int32_t enabled);
NODUS_HEADLESS_API int32_t nodus_headless_get_module_timing(NodusHeadlessGraph* g, int32_t module,
    uint64_t* run_count, double* total_wall_seconds);
// Optional interactive diagnostics. Begin before loading/starting the top graph, using a unique run id.
// Native stepped execution and the graph's own clock copy timing snapshots at their normal boundaries.
// A diagnostic thread updates the existing HOUSE_RUN_GRAPH page until finish after execution stops.
// No additional graph ticks are performed for diagnostics.
// A missing finish leaves the last partial checkpoint in the page. Finish with 0 records an incomplete session.
NODUS_HEADLESS_API int32_t nodus_headless_graph_report_begin(NodusHeadlessGraph* g, const char* path,
    const char* run_id, const char* label);
NODUS_HEADLESS_API int32_t nodus_headless_graph_report_finish(NodusHeadlessGraph* g, int32_t complete);
// The edge meter over a whole tree (canvas_hook.h MeterEdges is the same request on the top's hook port): every edge
// and wire is listened to for the next `ticks` ticks, then it stops by itself; 0 stops now. The graph report writes
// the readings as its own page entry, `name`. Off, it costs a publish one load and a tick nothing. At a quiescent
// boundary of the top canvas. Returns the paths listened to, or -1.
NODUS_HEADLESS_API int32_t nodus_headless_meter_edges(NodusHeadlessGraph* top, int32_t ticks, const char* name);
// The bytes a timing request with readings (canvas_hook.h timing_request) is answered with, for whoever steps the top
// canvas himself and needs no hook port of its own. At a quiescent boundary, never from a row. Returns their size, of which
// at most `capacity` are written; 0 while a Free table is in the middle of a tick: ask again after the next.
NODUS_HEADLESS_API int64_t nodus_headless_timing_reading(NodusHeadlessGraph* top, void* out, int64_t capacity);
NODUS_HEADLESS_API int32_t nodus_headless_run_to_quiescence(NodusHeadlessGraph* g, double dt, int32_t max_ticks);

// The graph's own clock. Only the top of a tree has one (a nested canvas runs on its holder row's ticks).
// Started, the runtime ticks the canvas on its own thread every `period_s`, handing each tick the real time
// since the last one, capped at `max_dt_s`. It submits a tick only when the previous one has completed, so
// ticks never pile up: a slow tick makes the next one's dt longer, it never queues a backlog. Hook ports and
// contract ports are served at each boundary, as nodus_headless_step serves them.
// While the clock runs, nodus_headless_step and nodus_headless_run_to_quiescence refuse (return 0): nothing
// outside the runtime advances the graph. Callers put input on ports and take output off them.
// start returns 0 on a nested canvas, a bad period, or a clock already running.
NODUS_HEADLESS_API int32_t nodus_headless_clock_start(NodusHeadlessGraph* g, double period_s, double max_dt_s);
NODUS_HEADLESS_API int32_t nodus_headless_clock_stop(NodusHeadlessGraph* g);
// Ticks the clock has completed since it started (0 if it never ran).
NODUS_HEADLESS_API uint64_t nodus_headless_clock_ticks(const NodusHeadlessGraph* g);

// The graph runs itself at `rate_hz` on Nodus's own threads: the same clock as above (period 1/rate_hz, each tick
// handed the real time since the last, capped at 4 periods or 50 ms, whichever is longer), submitted through the same
// ThreadManager path the full version's sim clock uses, so tables in Free mode run free as there. While it runs the
// shell only pushes and pulls port tokens (safe from another thread) and nodus_headless_step refuses.
// start returns 0 on a nested canvas, a non-positive rate, or when already running. stop joins and returns 1 (0 if
// not running). running is 1 between a successful start and stop.
NODUS_HEADLESS_API int32_t nodus_headless_run_start(NodusHeadlessGraph* g, double rate_hz);
NODUS_HEADLESS_API int32_t nodus_headless_run_stop(NodusHeadlessGraph* g);
NODUS_HEADLESS_API int32_t nodus_headless_running(NodusHeadlessGraph* g);
NODUS_HEADLESS_API int32_t nodus_headless_is_quiescent(const NodusHeadlessGraph* g);

// Step census: every nodus_headless_step since the process started, process-wide.
//   calls     steps taken by anyone
//   dt_sum    the dt they handed the graph, summed
//   in_rows   steps on a table thread except a canvas row forwarding its own tick once to its child
// Set NODUS_STEP_GUARD=1 to log each in-row step to stderr; =2 to also abort on it.
typedef struct NodusHeadlessStepCensus {
    uint64_t calls;
    double dt_sum;
    uint64_t in_rows;
    uint64_t runtimes_live;   // graph runtimes alive now: each is its own ThreadManager with its own threads
    uint64_t runtimes_made;   // graph runtimes created since the process started
} NodusHeadlessStepCensus;
NODUS_HEADLESS_API void nodus_headless_step_census(NodusHeadlessStepCensus* out);

// Event polling. Events are queued internally as they occur and drained
// here explicitly -- never delivered via a direct callback from the
// scheduler thread, so Python callers never need to acquire the GIL from a
// nodus-owned thread. Returns the number of events written into `out`
// (up to `capacity`).
NODUS_HEADLESS_API int32_t nodus_headless_poll_events(NodusHeadlessGraph* g, NodusHeadlessEvent* out, int32_t capacity);

// Mesh crypto (src/headless/nodus_mesh_crypto.cpp, on the pinned OpenSSL): the hybrid post-quantum signing and sealing
// behind the mesh rows (module_library/source/tools/mesh_{seal,sign,verify,open}.cpp) and the key operators
// (tools/mesh_keys). The node's keys are the folder NODUS_MESH_KEYS names. nodus_mesh_available is 0 in a build without
// the pinned OpenSSL, and every call then refuses.
#define NODUS_MESH_SEAL 1     // "NRS1" readers + snapshot -> "NMC1" sealed (or "NMC0" public)
#define NODUS_MESH_SIGN 2     // body -> "NMS2" envelope
#define NODUS_MESH_VERIFY 3   // envelope -> "NMV1" (a rotation or force record is applied instead, and yields nothing)
#define NODUS_MESH_OPEN 4     // "NMV1" -> "NMO1" (readable or not)
NODUS_HEADLESS_API int32_t nodus_mesh_available(void);
// The most bytes `op` can write for this input: the caller sizes its buffer with it (the caller owns the memory).
NODUS_HEADLESS_API uint64_t nodus_mesh_bound(int32_t op, const uint8_t* in, size_t n);
// 1: done, `written` bytes in `out` (0 when nothing goes on: a record applied); 0: refused.
NODUS_HEADLESS_API int32_t nodus_mesh_row(int32_t op, const uint8_t* in, size_t n, uint8_t* out, size_t cap, size_t* written);
// An operator command (keygen, root-keygen, rotate, force, accept; tools/mesh_keys prints the usage): 1 done, 0 refused;
// what it did, or why not, in `report`.
NODUS_HEADLESS_API int32_t nodus_mesh_operator(int32_t argc, const char* const* argv, char* report, size_t cap);

// A cable the graph's own description declares (a house names its machines' cables; nobody outside the graph lays
// them), as a port pair: "<place>.<row>:<port> > <place>.<row>:<port>", producer first, each port a row port's declared
// name (or index), as gp_canvas_resolve_port_pair's. A place is a path of table labels separated by '|': every segment
// but the last a table holding a canvas row (the canvas it holds is the next step), the last the table itself. The first
// segment is a table of `tree`, or, when `tree` has none of that name, the one table of that name anywhere in the tree.
// Ends on one canvas make a canvas edge; ends on two canvases of the tree a direct wire. `contract` is the cable's
// whole contract as text (nodus_cable_contract_parse; bytes and slots at least). Medium "invisible" is a cable that
// exists and carries but is never drawn: the many private edges of a faculty held in one place, never a machine's own
// cable. Medium "stack" is a stack cable: "<table>.stack:out > <table>.stack:in", the stack itself running from one table
// to the next; it is no FIFO and lays nothing (*out_kind 2, returns 0). At a quiescent boundary. Returns the canvas
// edge's index or the tree wire's number, with *out_kind 0 for an edge and 1 for a wire; -1 with the reason in `error`.
NODUS_HEADLESS_API int32_t nodus_headless_lay_cable(NodusHeadlessGraph* tree, const char* pair, const char* contract,
                                                    int32_t* out_kind, char* error, int32_t error_capacity);
// A table's identity: the name it answers to, unique in its tree (no two tables of one canvas share one; a place by an
// identity two canvases' tables share finds none). Cables name it as the place "@<identity>", so tables of one label (the
// chairs around a table) are each their own place. Without '|', '>', ':' or '@'. Returns 1, or 0 when refused.
NODUS_HEADLESS_API int32_t nodus_headless_set_module_identity(NodusHeadlessGraph* g, int32_t module, const char* identity);
// Give the table the identity it asks for, or, when another table of its tree (from the top canvas down) already
// answers to it, the first free "<identity>#2", "#3"... An identity names one table in the tree, so a clash is renamed,
// never refused. The identity given is written to out (its length returned), or 0 on a refusal (no table, an identity
// holding '|', '>', ':' or '@').
NODUS_HEADLESS_API int32_t nodus_headless_claim_module_identity(NodusHeadlessGraph* g, int32_t module, const char* identity,
                                                                char* out, int32_t capacity);
// A table's identity, written to `out`; returns its length, or -1 when it has none.
NODUS_HEADLESS_API int32_t nodus_headless_module_identity(NodusHeadlessGraph* g, int32_t module, char* out,
                                                          int32_t capacity);
// The table at a place (a path as nodus_headless_lay_cable's, or "@<identity>") and the canvas holding it, or -1.
NODUS_HEADLESS_API int32_t nodus_headless_find_place(NodusHeadlessGraph* tree, const char* place,
                                                     NodusHeadlessGraph** out_canvas);
// The place of a table: "@<identity>" when it has one, else, from its tree's top, the labels of the tables holding each
// canvas down to it, then its own, '|'-separated (the inverse of nodus_headless_find_place). Returns the length written (without the NUL), or -1.
NODUS_HEADLESS_API int32_t nodus_headless_place_of(NodusHeadlessGraph* g, int32_t module, char* out, int32_t capacity);

// A cable between two canvases, however they are nested: the output contact (from_module, from_contact) of a table in
// `from` and the input contact (to_module, to_contact) of a table in `to` share one FIFO. Each canvas holds the edge at
// its own end; neither canvas between them holds anything. Returns 1, or 0.
NODUS_HEADLESS_API int32_t nodus_headless_join(NodusHeadlessGraph* from, int32_t from_module, int32_t from_contact,
                                               NodusHeadlessGraph* to, int32_t to_module, int32_t to_contact,
                                               const NodusHeadlessFifoConfig* config);
// nodus_headless_join, kept as a wire of the tree: its index for nodus_headless_get/set_wire_contract (a joined wire
// stays seated), or -1. Both canvases must be of one tree.
NODUS_HEADLESS_API int32_t nodus_headless_join_wire(NodusHeadlessGraph* from, int32_t from_module, int32_t from_contact,
                                                    NodusHeadlessGraph* to, int32_t to_module, int32_t to_contact,
                                                    const NodusHeadlessFifoConfig* config);

#ifdef __cplusplus
}
#endif
