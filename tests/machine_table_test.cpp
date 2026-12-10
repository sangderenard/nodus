// A machine as one stateful table (include/table_object.h): the table's representative class holds every column of
// the machine's law, and all its rows share that object.
//
//   machine:  Input | Input | <law>.feed.write | <law> | <law>.feed.read | Output
//             one Input row per sample input (each its own canvas port, the cable it would be), feed write copying
//             each packet into its field, the CPU law row running `steps` serial steps on the fields (its state carried
//             in the object between packets), feed read pushing the first output's field as a packet, one Output row.
//
// No library, work token or receipt passes between the rows: they share the table's fields. The host sets the
// parameters and initial state by writing the fields. Every output packet is compared with the expected stream, and
// after each packet the other outputs are read from the object's fields and compared too.
//
// Usage: machine_table_test <manifest> <inputs.f64> <expected.f64> <steps per packet> <nodus root>
//                           <module library root> <row build root> [tolerance]
//   manifest      nodus.cpu-law-row.v1 (turing tools/build_law_nodus_row.py)
//   inputs.f64    float64, [sample input][sample] in manifest order (batch 1)
//   expected.f64  float64, [output][sample] in manifest order
#include "cpu_fabric_dispatch_tool.h"
#include "law_feed_tools.h"
#include "nodus_headless_abi.h"
#include "value_types.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {
struct Column { std::uint32_t buffer = 0; std::string name, role; };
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
            std::uint32_t feed = 0; Column c;
            if (!(s >> c.buffer >> feed >> c.name >> c.role)) return false;
            (key == "input" ? m.inputs : m.outputs).push_back(c);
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
    return !m.dll.empty() && !m.entry.empty() && m.batch == 1 && !m.inputs.empty() && !m.outputs.empty();
}
std::vector<double> read_f64(const char* path) {
    std::ifstream in(path, std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::vector<double> v(bytes.size() / sizeof(double));
    std::memcpy(v.data(), bytes.data(), v.size() * sizeof(double));
    return v;
}
std::vector<std::uint8_t> saved(const ITool& tool) {
    MemoryOutputArchive out;
    tool.serialize(out);
    return out.bytes;
}
constexpr std::uint32_t kLawFeedWriteMagic = 0x3157464C, kLawFeedReadMagic = 0x3152464C;   // law_feed_write/read.cpp
int fail(const char* what) {
    std::printf("FAIL %s\n", what);
    return 1;
}
}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc < 8)
        return fail("usage: machine_table_test <manifest> <inputs.f64> <expected.f64> <steps> <nodus root> "
                    "<module library root> <row build root> [tolerance]");
    Manifest m;
    if (!read_manifest(argv[1], m)) return fail("manifest");
    const auto inputs = read_f64(argv[2]), expected = read_f64(argv[3]);
    const auto steps = static_cast<std::uint32_t>(std::strtoul(argv[4], nullptr, 10));
    const std::string nodus_root = argv[5], library_root = argv[6], bin_root = argv[7];
    const double tolerance = argc > 8 ? std::strtod(argv[8], nullptr) : 1e-12;
    std::vector<const Column*> sample_inputs;
    for (const auto& c : m.inputs) if (c.role == "sample") sample_inputs.push_back(&c);
    const std::uint64_t per_packet = steps;
    if (!steps || sample_inputs.empty() || inputs.size() % (sample_inputs.size() * per_packet)) return fail("input stream size");
    const std::uint64_t samples = inputs.size() / sample_inputs.size();
    const int packets = static_cast<int>(samples / per_packet);
    if (expected.size() != m.outputs.size() * samples) return fail("expected stream size");

    // The machine's representative class: every column of its law, a per-sample column `steps` values, any other one.
    std::string cls = "nodus.table-class.v1\nclass " + m.entry + "\n";
    auto sampled = [](const Column& c) { return c.role == "sample"; };
    for (const auto& c : m.inputs) cls += "field " + c.name + " float64 " + std::to_string(sampled(c) ? per_packet : 1) + "\n";
    for (const auto& c : m.outputs) cls += "field " + c.name + " float64 " + std::to_string(per_packet) + "\n";

    // Its rows' settings: buffer i is field columns[i].
    nodus::gpu::CpuLawSettings law;
    law.id = "nodus.law.cpu." + m.entry; law.dll = m.dll; law.entry = m.entry; law.batch = 1; law.steps = steps;
    law.layout = {};
    law.layout.kind = nodus::gpu::CpuLawLayout::Kind::Law;
    for (const auto& c : m.inputs) {
        law.layout.inputs.push_back(c.buffer);
        law.columns.push_back(c.name);
        if (sampled(c)) law.layout.per_sample.push_back(c.buffer);
    }
    for (const auto& c : m.outputs) {
        law.layout.outputs.push_back(c.buffer);
        law.columns.push_back(c.name);
        law.layout.per_sample.push_back(c.buffer);
    }
    law.layout.state = m.state;
    nodus::gpu::LawFeedSettings write{law.id + ".feed.write", 0, 0, 1, steps, {}, {}};
    for (const auto* c : sample_inputs) write.columns.push_back(c->name);
    nodus::gpu::LawFeedSettings read{law.id + ".feed.read", 0, 0, 1, steps, {}, {m.outputs[0].name}};
    nodus::gpu::CpuFabricDispatchTool law_row;
    if (!law_row.configure(law)) return fail("law settings");
    if (!write.valid() || !read.valid()) return fail("feed settings");

    auto* graph = nodus_headless_create();
    if (!graph || !nodus_headless_set_scheduler_mode(graph, 1)) return fail("graph");
    // The three rows in the image's registry under their own ids, as the law-row precedent registers its rows; on a
    // stateful table they need no library.
    if (!nodus::gpu::register_law_feed_write(tool_registry_global(), write) ||
        !nodus::gpu::register_cpu_law_row(tool_registry_global(), law) ||
        !nodus::gpu::register_law_feed_read(tool_registry_global(), read)) return fail("register the rows");
    const char* write_id = write.id.c_str();
    const char* law_id = law.id.c_str();
    const char* read_id = read.id.c_str();

    GP_CanvasModuleDesc desc{};
    desc.w = 520; desc.h = 360;
    std::snprintf(desc.label, sizeof(desc.label), "%s", m.entry.c_str());
    const int t = nodus_headless_add_module(graph, &desc);
    std::vector<GP_CanvasModuleRowDesc> rows;
    for (std::size_t k = 0; k < sample_inputs.size(); ++k) rows.push_back({0, 0, 1, 0, nullptr});
    const int first_tool = static_cast<int>(rows.size());
    rows.push_back({1, 0, 0, 1, write_id});
    rows.push_back({1, 0, 0, 1, law_id});
    rows.push_back({1, 0, 0, 1, read_id});
    rows.push_back({2, 0, 1, 0, nullptr});
    if (t < 0 || !nodus_headless_set_module_rows(graph, t, rows.data(), static_cast<int>(rows.size())) ||
        !nodus_headless_set_module_stack_contract(graph, t, 1)) return fail("machine table");
    if (!nodus_headless_set_module_class(graph, t, cls.c_str())) return fail("machine class");
    // Each row's settings from its saved state, as a canvas file carries it (ROW_STATE).
    auto set_state = [&](int row, const std::vector<std::uint8_t>& bytes) {
        return nodus_headless_set_row_state(graph, t, row, bytes.data(), bytes.size()) != 0;
    };
    {
        MemoryOutputArchive w, r;
        if (!nodus::gpu::law_feed_serialize(w, kLawFeedWriteMagic, write) ||
            !nodus::gpu::law_feed_serialize(r, kLawFeedReadMagic, read)) return fail("feed row state");
        if (!set_state(first_tool, w.bytes)) return fail("feed write row state");
        if (!set_state(first_tool + 1, saved(law_row))) return fail("law row state");
        if (!set_state(first_tool + 2, r.bytes)) return fail("feed read row state");
    }
    // The parameters and the initial state: the host writes the fields.
    for (const auto& c : m.inputs) {
        if (sampled(c)) continue;
        auto it = m.values.find(c.name);
        double* f = static_cast<double*>(nodus_headless_module_object_field(graph, t, c.name.c_str(), nullptr, nullptr));
        if (it == m.values.end() || !f) return fail("parameter field");
        *f = it->second;
    }
    const int tensor_type = nodus_headless_abstract_tensor_type_id();
    NodusHeadlessFifoConfig lossless{8, 4, 0, tensor_type, 2, 16, 0};
    for (std::size_t k = 0; k < sample_inputs.size(); ++k)
        if (!nodus_headless_declare_input_port_ex(graph, sample_inputs[k]->name.c_str(), t, static_cast<int>(k), &lossless))
            return fail("input port");
    // A port is on a contact of the table: its Input rows' contacts first, then its Output row's.
    const int output_contact = static_cast<int>(sample_inputs.size());
    if (!nodus_headless_declare_output_port_ex(graph, "output", t, output_contact, &lossless, 1)) return fail("output port");

    std::vector<double> got(m.outputs.size() * samples, std::nan(""));
    int done = 0;
    for (int p = 0; p < packets; ++p) {
        std::vector<std::uint64_t> sent;
        for (std::size_t k = 0; k < sample_inputs.size(); ++k) {
            const std::uint64_t shape[1] = {per_packet};
            const auto h = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
            nodus_tensor_write(h, 0, inputs.data() + k * samples + p * per_packet, per_packet * sizeof(double));
            NodusHeadlessPublishResult res{};
            if (!nodus_headless_push_token_ex(graph, sample_inputs[k]->name.c_str(), &h, sizeof(h), &res) || !res.accepted)
                return fail("push a sample packet");
            sent.push_back(h);
        }
        std::uint64_t out = 0;
        std::size_t written = 0;
        for (int tick = 0; tick < 64 && !out; ++tick) {
            if (!nodus_headless_step(graph, 1.0 / 60.0)) return fail("step");
            if (!nodus_headless_pull_token(graph, "output", &out, sizeof(out), &written) || written != 8) out = 0;
        }
        if (!out) {
            // Which rows ran: what reached the fields.
            auto first = [&](const char* name) {
                const double* f = static_cast<const double*>(nodus_headless_module_object_field(graph, t, name, nullptr, nullptr));
                return f ? f[per_packet - 1] : std::nan("");
            };
            std::printf("packet %d: no output; rows %d; %s[last] %g (sent %g); %s[last] %g\n", p,
                        nodus_headless_get_module_row_count(graph, t), sample_inputs[0]->name.c_str(),
                        first(sample_inputs[0]->name.c_str()), inputs[p * per_packet + per_packet - 1],
                        m.outputs[0].name.c_str(), first(m.outputs[0].name.c_str()));
            return fail("output packet");
        }
        NodusTensorDesc d{};
        if (nodus_tensor_describe(out, &d) != NODUS_OK || d.total_bytes != per_packet * sizeof(double)) return fail("output size");
        nodus_tensor_read(out, 0, got.data() + p * per_packet, per_packet * sizeof(double));
        nodus_tensor_destroy(out);
        // The other outputs straight from the table's object, shared by the rows that wrote them.
        for (std::size_t j = 1; j < m.outputs.size(); ++j) {
            const double* f = static_cast<const double*>(
                nodus_headless_module_object_field(graph, t, m.outputs[j].name.c_str(), nullptr, nullptr));
            if (!f) return fail("output field");
            std::memcpy(got.data() + j * samples + p * per_packet, f, per_packet * sizeof(double));
        }
        for (const auto h : sent) nodus_tensor_destroy(h);
        ++done;
    }
    int bad = 0;
    for (std::size_t j = 0; j < m.outputs.size(); ++j) {
        double worst = 0, worst_abs = 0;
        for (std::uint64_t i = 0; i < samples; ++i) {
            const double e = expected[j * samples + i], g = got[j * samples + i];
            const double a = std::fabs(g - e), r = a / std::max(1.0, std::fabs(e));
            worst = std::max(worst, r); worst_abs = std::max(worst_abs, a);
        }
        std::printf("%s: max relative %.3e (max abs %.3e)\n", m.outputs[j].name.c_str(), worst, worst_abs);
        if (!(worst <= tolerance)) ++bad;
    }
    const double* phase = static_cast<const double*>(nodus_headless_module_object_field(graph, t, "phase", nullptr, nullptr));
    if (phase) std::printf("state phase after packet %d: %.17g\n", done, *phase);
    nodus_headless_destroy(graph);
    std::printf("%s: %d packets of %llu samples on one stateful table\n", bad ? "machine_table_test: FAILED" : "machine_table_test: ok",
                done, (unsigned long long)per_packet);
    return bad ? 1 : 0;
}
