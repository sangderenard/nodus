// canvas_row: a table row that holds a whole canvas (docs/MESH_CANVAS_UP_PORTS_2026-11-21.md, stage 3). Owner,
// 2026-11-21: "compartmentalize the canvas in a table, don't use mandated global namespace just nest it".
//
// The row owns its canvas outright: a nested graph with its own scheduler, its own tables and its own sim frame count
// (ThreadManager::TickRequest::canvas, GP_TableContext::owner_canvas). It has one of two roles.
//
// Host: the canvas runs here. Its declared ports are the row's ports, in declaration order: an IN canvas port is a row
// Argument port (into the row, on into the canvas), an OUT canvas port a row Return port. Owner, 2026-11-21: "the top
// level gives a tick to a table gives a tick to a row so the contained canvas receives a tick and can respect it or
// free run". Each execution moves what waits on the row's Argument ports into the canvas, gives the canvas the row's
// tick (ToolStackContext::dt / tick_id) -- its tables step on it, or free-run on their own workers where their exec
// mode is Free -- and moves what reached its OUT ports onto the row's Return ports while their edges can take it.
// Nothing is dropped: a token the canvas refuses is held by the row and offered again next execution, and the row
// reads no more from that port until it is taken. With a publish interval, every that many executions the row also
// puts the canvas's snapshot on one more Return port, "state", for the mesh: only the node that runs a canvas writes it.
//
// Replica: another node's canvas, read only. The row never steps it. Its one port is an Argument port "state"; each
// snapshot that arrives there replaces the replica. Owner, 2026-11-21: "by having the canvas state we should collect
// also any meta edges supplying traffic metrics": a snapshot is the canvas file and every meta group's records, and the
// replica's meta groups carry those records (gp_table_meta_append_records), so every reader of a meta edge sees the
// writer's traffic.
//
// The mesh, secured (docs/MESH_CANVAS_UP_PORTS_2026-11-21.md, stages 3-4; the mesh rows on src/headless/nodus_mesh_crypto.cpp).
// A host in mesh mode names its readers (node kids, public): it puts "NRS1" | n | reader kids | snapshot on "state",
// and the rows above it seal (to those readers; none = public) and sign (with the node's keys) on its way out. A
// replica names its one writer (a kid) and takes what the verify and open rows hand it, "NMO1" | writer | generation |
// readable | snapshot: only that writer, and only a later generation than the last one taken -- one writer per canvas,
// no replays. A replica that is no reader of the canvas learns only that its writer exists and its generation. A
// replica with no writer named takes plain snapshots, unsigned (the unsecured mesh of mesh_replica_test).
//
// The row's saved state (serialize/deserialize, the canvas file's ROW_STATE record) is its role, its publish interval,
// its mesh settings (readers, or the writer and the last generation taken), the snapshot it holds and every token in
// its custody (review f1a3eb8f: a token taken from one side and not yet handed to the other survives a save and reload,
// exactly once), so a table's canvas rows are saved inside the canvas that holds the table. Tokens still in an edge's
// FIFO are the edge's, and a canvas save does not keep FIFO contents.
// The source is module_library/source/tools/canvas_row.cpp.
#pragma once

#include "tool_api.h"

#include <cstdint>
#include <string>
#include <cstring>
#include <vector>

struct NodusHeadlessGraph;

namespace nodus::canvas_row {

inline constexpr const char* kCanvasRowToolId = "nodus.canvas_row";

enum class CanvasRowRole : uint32_t { Host = 0, Replica = 1 };

class CanvasRow : public ITool {
public:
    CanvasRow();
    ~CanvasRow() override;

    const char* id_cstr() const noexcept override { return kCanvasRowToolId; }
    const char* name_cstr() const noexcept override { return "Canvas row"; }
    void initialize(const ToolInitContext& ctx) override;
    void shutdown() override;
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    void execute_stack(ToolStackContext& context) override;
    bool serialize(OutputArchive& out) const override;
    bool deserialize(InputArchive& in) override;
    int32_t row_port_count() const override;
    ToolRowPort row_port(int32_t index) const override;

    // The canvas it holds (null until a saved canvas is given to it).
    NodusHeadlessGraph* canvas() const { return canvas_; }
    // ITool::nested_canvas: a host canvas; canvas ports declared on it since are appended to the row's ports, in
    // declaration order, up to 63. Hook ports (GP_CANVAS_PORT_HOOK) are the canvas's own and never row ports. A row with a publish interval does not grow: its "state" port follows the canvas
    // ports, and growing would move it under its edge. A replica holds another node's canvas: null.
    void* nested_canvas() override;

private:
    struct Port {
        std::string name;
        bool into_canvas = false;           // canvas IN port: the row's Argument port
        bool tensor = false;                // its edge carries AbstractTensor handles (the token is a handle)
        int32_t contact = -1, edge = -1;     // the declared root contact and its current edge index (runtime only)
        std::vector<uint8_t> held;          // a token in the row's custody: taken from one side, not yet given to the
                                            // other (offered again next execution); saved with the row
    };
    // The held tokens, saved: per port a kind (0 none, 1 raw bytes, 2 tensor) and the token -- a tensor as its dtype,
    // shape and bytes, since a handle means nothing in another process. Restored after the canvas is adopted.
    bool write_held(std::vector<uint8_t>& out) const;   // false: a held tensor could not be saved whole
    bool restore_held(const std::vector<uint8_t>& held);
    // Snapshot: magic "NCS1", version 2, canvas byte count (u64), the canvas file's bytes; the files a save writes beside
    // it in <file>.modules/ (count u32; each: relative name length u32, name, byte count u64, bytes); meta group count
    // (u32), then per group its id (u64), its record count (u32) and those records (GP_META_RECORD_WORDS u64 each),
    // oldest first.
    std::vector<uint8_t> snapshot() const;
    bool adopt(const std::vector<uint8_t>& snapshot);
    void release();
    void host(ToolStackContext& context);
    size_t token_bytes(Port& port) const;
    void replicate(ToolStackContext& context);
    bool take(const std::vector<uint8_t>& arrived);

    CanvasRowRole role_ = CanvasRowRole::Host;
    uint32_t publish_every_ = 0;            // executions between snapshots on "state" (0 = none)
    uint64_t executions_ = 0;
    NodusHeadlessGraph* canvas_ = nullptr;
    std::vector<uint8_t> held_snapshot_;    // the snapshot as last given (a replica's state; a host's if it cannot save)
    uint64_t held_state_ = 0;               // a snapshot tensor the "state" edge refused, offered again
    std::vector<Port> ports_;
    int32_t ports_seen_ = 0;
    uint64_t ring_refused_ = 0;             // stacks the canvas could not take, or that came back unreadable
    // A canvas's ring ports are the stack's way in and out of the row (owner, 2026-12-18: the 8228's lobe into each
    // machine): IN "ring_in" takes the table's stack packed, OUT "ring_out" gives the canvas's stack back. Neither is a
    // row port.
    static bool is_ring_port(const char* name) {
        return std::strcmp(name, "ring_in") == 0 || std::strcmp(name, "ring_out") == 0;
    }                // host: canvas ports taken up so far (hook ports are seen, never row ports)
    bool mesh_ = false;                     // host: "state" carries "NRS1" (readers + snapshot) for the seal row
    std::vector<uint8_t> readers_;          // host: reader kids, 32 bytes each (none = public)
    std::vector<uint8_t> writer_;           // replica: the one writer's kid (32 bytes), or empty (unsecured)
    uint64_t last_generation_ = 0;          // replica: the generation last taken from that writer
    bool readable_ = false;                 // replica: the last snapshot taken could be opened here
};

}  // namespace nodus::canvas_row
