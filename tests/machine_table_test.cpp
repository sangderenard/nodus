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
#include "machine_table.h"
#include "nodus_headless_abi.h"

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
using nodus::machine::MachineTable;
std::vector<std::string> lines_of(const std::string& path) {
    std::ifstream in(path);
    std::vector<std::string> lines;
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(line);
    }
    return lines;
}
std::vector<char> read_f64_bytes(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<char>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
std::vector<double> read_f64(const char* path) {
    std::ifstream in(path, std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::vector<double> v(bytes.size() / sizeof(double));
    std::memcpy(v.data(), bytes.data(), v.size() * sizeof(double));
    return v;
}
int fail(const char* what) {
    std::printf("FAIL %s\n", what);
    return 1;
}
}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc < 4) return fail("usage: machine_table_test <machine table> <inputs.f64> <expected.f64> [values] [tolerance]");
    // Options, anywhere after the program name: --copies=N runs N copies of the table side by side (each its own
    // ports, fed the same packets); --medium=<field>,<file>,<rows>,<columns> loads a float32 medium whole into a
    // tensor and writes its handle into the field (every copy's); --ahead=K keeps up to K packets in flight on each table (1..8; default 1,
    // lockstep); --mode=sequential|pooled|slip|free is every copy's exec mode (default: the
    // table's default). The rest are positional, as before.
    int copies = 1, exec_mode = -1, ahead = 1;
    struct Medium { std::string field, path; std::uint64_t rows = 0, cols = 0; };
    std::vector<Medium> media;
    {
        int kept = 1;
        for (int k = 1; k < argc; ++k) {
            const std::string a = argv[k];
            if (a.rfind("--copies=", 0) == 0) copies = std::max(1, std::atoi(a.c_str() + 9));
            else if (a.rfind("--medium=", 0) == 0) {
                Medium m;
                std::istringstream in(a.substr(9));
                std::string rows, cols;
                if (!std::getline(in, m.field, ',') || !std::getline(in, m.path, ',') || !std::getline(in, rows, ',') ||
                    !std::getline(in, cols, ','))
                    return fail("--medium=<field>,<float32 file>,<rows>,<columns>");
                m.rows = std::strtoull(rows.c_str(), nullptr, 10);
                m.cols = std::strtoull(cols.c_str(), nullptr, 10);
                media.push_back(m);
            } else if (a.rfind("--ahead=", 0) == 0) ahead = std::clamp(std::atoi(a.c_str() + 8), 1, 8);
            else if (a.rfind("--mode=", 0) == 0) {
                const std::string m = a.substr(7);
                exec_mode = m == "sequential" ? 0 : m == "pooled" ? 1 : m == "slip" ? 2 : m == "free" ? 3 : -2;
                if (exec_mode == -2) return fail("--mode is sequential, pooled, slip or free");
            } else argv[kept++] = argv[k];
        }
        argc = kept;
    }
    MachineTable table;
    std::string why;
    if (!nodus::machine::read_machine_table(argv[1], table, &why)) {
        std::printf("%s\n", why.c_str());
        return fail("machine table");
    }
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
    // The rows, registered under their own ids; on a stateful table they need no library.
    if (!nodus::machine::register_machine_rows(table, &why)) {
        std::printf("%s\n", why.c_str());
        return fail("register the rows");
    }
    auto* graph = nodus_headless_create();
    if (!graph || !nodus_headless_set_scheduler_mode(graph, 1)) return fail("graph");
    const int tensor_type = nodus_headless_abstract_tensor_type_id();
    // The ports' FIFOs hold every packet in flight.
    NodusHeadlessFifoConfig lossless{8, std::max(4, ahead + 1), 0, tensor_type, 2, 16, 0};
    std::vector<int> modules;
    for (int c = 0; c < copies; ++c) {
    const std::string suffix = copies > 1 ? "@" + std::to_string(c) : "";
        const int t = nodus::machine::add_machine_table(graph, table, table.machine, {}, &why);
        if (t < 0) {
            std::printf("%s\n", why.c_str());
            return fail("machine table");
        }
        modules.push_back(t);
        for (const auto& m : media) {
            const auto bytes = read_f64_bytes(m.path);
            const std::uint64_t shape[2] = {m.rows, m.cols};
            if (bytes.size() != m.rows * m.cols * sizeof(float)) return fail("medium size");
            const auto h = nodus_tensor_create(NODUS_DTYPE_F32, 2, shape);
            nodus_tensor_write(h, 0, bytes.data(), bytes.size());
            unsigned long long count = 0;
            const char* storage = nullptr;
            auto* f = static_cast<std::uint64_t*>(nodus_headless_module_object_field(graph, t, m.field.c_str(), &count, &storage));
            if (!f || !storage || std::string(storage) != "uint64") return fail("medium field");
            *f = h;
        }
    if (exec_mode >= 0 && !nodus_headless_set_module_exec_mode(graph, t, exec_mode)) return fail("exec mode");
        if (c == 0) std::printf("%s: %zu stages, %zu inputs, %zu outputs, %zu previous\n", table.machine.c_str(),
                    table.stages.size(), table.inputs.size(), table.outputs.size(), table.previous.size());
        // A port is on a contact of the table: its Input rows' contacts first, then its Output rows'.
        for (std::size_t k = 0; k < table.inputs.size(); ++k)
            if (!nodus_headless_declare_input_port_ex(graph, (table.inputs[k].first + suffix).c_str(), t, static_cast<int>(k), &lossless))
                return fail("input port");
        for (std::size_t k = 0; k < table.outputs.size(); ++k)
            if (!nodus_headless_declare_output_port_ex(graph, (table.outputs[k].first + suffix).c_str(), t,
                                                       static_cast<int>(table.inputs.size() + k), &lossless, 1))
                return fail("output port");
    }
    // Each packet goes to every copy; the step loop then runs until every copy's every output came back.
    std::vector<std::vector<double>> got(copies, std::vector<double>(table.outputs.size() * samples, std::nan("")));
    auto port = [&](const std::string& name, int c) { return copies > 1 ? name + "@" + std::to_string(c) : name; };
    std::uint64_t steps_taken = 0;
    const auto t0 = std::chrono::steady_clock::now();
    // Up to `ahead` packets are pushed before their outputs are read; each output port's FIFO is in packet order, so
    // each (copy, output) keeps its own count of packets read.
    const std::size_t O = table.outputs.size();
    std::vector<int> filled(copies * O, 0);
    std::vector<std::uint64_t> sent;
    int pushed = 0, done = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (done < packets) {
        while (pushed < packets && pushed < done + ahead) {
            for (int c = 0; c < copies; ++c)
                for (std::size_t k = 0; k < table.inputs.size(); ++k) {
                    const std::uint64_t shape[1] = {S};
                    const auto h = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
                    nodus_tensor_write(h, 0, inputs.data() + k * samples + pushed * S, S * sizeof(double));
                    NodusHeadlessPublishResult res{};
                    if (!nodus_headless_push_token_ex(graph, port(table.inputs[k].first, c).c_str(), &h, sizeof(h), &res) ||
                        !res.accepted)
                        return fail("push a sample packet");
                    sent.push_back(h);
                }
            ++pushed;
        }
        if (std::chrono::steady_clock::now() > deadline) {
            std::printf("packet %d: outputs did not come back\n", done);
            return fail("outputs");
        }
        if (!nodus_headless_step(graph, 1.0 / 60.0)) return fail("step");
        ++steps_taken;
        int least = packets;
        for (int c = 0; c < copies; ++c)
            for (std::size_t j = 0; j < O; ++j) {
                int& f = filled[c * O + j];
                std::uint64_t h = 0;
                std::size_t n = 0;
                while (f < pushed && nodus_headless_pull_token(graph, port(table.outputs[j].first, c).c_str(), &h, sizeof(h), &n) &&
                       n == 8) {
                    NodusTensorDesc d{};
                    if (nodus_tensor_describe(h, &d) != NODUS_OK || d.total_bytes != S * sizeof(double)) return fail("output size");
                    nodus_tensor_read(h, 0, got[c].data() + j * samples + f * S, S * sizeof(double));
                    nodus_tensor_destroy(h);
                    ++f;
                }
                least = std::min(least, f);
            }
        done = least;
    }
    for (const auto h : sent) nodus_tensor_destroy(h);
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    const double machine_frames = double(packets) * copies;
    std::printf("%d frames of %llu samples x %d table(s), mode %d, %d ahead, in %.0f us: %.1f us per frame, %.1f us per table-frame, "
                "%.1fx real time per table at 48 kHz, %.1f steps per frame\n",
                packets, (unsigned long long)S, copies, exec_mode, ahead, us, us / packets, us / machine_frames,
                (machine_frames * S / 48000.0) / (us * 1e-6), double(steps_taken) / packets);
    for (int c = 1; c < copies; ++c)
        if (std::memcmp(got[c].data(), got[0].data(), got[0].size() * sizeof(double)) != 0) {
            std::printf("copy %d differs from copy 0\n", c);
            return fail("copies");
        }
    int bad = 0;
    for (std::size_t j = 0; j < table.outputs.size(); ++j) {
        double worst = 0, worst_abs = 0;
        std::uint64_t at = 0;
        for (std::uint64_t i = 0; i < samples; ++i) {
            const double e = expected[j * samples + i], g = got[0][j * samples + i];
            const double a = (std::isnan(e) && std::isnan(g)) ? 0.0 : std::fabs(g - e);
            const double r = a / std::max(1.0, std::fabs(e));
            if (!(r <= worst)) { worst = r; at = i; }
            worst_abs = std::max(worst_abs, a);
        }
        std::printf("%-40s max relative %.3e (max abs %.3e, sample %llu: %.17g vs %.17g)\n", table.outputs[j].first.c_str(),
                    worst, worst_abs, (unsigned long long)at, got[0][j * samples + at], expected[j * samples + at]);
        if (!(worst <= tolerance)) ++bad;
    }
    if (argc > 6) {   // the streams this table produced, [output][sample], for a closer look
        std::ofstream dump(argv[6], std::ios::binary);
        dump.write(reinterpret_cast<const char*>(got[0].data()), static_cast<std::streamsize>(got[0].size() * sizeof(double)));
    }
    nodus_headless_destroy(graph);
    std::printf("%s: %d frames on one stateful table\n", bad ? "machine_table_test: FAILED" : "machine_table_test: ok", packets);
    return bad ? 1 : 0;
}
