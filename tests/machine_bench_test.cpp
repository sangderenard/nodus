// A whole machine bench on Nodus (include/machine_table.h): every machine one stateful table of its kind, every cable
// a lossless edge between two tables, from the files Turing prints (tools/build_machine_bench.py). The host feeds
// silence to every input no cable reaches, gives the raster source its frame store, and reads the scope's landings and
// the speakers' channels from the bench's output ports; they are compared with the web's bench run over the same
// frames (bench_host.Host, every machine on one host).
//
// A bench may be a canvas of its own with no screen and no speakers (the rack's power: every inlet and the strip, one
// sample a tick): then it is checked by its machines' fields after the run (--expect), against the reference its
// builder gives (the same circuit solved by engine_toy's circuit_graph), and the reference dir is "-".
//
// Usage: machine_bench_test <bench> <reference dir | -> <frames> [--mode=sequential|pooled|slip|free] [--ahead=K]
//                           [--medium=<placement>/<field>,<float32 file>,<channels>,<rows>,<columns>]...
//                           [--expect=<file>] [--unite=<name>=<bench>]...
//   reference dir: landing.f64 ([frame][landing column][sample]), audio_left.f32, audio_right.f32
//   --save=<dir>: write this run's landings and audio there in the reference's own layout (a reference for another
//            mode of the same bench: a run is compared with itself scheduled differently)
//   --expect: lines "<placement> <column> <value>": a machine's float64 field and the value it holds after the run;
//             "<name>:<placement>" names a machine of a united canvas
//   --unite: another canvas (the rack's power) built in a graph of its own, saved as a Nodus canvas file and united
//            into this one (nodus_headless_union_file): its tables run beside the bench's at their own rate, its
//            inputs fed and its outputs drained every step
//   --unite-mode=<mode>: the united canvases' own exec mode (each table keeps its own; default --mode's)
//   --switch=<frame>:<bench mode>:<united mode>: at that frame, every table of each part changes mode live
//            (repeatable); a graph edit, so free workers stop between row sequences and resume in the new mode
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
    std::string save;
    bool loopback = false;   // --loopback: every machine table in stack loopback (graph_runtime.h)
    bool wait_empty = false; // --wait-empty: every machine table waits on an empty input in a scheduled tick
    bool no_delay = false;   // --no-delay: the delayed cables' declared delay cleared (their seeds stay)
    struct Medium { std::string placement, field, path; std::uint64_t channels = 1, rows = 0, cols = 0; };
    std::vector<Medium> media;
    std::vector<std::string> args;
    std::string expect;
    std::vector<std::pair<std::string, std::string>> unite;   // name, bench file
    int unite_mode = -3;                                        // -3: --mode's
    struct Switch { int frame, bench, united; std::string only; };
    std::vector<Switch> switches;
    auto mode_of = [](const std::string& m) {
        return m == "sequential" ? 0 : m == "pooled" ? 1 : m == "slip" ? 2 : m == "free" ? 3 : -2;
    };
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
        } else if (a == "--wait-empty") {
            wait_empty = true;
        } else if (a == "--no-delay") {
            no_delay = true;
        } else if (a == "--loopback") {
            loopback = true;
        } else if (a.rfind("--save=", 0) == 0) {
            save = a.substr(7);
        } else if (a.rfind("--unite-mode=", 0) == 0) {
            unite_mode = mode_of(a.substr(13));
            if (unite_mode == -2) return fail("--unite-mode is sequential, pooled, slip or free");
        } else if (a.rfind("--switch=", 0) == 0) {
            std::istringstream in(a.substr(9));
            std::string f, bm, um;
            Switch w{};
            if (!std::getline(in, f, ':') || !std::getline(in, bm, ':') || !std::getline(in, um, ':') ||
                (w.bench = mode_of(bm)) == -2 || (w.united = mode_of(um)) == -2)
                return fail("--switch=<frame>:<bench mode>:<united mode>");
            w.frame = std::atoi(f.c_str());
            std::getline(in, w.only, ':');   // optional: one placement of the bench only
            switches.push_back(w);
        } else if (a.rfind("--unite=", 0) == 0) {
            const std::string u = a.substr(8);
            if (u.find('=') == std::string::npos) return fail("--unite=<name>=<bench>");
            unite.emplace_back(u.substr(0, u.find('=')), u.substr(u.find('=') + 1));
        } else if (a.rfind("--expect=", 0) == 0) {
            expect = a.substr(9);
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
    if (wait_empty)
        for (const auto& [p, m] : made.module)
            if (!nodus_headless_set_module_empty_input(graph, m, 1)) return fail("empty-input policy " + p);
    if (no_delay)
        for (int32_t e = 0; e < nodus_headless_get_edge_count(graph); ++e) nodus_headless_set_edge_delay(graph, e, 0);
    if (loopback)
        for (const auto& [p, m] : made.module)
            if (!nodus_headless_set_module_stack_loopback(graph, m, 1)) return fail("stack loopback " + p);
    std::printf("%s: %zu machines (%zu kinds), %zu cables; %zu silent inputs, %zu output ports\n", bench.identity.c_str(),
                bench.machines.size(), bench.kinds.size(), bench.cables.size(), made.inputs.size(), made.outputs.size());
    // The united canvases: each built alone, saved, and united into this graph; its modules shifted past ours.
    struct United { std::string name; std::uint64_t frame = 1; nodus::machine::BenchGraph made; };
    std::vector<United> united;
    for (const auto& [name, path] : unite) {
        nodus::machine::MachineBench other;
        if (!nodus::machine::read_machine_bench(path, other, &why)) return fail(name + ": " + why);
        auto* alone = nodus_headless_create();
        United u;
        u.name = name;
        u.frame = other.frame;
        if (!alone || !nodus::machine::add_machine_bench(alone, other, unite_mode == -3 ? exec_mode : unite_mode, 4,
                                                          u.made, &why))
            return fail(name + ": " + why);
        const std::string file = path + ".united.canvas";
        if (!nodus_headless_save_file(alone, file.c_str())) return fail(name + ": save " + file);
        nodus_headless_destroy(alone);
        const int32_t base = nodus_headless_get_module_count(graph);
        if (!nodus_headless_union_file(graph, file.c_str())) return fail(name + ": unite " + file);
        for (auto& [placement, module] : u.made.module) module += base;
        // the run's start, which the canvas file does not carry: the values, and each delayed cable's silence
        for (const auto h : u.made.primed) nodus_tensor_destroy(h);
        u.made.primed.clear();
        if (!nodus::machine::start_machine_bench(graph, other, u.made, &why)) return fail(name + ": " + why);
        std::printf("united %s: %zu machines at module %d, %zu inputs, %zu output ports\n", name.c_str(),
                    other.machines.size(), base, u.made.inputs.size(), u.made.outputs.size());
        united.push_back(std::move(u));
    }
    std::vector<std::uint64_t> united_silence;
    std::uint64_t united_ticks = 0;   // packets the united canvases' output ports gave: one per tick of their tables
    auto set_modes = [&](int bench_mode, int united_mode) {
        for (const auto& [p, m] : made.module) nodus_headless_set_module_exec_mode(graph, m, bench_mode);
        for (const auto& u : united)
            for (const auto& [p, m] : u.made.module) nodus_headless_set_module_exec_mode(graph, m, united_mode);
    };
    auto tend_united = [&] {
        for (const auto& u : united) {
            for (const auto& in : u.made.inputs) {
                const std::uint64_t shape[1] = {u.frame};
                const auto h = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
                nodus_tensor_zero(h, 0, 0);
                NodusHeadlessPublishResult res{};
                if (nodus_headless_push_token_ex(graph, in.c_str(), &h, sizeof(h), &res) && res.accepted)
                    united_silence.push_back(h);
                else
                    nodus_tensor_destroy(h);
            }
            for (const auto& out : u.made.outputs)
                for (;;) {
                    std::uint64_t h = 0;
                    std::size_t n = 0;
                    if (!nodus_headless_pull_token(graph, out.c_str(), &h, sizeof(h), &n) || n != 8) break;
                    nodus_tensor_destroy(h);
                    if (&out == &u.made.outputs.front()) ++united_ticks;   // one port's packets: one per tick
                }
        }
    };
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
    // A canvas with no reads of its own (the power alone) still runs its frames.
    if (reads.empty() && !united.empty()) {
        for (int k = 0; k < frames; ++k) {
            tend_united();
            if (!nodus_headless_step(graph, 1.0 / 60.0)) return fail("step");
            ++steps;
        }
        done = frames;
    }
    std::size_t next_switch = 0;
    std::sort(switches.begin(), switches.end(), [](const Switch& a, const Switch& b) { return a.frame < b.frame; });
    std::vector<std::pair<int, double>> phase_us;   // (frames done at the phase's start, us)
    auto phase_t0 = std::chrono::steady_clock::now();
    int phase_frames = 0;
    std::uint64_t phase_ticks = 0;
    auto end_phase = [&](const char* what) {
        const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - phase_t0).count();
        const int n = done - phase_frames;
        if (n > 0)
            std::printf("  %s frames %d..%d: %.1f us per frame, %.1f united ticks per frame\n", what, phase_frames, done,
                        us / n, double(united_ticks - phase_ticks) / n);
        phase_t0 = std::chrono::steady_clock::now();
        phase_frames = done;
        phase_ticks = united_ticks;
    };
    while (done < frames && !reads.empty()) {
        while (next_switch < switches.size() && done >= switches[next_switch].frame) {
            end_phase("phase");
            if (!switches[next_switch].only.empty()) {
                if (made.module.count(switches[next_switch].only))
                    nodus_headless_set_module_exec_mode(graph, made.module.at(switches[next_switch].only), switches[next_switch].bench);
            } else set_modes(switches[next_switch].bench, switches[next_switch].united);
            std::printf("  frame %d: bench mode %d, united mode %d\n", done, switches[next_switch].bench,
                        switches[next_switch].united);
            ++next_switch;
        }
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
        tend_united();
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
    if (!switches.empty()) end_phase("phase");
    if (!united.empty())
        std::printf("united canvases: %llu ticks, %.1f per frame\n", (unsigned long long)united_ticks,
                    double(united_ticks) / (std::max)(1, frames));
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    std::printf("%d frames of %llu samples, mode %d, %d ahead, in %.0f us: %.1f us per frame, %.1fx real time, %.1f steps "
                "per frame\n",
                frames, (unsigned long long)S, exec_mode, ahead, us, us / frames, (double(frames) * S / bench.rate) / (us * 1e-6),
                double(steps) / frames);
    for (const auto h : silence) nodus_tensor_destroy(h);
    for (const auto h : united_silence) nodus_tensor_destroy(h);
    for (const auto& u : united)
        for (const auto h : u.made.primed) nodus_tensor_destroy(h);
    for (const auto h : made.primed) nodus_tensor_destroy(h);
    int bad = 0;

    // The fields: each machine's float64 field after the run, against the value it must hold once its canvas has
    // settled. A canvas that runs at its own speed (the rack's power: its inlets start from silence and each inlet's
    // load follows its volts) converges over its ticks, and in free mode it has had however many the machine gave it.
    // So the graph is brought to a quiescent boundary (a graph edit, each table back to sequential, stops every free
    // worker between row sequences) and then stepped until no field it is checked on changes.
    if (!expect.empty()) {
        for (int32_t m = 0; m < nodus_headless_get_module_count(graph); ++m) nodus_headless_set_module_exec_mode(graph, m, 0);
        std::vector<std::pair<int32_t, std::string>> watched;
        {
            std::ifstream in(expect);
            std::string line;
            while (std::getline(in, line)) {
                std::istringstream l(line);
                std::string placement, column;
                if (!(l >> placement >> column)) continue;
                const nodus::machine::BenchGraph* of = &made;
                std::string who = placement;
                if (placement.find(':') != std::string::npos) {
                    who = placement.substr(placement.find(':') + 1);
                    of = nullptr;
                    for (const auto& u : united)
                        if (u.name == placement.substr(0, placement.find(':'))) of = &u.made;
                }
                if (of && of->module.count(who)) watched.emplace_back(of->module.at(who), column);
            }
        }
        auto snapshot = [&] {
            std::vector<double> v;
            for (const auto& [module, column] : watched) {
                unsigned long long count = 0;
                const auto* f = static_cast<const double*>(
                    nodus_headless_module_object_field(graph, module, column.c_str(), &count, nullptr));
                v.push_back(f && count ? f[count - 1] : 0.0);
            }
            return v;
        };
        int settle = 0;
        for (auto before = snapshot(); settle < 100000; ++settle) {
            tend_united();
            nodus_headless_step(graph, 0.0);
            const auto now = snapshot();
            if (now == before) break;
            before = now;
        }
        std::printf("settled after %d more ticks\n", settle);
        std::ifstream in(expect);
        if (!in) return fail("no --expect file " + expect);
        std::string line;
        int checked = 0;
        double worst = 0;
        while (std::getline(in, line)) {
            std::istringstream l(line);
            std::string placement, column;
            double want = 0;
            if (!(l >> placement >> column >> want)) continue;
            const nodus::machine::BenchGraph* of = &made;
            std::string who = placement;
            if (placement.find(':') != std::string::npos) {
                const std::string name = placement.substr(0, placement.find(':'));
                who = placement.substr(placement.find(':') + 1);
                of = nullptr;
                for (const auto& u : united)
                    if (u.name == name) of = &u.made;
            }
            const auto it = of ? of->module.find(who) : made.module.end();
            const bool found = of && it != of->module.end();
            unsigned long long count = 0;
            const char* storage = nullptr;
            const auto* f = !found ? nullptr : static_cast<const double*>(
                nodus_headless_module_object_field(graph, it->second, column.c_str(), &count, &storage));
            if (!f || !storage || std::string(storage) != "float64" || count == 0) {
                std::printf("%s/%s: no float64 field\n", placement.c_str(), column.c_str());
                ++bad;
                continue;
            }
            const double r = std::fabs(f[count - 1] - want) / (std::max)(1.0, std::fabs(want));
            worst = (std::max)(worst, r);
            std::printf("%s/%s: %.12g (reference %.12g)\n", placement.c_str(), column.c_str(), f[count - 1], want);
            if (!(r <= 1e-9)) ++bad;
            ++checked;
        }
        std::printf("%d fields checked, worst relative difference %.3e\n", checked, worst);
        if (checked == 0) ++bad;
    }
    if (!save.empty() && landing.size() + 2 <= got.size()) {
        std::vector<double> l(static_cast<std::size_t>(frames) * landing.size() * S);
        for (std::size_t w = 0; w < landing.size(); ++w)
            for (std::uint64_t i = 0; i < static_cast<std::uint64_t>(frames) * S; ++i)
                l[(i / S) * landing.size() * S + w * S + i % S] = got[w][i];
        std::ofstream(save + "/landing.f64", std::ios::binary).write(reinterpret_cast<const char*>(l.data()),
                                                                       static_cast<std::streamsize>(l.size() * sizeof(double)));
        for (int c = 0; c < 2; ++c) {
            std::vector<float> a(got[landing.size() + c].begin(), got[landing.size() + c].begin() + frames * S);
            std::ofstream(save + (c ? "/audio_right.f32" : "/audio_left.f32"), std::ios::binary)
                .write(reinterpret_cast<const char*>(a.data()), static_cast<std::streamsize>(a.size() * sizeof(float)));
        }
        std::printf("saved %d frames to %s\n", frames, save.c_str());
    }
    if (args[1] == "-") {
        nodus_headless_destroy(graph);
        std::printf("%s: %d frames of the whole bench\n", bad ? "machine_bench_test: FAILED" : "machine_bench_test: ok", frames);
        return bad ? 1 : 0;
    }

    // The web's: landing.f64 [frame][column][sample]; audio_<channel>.f32 [frame][sample], played as float32.
    const auto ref_landing = read_as<double>(args[1] + "/landing.f64");
    const auto ref_left = read_as<float>(args[1] + "/audio_left.f32");
    const auto ref_right = read_as<float>(args[1] + "/audio_right.f32");
    if (ref_landing.size() < frames * landing.size() * S || ref_left.size() < frames * S || ref_right.size() < frames * S)
        return fail("the reference holds fewer frames");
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
