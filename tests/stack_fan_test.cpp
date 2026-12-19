// The mesh fan: one tensor in, a clone row (tensor_clone) and a multi-port output (stack_out), one tensor out on each
// port. Owner, 2026-12-19: "clone row followed by a multi port output". Each port's reader owns what it is sent, so the
// tensors out are distinct handles carrying the same dtype, shape and bytes. Run it with a work folder.
#include "canvas_abi.h"
#include "nodus_headless_abi.h"
#include "headless_rows.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "../module_library/source/tools/stack_fan_settings.h"

#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <string>
#include <vector>

namespace {
int failures = 0;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAILED %s:%d: %s\n", __FILE__, __LINE__, #x); ++failures; } } while (0)

constexpr int32_t kCanvasPortOut = 0, kCanvasPortIn = 1;
constexpr int32_t kRowPortBase = 20000, kRowPortStride = 64;    // GP_CANVAS_ROW_PORT_CONTACT_BASE / _STRIDE

NodusHeadlessFifoConfig tensor_fifo() {
    NodusHeadlessFifoConfig f{8, 4, 0, 0, 2, 16, 0};
    f.type_id = nodus_headless_abstract_tensor_type_id();
    return f;
}
bool edge(NodusHeadlessGraph* g, int32_t a, int32_t ac, int32_t b, int32_t bc) {
    GP_CanvasEdgeDesc d{a, ac, b, bc};
    const int32_t e = nodus_headless_add_edge(g, &d, 0);
    const NodusHeadlessFifoConfig fifo = tensor_fifo();
    return e >= 0 && nodus_headless_configure_edge_fifo(g, e, &fifo);
}
template <class T> std::vector<uint8_t> bytes_of(const T& settings) {
    MemoryOutputArchive out;
    settings.serialize(out);
    return std::vector<uint8_t>(out.bytes.begin(), out.bytes.end());
}
std::vector<float> read_floats(uint64_t id) {
    NodusTensorDesc d{};
    if (!id || nodus_tensor_describe(id, &d) != NODUS_OK || d.dtype != NODUS_DTYPE_F32 || d.rank != 1) return {};
    std::vector<float> v(d.shape[0]);
    if (nodus_tensor_read(id, 0, v.data(), v.size() * sizeof(float)) != int64_t(v.size() * sizeof(float))) return {};
    return v;
}

void fan_case(const std::string& clone_id, const std::string& out_id) {
    NodusHeadlessGraph* g = nodus_headless_create();
    const int32_t in = nodus_headless_declare_canvas_port(g, "mesh", kCanvasPortIn, 1);
    const int32_t a = nodus_headless_declare_canvas_port(g, "a", kCanvasPortOut, 1);
    const int32_t b = nodus_headless_declare_canvas_port(g, "b", kCanvasPortOut, 1);
    const int32_t root = nodus_headless_canvas_root_module(g);
    GP_CanvasModuleDesc desc{};
    std::snprintf(desc.label, sizeof(desc.label), "fan");
    const int32_t fan = nodus_headless_add_module(g, &desc);
    CHECK(in >= 0 && a >= 0 && b >= 0 && root >= 0 && fan >= 0);
    const GP_CanvasModuleRowDesc rows[]{{0, 0, 1, 0, nullptr}, {1, 0, 0, 1, clone_id.c_str()}, {1, 0, 0, 1, out_id.c_str()}};
    CHECK(nodus_headless_set_module_rows(g, fan, rows, 3));
    CHECK(nodus_headless_set_module_stack_contract(g, fan, 1));
    CHECK(nodus_headless_set_module_empty_input(g, fan, 1));
    const auto clone = bytes_of(TensorCloneSettings{1});
    const auto out = bytes_of(StackOutSettings{2});
    CHECK(nodus_headless_set_row_state(g, fan, 1, clone.data(), clone.size()));
    CHECK(nodus_headless_set_row_state(g, fan, 2, out.data(), out.size()));
    CHECK(edge(g, root, in, fan, 0));
    CHECK(edge(g, fan, kRowPortBase + 2 * kRowPortStride + 0, root, a));
    CHECK(edge(g, fan, kRowPortBase + 2 * kRowPortStride + 1, root, b));

    const std::vector<float> mesh{1.f, 2.f, 3.f, 4.f, 5.f, 6.f};
    const uint64_t shape[]{mesh.size()};
    uint64_t sent = nodus_tensor_create(NODUS_DTYPE_F32, 1, shape);
    CHECK(sent && nodus_tensor_write(sent, 0, mesh.data(), mesh.size() * sizeof(float)) == int64_t(mesh.size() * sizeof(float)));
    CHECK(nodus_headless_canvas_port_publish(g, "mesh", &sent, sizeof(sent)));

    uint64_t got_a = 0, got_b = 0;
    for (int tick = 0; tick < 20 && (!got_a || !got_b); ++tick) {
        nodus_headless_step(g, 1.0 / 60.0);
        size_t written = 0;
        if (!got_a) nodus_headless_canvas_port_consume(g, "a", &got_a, sizeof(got_a), &written);
        if (!got_b) nodus_headless_canvas_port_consume(g, "b", &got_b, sizeof(got_b), &written);
    }
    CHECK(got_a && got_b);
    CHECK(got_a != got_b);                       // two tensors, each its reader's own
    CHECK(read_floats(got_a) == mesh);
    CHECK(read_floats(got_b) == mesh);
    if (got_a) nodus_tensor_destroy(got_a);
    if (got_b && got_b != got_a) nodus_tensor_destroy(got_b);

    nodus_headless_destroy(g);
    std::printf("fan: %s\n", failures ? "failed" : "two tensors out, one in");
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: stack_fan_test <work dir>\n"); return 2; }
    const auto dir = std::filesystem::path(argv[1]) / ("stack_fan_test_" + std::to_string(::time(nullptr)));
    std::filesystem::create_directories(dir);
    const std::string clone_id = headless_rows::build_named("tensor_clone", dir / "module_library");
    const std::string out_id = headless_rows::build_named("stack_out", dir / "module_library");
    if (clone_id.empty() || out_id.empty()) { std::fprintf(stderr, "the rows did not build\n"); return 2; }
    fan_case(clone_id, out_id);
    if (failures) { std::fprintf(stderr, "%d check(s) failed\n", failures); return 1; }
    std::printf("OK\n");
    return 0;
}
