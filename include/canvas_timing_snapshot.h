#pragma once
// The read-only TimingSnapshot response, carried as owned U8 tensor bytes on a canvas hook.
// It contains no handles to graphs, tables, rows, or the scheduler. NHR1 precedes NHT1.
// Integers and doubles use the little-endian representation of the existing hook protocol.
#include "canvas_hook.h"

#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace nodus::canvas_hook {

inline constexpr uint32_t kTimingMagic = 0x3154484Eu; // "NHT1"
inline constexpr uint32_t kTimingVersion = 2;
enum TimingSnapshotFlag : uint32_t {
    timing_topology_partial = 1, // a nested canvas was busy and had never been read, or a declared topology record failed to copy
    timing_measurement_enabled = 2, // measurement enablement was requested for the observed subtree
    timing_clock = 8, // the graph's own tick count and the table that asked follow everything else (a request with row = 1)
    timing_kits = 16, // this instance's kits follow everything else (TimingKit)
    timing_copies = 32, // the copies of this whole instance follow the kits (TimingCopy)
    timing_units = 64, // the tables that stand for others, compiled into one row, follow the copies (TimingUnit)
    timing_loan = 256,  // which of the meter's loans the readings belong to ends the record (a request with row = 2)
    timing_fusing = 128, // the tables being compiled into one row follow the units (TimingFusing)
    timing_links = 512, // connected endpoints follow the optional loan (TimingLink)
    timing_readings = 4, // the edge meter's readings follow the wires (a request with b = 1, while the meter runs)
};
enum TimingTableFlag : uint32_t {
    timing_table_measured = 1,   // the scheduler supplied the run and total-wall-time counters
    timing_table_nested_unavailable = 2, // it holds a canvas that was in the middle of a tick and has no earlier reading
    timing_table_paused = 4,
    timing_table_supercanvas_member = 128, // one independent child of the root program stack
    timing_table_python = 16,   // an installed row runs through the Python interpreter
    timing_table_gpu_work = 64,  // a bound shader, GPU worker, or fused unit with declared GPU work
    timing_table_python_callout = 32,   // an installed native row declares Python execution
    timing_table_joinable = 8,   // its rows, source at hand, can be compiled into one row with others (graph_cluster.h)
    timing_table_capsule = 256,
    timing_table_capsule_dormant = 512,
    timing_table_capsule_waking = 1024,
    timing_table_capsule_failed = 2048,
};

struct TimingHeader {
    uint32_t magic = kTimingMagic, version = kTimingVersion;
    uint64_t monotonic_ns = 0;     // observation time from steady_clock, independent of game/shell time
    uint32_t canvases = 0, tables = 0, rows = 0, edges = 0, wires = 0, flags = 0;
};
static_assert(sizeof(TimingHeader) == 40);

// Canvas identifiers are snapshot-local ordinals (not pointers); parents use an earlier ordinal or -1 for the root.
struct TimingCanvas {
    int32_t parent_canvas = -1, parent_module = -1, parent_row = -1;
    uint32_t module_count = 0;
    uint64_t monotonic_ns = 0;     // when this canvas was read: one that was busy is given as it last was
};
static_assert(sizeof(TimingCanvas) == 24);

struct TimingTableHead {
    uint64_t uuid = 0, runs = 0;  // UUID is zero where none was assigned
    double wall_seconds = 0.;     // elapsed table wall time, including any nested canvas wait; not process CPU time
    int32_t canvas = -1, module = -1, mode = -1;
    uint32_t flags = 0, row_count = 0, name_bytes = 0; // followed by the exact table identity bytes
};
static_assert(sizeof(TimingTableHead) == 48);
struct TimingTable {
    TimingTableHead head{};
    std::string name;             // empty for unnamed tables; the canvas ordinal/module index stays available
};
struct TimingRowHead {
    int32_t canvas = -1, module = -1, row = -1, kind = -1;
    int32_t tool = -1, tool_origin = -1;
    uint32_t name_bytes = 0;      // followed by the declared plugin id bytes (empty for builtin and Input/Output rows)
};
static_assert(sizeof(TimingRowHead) == 28);
struct TimingRow {
    TimingRowHead head{};
    std::string name;
};

struct TimingEdge {
    int32_t canvas = -1, from_module = -1, from_contact = -1, to_module = -1, to_contact = -1, type = 0;
};
static_assert(sizeof(TimingEdge) == 24);
struct TimingWire {
    int32_t from_canvas = -1, from_module = -1, from_contact = -1;
    int32_t to_canvas = -1, to_module = -1, to_contact = -1;
    int32_t plugged = 0; // either canvas ordinal may be -1 when that endpoint lies outside the observed subtree
};
static_assert(sizeof(TimingWire) == 28);

// One edge's or wire's readings while the edge meter runs (table_abi.h gp_table_meter_edges) and its settings now.
// NHT1's bytes carry them after the wires when its header says timing_readings: for each edge, then each wire, a
// PathRecord; then each canvas's meter time (u64), the wires', the observation's (u64), one tensor's and one clock read's (f64).
// Of what was written, `reads` were taken by the slowest reader and `dropped` were overwritten before it took them; the rest
// waits, looked at as a tick ends and as the next one starts. Where nobody reads (`unread`) nothing is taken and nothing waits. `occupancy_sum` over reads + dropped is how many
// ticks a packet lay there, whichever way it left.
struct PathReading {
    uint64_t feeds = 0, writes = 0, reads = 0, bytes = 0, refused = 0, dropped = 0, occupancy_sum = 0, full_ticks = 0;
    uint32_t occupancy = 0, slots = 0;
    int32_t keep = 0, on_change = 0, empty = 0, delay = 0;
    bool metered = false, tensor = false, joined = false;
    // By the reading table's own runs, whatever the house's tick: runs that took from here, of these those that found
    // several packets and those that left some of what they found, the packets found and taken, the most in one run.
    uint64_t turns = 0, several = 0, left = 0, found = 0, taken = 0;
    uint32_t most = 0;
    bool unread = false, ssbo = false;
};

struct PathRecord {
    uint64_t counts[13]{};
    uint32_t occupancy = 0, slots = 0;
    int32_t keep = 0, on_change = 0, empty = 0, delay = 0;
    uint32_t flags = 0, most = 0;   // 1 metered, 2 tensor, 4 joined, 8 nobody reads it, 16 SSBO-backed storage
    PathRecord() = default;
    explicit PathRecord(const PathReading& r)
        : counts{r.feeds, r.writes, r.reads, r.bytes, r.refused, r.dropped, r.occupancy_sum, r.full_ticks,
                 r.turns, r.several, r.left, r.found, r.taken},
          occupancy(r.occupancy), slots(r.slots), keep(r.keep), on_change(r.on_change), empty(r.empty), delay(r.delay),
          flags((r.metered ? 1u : 0u) | (r.tensor ? 2u : 0u) | (r.joined ? 4u : 0u) | (r.unread ? 8u : 0u) | (r.ssbo ? 16u : 0u)), most(r.most) {}
    PathReading reading() const {
        return {counts[0], counts[1], counts[2], counts[3], counts[4], counts[5], counts[6], counts[7], occupancy, slots,
                keep, on_change, empty, delay, (flags & 1u) != 0, (flags & 2u) != 0, (flags & 4u) != 0,
                counts[8], counts[9], counts[10], counts[11], counts[12], most, (flags & 8u) != 0, (flags & 16u) != 0};
    }
};
static_assert(sizeof(PathRecord) == 136);

// A kit this instance has planted for another one (kit_records.h): the group it clones, and how far it has really got.
struct TimingKit {
    // A port: its table here; which of the kit's roots carries it; whether that root's link is open; the tensors that have
    // crossed. A root is one link between the two instances: it carries one input to the kit, one output back, or both.
    struct End { int32_t table = -1; uint8_t output = 0, up = 0; uint16_t root = 0; uint64_t moved = 0; };
    int32_t canvas = 0;                  // the group's canvas, and its tables
    std::vector<int32_t> tables;
    std::vector<End> ends;
    uint32_t stage = 0;                  // kit_records.h KitStage
    uint8_t handed = 0, lifted = 0;
    uint8_t local = 0;                   // its place is this instance: its table is `table`, in the same canvas as the group, and it has no roots
    int32_t table = -1;                  // with local: that table (-1 until it is laid)
    std::string name, peer, said;        // its table over there is "kit <name>"; the hub's link it went over; why it was refused
    // A kit carried whole: the row libraries it takes with it, how many of them are packed here so far, and how many the
    // other side has built. All 0 for a kit compiled as one row.
    uint32_t parts = 0, packed = 0, built = 0;
};

// A copy of this whole instance as a process of its own (kit_records.h CopyStage), as far as it has really got.
struct TimingCopy {
    uint32_t stage = 0, libraries = 0, done = 0, built = 0;   // its row libraries; those tried; those built again from source
    uint8_t child = 0;                                        // started here as a child, or written for an independent start
    int32_t pid = 0;                                          // a child's process, once it has said it
    std::string name, said;                                   // its graph is looked at under `name`; why it was refused
};

// A table that stands for others, which are stopped: several compiled into one row (nodus_headless_fuse.inl), across canvases
// too. They are kept as they were, so they can go on by themselves at any time.
struct TimingUnit {
    struct At { int32_t canvas = 0, module = 0; };
    // One of its own cables: its contact, and the table inside whose cable that was.
    struct Port { int32_t contact = 0, member = 0, output = 0; };
    At table;
    std::vector<At> members, holders;      // holders: canvas rows stopped with them, nothing being left in them to run
    std::vector<Port> ports;
};

// The graph compiling itself, as far as it has really got: the tables that are to be one row, and what is being done.
struct TimingFusing {
    enum Stage : uint32_t { none, planned, compiling, built };
    uint32_t stage = none, seconds = 0;    // how long it has been at it
    std::string now;                       // in words; none: nothing is being done
    std::vector<TimingUnit::At> members;
};

struct TimingLink {
    int32_t table = -1;         // bulk send table on the root canvas
    uint32_t role = 0;          // Link Role, host (1) or dialer (2)
    std::array<uint8_t, 16> connection{};
    std::array<uint64_t, 9> counts{};
};
static_assert(sizeof(TimingLink) == 96);

struct TimingSnapshot {
    TimingHeader header;
    std::vector<TimingCanvas> canvases;
    std::vector<TimingTable> tables;
    std::vector<TimingRow> rows;
    std::vector<TimingEdge> edges;
    std::vector<TimingWire> wires;
    std::vector<PathReading> edge_readings, wire_readings;   // one per edge and per wire, or empty: the meter is off
    // What the looking itself costs, so it can be taken out of the tables' times: each canvas's listening since the
    // meter began, one tensor sized at a publish, one clock read, and the last whole observation.
    std::vector<uint64_t> canvas_meter_ns;
    uint64_t wires_meter_ns = 0, observe_ns = 0;
    double tensor_ns = 0., clock_ns = 0.;
    std::vector<TimingKit> kits;   // with timing_kits, after everything else; the flag follows whether there are any
    std::vector<TimingCopy> copies;   // with timing_copies, after the kits; the flag follows whether there are any
    std::vector<TimingUnit> units;    // with timing_units, after the copies; the flag follows whether there are any
    TimingFusing fusing;              // with timing_fusing, after the units; the flag follows whether it says anything
    uint64_t ticks = 0;        // with timing_clock: this graph's ticks, and the root table whose request this answers
    int32_t asked_by = -1;
    uint64_t loan = 0;         // with timing_loan: counts of two loans both begin at zero, so they are not each other's difference
    std::vector<TimingLink> links;
};

inline bool valid_timing_link(const TimingLink& link, uint32_t tables) {
    if (link.table < 0 || uint32_t(link.table) >= tables || (link.role != 1 && link.role != 2)) return false;
    for (const auto byte : link.connection) if (byte) return true;
    return false;
}

// A table/row is addressed by the canvas ordinal and its local index. Check the record association
// before a consumer uses these indices to populate a layout or shader buffer.
inline bool valid_timing_topology(const TimingSnapshot& s) {
    if (s.canvases.empty()) return false;
    const auto module_exists = [&](int32_t canvas, int32_t module) {
        return canvas >= 0 && size_t(canvas) < s.canvases.size() && module >= 0 &&
               uint32_t(module) < s.canvases[size_t(canvas)].module_count;
    };
    size_t table_index = 0, row_index = 0;
    for (size_t ci = 0; ci < s.canvases.size(); ++ci) {
        const auto& canvas = s.canvases[ci];
        if (ci == 0) {
            if (canvas.parent_canvas != -1 || canvas.parent_module != -1 || canvas.parent_row != -1) return false;
        } else if (canvas.parent_canvas < 0 || size_t(canvas.parent_canvas) >= ci ||
                   !module_exists(canvas.parent_canvas, canvas.parent_module) || canvas.parent_row < 0) return false;
        if (canvas.module_count > s.tables.size() - table_index) return false;
        for (uint32_t m = 0; m < canvas.module_count; ++m) {
            const auto& t = s.tables[table_index++].head;
            if (t.canvas < 0 || size_t(t.canvas) != ci || t.module < 0 || uint32_t(t.module) != m ||
                t.mode < -1 || t.mode > 3 || !std::isfinite(t.wall_seconds) || t.wall_seconds < 0. ||
                t.row_count > s.rows.size() - row_index) return false;
            int32_t previous = -1;
            for (uint32_t k = 0; k < t.row_count; ++k) {
                const auto& row = s.rows[row_index++].head;
                if (row.canvas != t.canvas || row.module != t.module || row.row <= previous) return false;
                previous = row.row;
            }
        }
    }
    if (table_index != s.tables.size() || row_index != s.rows.size()) return false;
    for (const auto& edge : s.edges)
        if (!module_exists(edge.canvas, edge.from_module) || !module_exists(edge.canvas, edge.to_module)) return false;
    for (const auto& wire : s.wires)
        if ((wire.from_canvas >= 0 && !module_exists(wire.from_canvas, wire.from_module)) ||
            (wire.to_canvas >= 0 && !module_exists(wire.to_canvas, wire.to_module)) ||
            wire.from_canvas < -1 || wire.to_canvas < -1 || (wire.from_canvas < 0 && wire.to_canvas < 0) ||
            (wire.plugged != 0 && wire.plugged != 1)) return false;
    return true;
}

// Nanoseconds of measuring inside each table's wall time, in table order, for the runs and readings the snapshot has.
// A table's own: one clock read a run and the sizing of each tensor it sent. The table holding a canvas also contains
// that canvas's: its tables' own, their second clock read, and its listening. A canvas follows the one that holds it.
inline std::vector<double> measuring_ns(const TimingSnapshot& s) {
    std::vector<double> own(s.tables.size(), 0.);
    std::vector<size_t> first(s.canvases.size() + 1, 0);
    for (size_t c = 0; c < s.canvases.size(); ++c) first[c + 1] = first[c] + s.canvases[c].module_count;
    const auto sent = [&](int32_t c, int32_t m, const PathReading& r) {
        if (r.tensor && c >= 0 && m >= 0) own[first[size_t(c)] + size_t(m)] += double(r.writes) * s.tensor_ns;
    };
    for (size_t i = 0; i < s.edge_readings.size(); ++i) sent(s.edges[i].canvas, s.edges[i].from_module, s.edge_readings[i]);
    for (size_t i = 0; i < s.wire_readings.size(); ++i) sent(s.wires[i].from_canvas, s.wires[i].from_module, s.wire_readings[i]);
    for (size_t c = s.canvases.size(); c-- > 0;) {
        double all = c < s.canvas_meter_ns.size() ? double(s.canvas_meter_ns[c]) : 0.;
        for (size_t t = first[c]; t < first[c + 1]; ++t) {
            const double reads = s.tables[t].head.flags & timing_table_measured ? double(s.tables[t].head.runs) * s.clock_ns : 0.;
            own[t] += reads;
            all += own[t] + reads;
        }
        const auto& at = s.canvases[c];
        if (at.parent_canvas >= 0) own[first[size_t(at.parent_canvas)] + size_t(at.parent_module)] += all;
    }
    return own;
}

inline std::vector<uint8_t> timing_request(uint64_t tag, bool enable_measurement = false, bool readings = false, bool clock = false, bool loan = false) {
    return request(Op::TimingSnapshot, tag, -1, clock ? 1 : loan ? 2 : -1, enable_measurement ? 1 : 0, readings ? 1 : -1, "", nullptr, 0);
}

inline bool is_timing_request(const RequestHead& head) {
    return head.op == static_cast<uint32_t>(Op::TimingSnapshot);
}
inline bool valid_timing_request(const RequestHead& head) {
    return is_timing_request(head) && head.text_bytes == 0 && head.data_bytes == 0 &&
           (head.a == 0 || head.a == 1) && (head.b == -1 || head.b == 1);
}

namespace timing_detail {
template<class T> void append(std::vector<uint8_t>& bytes, const T& value) {
    const auto* p = reinterpret_cast<const uint8_t*>(&value);
    bytes.insert(bytes.end(), p, p + sizeof(value));
}
inline void append(std::vector<uint8_t>& bytes, const std::string& text) {
    bytes.insert(bytes.end(), text.begin(), text.end());
}
struct Reader {
    const uint8_t* bytes;
    size_t length, offset = 0;
    size_t remaining() const { return length - offset; }
    template<class T> bool read(T& value) {
        if (sizeof(value) > remaining()) return false;
        std::memcpy(&value, bytes + offset, sizeof(value));
        offset += sizeof(value);
        return true;
    }
    bool text(std::string& value, size_t n) {
        if (n > remaining()) return false;
        value.assign(reinterpret_cast<const char*>(bytes + offset), n);
        offset += n;
        return true;
    }
};
} // namespace timing_detail

inline bool encode_timing_snapshot(const Result& result, const TimingSnapshot& snapshot, std::vector<uint8_t>& bytes) {
    const size_t max_count = std::numeric_limits<uint32_t>::max();
    if (result.magic != kResultMagic || result.op != static_cast<uint32_t>(Op::TimingSnapshot) || result.status != 1 ||
        result.value < 0 || size_t(result.value) != snapshot.tables.size() ||
        snapshot.canvases.empty() || snapshot.canvases.size() > max_count ||
        snapshot.tables.size() > max_count || snapshot.rows.size() > max_count ||
        snapshot.edges.size() > max_count || snapshot.wires.size() > max_count || !valid_timing_topology(snapshot))
        return false;
    for (const auto& t : snapshot.tables) if (t.name.size() > max_count) return false;
    for (const auto& r : snapshot.rows) if (r.name.size() > max_count) return false;
    using timing_detail::append;
    std::vector<uint8_t> encoded;
    TimingHeader h = snapshot.header;
    h.magic = kTimingMagic; h.version = kTimingVersion;
    h.flags = snapshot.kits.empty() ? h.flags & ~uint32_t(timing_kits) : h.flags | timing_kits;
    h.flags = snapshot.copies.empty() ? h.flags & ~uint32_t(timing_copies) : h.flags | timing_copies;
    h.flags = snapshot.units.empty() ? h.flags & ~uint32_t(timing_units) : h.flags | timing_units;
    h.flags = snapshot.fusing.now.empty() ? h.flags & ~uint32_t(timing_fusing) : h.flags | timing_fusing;
    h.flags = snapshot.links.empty() ? h.flags & ~uint32_t(timing_links) : h.flags | timing_links;
    h.canvases = uint32_t(snapshot.canvases.size()); h.tables = uint32_t(snapshot.tables.size());
    h.rows = uint32_t(snapshot.rows.size()); h.edges = uint32_t(snapshot.edges.size());
    h.wires = uint32_t(snapshot.wires.size());
    append(encoded, result);
    append(encoded, h);
    for (const auto& canvas : snapshot.canvases) append(encoded, canvas);
    for (const auto& table : snapshot.tables) {
        auto t = table.head; t.name_bytes = uint32_t(table.name.size());
        append(encoded, t); append(encoded, table.name);
    }
    for (const auto& row : snapshot.rows) {
        auto r = row.head; r.name_bytes = uint32_t(row.name.size());
        append(encoded, r); append(encoded, row.name);
    }
    for (const auto& edge : snapshot.edges) append(encoded, edge);
    for (const auto& wire : snapshot.wires) append(encoded, wire);
    if (h.flags & timing_readings) {
        if (snapshot.edge_readings.size() != snapshot.edges.size() || snapshot.wire_readings.size() != snapshot.wires.size() ||
            snapshot.canvas_meter_ns.size() != snapshot.canvases.size()) return false;
        for (const auto* each : {&snapshot.edge_readings, &snapshot.wire_readings})
            for (const auto& r : *each) append(encoded, PathRecord(r));
        for (const auto ns : snapshot.canvas_meter_ns) append(encoded, ns);
        append(encoded, snapshot.wires_meter_ns); append(encoded, snapshot.observe_ns);
        append(encoded, snapshot.tensor_ns); append(encoded, snapshot.clock_ns);
    }
    if (h.flags & timing_clock) { append(encoded, snapshot.ticks); append(encoded, int64_t(snapshot.asked_by)); }
    if (h.flags & timing_kits) {
        append(encoded, uint32_t(snapshot.kits.size()));
        for (const auto& k : snapshot.kits) {
            const uint32_t head[8] = {uint32_t(k.canvas), uint32_t(k.tables.size()), uint32_t(k.ends.size()), k.stage, uint32_t(k.handed | k.lifted << 1 | k.local << 2 | (k.parts ? 8 : 0)),
                                      uint32_t(k.name.size()), uint32_t(k.peer.size()), uint32_t(k.said.size())};
            append(encoded, head);
            for (const int32_t t : k.tables) append(encoded, t);
            if (k.local) append(encoded, k.table);
            if (k.parts) { append(encoded, k.parts); append(encoded, k.packed); append(encoded, k.built); }
            for (const auto& e : k.ends) { append(encoded, e.table); append(encoded, uint32_t(e.output | e.up << 1 | uint32_t(e.root) << 8)); append(encoded, e.moved); }
            append(encoded, k.name); append(encoded, k.peer); append(encoded, k.said);
        }
    }
    if (h.flags & timing_copies) {
        append(encoded, uint32_t(snapshot.copies.size()));
        for (const auto& c : snapshot.copies) {
            const uint32_t head[8] = {c.stage, c.libraries, c.done, c.built, c.child, uint32_t(c.pid), uint32_t(c.name.size()), uint32_t(c.said.size())};
            append(encoded, head);
            append(encoded, c.name); append(encoded, c.said);
        }
    }
    if (h.flags & timing_units) {
        append(encoded, uint32_t(snapshot.units.size()));
        for (const auto& u : snapshot.units) {
            append(encoded, u.table);
            for (const size_t n : {u.members.size(), u.holders.size(), u.ports.size()}) append(encoded, uint32_t(n));
            for (const auto* list : {&u.members, &u.holders}) for (const auto& t : *list) append(encoded, t);
            for (const auto& p : u.ports) append(encoded, p);
        }
    }
    if (h.flags & timing_fusing) {
        const auto& f = snapshot.fusing;
        for (const uint32_t n : {f.stage, f.seconds, uint32_t(f.members.size()), uint32_t(f.now.size())}) append(encoded, n);
        for (const auto& t : f.members) append(encoded, t);
        append(encoded, f.now);
    }
    if (h.flags & timing_loan) append(encoded, snapshot.loan);
    if (h.flags & timing_links) {
        if (snapshot.links.size() > snapshot.canvases.front().module_count) return false;
        append(encoded, uint32_t(snapshot.links.size()));
        for (const auto& link : snapshot.links) {
            if (!valid_timing_link(link, snapshot.canvases.front().module_count)) return false;
            append(encoded, link);
        }
    }
    bytes = std::move(encoded);
    return true;
}

inline bool decode_timing_snapshot(const uint8_t* bytes, size_t length, Result& result, TimingSnapshot& snapshot) {
    if (!bytes) return false;
    timing_detail::Reader r{bytes, length};
    Result reply;
    TimingSnapshot next;
    auto& h = next.header;
    if (!r.read(reply) || reply.magic != kResultMagic || reply.op != static_cast<uint32_t>(Op::TimingSnapshot) ||
        reply.status != 1 || reply.value < 0 || !r.read(h) || h.magic != kTimingMagic || h.version != kTimingVersion ||
        !h.canvases || uint32_t(reply.value) != h.tables)
        return false;
    const uint64_t minimum = uint64_t(h.canvases)*sizeof(TimingCanvas) + uint64_t(h.tables)*sizeof(TimingTableHead) +
        uint64_t(h.rows)*sizeof(TimingRowHead) + uint64_t(h.edges)*sizeof(TimingEdge) + uint64_t(h.wires)*sizeof(TimingWire);
    if (minimum > r.remaining()) return false;
    next.canvases.resize(h.canvases); next.tables.resize(h.tables); next.rows.resize(h.rows);
    next.edges.resize(h.edges); next.wires.resize(h.wires);
    for (auto& canvas : next.canvases) if (!r.read(canvas)) return false;
    for (auto& table : next.tables)
        if (!r.read(table.head) || !r.text(table.name, table.head.name_bytes) ||
            !std::isfinite(table.head.wall_seconds) || table.head.wall_seconds < 0.) return false;
    for (auto& row : next.rows) if (!r.read(row.head) || !r.text(row.name, row.head.name_bytes)) return false;
    for (auto& edge : next.edges) if (!r.read(edge)) return false;
    for (auto& wire : next.wires) if (!r.read(wire)) return false;
    const size_t clock = h.flags & timing_clock ? 16 : 0;
    if (h.flags & timing_readings) {
        const size_t needed = (next.edges.size() + next.wires.size()) * sizeof(PathRecord) + next.canvases.size() * 8 + 32 + clock;
        if (h.flags & (timing_kits | timing_copies | timing_units | timing_fusing | timing_loan | timing_links) ? r.remaining() < needed : r.remaining() != needed) return false;
        for (size_t i = 0; i < next.edges.size() + next.wires.size(); ++i) {
            PathRecord record;
            if (!r.read(record)) return false;
            (i < next.edges.size() ? next.edge_readings : next.wire_readings).push_back(record.reading());
        }
        next.canvas_meter_ns.resize(next.canvases.size());
        for (auto& ns : next.canvas_meter_ns) if (!r.read(ns)) return false;
        if (!r.read(next.wires_meter_ns) || !r.read(next.observe_ns) || !r.read(next.tensor_ns) || !r.read(next.clock_ns) ||
            !std::isfinite(next.tensor_ns) || !std::isfinite(next.clock_ns)) return false;
    }
    if (clock) {
        int64_t by = -1;
        if (!r.read(next.ticks) || !r.read(by) || by < -1 || by >= int64_t(next.canvases[0].module_count)) return false;
        next.asked_by = int32_t(by);
    }
    if (h.flags & timing_kits) {
        uint32_t count = 0;
        if (!r.read(count) || count > 4096) return false;
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t head[8] = {};
            TimingKit k;
            if (!r.read(head) || head[0] >= h.canvases || head[1] > 4096 || head[2] > 256) return false;
            k.canvas = int32_t(head[0]); k.stage = head[3]; k.handed = head[4] & 1; k.lifted = head[4] >> 1 & 1; k.local = head[4] >> 2 & 1;
            k.tables.resize(head[1]); k.ends.resize(head[2]);
            const int32_t modules = int32_t(next.canvases[head[0]].module_count);
            for (auto& t : k.tables) if (!r.read(t) || t < 0 || t >= modules) return false;
            if (k.local && (!r.read(k.table) || k.table < -1 || k.table >= modules)) return false;
            if ((head[4] & 8) && (!r.read(k.parts) || !r.read(k.packed) || !r.read(k.built))) return false;
            for (auto& e : k.ends) {
                uint32_t f = 0;
                if (!r.read(e.table) || !r.read(f) || !r.read(e.moved) || e.table < 0 || e.table >= modules) return false;
                e.output = f & 1; e.up = f >> 1 & 1; e.root = uint16_t(f >> 8);
            }
            if (!r.text(k.name, head[5]) || !r.text(k.peer, head[6]) || !r.text(k.said, head[7])) return false;
            next.kits.push_back(std::move(k));
        }
    }
    if (h.flags & timing_copies) {
        uint32_t count = 0;
        if (!r.read(count) || count > 64) return false;
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t head[8] = {};
            TimingCopy c;
            if (!r.read(head) || head[0] > 16 || head[4] > 1 || head[6] > 64 || head[7] > 4096) return false;
            c.stage = head[0]; c.libraries = head[1]; c.done = head[2]; c.built = head[3]; c.child = uint8_t(head[4]); c.pid = int32_t(head[5]);
            if (!r.text(c.name, head[6]) || !r.text(c.said, head[7])) return false;
            next.copies.push_back(std::move(c));
        }
    }
    if (h.flags & timing_units) {
        uint32_t count = 0;
        if (!r.read(count) || count > 4096) return false;
        const auto there = [&](const TimingUnit::At& t) { return t.canvas >= 0 && uint32_t(t.canvas) < h.canvases && t.module >= 0 && uint32_t(t.module) < next.canvases[size_t(t.canvas)].module_count; };
        for (uint32_t i = 0; i < count; ++i) {
            TimingUnit u;
            uint32_t n[3] = {};
            if (!r.read(u.table) || !r.read(n) || !there(u.table) || !n[0] || n[0] > h.tables || n[1] > h.tables || n[2] > 65536) return false;
            u.members.resize(n[0]); u.holders.resize(n[1]); u.ports.resize(n[2]);
            for (auto* list : {&u.members, &u.holders}) for (auto& t : *list) if (!r.read(t) || !there(t)) return false;
            for (auto& p : u.ports) if (!r.read(p) || p.member < 0 || size_t(p.member) >= u.members.size()) return false;
            next.units.push_back(std::move(u));
        }
    }
    if (h.flags & timing_fusing) {
        auto& f = next.fusing;
        uint32_t members = 0, bytes_now = 0;
        if (!r.read(f.stage) || !r.read(f.seconds) || !r.read(members) || !r.read(bytes_now) || members > h.tables || bytes_now > 4096) return false;
        f.members.resize(members);
        for (auto& t : f.members)
            if (!r.read(t) || t.canvas < 0 || uint32_t(t.canvas) >= h.canvases || t.module < 0 || uint32_t(t.module) >= next.canvases[size_t(t.canvas)].module_count) return false;
        if (!r.text(f.now, bytes_now)) return false;
    }
    if ((h.flags & timing_loan) && !r.read(next.loan)) return false;
    if (h.flags & timing_links) {
        uint32_t count = 0;
        if (!r.read(count) || count > next.canvases.front().module_count || count > r.remaining() / sizeof(TimingLink)) return false;
        next.links.resize(count);
        for (auto& link : next.links)
            if (!r.read(link) || !valid_timing_link(link, next.canvases.front().module_count)) return false;
    }
    if (r.remaining() || !valid_timing_topology(next)) return false;
    result = reply;
    snapshot = std::move(next);
    return true;
}

} // namespace nodus::canvas_hook
