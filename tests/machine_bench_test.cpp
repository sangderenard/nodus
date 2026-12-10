// A whole machine bench on Nodus (include/machine_table.h): every machine one stateful table of its kind, every cable
// a lossless edge between two tables, from the files Turing prints (tools/build_machine_bench.py). The host feeds
// silence to every input no cable reaches, gives the raster source its frame store, and reads the scope's landings and
// the speakers' channels from the bench's output ports; they are compared with the web's bench run over the same
// frames (bench_host.Host, every machine on one host).
//
// Usage: machine_bench_test <bench> <reference dir> <frames> [--mode=sequential|pooled|slip|free] [--ahead=K]
//                           [--medium=<placement>/<field>,<float32 file>,<channels>,<rows>,<columns>]...
//   reference dir: landing.f64 ([frame][landing column][sample]), audio_left.f32, audio_right.f32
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
std::vector<char> bytes_of(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<char>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
template <class T> std::vector<T> read_as(const std::string& path) {
    const auto b = bytes_of(path);
    std::vector<T> v(b.size() / sizeof(T));
    std::memcpy(v.data(), b.data(), v.size() * sizeof(T));
    return v;
}
int fail(const std::string& what) {
    std::printf("FAIL %s\n", what.c_str());
    return 1;
}
}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    int exec_mode = -1, ahead = 1;
    struct Medium { std::string placement, field, path; std::uint64_t channels = 1, rows = 0, cols = 0; };
    std::vector<Medium> media;
    std::vector<std::string> args;
    for (int k = 1; k < argc; ++k) {
        const std::string a = argv[k];
        if (a.rfind("--mode=", 0) == 0) {
            const std::string m = a.substr(7);
            exec_mode = m == "sequential" ? 0 : m == "pooled" ? 1 : m == "slip" ? 2 : m == "free" ? 3 : -2;
            if (exec_mode == -2) return fail("--mode is sequential, pooled, slip or free");
        } else if (a.rfind("--ahead=", 0) == 0) {
            ahead = std::clamp(std::atoi(a.c_str() + 8), 1, 8);
        } else if (a.rfind("--medium=", 0) == 0) {
            Medium m;
            std::istringstream in(a.substr(9));
            std::string where, channels, rows, cols;
            if (!std::getline(in, where, ',') || !std::getline(in, m.path, ',') || !std::getline(in, channels, ',') ||
                !std::getline(in, rows, ',') || !std::getline(in, cols, ',') || where.find('/') == std::string::npos)
                return fail("--medium=<placement>/<field>,<float32 file>,<channels>,<rows>,<columns>");
            m.channels = std::strtoull(channels.c_str(), nullptr, 10);
            m.placement = where.substr(0, where.find('/'));
            m.field = where.substr(where.find('/') + 1);
            m.rows = std::strtoull(rows.c_str(), nullptr, 10);
            m.cols = std::strtoull(cols.c_str(), nullptr, 10);
            media.push_back(m);
        } else args.push_back(a);
    }
    if (args.size() < 3) return fail("usage: machine_bench_test <bench> <reference dir> <frames> [options]");
    const int frames = std::atoi(args[2].c_str());

    nodus::machine::MachineBench bench;
    std::string why;
    if (!nodus::machine::read_machine_bench(args[0], bench, &why)) return fail(why);
    auto* graph = nodus_headless_create();
    if (!graph || !nodus_headless_set_scheduler_mode(graph, 1)) return fail("graph");
    nodus::machine::BenchGraph made;
    if (!nodus::machine::add_machine_bench(graph, bench, exec_mode, std::max(4, ahead + 1), made, &why)) return fail(why);
    std::printf("%s: %zu machines (%zu kinds), %zu cables; %zu silent inputs, %zu output ports\n", bench.identity.c_str(),
                bench.machines.size(), bench.kinds.size(), bench.cables.size(), made.inputs.size(), made.outputs.size());
    // The media: each loaded whole into a tensor whose handle the machine's field holds.
    for (const auto& m : media) {
        const auto b = bytes_of(m.path);
        if (b.size() != m.channels * m.rows * m.cols * sizeof(float)) return fail("medium size " + m.path);
        const std::uint64_t shape[3] = {m.channels, m.rows, m.cols};
        const auto h = nodus_tensor_create(NODUS_DTYPE_F32, 3, shape);
        nodus_tensor_write(h, 0, b.data(), b.size());
        unsigned long long count = 0;
        const char* storage = nullptr;
        auto* f = static_cast<std::uint64_t*>(nodus_headless_module_object_field(graph, made.module.at(m.placement),
                                                                                  m.field.c_str(), &count, &storage));
        if (!f || !storage || std::string(storage) != "uint64") return fail("medium field " + m.field);
        *f = h;
    }

    const std::uint64_t S = bench.frame;
    // The ports read: every screen landing (in the table's order, the web's hit layout) and each speaker channel.
    std::vector<std::string> landing, audio_left, audio_right;
    for (const auto& o : made.outputs) {
        if (o.find("/screen.") != std::string::npos) landing.push_back(o);
        if (o == "speaker_left/audio.drive") audio_left.push_back(o);
        if (o == "speaker_right/audio.drive") audio_right.push_back(o);
    }
    std::vector<std::string> reads = landing;
    reads.insert(reads.end(), audio_left.begin(), audio_left.end());
    reads.insert(reads.end(), audio_right.begin(), audio_right.end());
    // Every other output port is read and dropped, so no port fills.
    for (const auto& o : made.outputs)
        if (std::find(reads.begin(), reads.end(), o) == reads.end()) reads.push_back(o);
    std::vector<std::vector<double>> got(reads.size(), std::vector<double>(frames * S, 0.0));
    std::vector<int> filled(reads.size(), 0);
    std::vector<std::uint64_t> silence;
    int pushed = 0, done = 0;
    std::uint64_t steps = 0;
    const auto t0 = std::chrono::steady_clock::now();
    const auto deadline = t0 + std::chrono::seconds(60);
    while (done < frames) {
        while (pushed < frames && pushed < done + ahead) {
            for (const auto& name : made.inputs) {
                const std::uint64_t shape[1] = {S};
                const auto h = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
                nodus_tensor_zero(h, 0, 0);
                NodusHeadlessPublishResult res{};
                if (!nodus_headless_push_token_ex(graph, name.c_str(), &h, sizeof(h), &res) || !res.accepted)
                    return fail("push silence into " + name);
                silence.push_back(h);
            }
            ++pushed;
        }
        if (std::chrono::steady_clock::now() > deadline) {
            for (std::size_t j = 0; j < reads.size(); ++j)
                if (filled[j] < pushed) std::printf("  %s: %d of %d frames\n", reads[j].c_str(), filled[j], pushed);
            return fail("the bench's outputs did not come back");
        }
        if (!nodus_headless_step(graph, 1.0 / 60.0)) return fail("step");
        ++steps;
        int least = frames;
        for (std::size_t j = 0; j < reads.size(); ++j) {
            std::uint64_t h = 0;
            std::size_t n = 0;
            while (filled[j] < pushed && nodus_headless_pull_token(graph, reads[j].c_str(), &h, sizeof(h), &n) && n == 8) {
                NodusTensorDesc d{};
                if (nodus_tensor_describe(h, &d) != NODUS_OK || d.total_bytes != S * sizeof(double)) return fail("output size");
                nodus_tensor_read(h, 0, got[j].data() + filled[j] * S, S * sizeof(double));
                nodus_tensor_destroy(h);
                ++filled[j];
            }
            least = std::min(least, filled[j]);
        }
        done = least;
    }
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    std::printf("%d frames of %llu samples, mode %d, %d ahead, in %.0f us: %.1f us per frame, %.1fx real time, %.1f steps "
                "per frame\n",
                frames, (unsigned long long)S, exec_mode, ahead, us, us / frames, (double(frames) * S / bench.rate) / (us * 1e-6),
                double(steps) / frames);
    for (const auto h : silence) nodus_tensor_destroy(h);
    for (const auto h : made.primed) nodus_tensor_destroy(h);

    // The web's: landing.f64 [frame][column][sample]; audio_<channel>.f32 [frame][sample], played as float32.
    const auto ref_landing = read_as<double>(args[1] + "/landing.f64");
    const auto ref_left = read_as<float>(args[1] + "/audio_left.f32");
    const auto ref_right = read_as<float>(args[1] + "/audio_right.f32");
    if (ref_landing.size() < frames * landing.size() * S || ref_left.size() < frames * S || ref_right.size() < frames * S)
        return fail("the reference holds fewer frames");
    int bad = 0;
    auto report = [&](const std::string& name, auto expected_at, const std::vector<double>& g, bool as_float) {
        double worst = 0, worst_abs = 0;
        std::uint64_t at = 0;
        for (std::uint64_t i = 0; i < frames * S; ++i) {
            const double e = expected_at(i);
            const double v = as_float ? double(float(g[i])) : g[i];
            const double a = (std::isnan(e) && std::isnan(v)) ? 0.0 : std::fabs(v - e);
            const double r = a / (std::max)(1.0, std::fabs(e));
            if (!(r <= worst)) { worst = r; at = i; }
            worst_abs = (std::max)(worst_abs, a);
        }
        std::printf("%-34s max relative %.3e (max abs %.3e at frame %llu sample %llu)\n", name.c_str(), worst, worst_abs,
                    (unsigned long long)(at / S), (unsigned long long)(at % S));
        if (!(worst <= 1e-12)) {
            ++bad;
            std::printf("    first samples, here / web:");
            for (std::uint64_t i = 0; i < 4 && i < frames * S; ++i) std::printf(" %.6g/%.6g", g[i], expected_at(i));
            std::printf("\n");
        }
    };
    for (std::size_t w = 0; w < landing.size(); ++w)
        report(landing[w], [&](std::uint64_t i) { return ref_landing[(i / S) * landing.size() * S + w * S + i % S]; }, got[w], false);
    if (audio_left.empty() || audio_right.empty()) return fail("no speaker ports");
    report(audio_left[0], [&](std::uint64_t i) { return double(ref_left[i]); }, got[landing.size()], true);
    report(audio_right[0], [&](std::uint64_t i) { return double(ref_right[i]); }, got[landing.size() + 1], true);
    nodus_headless_destroy(graph);
    std::printf("%s: %d frames of the whole bench\n", bad ? "machine_bench_test: FAILED" : "machine_bench_test: ok", frames);
    return bad ? 1 : 0;
}
