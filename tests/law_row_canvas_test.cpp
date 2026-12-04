// A Turing law product as a stateful CPU law row in one headless canvas (include/cpu_fabric_dispatch_tool.h,
// include/law_feed_tools.h), fed by F64 sample packets on FIFOs:
//
//   feed write:  Input(1) | <law>.feed.write | Output(1)     F64 packet -> written into the sample input feeds
//   law:         Input(1) | <law>              | Output(1)    work token -> `steps` serial steps, state carried
//   feed read:   Input(1) | <law>.feed.read  | Output(1)     receipt -> F64 [outputs, steps * batch]
//   edges: feed write -> law -> feed read (lossless tensor FIFOs); ports "samples" (in), "outputs" (out).
//
// The law's state lives in the library between packets. Every output is compared with an expected stream.
//
// Usage: test_law_row_canvas <manifest> <inputs.f64> <expected.f64> <steps per packet> [tolerance]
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
    if (argc < 5) return fail("usage: test_law_row_canvas <manifest> <inputs.f64> <expected.f64> <steps> [tolerance]");
    Manifest m;
    if (!read_manifest(argv[1], m)) return fail("manifest");
    const auto inputs = read_f64(argv[2]), expected = read_f64(argv[3]);
    const auto steps = static_cast<std::uint32_t>(std::strtoul(argv[4], nullptr, 10));
    const double tolerance = argc > 5 ? std::strtod(argv[5], nullptr) : 1e-12;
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
    auto table = [&](const char* label, int x, const std::string& row) {
        GP_CanvasModuleDesc desc{};
        desc.x = x; desc.y = 0; desc.w = 420; desc.h = 320;
        std::snprintf(desc.label, sizeof(desc.label), "%s", label);
        const int idx = nodus_headless_add_module(graph, &desc);
        GP_CanvasModuleRowDesc rows[] = {{0, 0, 1, 0, nullptr}, {1, 0, 0, 1, row.c_str()}, {2, 0, 1, 0, nullptr}};
        if (idx < 0 || !nodus_headless_set_module_rows(graph, idx, rows, 3) ||
            !nodus_headless_set_module_stack_contract(graph, idx, 1)) return -1;
        return idx;
    };
    const int w = table("feed write", 0, write.id), l = table("law", 480, law.id), r = table("feed read", 960, read.id);
    if (w < 0 || l < 0 || r < 0) return fail("tables");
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

    std::vector<double> got(outputs.size() * samples, std::nan(""));
    int pushed = 0, pulled = 0;
    for (int tick = 0; tick < 100000 && pulled < packets; ++tick) {
        while (pushed < packets) {
            const std::uint64_t shape[2] = {sample_inputs.size(), per_packet};
            const auto packet = nodus_tensor_create(NODUS_DTYPE_F64, 2, shape);
            for (std::size_t j = 0; j < sample_inputs.size(); ++j)
                nodus_tensor_write(packet, j * per_packet * sizeof(double), inputs.data() + j * samples + pushed * per_packet,
                                   per_packet * sizeof(double));
            NodusHeadlessPublishResult res{};
            if (!nodus_headless_push_token_ex(graph, "samples", &packet, sizeof(packet), &res) || !res.accepted) {
                nodus_tensor_destroy(packet);
                break;
            }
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
            nodus_tensor_destroy(out);
            ++pulled;
        }
    }
    nodus_headless_destroy(graph);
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
