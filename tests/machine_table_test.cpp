// A machine as one stateful table (include/table_object.h), from the files Turing prints for it
// (turing tools/build_machine_table.py): its class (nodus.table-class.v1) and its table (nodus.machine-table.v1).
//
//   machine:  Input x inputs | feed write | feed previous | <stage law> x stages | feed read | Output x outputs
//
// One Input row per input socket, each its own canvas port, as the cable it would be; feed write copying each packet
// into its field; feed previous filling the previous-sample columns; one CPU law row per stage, in the order the
// table gives, each running on the table's fields (a sample stage `frame` steps of one sample, a frame stage one step
// of the frame); feed read pushing each output's field as a packet; one Output row per output, each its own canvas
// port. No library, work token or receipt passes between the rows: they share the table's object. The host writes
// every value (a setting into all of its field's values) before the first frame.
//
// Every output packet is compared with the expected stream.
//
// Usage: machine_table_test <machine table> <inputs.f64> <expected.f64> [values] [tolerance] [got.f64]
//   inputs.f64    float64, [input][sample] in the table's input order
//   expected.f64  float64, [output][sample] in the table's output order
//   values        "<field> <value>" lines: the instance's settings, over the table's own values
#include "cpu_fabric_dispatch_tool.h"
#include "law_feed_tools.h"
#include "nodus_headless_abi.h"
#include "value_types.h"

#include <algorithm>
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
#include <vector>

namespace {
struct Column { std::uint32_t buffer = 0; std::string name, role; };
struct Stage {
    std::string run, manifest, dll, entry, name;
    std::uint32_t steps = 1;
    std::uint64_t batch = 1;
    std::vector<Column> inputs, outputs;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> state;
    std::map<std::string, std::string> bind;   // column -> field
};
struct Table {
    std::string machine, class_path;
    std::uint64_t frame = 0;
    std::vector<Stage> stages;
    std::vector<std::pair<std::string, std::string>> inputs, outputs, previous;   // (socket or name, field), (field, of)
    std::map<std::string, double> values;
};
std::vector<std::string> lines_of(const std::string& path) {
    std::ifstream in(path);
    std::vector<std::string> lines;
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(line);
    }
    return lines;
}
bool read_stage(Stage& st) {
    const auto lines = lines_of(st.manifest);
    if (lines.empty() || lines[0].rfind("nodus.cpu-law-row.v1", 0) != 0) return false;
    for (const auto& line : lines) {
        std::istringstream s(line);
        std::string key;
        if (!(s >> key)) continue;
        if (key == "law") s >> st.name;
        else if (key == "dll") std::getline(s >> std::ws, st.dll);
        else if (key == "entry") s >> st.entry;
        else if (key == "input" || key == "output") {
            std::uint32_t feed = 0; Column c;
            if (!(s >> c.buffer >> feed >> c.name >> c.role)) return false;
            (key == "input" ? st.inputs : st.outputs).push_back(c);
        } else if (key == "state") {
            std::uint32_t from = 0, to = 0;
            if (!(s >> from >> to)) return false;
            st.state.push_back({from, to});
        }
    }
    return !st.dll.empty() && !st.entry.empty() && !st.outputs.empty();
}
bool read_table(const char* path, Table& t) {
    const auto lines = lines_of(path);
    if (lines.empty() || lines[0] != "nodus.machine-table.v1") return false;
    for (const auto& line : lines) {
        std::istringstream s(line);
        std::string key;
        if (!(s >> key)) continue;
        if (key == "machine") s >> t.machine;
        else if (key == "frame") s >> t.frame;
        else if (key == "class") std::getline(s >> std::ws, t.class_path);
        else if (key == "stage") {
            Stage st;
            if (!(s >> st.run >> st.steps >> st.batch) || !std::getline(s >> std::ws, st.manifest) || !read_stage(st)) return false;
            t.stages.push_back(std::move(st));
        } else if (key == "bind") {
            std::string stage, column, field;
            if (!(s >> stage >> column >> field)) return false;
            auto it = std::find_if(t.stages.begin(), t.stages.end(), [&](const Stage& st) { return st.name == stage; });
            if (it == t.stages.end()) return false;
            it->bind[column] = field;
        } else if (key == "input" || key == "output" || key == "previous") {
            std::string a, b;
            if (!(s >> a >> b)) return false;
            (key == "input" ? t.inputs : key == "output" ? t.outputs : t.previous).push_back({a, b});
        } else if (key == "value") {
            std::string name, text;
            if (!(s >> name >> text)) return false;
            t.values[name] = std::strtod(text.c_str(), nullptr);
        }
    }
    return t.frame && !t.class_path.empty() && !t.stages.empty() && !t.inputs.empty() && !t.outputs.empty();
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
constexpr std::uint32_t kLawFeedWriteMagic = 0x3157464C, kLawFeedReadMagic = 0x3152464C,
                        kLawFeedPreviousMagic = 0x3150464C;   // law_feed_write/read/previous.cpp
int fail(const char* what) {
    std::printf("FAIL %s\n", what);
    return 1;
}
}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc < 4) return fail("usage: machine_table_test <machine table> <inputs.f64> <expected.f64> [values] [tolerance]");
    Table table;
    if (!read_table(argv[1], table)) return fail("machine table");
    const auto inputs = read_f64(argv[2]), expected = read_f64(argv[3]);
    if (argc > 4)
        for (const auto& line : lines_of(argv[4])) {
            std::istringstream s(line);
            std::string name, text;
            if (s >> name >> text) table.values[name] = std::strtod(text.c_str(), nullptr);
        }
    const double tolerance = argc > 5 ? std::strtod(argv[5], nullptr) : 1e-12;
    const std::uint64_t S = table.frame;
    if (inputs.size() % (table.inputs.size() * S)) return fail("input stream size");
    const std::uint64_t samples = inputs.size() / table.inputs.size();
    const int packets = static_cast<int>(samples / S);
    if (expected.size() != table.outputs.size() * samples) return fail("expected stream size");
    std::string cls;
    for (const auto& line : lines_of(table.class_path)) cls += line + "\n";

    // The rows, registered under their own ids; on a stateful table they need no library.
    auto& registry = tool_registry_global();
    const std::string prefix = "nodus.machine." + table.machine;
    nodus::gpu::LawFeedSettings write{prefix + ".feed.write", 0, 0, 1, static_cast<std::uint32_t>(S), {}, {}};
    for (const auto& [socket, field] : table.inputs) write.columns.push_back(field);
    nodus::gpu::LawFeedSettings read{prefix + ".feed.read", 0, 0, 1, static_cast<std::uint32_t>(S), {}, {}};
    for (const auto& [name, field] : table.outputs) read.columns.push_back(field);
    nodus::gpu::LawFeedSettings previous{prefix + ".feed.previous", 0, 0, 1, static_cast<std::uint32_t>(S), {}, {}};
    for (const auto& [field, of] : table.previous) { previous.columns.push_back(field); previous.columns.push_back(of); }
    if (!nodus::gpu::register_law_feed_write(registry, write) || !nodus::gpu::register_law_feed_read(registry, read) ||
        (!previous.columns.empty() && !nodus::gpu::register_law_feed_previous(registry, previous)))
        return fail("register the feed rows");
    std::vector<nodus::gpu::CpuLawSettings> laws;
    for (const auto& st : table.stages) {
        nodus::gpu::CpuLawSettings law;
        law.id = prefix + "." + st.name; law.dll = st.dll; law.entry = st.entry; law.batch = st.batch; law.steps = st.steps;
        law.layout = {};
        law.layout.kind = nodus::gpu::CpuLawLayout::Kind::Law;
        auto field = [&](const std::string& column) {
            auto it = st.bind.find(column);
            return it == st.bind.end() ? column : it->second;
        };
        for (const auto& c : st.inputs) {
            law.layout.inputs.push_back(c.buffer);
            law.columns.push_back(field(c.name));
            if (c.role == "sample") law.layout.per_sample.push_back(c.buffer);
        }
        for (const auto& c : st.outputs) {
            law.layout.outputs.push_back(c.buffer);
            law.columns.push_back(c.name);
            law.layout.per_sample.push_back(c.buffer);
        }
        law.layout.state = st.state;
        if (!nodus::gpu::register_cpu_law_row(registry, law)) {
            std::printf("stage %s\n", st.name.c_str());
            return fail("register a law row");
        }
        laws.push_back(std::move(law));
    }

    auto* graph = nodus_headless_create();
    if (!graph || !nodus_headless_set_scheduler_mode(graph, 1)) return fail("graph");
    GP_CanvasModuleDesc desc{};
    desc.w = 520; desc.h = 720;
    std::snprintf(desc.label, sizeof(desc.label), "%s", table.machine.c_str());
    const int t = nodus_headless_add_module(graph, &desc);
    std::vector<GP_CanvasModuleRowDesc> rows;
    for (std::size_t k = 0; k < table.inputs.size(); ++k) rows.push_back({0, 0, 1, 0, nullptr});
    const int write_row = static_cast<int>(rows.size());
    rows.push_back({1, 0, 0, 1, write.id.c_str()});
    const int previous_row = previous.columns.empty() ? -1 : static_cast<int>(rows.size());
    if (previous_row >= 0) rows.push_back({1, 0, 0, 1, previous.id.c_str()});
    const int first_law = static_cast<int>(rows.size());
    for (const auto& law : laws) rows.push_back({1, 0, 0, 1, law.id.c_str()});
    const int read_row = static_cast<int>(rows.size());
    rows.push_back({1, 0, 0, 1, read.id.c_str()});
    for (std::size_t k = 0; k < table.outputs.size(); ++k) rows.push_back({2, 0, 1, 0, nullptr});
    if (t < 0 || !nodus_headless_set_module_rows(graph, t, rows.data(), static_cast<int>(rows.size())) ||
        !nodus_headless_set_module_stack_contract(graph, t, 1)) return fail("machine table");
    if (!nodus_headless_set_module_class(graph, t, cls.c_str())) return fail("machine class");
    // Each row's settings from its saved state, as a canvas file carries it (ROW_STATE).
    auto set_state = [&](int row, const std::vector<std::uint8_t>& bytes) {
        return nodus_headless_set_row_state(graph, t, row, bytes.data(), bytes.size()) != 0;
    };
    {
        MemoryOutputArchive w, r, p;
        if (!nodus::gpu::law_feed_serialize(w, kLawFeedWriteMagic, write) ||
            !nodus::gpu::law_feed_serialize(r, kLawFeedReadMagic, read) ||
            !nodus::gpu::law_feed_serialize(p, kLawFeedPreviousMagic, previous)) return fail("feed row state");
        if (!set_state(write_row, w.bytes) || !set_state(read_row, r.bytes) ||
            (previous_row >= 0 && !set_state(previous_row, p.bytes))) return fail("feed row state");
        for (std::size_t k = 0; k < laws.size(); ++k) {
            nodus::gpu::CpuFabricDispatchTool row;
            if (!row.configure(laws[k]) || !set_state(first_law + static_cast<int>(k), saved(row)))
                return fail("law row state");
        }
    }
    // The values: the host writes each into every value of its field.
    int written = 0;
    for (const auto& [name, value] : table.values) {
        unsigned long long count = 0;
        auto* f = static_cast<double*>(nodus_headless_module_object_field(graph, t, name.c_str(), &count, nullptr));
        if (!f) continue;   // a setting of the instance no stage of this table reads
        std::fill(f, f + count, value);
        ++written;
    }
    std::printf("%s: %zu stages, %zu inputs, %zu outputs, %zu previous; %d values written\n", table.machine.c_str(),
                table.stages.size(), table.inputs.size(), table.outputs.size(), table.previous.size(), written);
    const int tensor_type = nodus_headless_abstract_tensor_type_id();
    NodusHeadlessFifoConfig lossless{8, 4, 0, tensor_type, 2, 16, 0};
    // A port is on a contact of the table: its Input rows' contacts first, then its Output rows'.
    for (std::size_t k = 0; k < table.inputs.size(); ++k)
        if (!nodus_headless_declare_input_port_ex(graph, table.inputs[k].first.c_str(), t, static_cast<int>(k), &lossless))
            return fail("input port");
    for (std::size_t k = 0; k < table.outputs.size(); ++k)
        if (!nodus_headless_declare_output_port_ex(graph, table.outputs[k].first.c_str(), t,
                                                   static_cast<int>(table.inputs.size() + k), &lossless, 1))
            return fail("output port");

    std::vector<double> got(table.outputs.size() * samples, std::nan(""));
    const auto t0 = std::chrono::steady_clock::now();
    for (int p = 0; p < packets; ++p) {
        std::vector<std::uint64_t> sent;
        for (std::size_t k = 0; k < table.inputs.size(); ++k) {
            const std::uint64_t shape[1] = {S};
            const auto h = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
            nodus_tensor_write(h, 0, inputs.data() + k * samples + p * S, S * sizeof(double));
            NodusHeadlessPublishResult res{};
            if (!nodus_headless_push_token_ex(graph, table.inputs[k].first.c_str(), &h, sizeof(h), &res) || !res.accepted)
                return fail("push a sample packet");
            sent.push_back(h);
        }
        std::vector<std::uint64_t> outs(table.outputs.size(), 0);
        std::size_t have = 0;
        for (int tick = 0; tick < 64 && have < outs.size(); ++tick) {
            if (!nodus_headless_step(graph, 1.0 / 60.0)) return fail("step");
            for (std::size_t j = 0; j < outs.size(); ++j) {
                std::size_t n = 0;
                if (!outs[j] && nodus_headless_pull_token(graph, table.outputs[j].first.c_str(), &outs[j], sizeof(outs[j]), &n) &&
                    n == 8) ++have;
            }
        }
        if (have < outs.size()) { std::printf("packet %d: %zu of %zu outputs\n", p, have, outs.size()); return fail("outputs"); }
        for (std::size_t j = 0; j < outs.size(); ++j) {
            NodusTensorDesc d{};
            if (nodus_tensor_describe(outs[j], &d) != NODUS_OK || d.total_bytes != S * sizeof(double)) return fail("output size");
            nodus_tensor_read(outs[j], 0, got.data() + j * samples + p * S, S * sizeof(double));
            nodus_tensor_destroy(outs[j]);
        }
        for (const auto h : sent) nodus_tensor_destroy(h);
    }
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    std::printf("%d frames of %llu samples in %.0f us: %.1f us per frame, %.1fx real time at 48 kHz\n", packets,
                (unsigned long long)S, us, us / packets, (double(packets) * S / 48000.0) / (us * 1e-6));
    int bad = 0;
    for (std::size_t j = 0; j < table.outputs.size(); ++j) {
        double worst = 0, worst_abs = 0;
        std::uint64_t at = 0;
        for (std::uint64_t i = 0; i < samples; ++i) {
            const double e = expected[j * samples + i], g = got[j * samples + i];
            const double a = (std::isnan(e) && std::isnan(g)) ? 0.0 : std::fabs(g - e);
            const double r = a / std::max(1.0, std::fabs(e));
            if (!(r <= worst)) { worst = r; at = i; }
            worst_abs = std::max(worst_abs, a);
        }
        std::printf("%-40s max relative %.3e (max abs %.3e, sample %llu: %.17g vs %.17g)\n", table.outputs[j].first.c_str(),
                    worst, worst_abs, (unsigned long long)at, got[j * samples + at], expected[j * samples + at]);
        if (!(worst <= tolerance)) ++bad;
    }
    if (argc > 6) {   // the streams this table produced, [output][sample], for a closer look
        std::ofstream dump(argv[6], std::ios::binary);
        dump.write(reinterpret_cast<const char*>(got.data()), static_cast<std::streamsize>(got.size() * sizeof(double)));
    }
    nodus_headless_destroy(graph);
    std::printf("%s: %d frames on one stateful table\n", bad ? "machine_table_test: FAILED" : "machine_table_test: ok", packets);
    return bad ? 1 : 0;
}
