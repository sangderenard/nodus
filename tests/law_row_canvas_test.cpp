// A Turing law product as a stateful CPU law row in one headless canvas (include/cpu_fabric_dispatch_tool.h,
// include/law_feed_tools.h), fed by F64 sample packets on FIFOs:
//
//   feed write:  Input(1) | <law>.feed.write | tensor_returns | Output(1)   F64 packet -> the sample input feeds
//   law:         Input(1) | <law>            | tensor_returns | Output(1)   work token -> `steps` serial steps
//   feed read:   Input(1) | <law>.feed.read  | tensor_returns | Output(1)   receipt -> F64 [outputs, steps * batch]
//   canvas mint (include/canvas_mint.h): made on first use; each blank stream is a supply from it, by size:
//     U64 [4] work token -> feed write.1:blank      U64 [9] receipt -> law.1:blank
//     F64 [outputs, steps * batch] -> feed read.1:blank      F64 [sample inputs, steps * batch] -> canvas port "blanks"
//   edges: feed write -> law -> feed read (lossless tensor FIFOs); ports "samples" (in), "outputs" (out);
//          every return drains into the canvas mint's "returned": the three tables' returns rows and canvas port "spent".
//
// Every tensor of the run is a mint blank (tensor_mint.cpp, owner 2026-11-19; mint_blank.h): the three law rows are
// Borrowers and take their outputs from their "blank" ports; what they pop goes back through their table's returns
// row to the canvas mint, where the row of its size keeps it, zeroes it and lends it again. This host, the canvas's upper layer, takes sample
// blanks from "blanks", copies a packet of samples into each and pushes it on "samples"; it reads each output packet
// and hands it back on "spent". The law's state lives in the library between packets. Every output is
// compared with an expected stream; once the mints are primed the run must allocate fewer tensors than it has packets,
// and what outlives the canvas can only be the mints' stock.
//
// Usage: test_law_row_canvas <manifest> <inputs.f64> <expected.f64> <steps per packet> <nodus root>
//                            <module library root> <row build root> [tolerance]
//   manifest      the layout the Turing tool tools/build_law_nodus_row.py writes (nodus.cpu-law-row.v1)
//   inputs.f64    float64, [sample input][sample][lane] in manifest order
//   expected.f64  float64, [output][sample][lane] in manifest order
#include "kernel_library_session.h"
#include "canvas_mint.h"
#include "nodus_headless_abi.h"
#include "value_types.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {
constexpr std::uint64_t kCard = 11, kProcess = 1, kBase = 5000;

struct Column { std::uint32_t feed = 0; std::string name, role; };
struct Manifest {
    std::string dll, entry;
    std::uint64_t batch = 0;
    std::vector<Column> inputs, outputs;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> state;
    std::map<std::string, double> values;
};
bool read_manifest(const char* path, Manifest& m) {
    std::ifstream in(path);
    std::string line;
    if (!std::getline(in, line) || line.rfind("nodus.cpu-law-row.v1", 0) != 0) return false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::istringstream s(line);
        std::string key;
        if (!(s >> key)) continue;
        if (key == "dll") { std::getline(s >> std::ws, m.dll); }
        else if (key == "entry") s >> m.entry;
        else if (key == "batch") s >> m.batch;
        else if (key == "input" || key == "output") {
            std::uint32_t buffer = 0; Column c;
            if (!(s >> buffer >> c.feed >> c.name >> c.role)) return false;
            auto& list = key == "input" ? m.inputs : m.outputs;
            if (buffer != m.inputs.size() + m.outputs.size() || (key == "input" && !m.outputs.empty()))
                return false;                                  // buffers in order: inputs, then outputs
            list.push_back(c);
        } else if (key == "state") {
            std::uint32_t from = 0, to = 0;
            if (!(s >> from >> to)) return false;
            m.state.push_back({from, to});
        } else if (key == "value") {
            std::string name, text;
            if (!(s >> name >> text)) return false;
            m.values[name] = std::strtod(text.c_str(), nullptr);
        }
    }
    return !m.dll.empty() && !m.entry.empty() && m.batch && !m.inputs.empty() && !m.outputs.empty();
}
std::vector<double> read_f64(const char* path) {
    std::ifstream in(path, std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::vector<double> v(bytes.size() / sizeof(double));
    std::memcpy(v.data(), bytes.data(), v.size() * sizeof(double));
    return v;
}
std::uint64_t u64_tensor(const std::vector<std::uint64_t>& words) {
    const std::uint64_t shape[1] = {words.size()};
    const auto h = nodus_tensor_create(NODUS_DTYPE_U64, 1, shape);
    nodus_tensor_write(h, 0, words.data(), words.size() * sizeof(std::uint64_t));
    return h;
}
// One library request through the session's row: control U64[12] under its payload; returns the status.
std::uint64_t request(ITool& library, const std::array<std::uint64_t, 12>& control, std::uint64_t payload) {
    RawStackFrame frame;
    raw_stack_init_frame(frame, 4096);
    const auto c = u64_tensor(std::vector<std::uint64_t>(control.begin(), control.end()));
    raw_stack_push_abstract_tensor(frame, {c});
    raw_stack_push_abstract_tensor(frame, {payload});
    ToolStackContext context;
    context.stack.raw = &frame;
    library.execute_stack(context);
    std::uint64_t status = 99;
    nodus::tensors::AbstractTensorHandle receipt{};
    if (context.succeeded && raw_stack_pop_abstract_tensor(frame, receipt)) {
        nodus_tensor_read(receipt.id, 0, &status, sizeof(status));
        nodus_tensor_destroy(receipt.id);
    }
    nodus_tensor_destroy(c);
    raw_stack_free_mask(frame);
    if (frame.backend) gp_mem_backend_release(frame.backend);
    return status;
}
int fail(const char* what) {
    std::printf("FAIL %s\n", what);
    return 1;
}
}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc < 8)
        return fail("usage: test_law_row_canvas <manifest> <inputs.f64> <expected.f64> <steps> <nodus root> "
                    "<module library root> <row build root> [tolerance]");
    Manifest m;
    if (!read_manifest(argv[1], m)) return fail("manifest");
    const auto inputs = read_f64(argv[2]), expected = read_f64(argv[3]);
    const auto steps = static_cast<std::uint32_t>(std::strtoul(argv[4], nullptr, 10));
    const std::string nodus_root = argv[5], library_root = argv[6], bin_root = argv[7];
    const double tolerance = argc > 8 ? std::strtod(argv[8], nullptr) : 1e-12;
    std::vector<std::uint32_t> sample_inputs, outputs, sampled;
    for (const auto& c : m.inputs) if (c.role == "sample") { sample_inputs.push_back(c.feed); sampled.push_back(c.feed); }
    for (const auto& c : m.outputs) { outputs.push_back(c.feed); if (c.role == "sample") sampled.push_back(c.feed); }
    const std::uint64_t per_packet = std::uint64_t(steps) * m.batch;
    if (!steps || sample_inputs.empty() || inputs.size() % (sample_inputs.size() * per_packet)) return fail("input stream size");
    const std::uint64_t samples = inputs.size() / sample_inputs.size();   // per feed, lanes included
    const int packets = static_cast<int>(samples / per_packet);
    if (expected.size() != outputs.size() * samples) return fail("expected stream size");

    nodus::gpu::KernelLibrarySession session(tool_registry_global());
    if (!session) return fail("no state library");
    ITool& library = session.library_row();
    std::array<std::uint64_t, 12> card{1, kCard, kProcess, 0, 64ull << 20};
    for (std::size_t d = 0; d < session.library().device_count() && d < 3; ++d) card[5 + d] = 1ull << 20;
    const auto dummy = u64_tensor({0});
    if (request(library, card, dummy) != 0) return fail("Card");
    nodus_tensor_destroy(dummy);
    // Every feed: sample feeds hold steps * batch values, state and parameter feeds batch copies of their value.
    auto put = [&](const Column& c) {
        const bool per = std::find(sampled.begin(), sampled.end(), c.feed) != sampled.end();
        std::vector<double> v(per ? per_packet : m.batch, 0.0);
        if (!per) {
            auto it = m.values.find(c.name);
            if (it == m.values.end()) { std::printf("no value for %s\n", c.name.c_str()); return false; }
            std::fill(v.begin(), v.end(), it->second);
        }
        const std::uint64_t shape[1] = {v.size()};
        const auto t = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
        nodus_tensor_write(t, 0, v.data(), v.size() * sizeof(double));
        const bool ok = request(library, {2, kCard, kProcess, kBase + c.feed}, t) == 0;
        nodus_tensor_destroy(t);
        return ok;
    };
    for (const auto& c : m.inputs) if (!put(c)) return fail("Put input feed");
    for (const auto& c : m.outputs) if (!put(c)) return fail("Put output feed");

    nodus::gpu::CpuLawSettings law;
    law.id = "nodus.law.cpu." + m.entry; law.dll = m.dll; law.entry = m.entry; law.batch = m.batch; law.steps = steps;
    law.program_id = 1;
    law.layout = {};
    law.layout.kind = nodus::gpu::CpuLawLayout::Kind::Law;
    for (const auto& c : m.inputs) law.layout.inputs.push_back(c.feed);
    law.layout.outputs = outputs; law.layout.per_sample = sampled; law.layout.state = m.state;
    nodus::gpu::LawFeedSettings write{law.id + ".feed.write", kCard, kBase, m.batch, steps, sample_inputs};
    nodus::gpu::LawFeedSettings read{law.id + ".feed.read", kCard, kBase, m.batch, steps, outputs};
    if (!session.register_law_program(law, write, read)) {
        std::printf("law layout valid %d, feed write valid %d, feed read valid %d\n", int(law.layout.valid()),
                    int(write.valid()), int(read.valid()));
        return fail("register_law_program");
    }

    auto* graph = nodus_headless_create();
    if (!graph) return fail("nodus_headless_create");
    if (!nodus_headless_set_scheduler_mode(graph, 1)) return fail("scheduler");
    // The mint's return path (tool_api.h ToolTensorRole): the three rows are Borrowers, so each table gets a
    // tensor_returns row, whose "returns" port drains into the canvas mint's "returned" port.
    char mint_id[1024] = {}, returns_id[1024] = {};
    auto build_row = [&](const char* name, char* id) {
        const std::string source = library_root + "/source/tools/" + name + ".cpp";
        return nodus_headless_build_plugin_source(source.c_str(), nodus_root.c_str(), bin_root.c_str(), id, 1024) != 0;
    };
    if (!build_row("tensor_mint", mint_id) || !build_row("tensor_returns", returns_id)) return fail("build mint/returns rows");
    auto table = [&](const char* label, int x, const std::string& row) {
        GP_CanvasModuleDesc desc{};
        desc.x = x; desc.y = 0; desc.w = 420; desc.h = 320;
        std::snprintf(desc.label, sizeof(desc.label), "%s", label);
        const int idx = nodus_headless_add_module(graph, &desc);
        GP_CanvasModuleRowDesc rows[] = {{0, 0, 1, 0, nullptr}, {1, 0, 0, 1, row.c_str()}, {1, 0, 0, 1, returns_id},
                                         {2, 0, 1, 0, nullptr}};
        if (idx < 0 || !nodus_headless_set_module_rows(graph, idx, rows, 4) ||
            !nodus_headless_set_module_stack_contract(graph, idx, 1)) return -1;
        return idx;
    };
    const int w = table("feed write", 0, write.id), l = table("law", 480, law.id), r = table("feed read", 960, read.id);
    if (w < 0 || l < 0 || r < 0) return fail("tables");
    // The canvas mint (include/canvas_mint.h), made on first use: every blank stream is a supply from it, every return
    // a drain into it. Each size lands in its class table as a tensor_mint row pushed by the Plugin-menu operator.
    char canvas_row_id[1024] = {}, learner_id[1024] = {};
    if (!build_row("canvas_row", canvas_row_id) || !build_row("mint_learner", learner_id))
        return fail("build canvas row / mint learner");
    const int tensor_type = nodus_headless_abstract_tensor_type_id();
    NodusHeadlessFifoConfig lossless{8, 4, 0, tensor_type, 2, 16, 0};
    auto edge = [&](int a, int b) {   // contact 1 is a table's output, contact 0 its input
        GP_CanvasEdgeDesc e{};
        e.a_module = a; e.a_contact_idx = 1; e.b_module = b; e.b_contact_idx = 0;
        const int idx = nodus_headless_add_edge(graph, &e, 0);
        return idx >= 0 && nodus_headless_configure_edge_fifo(graph, idx, &lossless);
    };
    if (!edge(w, l) || !edge(l, r)) return fail("edges");
    if (!nodus_headless_declare_input_port_ex(graph, "samples", w, 0, &lossless)) return fail("samples port");
    if (!nodus_headless_declare_output_port_ex(graph, "outputs", r, 1, &lossless, 1)) return fail("outputs port");
    constexpr int kRowPortBase = 20000, kRowPortStride = 64;   // canvas_abi.h GP_CANVAS_ROW_PORT_*
    auto row_contact = [](int row, int port) { return kRowPortBase + row * kRowPortStride + port; };
    // Each table's tensor_returns row (row 2, its port "returns") drains into the mint; each law row's "blank" (row 1,
    // port 0) is supplied by it.
    for (const int t : {w, l, r})
        if (nodus_headless_canvas_mint_drain(graph, canvas_row_id, mint_id, learner_id, t, row_contact(2, 0)) < 0)
            return fail("drain a returns row into the canvas mint");
    std::vector<int> blank_edges;   // drained by this host at the end: blanks lent and never taken
    struct Supply { int table; int dtype; std::uint32_t rank; std::uint64_t shape[2]; };
    const Supply supplies[] = {{w, NODUS_DTYPE_U64, 1, {4, 0}},                                    // work token
                               {l, NODUS_DTYPE_U64, 1, {9, 0}},                                    // receipt
                               {r, NODUS_DTYPE_F64, 2, {outputs.size(), per_packet}}};             // output packet
    for (const auto& s : supplies) {
        const int idx = nodus_headless_canvas_mint_supply(graph, canvas_row_id, mint_id, learner_id, s.table, row_contact(1, 0),
                                                          s.dtype, s.rank, s.shape);
        if (idx < 0) return fail("supply a law row from the canvas mint");
        blank_edges.push_back(idx);
    }
    // This host's two canvas ports: the sample blanks come out on "blanks", supplied by the mint; the output packets
    // it has read go back on "spent", drained into it.
    const int blanks = nodus_headless_declare_canvas_port(graph, "blanks", 0, 1);
    const int spent = nodus_headless_declare_canvas_port(graph, "spent", 1, 1);
    const int root = nodus_headless_canvas_root_module(graph);
    if (blanks < 0 || spent < 0 || root < 0) return fail("canvas ports");
    {
        const std::uint64_t shape[2] = {sample_inputs.size(), per_packet};
        if (nodus_headless_canvas_mint_supply(graph, canvas_row_id, mint_id, learner_id, root, blanks, NODUS_DTYPE_F64, 2, shape) < 0)
            return fail("supply the sample blanks");
        if (nodus_headless_canvas_mint_drain(graph, canvas_row_id, mint_id, learner_id, root, spent) < 0)
            return fail("drain the spent outputs");
    }
    const int mint = nodus_headless_canvas_mint(graph, canvas_row_id, mint_id, learner_id);
    NodusHeadlessGraph* mint_canvas = mint >= 0 ? nodus_headless_row_canvas(graph, mint, 0) : nullptr;
    if (!mint_canvas || nodus_headless_canvas_mint(graph, canvas_row_id, mint_id, learner_id) != mint) return fail("one canvas mint");
    {
        int sized = 0, classes = 0;
        const std::string prefix = nodus::canvas_mint::kClassLabelPrefix;
        for (int t = 0; t < nodus_headless_get_module_count(mint_canvas); ++t) {
            GP_CanvasModuleDesc d{};
            if (!nodus_headless_get_module_desc(mint_canvas, t, &d) || std::string(d.label).rfind(prefix, 0) != 0) continue;
            ++classes;
            for (int row = 0; row < nodus_headless_get_module_row_count(mint_canvas, t); ++row) {
                std::uint8_t state[nodus::canvas_mint::kMintStateBytes + 8] = {};
                std::size_t size = 0;
                std::int32_t dtype = 0;
                if (nodus_headless_get_row_state(mint_canvas, t, row, state, sizeof(state), &size) &&
                    size == nodus::canvas_mint::kMintStateBytes) {
                    std::memcpy(&dtype, state + 8, sizeof(dtype));
                    if (dtype > 0) ++sized;   // a gate has no size
                }
            }
        }
        std::printf("canvas mint: table %d, %d sized mint rows across %d class tables, %d nested canvas ports\n", mint,
                    sized, classes, nodus_headless_canvas_port_count(mint_canvas));
        // The input and output packet routes share a mint row when their typed shapes match.
        const int expected_sizes = std::size(supplies) + (sample_inputs.size() != outputs.size());
        if (classes != nodus::canvas_mint::kSizeClassCount || sized != expected_sizes)
            return fail("the canvas mint's class tables");
    }

    // Live tensors: the arena's leases. Every tensor of the run is a mint blank and goes back to its mint.
    auto live = [] { NodusArenaStats s{}; nodus_tensor_arena_stats(&s); return s; };
    const auto start = live();
    for (int k = 0; k < 4; ++k) if (!nodus_headless_step(graph, 1.0 / 60.0)) return fail("step");
    const auto before = live();
    // Tensor handle ids come from one rising counter (in_memory_backend.cpp g_next_id): a probe made and freed before
    // and after the packets shows how many tensors the run created.
    auto probe_id = [] {
        const std::uint64_t one[1] = {1};
        const auto h = nodus_tensor_create(NODUS_DTYPE_U64, 1, one);
        nodus_tensor_destroy(h);
        return h;
    };
    const auto id_before = probe_id();

    std::vector<double> got(outputs.size() * samples, std::nan(""));
    int pushed = 0, pulled = 0;
    std::vector<std::uint64_t> used;   // the distinct blanks this host filled
    std::vector<std::uint64_t> outs;   // the distinct output packets it read
    std::uint64_t held = 0;            // a filled blank the samples port refused, pushed again next tick
    int unreturned = 0;                // output packets the "spent" port refused
    // Speed: the packet loop's wall time and ticks, and the most tensors live at once (the arena's leases, sampled
    // after every tick: blanks in flight plus every mint's stock).
    std::uint64_t peak_live = live().active_leases;
    int ticks = 0;
    const auto t0 = std::chrono::steady_clock::now();
    for (int tick = 0; tick < 100000 && pulled < packets; ++tick) {
        while (pushed < packets) {
            std::uint64_t packet = held;
            if (!packet) {
                std::size_t written = 0;
                if (!nodus_headless_canvas_port_consume(graph, "blanks", &packet, sizeof(packet), &written) ||
                    written != sizeof(packet)) break;
                NodusTensorDesc d{};
                if (nodus_tensor_describe(packet, &d) != NODUS_OK || d.dtype != NODUS_DTYPE_F64 ||
                    d.total_bytes != sample_inputs.size() * per_packet * sizeof(double)) return fail("blank size");
                for (std::size_t j = 0; j < sample_inputs.size(); ++j)
                    nodus_tensor_write(packet, j * per_packet * sizeof(double),
                                       inputs.data() + j * samples + pushed * per_packet, per_packet * sizeof(double));
                if (std::find(used.begin(), used.end(), packet) == used.end()) used.push_back(packet);
            }
            NodusHeadlessPublishResult res{};
            if (!nodus_headless_push_token_ex(graph, "samples", &packet, sizeof(packet), &res) || !res.accepted) {
                held = packet;
                break;
            }
            held = 0;
            ++pushed;
        }
        if (!nodus_headless_step(graph, 1.0 / 60.0)) return fail("step");
        ++ticks;
        peak_live = std::max<std::uint64_t>(peak_live, live().active_leases);
        std::uint64_t out = 0;
        std::size_t written = 0;
        while (pulled < packets && nodus_headless_pull_token(graph, "outputs", &out, sizeof(out), &written) && written == 8) {
            NodusTensorDesc d{};
            if (nodus_tensor_describe(out, &d) != NODUS_OK || d.dtype != NODUS_DTYPE_F64 ||
                d.total_bytes != outputs.size() * per_packet * sizeof(double)) return fail("output packet");
            for (std::size_t j = 0; j < outputs.size(); ++j)
                nodus_tensor_read(out, j * per_packet * sizeof(double), got.data() + j * samples + pulled * per_packet,
                                  per_packet * sizeof(double));
            if (std::find(outs.begin(), outs.end(), out) == outs.end()) outs.push_back(out);
            if (!nodus_headless_canvas_port_publish(graph, "spent", &out, sizeof(out))) {
                nodus_tensor_destroy(out);   // the return edge is full: this one is not recycled
                ++unreturned;
            }
            ++pulled;
        }
    }
    const double loop_us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    std::printf("SPEED packets %d ticks %d wall %.1f us per packet %.1f us per tick %.1f us; peak live tensors %llu\n",
                pulled, ticks, loop_us, loop_us / std::max(pulled, 1), loop_us / std::max(ticks, 1),
                (unsigned long long)peak_live);
    for (int k = 0; k < 16; ++k) if (!nodus_headless_step(graph, 1.0 / 60.0)) return fail("step");   // returns drain
    const auto after = live();
    const auto created = probe_id() - id_before - 1;
    std::printf("live tensors (arena leases) before the packets %llu, after them %llu; tensors created during the "
                "run %llu\n", (unsigned long long)before.active_leases, (unsigned long long)after.active_leases,
                (unsigned long long)created);
    std::printf("sample packets: %d pushed in %zu distinct mint blanks; output packets: %d read in %zu distinct\n",
                pushed, used.size(), pulled, outs.size());
    // The learner: a returned tensor of a size no class holds (F64[3]) reaches it past the last gate; it asks the mint
    // canvas, through its hook port, for a mint row of that size in class 0, and hands the tensor back to the first
    // gate, where the new row keeps it.
    auto class_rows = [&](NodusHeadlessGraph* c, int k, int32_t dtype, std::uint32_t rank, const std::uint64_t* shape) {
        const int t = [&] {
            for (int i = 0; i < nodus_headless_get_module_count(c); ++i) {
                GP_CanvasModuleDesc d{};
                if (nodus_headless_get_module_desc(c, i, &d) &&
                    std::string(d.label) == std::string(nodus::canvas_mint::kClassLabelPrefix) + std::to_string(k))
                    return i;
            }
            return -1;
        }();
        int n = 0;
        for (int row = 0; t >= 0 && row < nodus_headless_get_module_row_count(c, t); ++row) {
            std::uint8_t state[nodus::canvas_mint::kMintStateBytes + 8] = {};
            std::size_t size = 0;
            if (nodus_headless_get_row_state(c, t, row, state, sizeof(state), &size) &&
                nodus::canvas_mint::mint_state_is_size(state, size, dtype, rank, shape)) ++n;
        }
        return n;
    };
    const std::uint64_t probe_shape[1] = {3};
    const auto probe = nodus_tensor_create(NODUS_DTYPE_F64, 1, probe_shape);
    if (!probe || class_rows(mint_canvas, 0, NODUS_DTYPE_F64, 1, probe_shape) != 0) return fail("probe size is new");
    if (!nodus_headless_canvas_port_publish(graph, "spent", &probe, sizeof(probe))) return fail("return the probe");
    int learned_at = -1;
    for (int k = 0; k < 64 && learned_at < 0; ++k) {
        if (!nodus_headless_step(graph, 1.0 / 60.0)) return fail("step");
        if (class_rows(mint_canvas, 0, NODUS_DTYPE_F64, 1, probe_shape) == 1) learned_at = k + 1;
    }
    for (int k = 0; k < 8; ++k) if (!nodus_headless_step(graph, 1.0 / 60.0)) return fail("step");
    NodusTensorDesc probe_desc{};
    const bool probe_kept = nodus_tensor_describe(probe, &probe_desc) == NODUS_OK;
    std::printf("mint learner: an F64[3] mint row in class 0 after %d ticks; the probe tensor %s\n", learned_at,
                probe_kept ? "kept" : "gone");
    if (learned_at < 0 || class_rows(mint_canvas, 0, NODUS_DTYPE_F64, 1, probe_shape) != 1)
        return fail("the learner did not push a mint row for the new size");
    if (!probe_kept) return fail("the probe tensor was destroyed, not kept by its new mint row");
    // The learned row is the canvas's: a mint table reloaded from the canvas row's saved state has it.
    {
        std::size_t bytes = 0;
        nodus_headless_get_row_state(graph, mint, 0, nullptr, 0, &bytes);
        std::vector<std::uint8_t> saved(bytes);
        if (!bytes || !nodus_headless_get_row_state(graph, mint, 0, saved.data(), saved.size(), &bytes))
            return fail("save the mint canvas");
        auto* again = nodus_headless_create();
        GP_CanvasModuleDesc d{};
        d.w = 420; d.h = 160;
        std::snprintf(d.label, sizeof(d.label), "%s", nodus::canvas_mint::kMintLabel);
        const int t = again ? nodus_headless_add_module(again, &d) : -1;
        const GP_CanvasModuleRowDesc rows[] = {{1, 0, 0, 1, canvas_row_id}};
        NodusHeadlessGraph* reloaded = t >= 0 && nodus_headless_set_module_rows(again, t, rows, 1) &&
                                               nodus_headless_set_row_state(again, t, 0, saved.data(), saved.size())
                                           ? nodus_headless_row_canvas(again, t, 0) : nullptr;
        const int rows_again = reloaded ? class_rows(reloaded, 0, NODUS_DTYPE_F64, 1, probe_shape) : -1;
        std::printf("reloaded mint canvas: %d F64[3] mint row(s) in class 0\n", rows_again);
        if (again) nodus_headless_destroy(again);
        if (rows_again != 1) return fail("the learned mint row did not survive a save and reload");
    }
    // The blanks still on the "blanks" edge were lent to this host and never used: it frees them, as an upper layer
    // that stops reading must (a canvas does not free the handles queued on its edges when it is destroyed).
    int unused = held ? 1 : 0;
    if (held) nodus_tensor_destroy(held);
    for (;;) {
        std::uint64_t blank = 0;
        std::size_t written = 0;
        if (!nodus_headless_canvas_port_consume(graph, "blanks", &blank, sizeof(blank), &written) || written != 8) break;
        nodus_tensor_destroy(blank);
        ++unused;
    }
    for (const int e : blank_edges)
        for (;;) {
            std::uint64_t blank = 0;
            std::size_t written = 0;
            if (!nodus_headless_consume_edge_token(graph, e, &blank, sizeof(blank), &written) || written != 8) break;
            nodus_tensor_destroy(blank);
            ++unused;
        }
    std::printf("unused blanks freed at the end %d; output packets not returned %d\n", unused, unreturned);
    nodus_headless_destroy(graph);
    const auto end = live();
    // What may outlive the canvas is the mints' stock: blanks each zeroed and keeps (at most its class's depth), freed
    // when its row is unregistered. A handle lost per packet would show as more than that, and as allocations in the run.
    using nodus::canvas_mint::class_of;
    using nodus::canvas_mint::kSizeClasses;
    const std::uint64_t sample_depth = kSizeClasses[class_of(8ull * sample_inputs.size() * per_packet)].depth;
    const std::uint64_t stock_bound = kSizeClasses[class_of(8 * 4)].depth + kSizeClasses[class_of(8 * 9)].depth +
                                      kSizeClasses[class_of(8ull * outputs.size() * per_packet)].depth + sample_depth +
                                      1;   // the probe, kept by its learned mint row
    int stock = 0;
    for (const auto id : used) { NodusTensorDesc d{}; if (nodus_tensor_describe(id, &d) == NODUS_OK) ++stock; }
    std::printf("live tensors before the canvas %llu, after it was destroyed %llu (the four mints' stock, at most %llu; "
                "the sample mint's %d)\n",(unsigned long long)start.active_leases, (unsigned long long)end.active_leases,
                (unsigned long long)stock_bound, stock);
    if (end.active_leases - start.active_leases > stock_bound || static_cast<std::uint64_t>(stock) > sample_depth)
        return fail("tensor handles leaked");
    if (created >= static_cast<std::uint64_t>(packets)) return fail("the run creates tensors per packet");
    std::printf("packets pushed %d pulled %d of %d (%u samples x %llu lanes each)\n", pushed, pulled, packets, steps,
                static_cast<unsigned long long>(m.batch));
    if (pulled != packets) return fail("not every packet came back");

    int failures = 0;
    for (std::size_t j = 0; j < outputs.size(); ++j) {
        double worst = 0, worst_abs = 0;
        std::uint64_t at = 0;
        for (std::uint64_t i = 0; i < samples; ++i) {
            const double a = got[j * samples + i], b = expected[j * samples + i];
            const double scale = std::max(std::fabs(a), std::fabs(b));
            const double rel = a == b ? 0.0 : (scale > 0 ? std::fabs(a - b) / scale : 0.0);
            if (!(rel <= worst) || std::isnan(a)) { worst = std::isnan(a) ? INFINITY : rel; at = i; }
            worst_abs = std::max(worst_abs, std::fabs(a - b));
        }
        std::printf("%-24s max relative %.3e (sample %llu: %.17g vs %.17g) max absolute %.3e\n",
                    m.outputs[j].name.c_str(), worst, static_cast<unsigned long long>(at), got[j * samples + at],
                    expected[j * samples + at], worst_abs);
        if (!(worst <= tolerance)) ++failures;
    }
    for (std::size_t j = 0; j < outputs.size(); ++j) {
        if (m.outputs[j].name.find("blown") == std::string::npos) continue;
        std::uint64_t first = 0;
        while (first < samples && got[j * samples + first] == 0) ++first;
        std::printf("%s first nonzero at sample %lld\n", m.outputs[j].name.c_str(),
                    first < samples ? static_cast<long long>(first) : -1ll);
    }
    // The state the library holds after the last packet.
    for (const auto& [from, to] : m.state) {
        auto loan = session.library().borrow_cpu(kCard, kBase + to, false);
        const auto name = std::find_if(m.inputs.begin(), m.inputs.end(), [&](const Column& c) { return c.feed == to; });
        if (loan && name != m.inputs.end())
            std::printf("state %s after packet %d: %.17g\n", name->name.c_str(), packets, static_cast<const double*>(loan.data())[0]);
    }
    if (failures) return fail("outputs differ from the expected stream");
    std::printf("PASSED: %d packets through feed write -> law -> feed read, state carried in the library\n", packets);
    return 0;
}
