// machine_table.h -- a machine as one stateful table, from the files Turing prints for it (owner design, 2026-12-10).
//
// Turing (tools/build_machine_table.py) prints a machine kind's class (nodus.table-class.v1, include/table_object.h)
// and its table (nodus.machine-table.v1): the stages in order, each a CPU law row (nodus.cpu-law-row.v1), the input
// and output sockets with their fields, the previous-sample columns and the values. A host reads the table, registers
// its rows once per kind, and adds the machine to a graph as one table:
//
//   Input x inputs | feed write | feed previous | <stage> x stages | feed read | Output x outputs
//
// A stage is a CPU law row (a `stage` line: nodus.cpu-law-row.v1) or a compiled row tool (a `tool` line: the receipt
// of a product of tools/turing_row_tool_compiler.py). A row tool is adopted (turing_product_adopter.h) when its rows
// are registered, its wrapper built into the product's own module_library; in the table it runs in object mode,
// reading and writing the object's fields named by its columns (`bind` renames a column's field, as for a law).
//
// All rows share the table's object; nothing passes between them on the stack. The table's contacts are its Input
// rows' (the input sockets, in order) and then its Output rows' (the output sockets, then the screen's landings).
//
// Compiled with the headless ABI into the program that uses it (src/headless/), as the ABI itself is.
#pragma once

#include "cpu_fabric_dispatch_tool.h"
#include "nodus_headless_abi.h"

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace nodus::machine {

struct LawColumn {
    std::uint32_t buffer = 0;
    std::string name, role;
};

struct LawStage {
    std::string run, manifest, dll, entry, name;
    std::string receipt;   // a row tool's product receipt (a `tool` line); empty for a CPU law row
    bool socketed = false; // a `socket` line holds the field bindings until a chip is installed
    std::uint32_t steps = 1;
    std::uint64_t batch = 1;
    std::vector<LawColumn> inputs, outputs;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> state;   // output buffer -> state input buffer
    std::map<std::string, std::string> bind;                       // column -> field it reads
    std::vector<nodus::gpu::CpuLawLookup> lookups;                 // read before each step
};

struct MachineTable {
    std::string machine, class_path, class_text;
    std::uint64_t frame = 0;
    std::vector<LawStage> stages;
    std::vector<std::pair<std::string, std::string>> inputs, outputs;   // (socket or name, field)
    std::vector<std::pair<std::string, std::string>> previous;          // (field, of)
    std::map<std::string, int> delayed;   // input socket -> the frames late it reads its cable (a tape monitor's return)
    std::map<std::string, double> values;
    // A field's values one by one (a `values <field> <v0> <v1> ...` line): a constant row such as a tone row's harmonic
    // numbers. Written after `values`, from the field's first value; a shorter list leaves the rest as they are.
    std::map<std::string, std::vector<double>> vectors;
    // The table's scheduling contract (a `schedule` line, from the kind's origin): its class (realtime, normal,
    // background), its period and its deadline in seconds. Carried, not yet enforced: Nodus has no table class or
    // deadline scheduler, and a table runs every tick of its canvas.
    std::string schedule_class;
    double period_s = 0, deadline_s = 0;
};

// Read a machine table and its stages' manifests and class. A path starting ./ is relative to the table.
// On refusal returns false with the reason in *error.
bool read_machine_table(const std::string& path, MachineTable& out, std::string* error);

// Where a row tool product a table names is built: by default the product's own folder (<receipt folder>/module_library).
// A host whose products sit in a folder it will replace (a game's install) names a library root instead; each product
// is built under <root>/<the receipt's content hash>/, a folder that outlasts the install and is the same for the same
// product. Set before the first table that adopts.
void set_adoption_library(const std::string& root);

// A row tool product alone, for whoever lays its row themselves: builds and loads the wrapper of the product `receipt` names
// (once a process), the tool id it was loaded as ("" before that), and its row's settings: the field each column is.
bool adopt_row_tool(const std::string& receipt, std::string* error);
std::string adopted_tool(const std::string& receipt);
std::vector<std::uint8_t> tool_fields(const std::map<std::string, std::string>& bind);

// Register the table's rows in the process's tool registry, under ids "nodus.machine.<machine>.*". Once per kind:
// every table of the kind uses the same rows.
bool register_machine_rows(const MachineTable& table, std::string* error);

// Add one machine of the kind to `graph` as one stateful table: its rows, its class, each row's settings, and its
// values (the table's own, then `values` over them; each written into every value of its field). Returns the module
// index, or -1 with the reason in *error.
int32_t add_machine_table(NodusHeadlessGraph* graph, const MachineTable& table, const std::string& label,
                          const std::map<std::string, double>& values, std::string* error);

// A socketed single-chip table has its normal class and settings with an empty chip socket at boot. It has no
// contacts: its fields are its only pins.
int32_t add_socketed_machine_table(NodusHeadlessGraph* graph, const MachineTable& table,
                                   const std::string& label, std::string* error);
// The same socket with a machine table's contacts: an Input row per input socket, feed write, the chip when one is
// fitted, feed read, an Output row per output. Cables go on its contacts (machine_contact) once and stay there as
// chips are fitted and removed. It runs when every input holds a packet, and puts one packet on every output.
int32_t add_cabled_machine_socket(NodusHeadlessGraph* graph, const MachineTable& table,
                                  const std::string& label, std::string* error);
// Bind the already-adopted product, or clear the socket with an empty receipt. The table object, its contacts and
// the cables on them stay in place.
bool bind_machine_socket(NodusHeadlessGraph* graph, int32_t module, const MachineTable& table,
                         const std::string& receipt, std::string* error);
// The same, by the registered id of the chip's row tool (empty clears the socket).
bool bind_machine_socket_tool(NodusHeadlessGraph* graph, int32_t module, const MachineTable& table,
                              const std::string& tool, std::string* error);
// A bare socket with gate rows: each gate (a registered row tool id) runs, in order, before the chip on every run of
// the table; a gate that is a Break row and declines the flow skips the rest of the table on that tick (a timing card
// on the board decides whether the chip runs and writes its time step). The gates are bound with or without a chip,
// and stay in place as chips are fitted and removed: pass the same gates on every bind. Refused on a cabled socket.
bool bind_machine_socket_gated(NodusHeadlessGraph* graph, int32_t module, const MachineTable& table,
                               const std::string& tool, const std::vector<std::string>& gates, std::string* error);

// The contact of a socket of the table (an input's or an output's name), or -1.
int32_t machine_contact(const MachineTable& table, const std::string& socket);

// A bench (nodus.machine-bench.v1, turing tools/build_machine_bench.py): every machine of an origin, each one table
// of its kind, its settings, the media it starts with, and the cables between the tables.
struct MachineBench {
    struct Machine {
        std::string placement, kind, table_path;
        std::map<std::string, double> values;
    };
    struct Medium { std::string placement, field, kind, path; };
    struct Cable {
        std::string from, from_socket, to, to_socket;
        // The cable's contract (NodusCableContract), as its line names it after the sockets: any of bytes slots keep
        // type layout dtype backend delay on_change sparse accumulate threshold order plugged medium. What it does not
        // name (contract.given) is the host's: its FIFO, no delay beyond the input's own, every mode off.
        NodusCableContract contract{};
    };
    // A place (a `place <id> [<parent>]` line): a canvas held by a row of its parent place's canvas, or of the bench's
    // own graph when it names no parent. A house is a place, a room is a place in it, a shed is a place in a yard.
    // A rack (a `rack <id> [<parent>]` line; owner, 2026-12-18: "a rack so of course it has the ibm ring machine by
    // default, and it's going to auto wire the stack"): a table in its parent place (nodus_headless_add_rack), whose
    // machines are the places named in it, each a canvas row of the rack's table in the order written, the rack's
    // stack running down them. A rack holds no machine itself: a machine stands in one of its places.
    struct Place { std::string id, parent; bool rack = false; };
    // A port of the bench itself (a `port in|out <name> <placement> <socket>` line): the socket reached from outside
    // the bench, through every place between.
    struct Port {
        std::string name, placement, socket;
        bool input = true;
    };
    std::string identity;
    std::uint64_t frame = 0;
    double rate = 0;
    std::vector<Machine> machines;
    std::vector<Medium> media;
    std::vector<Cable> cables;
    std::vector<Place> places;
    std::map<std::string, std::string> at;     // placement -> the place it stands in (an `at <placement> <place>` line)
    std::map<std::string, std::string> chips;  // placement -> the chip in its socket (a `chip <placement> <tool id or receipt>` line)
    std::vector<Port> ports;
    std::map<std::string, MachineTable> kinds;   // each kind's table, read once
};

// Read a bench and every kind's table. On refusal returns false with the reason in *error.
bool read_machine_bench(const std::string& path, MachineBench& out, std::string* error);

// What add_machine_bench made: each machine's table, and the ports a host uses. An input socket no cable reaches is
// an input port "<placement>/<socket>" (the host feeds it; silence is a packet of zeros), and every output that is not
// a socket (a screen's landing "screen.<column>", a speaker's "audio.<column>") an output port "<placement>/<name>".
struct BenchGraph {
    std::map<std::string, int32_t> module;   // placement -> table, in graph_of(placement)
    std::vector<std::string> inputs, outputs;
    // A bench with places: each place's canvas, and the canvas each machine stands in. A machine in no place stands in
    // the bench's own graph and is not listed.
    std::map<std::string, NodusHeadlessGraph*> place;
    std::map<std::string, NodusHeadlessGraph*> standing;
    // A bench with places: each `port` line's canvas, where the host pushes or pulls it by name.
    std::map<std::string, NodusHeadlessGraph*> port_graph;
    // A bench with places: each cable between places, by its name, as the direct wire it is (its contract is read and
    // put with nodus_headless_get/set_wire_contract on any canvas of the tree).
    std::map<std::string, int32_t> wires;
    struct WantedPort { std::string name, placement; int32_t contact = -1; bool input = true; };
    std::vector<WantedPort> ports_wanted;
    // The silent packets each edge into a delayed input started with (its frames of delay): the host destroys them
    // when it is done with the bench.
    std::vector<std::uint64_t> primed;
};

// Register every kind's rows, add every machine as one table (exec mode `exec_mode`, or the default when < 0), connect
// every cable as an edge of `slots` tensor packets (a cable's own slots and keep when its line declares them: keep is
// the edge's top_k, so a slow or background reader takes the newest packets and never holds its writer back), and
// declare the ports.
//
// A bench with places (docs: a place is a canvas; a room is a place) nests them first, each place a canvas held by a
// canvas row ("nodus.canvas_row", which the host has registered) of its parent. A machine stands in its `at` place.
// A cable between machines in one place is an edge of its canvas; between places it is one FIFO the two canvases
// share (nodus_headless_join), whatever places lie between: the nesting decides who ticks whom, never where a cable
// may go. A kind whose table is a chip socket is added as a cabled socket, and a `chip` line fits its chip. In a bench with places only the `port` lines reach the host, as
// host ports of the canvas their machine stands in (out.port_graph); a placed machine's socket that nothing reaches is simply not plugged in, and its outputs
// that go nowhere drain into a one-packet port of its own place. A cable into a delayed input starts
// with that many frames of silence on its edge, so it may close a loop of machines; a loop with no delayed input is
// refused by the bench's composer before it gets here. A bench with such a seeded cable runs in Free only
// (exec_mode 3): in any other mode, the default included, it is refused before the graph changes, since a scheduled
// mode subscribes Input at the newest packet and would skip the silence. Returns false with the reason.
bool add_machine_bench(NodusHeadlessGraph* graph, const MachineBench& bench, int32_t exec_mode, int32_t slots,
                       BenchGraph& out, std::string* error);

// A bench's run-start state, which a canvas file does not carry (live samples are never saved, and a field's values
// are the run's): every machine's values into its fields, and every edge into a delayed input started with its frames
// of silence (out.primed). For a bench united into a graph from its saved canvas (nodus_headless_union_file):
// `out.module` names its tables there. add_machine_bench does the same for a bench it builds.
bool start_machine_bench(NodusHeadlessGraph* graph, const MachineBench& bench, BenchGraph& out, std::string* error);

}  // namespace nodus::machine
