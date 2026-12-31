#pragma once
// Canvas hook ports (canvas_abi.h GP_CANVAS_PORT_HOOK): a row asks its own canvas to run the canvas operators -- the
// UI's handlers (add a plugin row, set a row's saved state, a table action such as clone, draw an edge) -- by
// publishing a request on an edge that ends at the canvas's hook port. After each tick, at the quiescent boundary, the
// host (nodus_headless_step) takes every waiting request, runs it on that canvas, and puts one result per request on
// the edge that starts at the hook port. Owner, 2026-12-04: the dynamic canvas operators are hooks tied into the UI
// actions live optimization performs; the canvas mint's learner is their first user (canvas_mint.h).
//
// Requests and results ride tensor edges as U8 tensors (the token is the handle). The host destroys a request once
// read; the reader of a result destroys it. A request for a table that free-runs on its own worker (exec mode 3) waits
// one tick: the table is switched to Sequential, so the next tick stops and joins its worker and runs it on the tick;
// at the boundary after that tick the request is run, its result sent, and the table goes back to Free.
//
// Request "NHK1" v1, little endian:
//   u32 magic, u32 version, u32 op, u32 text_bytes, u64 tag, i32 module, i32 row, i32 a, i32 b, u32 data_bytes,
//   u32 reserved, then text_bytes of text, then data_bytes of data.
// Result "NHR1": u32 magic, u32 op, u64 tag, i32 status (1 done, 0 refused), i32 value.
// TimingSnapshot (canvas_timing_snapshot.h) appends a versioned copy of timing counters and topology after NHR1.
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace nodus::canvas_hook {

inline constexpr uint32_t kRequestMagic = 0x314B484Eu;   // "NHK1"
inline constexpr uint32_t kResultMagic = 0x3152484Eu;    // "NHR1"
inline constexpr uint32_t kVersion = 1;

enum class Op : uint32_t {
    PushRow = 1,       // module; text = plugin id; data = the new row's saved state (optional). value = the new row.
    SetRowState = 2,   // module, row; data = the saved state. value = 1.
    ModuleAction = 3,  // module, a = the action (GP_CANVAS_ACTION_*, e.g. MODULE_CLONE 2073). value = the focused table.
    AddEdge = 4,       // module = a_module, row = a_contact, a = b_module, b = b_contact; data = a NodusHeadlessFifoConfig
                       // (optional). value = the edge's index.
    // The settings a table's consumers depend on (owner, 2026-12-18: a ring's controller dictates, by the canvas's own
    // operators, what its consumers demand). module is the table the setting belongs to.
    SetEdgeContract = 5,  // module = the edge's reading table, a = the edge's index; data = a NodusCableContract. value = 1.
    SetPortEmpty = 6,     // module, a = the Input contact, b = the setting (port_empty.h: 0 table .. 4 skip). value = 1.
    SetLoopback = 7,      // module, a = stack loopback on (1) or off (0); data = a NodusHeadlessLoopbackPolicy
                          // (optional). value = 1.
    // A table's own execution settings (the timing gate's, owner 2026-12-18: "make the timing cards interface with the
    // real settings").
    SetSkipCount = 8,     // module, a = the ticks the table skips between runs (0 = every tick). value = 1.
    SetPaused = 9,        // module, a = 1 paused (the table does no work), 0 running. value = 1.
    TimingSnapshot = 10, // this canvas and its descendants; a = 1 has the tables timed for the next 900 ticks, 0 only observes.
                         // No table is parked, stopped or changed: a canvas in the middle of a tick leaves its reading at
                         // that tick's end, and the answer comes at the boundary after it. The result's value is the number of copied table records.
    // Root hook. Each text line contains a quoted table place identifying
    // the owning canvas ("" for root), edge/wire index, wire flag, keep,
    // input empty setting, source execution mode, target execution mode.
    // Wire indices refer to the root's wire table. No binary data.
    SetPathPolicy = 11,
    // Root hook. data = a graph_policy.h record: run modes and edge and port contracts by index, one change for
    // the whole graph, with a trial that undoes itself. The result carries a Receipt.
    SetGraphPolicy = 12,
    // Root hook. Meters every edge and wire of the tree for a = ticks (0 stops now), for the graph report's page; the
    // lease runs out by itself, so nothing stays on after its viewer has gone. Asking again under the same name
    // extends it; under another it starts again from zero. text = the window's name on the page. value = paths metered.
    // b = milliseconds between the page's readings (500 to 600000), or -1 to leave that as it is.
    // Without a name it only lengthens the listening that is on, whoever began it, and never restarts it.
    MeterEdges = 13,
    InsertRow = 14,       // module, row = where it goes; text = plugin id; data = its saved state (optional). The rows from
                          // there on move down one, their cables re-laid (what waited on those is lost). value = the row.
    RemoveRow = 15,       // module, row. Its own cables are unplugged; the later rows' re-laid. value = 1.
    // Root hook. Every row of one kind made again from another library, where it stands (gp_canvas_replace_module_row).
    // text = the row's base id, a line break, the library file. a = ticks (0 to 3600) the paths into its tables refuse
    // new packets first, so what waits there is used up by the present version; past that the new one takes the rest,
    // or with bit 0 of b nothing is changed; with bit 1 they are put under guard (row_guard.h); with bit 2 each runs in a
    // process of its own, under guard (row_process.h), and without it in this one. A stopped table is not
    // waited for and starts again. All of them are replaced or none. value = the rows it will replace.
    ReplaceRows = 16,
    // Root hook. text = a row's base id; a = 1 puts its rows under guard (row_guard.h), 2 takes the guards off their
    // tables. value = its rows; after the result, UTF-8 JSON: the library and source they run, how many are guarded, failed or apart,
    // and how the last ReplaceRows went.
    RowVersion = 17,
    // Root hook. text = the name this instance gives a linked one; data = that one's whole TimingSnapshot result
    // (graph_peer.h). The graph report shows it beside this graph until it is 30 s old. a = -1 with no data takes it away.
    // a = -2 reads back peer `row` as the report holds it (graph_peer::encode_peer), value = how many there are.
    // a = -3 is the same over those to pass on: looked at over a link of this instance's own, and not the asking table's.
    // a = 1 takes one a peer passed on, data = that record, text = that peer.
    // It changes nothing in either graph. value = its tables.
    PeerGraph = 18,
    // Kits (kit_records.h). LayKit and LiftKit are a row worker's, asked on its own hook port "<link>.kits":
    // LayKit: text = the kit's row as built here (a library file); data = its KitPlan. A table "kit <key>" of that one row,
    //   with a cable of its own, over the worker's hub, for each port. Asking again is harmless. value = the table.
    // LiftKit: text = the kit's name. Its table is stopped. value = the table. With a = 1 it is cleared instead: taken
    // out of the canvas with its roots' tables (value 0; the text after says how many).
    // After either result, UTF-8 text: why it was refused.
    LayKit = 19,
    LiftKit = 20,
    // Root hook: this instance's own kits. a = the group's canvas (its place in a TimingSnapshot: 0 is the top canvas, a
    // canvas held by a canvas row has the number the snapshot gives it), data = its tables (i32 each, of that canvas) for b = 0
    // and 1; text is lines.
    //   b = 0  text: the repo. Writes the group's one source (nodus_headless_fuse_source); after the result, its file.
    //   b = 1  text: the repo, the library built from that source, the link to a row worker (none: a kit whose place is this
    //          instance). Plants the kit (nodus_headless_plant_kit); after the result, the kit's name. value = the planter's table.
    //   b = 2, 3, 4  text: the link (empty for a kit of this instance); data = the kit's key (u64). Hands it over, takes it back, takes it back and has its
    //          table stopped there (nodus_headless_hand_kit). value 1 = done, 2 = it waits for its cables to empty (text:
    //          for what); where the group is, is the kit's own (the canvas it was planted from).
    //   b = 7  as b = 2, and the kit stays handed over when a root loses its link; after b = 2 it comes home by itself.
    //   b = 10 duty (docs/TWIN_DUTY.md): text: the link; data = the key (u64), then (canvas, table) i32 pairs, a canvas as
    //          in a TimingSnapshot: the tables of a kit carried whole that the other instance is to run
    //          (nodus_headless_kit_duty). value = which change of its duty this is. The text after says how many tables.
    //   b = 11 text: the link; data = the key. Once the other instance has answered that change, those tables are stopped
    //          here (nodus_headless_settle_kit_duty). value 1 = done, 0 = not answered yet (text: what it said).
    // After a refusal, UTF-8 text: why.
    Kit = 21,
    // A row worker's, on its hook port "<link>.kits" (kit_records.h kDutyKit): text = the kit's name; data = a KitDuty.
    // The tables of that kit that run in this canvas; the rest of it stands stopped. value = how many run; -2: the kit
    // does not stand here. After the result, UTF-8 text: how it stands, or why it was refused.
    StandKit = 22,
    // Root hook: a copy of this whole instance as a process of its own (nodus_headless_copy_instance). text = lines: its
    // name, its folder, the checkout, the row builder, the host program (may be empty when a = 0), then arguments for the
    // host, one a line. a = 1 starts it as a child, 0 only writes it; b = 1 uses the libraries as they are built here, 0
    // builds each again from its recorded source; 2 is as 1, but of the state alone (a = 0): the folder gets copy.canvas and
    // start.args, no link is hosted, and the same name may be asked for again. value = 1. a = -1 changes nothing: value = how many copies there are.
    // After the result, UTF-8 text: why it was refused; for a = -1 a line a copy: name, stage, libraries, done, built
    // from source, child, process id, link port, graph seen, and why it was refused.
    CopyInstance = 23,
    // Root hook: tables compiled into one row where they are, and back (nodus_headless_fuse_group). data = (int32 canvas,
    // int32 table) pairs, a canvas its place in a TimingSnapshot; table -1: every table of that canvas and those below it;
    // none: every table there is. The one row is laid in the deepest canvas that holds them all.
    //   b = 0 text: the checkout; a = nodus_headless_fuse_group's flags. value = how many tables its source has; the text
    //         after: the source's path on the first line, then what is in it, then each table left out and why, a line each.
    //         Compile it with nodus_row_build, outside the house's ticks.
    //   b = 1 text: the checkout and the built library, a line each; a = the same flags: laid, cabled in, the tables
    //         stopped. value = the new table; the text after: its canvas's place, then what was done.
    //   b = 2 data = one pair: that table is taken apart again. value 1.
    //   b = 3 changes nothing: value = how many such tables run. The text after, a line each: canvas, table, how many
    //         tables it stands for, its name.
    //   b = 4 how the graph runs, and changes nothing: the text after: its ticks, a clock in nanoseconds, the processor
    //         time this process has used in nanoseconds, and a number that is another one after a change to the graph.
    //   b = 5 the graph fuses itself (fuse_keeper.cpp): a = 1 on, text = the keeper's settings; 0 off, what is fused
    //         stays; -1 asks. value = 1 on, 0 off. The text after: its settings, and on the last line how it stands.
    //   b = 6 text: the checkout. value = how many rows' sources were not compared with their libraries yet; the text
    //         after: library|source, a line each. Planning (b = 0) compares them itself, which takes Git a while.
    // A table that stands in a fused one is changed by taking that apart first: a SetGraphPolicy that names it is answered
    // stale and can be asked again, ReplaceRows and the table requests go on at once.
    // After a refusal, UTF-8 text: why.
    FuseGroup = 24,
    // Root hook. The graph report's latest reading, for the row that serves its page (module_library/source/tools/
    // graph_page.cpp). a = milliseconds between the readings its viewers want (500 to 600000); asking keeps the edge meter
    // on for a while, as MeterEdges does. data = the version it has, 8 bytes. value = 1 with a newer one after: its version,
    // 8 bytes, and the entry as JSON; 0 when there is none newer.
    GraphPage = 25,
    // Root hook. What the cables carry right now (edge_samples.h): the start of the newest packet on each, copied once for each
    // time this is asked, while the edge meter is on. Costly beside a reading, and it shows what the packets say.
    // a = columns (16 to 512), b = 0: this tree's own; after the result, the bytes edge_samples.h describes; value = the cables
    // in them, their numbers those of the graph's readings.
    // b = 1 is the same with those of the instances this one looks at, and asks them for more for the next six seconds.
    // b = 2: text = the name this instance gives a linked one, data = that one's answer. b = 3: nothing but the result.
    // For both, value = the columns wanted of linked instances now, 0 when nobody is looking.
    EdgeSamples = 26,
    // Root hook: this whole instance as a kit another one lays as a child of its own (graph_tuning.h).
    //   a = 0  text: a folder of this instance's to write its state in on the way. value 1: it is being written.
    //   a = 1  value = how many pieces it has, 0 while it is not ready. After the result, UTF-8 lines: the machine it is
    //          for, then a line a piece: bytes, hash, name. The first is the state (its files, one after another), the others row libraries.
    //   a = 2  row = the piece, b = the part of it (graph_tuning::kPartBytes). value = its parts; after the result, that part.
    //   a = 3  the kit was taken: it is forgotten here. value 1.
    // After a refusal, UTF-8 text: why.
    InstanceKit = 27,
    // Root hook. The graph stands still for a = seconds (graph_tuning::kLongestLease at most; 0 lets it go on now), but for its links and
    // what has the word on it. text = the link whose tuning row asks (nodus_headless_offer_tuning); refused without one. Asked again it
    // lasts from then on. A save lets it go on first. value = the seconds.
    Hold = 28,
    // What a tuner found, text. For the row that offers the tuning (tune_offer.cpp), which answers it; the canvas refuses it.
    Findings = 29,
    // Root hook. Is somebody looking at this graph? value = the milliseconds the last look still counts, 0 when nobody is.
    // b = 1: does somebody who looks here themselves, not through a linked instance, look at the linked instance named by the
    // text's one line "feed <name>"? b = 0: at this graph, whoever it is; and then text = lines "rest <table>" and "by <table>", tables of the top canvas. a = 1 pauses the first ones that run, 2 has those in
    // data go on ("<table>" a line). After the result, UTF-8 lines: "moved <packets the second ones have sent so far>", and
    // "resting <table>" for each that this pauses or found paused in data. Its row is graph_rest.cpp.
    Watched = 30,
    // Root hook. a selects the run-profile operation (graph_policy.h). It uses the same table settings,
    // path settings, topology guard, and trial machinery as SetGraphPolicy.
    RunProfile = 31,
    // Root hook. How this instance fuses and encapsidates itself. text = an order, lines (instance_policy.h). value 1; after the
    // result, UTF-8 lines: how it stands now, or after a refusal why.
    InstancePolicy = 32,
    // Root hook. The orders that wait here for a linked instance, for the row that looks at it (graph_view_peer.cpp). text = the
    // name this instance gives that one. b = 0: value = the number of an order not sent yet and the text after it, or 0.
    // b = 1: tag = the order's number, data = that one's whole answer. value 1.
    PeerPolicy = 33,
    // Replace an input's known normal connection with a physical cable.
    // module and row identify the output contact, a and b the input contact.
    // data names the socket's normal source and, when present, the outlet's
    // idle terminator. text is the new cable's medium, value its edge index.
    PatchInput = 34,
};
struct PatchNormal { int32_t module, contact, terminator = -1, terminator_contact = -1; };
// In table requests, module -1 is the table whose edge carried the request to the hook port: a row asks about its own
// table without knowing its index. A TimingSnapshot request is independent of this field.

struct RequestHead {
    uint32_t magic = kRequestMagic;
    uint32_t version = kVersion;
    uint32_t op = 0;
    uint32_t text_bytes = 0;
    uint64_t tag = 0;
    int32_t module = -1, row = -1, a = -1, b = -1;
    uint32_t data_bytes = 0;
    uint32_t reserved = 0;
};
static_assert(sizeof(RequestHead) == 48, "NHK1 head is 48 bytes");

struct Result {
    uint32_t magic = kResultMagic;
    uint32_t op = 0;
    uint64_t tag = 0;
    int32_t status = 0;
    int32_t value = -1;
};
static_assert(sizeof(Result) == 24, "NHR1 is 24 bytes");

inline std::vector<uint8_t> request(Op op, uint64_t tag, int32_t module, int32_t row, int32_t a, int32_t b,
                                    const std::string& text, const void* data, size_t data_bytes) {
    RequestHead h;
    h.op = static_cast<uint32_t>(op);
    h.tag = tag;
    h.module = module; h.row = row; h.a = a; h.b = b;
    h.text_bytes = static_cast<uint32_t>(text.size());
    h.data_bytes = static_cast<uint32_t>(data_bytes);
    std::vector<uint8_t> out(sizeof(h) + text.size() + data_bytes);
    std::memcpy(out.data(), &h, sizeof(h));
    if (!text.empty()) std::memcpy(out.data() + sizeof(h), text.data(), text.size());
    if (data_bytes) std::memcpy(out.data() + sizeof(h) + text.size(), data, data_bytes);
    return out;
}

// The request's head, text and data, or false when it is not a whole NHK1 v1 request.
inline bool parse(const uint8_t* bytes, size_t size, RequestHead& h, std::string& text, const uint8_t*& data) {
    if (size < sizeof(RequestHead)) return false;
    std::memcpy(&h, bytes, sizeof(h));
    if (h.magic != kRequestMagic || h.version != kVersion) return false;
    if (static_cast<uint64_t>(h.text_bytes) + h.data_bytes != size - sizeof(h)) return false;
    text.assign(reinterpret_cast<const char*>(bytes + sizeof(h)), h.text_bytes);
    data = bytes + sizeof(h) + h.text_bytes;
    return true;
}

}  // namespace nodus::canvas_hook
