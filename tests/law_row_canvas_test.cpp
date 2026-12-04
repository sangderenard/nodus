// A Turing law product as a stateful CPU law row in one headless canvas (include/cpu_fabric_dispatch_tool.h,
// include/law_feed_tools.h), fed by F64 sample packets on FIFOs:
//
//   feed write:  Input(1) | <law>.feed.write | tensor_returns | Output(1)   F64 packet -> the sample input feeds
//   law:         Input(1) | <law>            | tensor_returns | Output(1)   work token -> `steps` serial steps
//   feed read:   Input(1) | <law>.feed.read  | tensor_returns | Output(1)   receipt -> F64 [outputs, steps * batch]
//   mint bin: tensor_mint x 5, greedy, mixed sizes (one table holds every size), pushed by the Plugin-menu operator
//   and cloned by the clone operator; the run uses the clone:
//     row 0 F64 [outputs, steps * batch]  blank0 -> feed read.1:blank
//     row 1 U64 [4] work token            blank0 -> feed write.1:blank
//     row 2 F64 [sample inputs, steps * batch]  blank0 -> canvas port "blanks" (out)
//     row 3 U64 [9] receipt               blank0 -> law.1:blank
//     row 4 no size: the trash for sizes no row keeps
//   edges: feed write -> law -> feed read (lossless tensor FIFOs); ports "samples" (in), "outputs" (out);
//          every return enters at the clone's row 0 "returned": the three tables' returns rows and canvas port "spent" (in).
//
// Every tensor of the run is a mint blank (tensor_mint.cpp, owner 2026-11-19; mint_blank.h): the three law rows are
// Borrowers and take their outputs from their "blank" ports; what they pop goes back through their table's returns
// row to the mint table, where the row of its size keeps it, zeroes it and lends it again. This host, the canvas's upper layer, takes sample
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
#include "nodus_headless_abi.h"
#include "value_types.h"

#include <algorithm>
#include <array>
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
    // The mint table's return path (tool_api.h ToolTensorRole): the three rows are Borrowers, so each table gets a
    // tensor_returns row, whose "returns" port feeds the mint table's "returned" port.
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
    // One table of greedy mints (tensor_mint.cpp, owner 2026-12-04), sizes mixed in no particular order, built and
    // expanded only through the canvas operators (nodus_headless_push_plugin_row, nodus_headless_module_action):
    //   tensor_mint: output | token | sample | receipt | no size (the trash)
    // Each row's size is its saved state, set as a size class's default parameters would be. The table is then cloned
    // (parallel expansion: the clone carries its rows' states) and the run uses the clone; every return enters at its
    // row 0.
    const int template_mint = [&] {
        GP_CanvasModuleDesc desc{};
        desc.x = 0; desc.y = 400; desc.w = 420; desc.h = 480;
        std::snprintf(desc.label, sizeof(desc.label), "%s", "mint bin");
        const int idx = nodus_headless_add_module(graph, &desc);
        GP_CanvasModuleRowDesc rows[] = {{1, 0, 0, 1, mint_id}};
        if (idx < 0 || !nodus_headless_set_module_rows(graph, idx, rows, 1) ||
            !nodus_headless_set_module_stack_contract(graph, idx, 1)) return -1;
        for (int k = 0; k < 4; ++k)
            if (nodus_headless_push_plugin_row(graph, idx, mint_id) != k + 1) return -1;
        return idx;
    }();
    if (template_mint < 0) return fail("mint table through the canvas operators");
    constexpr int kOutputRow = 0, kTokenRow = 1, kSampleRow = 2, kReceiptRow = 3;
    auto mint_state = [](int dtype, std::uint64_t d0, std::uint64_t d1) {   // tensor_mint.cpp "MNT1" v1
        std::vector<std::uint8_t> b(8 + 8 + 32 + 8);
        const std::uint32_t head[2] = {0x31544E4Du, 1};
        const std::int32_t kind[2] = {dtype, d1 ? 2 : 1};
        const std::uint64_t shape[4] = {d0, d1, 0, 0}, depth = 8;
        std::memcpy(b.data(), head, 8); std::memcpy(b.data() + 8, kind, 8);
        std::memcpy(b.data() + 16, shape, 32); std::memcpy(b.data() + 48, &depth, 8);
        return b;
    };
    const std::pair<int, std::vector<std::uint8_t>> classes[4] = {
        {kOutputRow, mint_state(NODUS_DTYPE_F64, outputs.size(), per_packet)},
        {kTokenRow, mint_state(NODUS_DTYPE_U64, 4, 0)},
        {kSampleRow, mint_state(NODUS_DTYPE_F64, sample_inputs.size(), per_packet)},
        {kReceiptRow, mint_state(NODUS_DTYPE_U64, 9, 0)}};
    for (const auto& [row, state] : classes)
        if (!nodus_headless_set_row_state(graph, template_mint, row, state.data(), state.size())) return fail("mint size");
    const int mint = nodus_headless_module_action(graph, template_mint, GP_CANVAS_ACTION_MODULE_CLONE);
    if (mint < 0 || mint == template_mint) return fail("clone through the canvas operator");
    for (const auto& [row, state] : classes) {   // the clone carries the sizes
        std::vector<std::uint8_t> got(state.size() + 16);
        std::size_t size = 0;
        if (!nodus_headless_get_row_state(graph, mint, row, got.data(), got.size(), &size) || size != state.size() ||
            std::memcmp(got.data(), state.data(), size) != 0) return fail("the clone did not carry a mint's size");
    }
    std::printf("mint bin: 4 of its 5 rows pushed by the Plugin-menu operator, cloned by the clone operator (table %d -> %d)\n",
                template_mint, mint);
    const std::string M = "#" + std::to_string(mint);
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
    NodusHeadlessFifoConfig returns = lossless;
    returns.slots = 16;   // a whole tick of a table's returns
    auto pair = [&](const std::string& text, const NodusHeadlessFifoConfig& fifo) {
        char error[512] = {};
        const int idx = nodus_headless_apply_port_pair(graph, text.c_str(), error, sizeof(error));
        if (idx < 0 || !nodus_headless_configure_edge_fifo(graph, idx, &fifo)) {
            std::printf("port pair %s: %s\n", text.c_str(), error);
            return -1;
        }
        return idx;
    };
    for (const char* t : {"feed write", "law", "feed read"})
        if (pair(std::string(t) + ".2:returns > " + M + ".0:returned", returns) < 0) return fail("returns port pair");
    std::vector<int> blank_edges;   // drained by this host at the end: blanks lent and never taken
    for (const auto& [row, borrower] : {std::pair{kTokenRow, "feed write"}, std::pair{kReceiptRow, "law"},
                                        std::pair{kOutputRow, "feed read"}}) {
        const int idx = pair(M + "." + std::to_string(row) + ":blank0 > " + borrower + ".1:blank", lossless);
        if (idx < 0) return fail("blank port pair");
        blank_edges.push_back(idx);
    }
    // This host's two canvas ports: the sample blanks come out on "blanks" (the sample row's port 1, "blank0"); the
    // output packets it has read go back on "spent" to the mint table's row 1 (its port 0, "returned").
    constexpr int kRowPortBase = 20000, kRowPortStride = 64;   // canvas_abi.h GP_CANVAS_ROW_PORT_*
    const int blanks = nodus_headless_declare_canvas_port(graph, "blanks", 0, 1);
    const int spent = nodus_headless_declare_canvas_port(graph, "spent", 1, 1);
    const int root = nodus_headless_canvas_root_module(graph);
    if (blanks < 0 || spent < 0 || root < 0) return fail("canvas ports");
    {
        GP_CanvasEdgeDesc e{};
        e.a_module = mint; e.a_contact_idx = kRowPortBase + kSampleRow * kRowPortStride + 1;
        e.b_module = root; e.b_contact_idx = blanks;
        const int idx = nodus_headless_add_edge(graph, &e, 0);
        if (idx < 0 || !nodus_headless_configure_edge_fifo(graph, idx, &lossless)) return fail("blanks port");
        GP_CanvasEdgeDesc back{};
        back.a_module = root; back.a_contact_idx = spent;
        back.b_module = mint; back.b_contact_idx = kRowPortBase + 0 * kRowPortStride + 0;
        const int bidx = nodus_headless_add_edge(graph, &back, 0);
        if (bidx < 0 || !nodus_headless_configure_edge_fifo(graph, bidx, &returns)) return fail("spent outputs port");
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
    for (int k = 0; k < 16; ++k) if (!nodus_headless_step(graph, 1.0 / 60.0)) return fail("step");   // returns drain
    const auto after = live();
    const auto created = probe_id() - id_before - 1;
    std::printf("live tensors (arena leases) before the packets %llu, after them %llu; tensors created during the "
                "run %llu\n", (unsigned long long)before.active_leases, (unsigned long long)after.active_leases,
                (unsigned long long)created);
    std::printf("sample packets: %d pushed in %zu distinct mint blanks; output packets: %d read in %zu distinct\n",
                pushed, used.size(), pulled, outs.size());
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
    // What may outlive the canvas is the mints' stock: blanks each zeroed and keeps (at most its depth, 8), freed when
    // its row is unregistered. A handle lost per packet would show as more than that, and as allocations in the run.
    int stock = 0;
    for (const auto id : used) { NodusTensorDesc d{}; if (nodus_tensor_describe(id, &d) == NODUS_OK) ++stock; }
    std::printf("live tensors before the canvas %llu, after it was destroyed %llu (the four mints' stock; the sample "
                "mint's %d)\n", (unsigned long long)start.active_leases, (unsigned long long)end.active_leases, stock);
    if (end.active_leases - start.active_leases > 4 * 8 || stock > 8) return fail("tensor handles leaked");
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
