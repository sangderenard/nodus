// HAVP v4 closed-loop test: AvatarProjector accepts articulated physics poses (pin 4),
// live mesh vertices (pin 5), emits WalkEdit poses (pin 6), MeshUpdate packets (pin 7),
// and walker receipt feedback (pin 8) while preserving v1..v3 behavior.
#include "house/avatar_projector.h"
#include "house/walk_signals.h"
#include "house_row_test_ports.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <vector>

using namespace studio;
using house_test::Ports;
#define CHECK(c) do { if (!(c)) { std::cerr << "Failed line " << __LINE__ << ": " << #c << '\n'; return 1; } } while (0)

namespace {
struct Kept final : OutputArchive, InputArchive {
    std::vector<char> bytes;
    std::size_t at{};
    bool write(const void* d, size_t n) override {
        const auto* c = static_cast<const char*>(d);
        bytes.insert(bytes.end(), c, c + n);
        return true;
    }
    bool read(void* d, size_t n) override {
        if (at + n > bytes.size()) return false;
        std::memcpy(d, bytes.data() + at, n);
        at += n;
        return true;
    }
};

std::uint64_t make_f64_tensor(const std::vector<double>& values) {
    const std::uint64_t count = values.size();
    const auto h = nodus_tensor_create(NODUS_DTYPE_F64, 1, &count);
    if (!h) return 0;
    nodus_tensor_write(h, 0, values.data(), std::int64_t(count * sizeof(double)));
    return h;
}
}  // namespace

int main() {
    machines::AvatarProjectorSettings s;
    s.articulated_poses = {10, 11};
    s.mesh_first = 36;
    s.mesh_vertices = 3;

    Kept kept;
    std::unique_ptr<ITool> row(machines::make_avatar_projector());
    CHECK(s.serialize(kept));
    CHECK(row->deserialize(kept));
    CHECK(row->row_port_count() == 9);

    Ports ports;
    ports.available.fill(true);
    // 1. Send resident receipt on pin 0 -> should publish WalkEdit on pin 1 + F64[8] feedback on pin 8
    std::array<double, 8> receipt{1.0, 0.0, 0.0, 1.5, 0.24, -0.5, 0.0, 1.65};
    ports.send(0, receipt);

    // 2. Send 2 articulated column-major 4x4 poses on pin 4
    std::vector<double> poses(32, 0.0);
    poses[0] = poses[5] = poses[10] = poses[15] = 1.0;
    poses[12] = 0.25;
    poses[16 + 0] = poses[16 + 5] = poses[16 + 10] = poses[16 + 15] = 1.0;
    poses[16 + 13] = 1.10;
    ports.send(4, make_f64_tensor(poses));

    // 3. Send 3 vertices x 6 floats (pos + normal) on pin 5
    std::vector<double> mesh(18, 0.0);
    mesh[0] = 0.1; mesh[4] = 1.0;
    mesh[6] = 0.2; mesh[10] = 1.0;
    mesh[12] = 0.3; mesh[16] = 1.0;
    ports.send(5, make_f64_tensor(mesh));

    ports.run(*row, nullptr);

    // Verify pin 6 emitted 2 WalkEdits for poses 10 and 11
    const auto e0 = ports.take<machines::WalkEdit>(6);
    const auto e1 = ports.take<machines::WalkEdit>(6);
    CHECK(e0.kind == machines::WalkEdit::pose && e0.index == 10 && e0.values[12] == 0.25);
    CHECK(e1.kind == machines::WalkEdit::pose && e1.index == 11 && e1.values[13] == 1.10);

    // Verify pin 7 emitted a valid phong_raster MeshUpdate U8 packet (16 + 3*6*4 = 88 bytes)
    const auto mesh_pkt = ports.take<std::uint64_t>(7);
    CHECK(mesh_pkt != 0);
    NodusTensorDesc desc{};
    CHECK(nodus_tensor_describe(mesh_pkt, &desc) == NODUS_OK);
    CHECK(desc.dtype == NODUS_DTYPE_U8 && desc.total_bytes == 16 + 3 * 6 * sizeof(float));
    std::uint32_t first{}, verts{};
    CHECK(nodus_tensor_read(mesh_pkt, 0, &first, 4) == 4 && first == 36);
    CHECK(nodus_tensor_read(mesh_pkt, 4, &verts, 4) == 4 && verts == 3);
    nodus_tensor_destroy(mesh_pkt);

    // Verify pin 8 emitted closed-loop walker feedback F64[8]
    const auto fb = ports.take<std::uint64_t>(8);
    CHECK(fb != 0);
    std::array<double, 8> got_fb{};
    CHECK(nodus_tensor_read(fb, 0, got_fb.data(), std::int64_t(sizeof(got_fb))) == std::int64_t(sizeof(got_fb)));
    CHECK(got_fb[3] == 1.5 && got_fb[4] == 0.24 && got_fb[5] == -0.5);
    nodus_tensor_destroy(fb);

    row->shutdown();
    std::cout << "avatar projector physics loop: passed\n";
    return 0;
}
