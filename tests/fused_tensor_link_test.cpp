// Run the packed cable correction through a generated, versioned fused row.
// Link against canvas_tables_static, as for tensor_graph_execute. No graph runs.
//   fused_tensor_link_test <nodus checkout> <scratch module_library> <packed levels>
// Each level under <packed levels> is a decimal width with d, rest, on, denom,
// active and fix .f64 tensors, plus the point owner.i64 column from the author.
// The test uses the actual captured first even half-sweep of each mesh level.
#include "fuse_source.h"
#include "plugin_manager.h"
#include "house_row_test_ports.h"
#include "common/tensors/abstraction/abstract_tensor_graph_ir.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "common/tensors/abstraction/tensor_math.h"
#include "tool_registry.h"
#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <cstring>
#include <stdexcept>
#include <vector>
using namespace nodus::tensors;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using V = std::vector<double>;
using Id = std::uint64_t;
static_assert(std::endian::native == std::endian::little && sizeof(double) == 8);
static void check(bool b, const std::string &why) {
    if (!b)
        throw std::runtime_error(why);
}
static V file(const fs::path &p, size_t count) {
    check(fs::file_size(p) == count * sizeof(double), p.string() + " byte count");
    V v(count);
    std::ifstream f(p, std::ios::binary);
    check(bool(f.read((char *)v.data(), count * sizeof(double))), p.string() + " short read");
    for (double x : v)
        check(std::isfinite(x), p.string() + " nonfinite");
    return v;
}

// Keep all repeated reads within the producer's stack. A tensor only crosses
// an ownership boundary once, including the surviving d and length.
static nodus::fused::Group group(const fs::path &root) {
    using namespace nodus::fused;
    Group g;
    g.tables = 3;
    g.label = "Diagnostic cable link correction";
    g.sources = {root / "module_library/source/tools/tensor_handle_dup.cpp"};
    g.ports = {{false, "d", 8},  {false, "ones", 8},  {false, "epsilon", 8}, {false, "rest", 8},
               {false, "on", 8}, {false, "denom", 8}, {true, "fix", 8}};
    for (int pin = 0; pin < 7; ++pin)
        g.cables.push_back({pin, 8, 2, 1});
    for (int c = 0; c < 4; ++c)
        g.cables.push_back({-1, 8, 2, 1});
    constexpr int delta = 7, length = 8, displacement = 9, ratio = 10;
    int t = 0;
    auto input = [&](int c) { g.steps.push_back({t, Do::In, c}); };
    auto output = [&](int c) { g.steps.push_back({t, Do::Out, c}); };
    auto run = [&](const char *name) {
        g.steps.push_back({t, Do::Run, int(g.rows.size())});
        g.rows.push_back(name ? -1 : 0);
        g.built.push_back(name ? std::string("abstract_tensor.") + name : "");
    };
    // A: [d, d, d] -> [d, length] -> [d, length, length-rest].
    input(0);
    run(nullptr);
    run(nullptr);
    run("mul");
    input(1);
    run("matmul");
    input(2);
    run("add");
    run("sqrt");
    run(nullptr);
    input(3);
    run("sub");
    output(delta);
    output(length);
    output(displacement);
    // B: the ratio for each link.
    t = 1;
    input(delta);
    input(length);
    run("truediv");
    output(ratio);
    // C: include only active links on this half-sweep and apply their weights.
    t = 2;
    input(displacement);
    input(ratio);
    run("mul");
    input(4);
    run("mul");
    input(5);
    run("truediv");
    output(6);
    return g;
}
static void test(ITool &op, const fs::path &root, const fs::path &destination, int n) {
    auto dir = root / std::to_string(n);
    auto d = file(dir / "d.f64", 3 * n), rest = file(dir / "rest.f64", n), on = file(dir / "on.f64", n),
         denom = file(dir / "denom.f64", n), expected = file(dir / "fix.f64", 3 * n),
         active = file(dir / "active.f64", n);
    std::vector<int64_t> owner(n + 1);
    std::ifstream input(dir / "owner.i64", std::ios::binary);
    check(bool(input.read((char *)owner.data(), owner.size() * 8)) && input.peek() == EOF, "owner shape");
    int separators = 0;
    for (int k = 0; k < n; ++k) {
        const bool split = owner[k] != owner[k + 1];
        check(active[k] == (split ? 0 : 1), "active mask disagrees with point owners");
        check(on[k] == (!split && k % 2 == 0 ? 1 : 0), "incorrect even mask");
        separators += split;
    }
    check(separators == 25, "expected all 26 cables with 25 separators");
    house_test::Ports ports;
    ToolStackContext ctx{};
    ctx.row_ports = &ports.access;
    auto send = [&](int port, int m, int k, const V &data) {
        const Id shape[] = {Id(m), Id(k)};
        check(Id(m) * k == data.size(), "feed shape");
        auto h = nodus_tensor_create(NODUS_DTYPE_F64, 2, shape);
        const auto bytes = data.size() * sizeof(double);
        check(h && nodus_tensor_write(h, 0, data.data(), bytes) == int64_t(bytes), "write feed");
        ports.send(port, h); // The fused row takes ownership on consumption.
    };
    auto send_all = [&] {
        send(0, n, 3, d);
        send(1, 3, 1, V{1, 1, 1});
        send(2, 1, 1, V{1e-30});
        send(3, n, 1, rest);
        send(4, n, 1, on);
        send(5, n, 1, denom);
    };
    V out(3 * n);
    auto verify = [&] {
        check(ports.outputs[6].size() == 1, "expected exactly one correction");
        auto h = ports.take<Id>(6);
        NodusTensorDesc desc{};
        check(nodus_tensor_describe(h, &desc) == NODUS_OK && desc.dtype == NODUS_DTYPE_F64 &&
                  desc.rank == 2 && desc.shape[0] == n && desc.shape[1] == 3,
              "fused packet shape");
        check(nodus_tensor_read(h, 0, out.data(), out.size() * 8) == int64_t(out.size() * 8),
              "read fused result");
        nodus_tensor_destroy(h);
        check(!std::memcmp(out.data(), expected.data(), 8 * out.size()),
              "bit differences at n=" + std::to_string(n));
        for (int k = 0; k < n; ++k)
            if (!active[k]) {
                for (int j = 0; j < 3; ++j)
                    if (out[3 * k + j] != 0.0)
                        throw std::runtime_error("active separator");
            }
    };
    // Deliberately refuse a publish, then restore output room, with no second input.
    send_all();
    ports.available[6] = false;
    op.execute_stack(ctx);
    check(ctx.succeeded && ports.outputs[6].empty(), "published into a blocked output");
    ports.available[6] = true;
    op.execute_stack(ctx);
    check(ctx.succeeded, "retry failed");
    verify();
    op.execute_stack(ctx);
    check(ports.outputs[6].empty(), "duplicate reply");
    std::ofstream carried(destination / ("fused-" + std::to_string(n) + "-fix.f64"), std::ios::binary);
    check(bool(carried.write((const char *)out.data(), out.size() * 8)), "save result");
    NodusArenaStats before{}, after{};
    check(nodus_tensor_arena_stats(&before) == NODUS_OK, "initial stats");
    V us;
    for (int repeat = 0; repeat < 1051; ++repeat) {
        send_all();
        auto start = Clock::now();
        op.execute_stack(ctx);
        double t = std::chrono::duration<double, std::micro>(Clock::now() - start).count();
        check(ctx.succeeded, "dispatch failed");
        verify();
        if (repeat >= 50)
            us.push_back(t);
    }
    check(nodus_tensor_arena_stats(&after) == NODUS_OK, "final stats");
    std::sort(us.begin(), us.end());
    std::cout << "packed=" << n << " checked_per_run=" << out.size()
              << " blocked_then_retried=1 separators=25"
              << " bit_differences=0 repeated_results=1051 us_p10=" << us[100] << " median=" << us[500]
              << " p90=" << us[900] << " active_tensor_leases=" << before.active_leases << "->"
              << after.active_leases << std::endl;
    check(before.active_leases == after.active_leases &&
              before.active_leased_bytes == after.active_leased_bytes,
          "leaked tensors");
}
int main(int argc, char **argv) try {
    check(argc == 4, "arguments: Nodus root, scratch library root, packed input directory");
    const auto repo = fs::canonical(argv[1]), destination = fs::absolute(argv[2]);
    check(tensor_math_default_engine(TensorDType::F64) == TensorMathEngine::Eigen,
          "F64 engine must be Eigen");
    auto &registry = tool_registry_global();
    if (!registry.find("abstract_tensor.mul"))
        register_abstract_tensor_tool_ir(registry);
    auto plan = group(repo);
    size_t registered = 0;
    for (const auto &name : plan.built) {
        if (name.empty())
            continue;
        auto *row = registry.find(name);
        check(row && row->library_path.empty(), "unavailable built-in " + name);
        ++registered;
    }
    std::string id, why;
    auto text = nodus::fused::source_of(plan, repo, id, why);
    check(!text.empty(), why);
    auto file = destination / "source" / "fused" / ("fused_" + id.substr(id.rfind('.') + 1) + ".cpp");
    fs::create_directories(file.parent_path());
    auto bin = destination / "bin";
    fs::create_directories(bin);
    if (!fs::exists(file)) {
        std::ofstream f(file, std::ios::binary);
        check(bool(f << text), "write fused source");
    }
    check(nodus::plugin_versions::text_of(file) == text, "generated source changed on disk");
    char tool[1024]{};
    std::cout << "engine=Eigen, dtype=F64 built_in_calls=" << registered << " fused id=" << id
              << " source=" << file << std::endl;
    check(gp_plugin_build_module_and_load(file.string().c_str(), repo.string().c_str(), bin.string().c_str(),
                                          nullptr, tool, sizeof(tool)) != 0,
          "Nodus row build and load");
    auto *entry = registry.find(tool);
    check(entry, "no registry entry for fused plugin");
    auto version = nodus::plugin_versions::version_of(entry->library_path);
    std::cout << "plugin=" << entry->library_path << " version=" << version << std::endl;
    check(!version.empty(), "no Nodus row source record");
    auto fused = registry.create(tool);
    check(fused && std::string(fused->id_cstr()) == id, "wrong plugin");
    fused->initialize({});
    struct Shutdown {
        ITool &row;
        ~Shutdown() { row.shutdown(); }
    } shutdown{*fused};
    check(fused->row_port_count() == 7, "fused port count");
    for (int k = 0; k < 7; ++k) {
        auto port = fused->row_port(k);
        check(port.token_bytes == 8 && port.name == plan.ports[k].name &&
                  port.kind == (k == 6 ? ToolPortKind::Return : ToolPortKind::Argument),
              "wrong live port");
    }
    for (int n : {216, 284, 471})
        test(*fused, argv[3], destination, n);
    return 0;
} catch (const std::exception &e) {
    std::cerr << "ERROR: " << e.what() << std::endl;
    return 1;
}
