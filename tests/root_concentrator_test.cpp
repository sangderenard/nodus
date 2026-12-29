// Exercise the installed row entry and tensor ABI without starting a graph.
// canvas_row_test --supercanvas covers the actual authenticated bulk pair.
#include "../module_library/source/tools/root_concentrator.cpp"
#include "house_row_test_ports.h"

namespace {
using namespace nodus::concentrator;
using house_test::Ports;

void check(bool condition, std::source_location here = std::source_location::current()) {
    if (!condition) {
        std::fprintf(stderr, "%s:%u failed\n", here.file_name(), unsigned(here.line()));
        std::abort();
    }
}
bool load(ITool& row, const std::vector<uint8_t>& state) {
    MemoryInputArchive in(state);
    return row.deserialize(in) && in.remaining() == 0;
}
uint64_t sample(double value) {
    const uint64_t dims[] = {1, 2};
    const double data[] = {value, -value};
    const auto h = nodus_tensor_create(NODUS_DTYPE_F64, 2, dims);
    check(h && nodus_tensor_write(h, 0, data, sizeof(data)) == sizeof(data));
    return h;
}
void expect(Ports& p, int pin, double value) {
    const auto h = p.take<uint64_t>(pin);
    NodusTensorDesc d{};
    check(nodus_tensor_describe(h, &d) == NODUS_OK && d.dtype == NODUS_DTYPE_F64 &&
          d.rank == 2 && d.shape[0] == 1 && d.shape[1] == 2);
    double data[2]{};
    check(nodus_tensor_read(h, 0, data, sizeof(data)) == sizeof(data));
    check(data[0] == value && data[1] == -value);
    nodus_tensor_destroy(h);
}
}

int main() {
    const auto a = nodus::stack_row_address("root-a/member/1", 0);
    const auto b = nodus::stack_row_address("root-a/member/2", 0);
    const auto x = nodus::stack_row_address("root-b/member/1", 0);
    const auto y = nodus::stack_row_address("root-b/member/2", 0);
    const auto outbound = settings({{a, y}, {b, x}});
    const auto inbound = settings({{x, b}, {y, a}});
    check(settings({{a, y}, {a, x}}).empty() && settings({{a, x}, {b, x}}).empty());
    check(settings({{0, x}}).empty() && settings({{a, nodus::kStackBroadcastAddress}}).empty());
    check(settings({{a, y, false, false}}).empty());
    RootConcentratorTool left, right;
    std::vector<Lobe> many;
    for (uint64_t i = 1; i <= 64; ++i) many.push_back({i, i});
    check(load(left, settings(many)) && left.row_port_count() == 130);
    check(left.row_port(to_member(63)).token_bytes == sizeof(uint64_t));
    check(load(left, outbound) && load(right, inbound));
    MemoryOutputArchive saved;
    check(left.serialize(saved) && saved.bytes == outbound);
    check(left.row_port_count() == 6 && left.row_port(to_member(1)).kind == ToolPortKind::Return);
    Ports l, r;
    l.available.fill(true);
    r.available.fill(true);
    l.send(from_member(0), sample(1));
    l.send(from_member(0), sample(1));  // identical, still two deliveries
    l.send(from_member(1), sample(2));
    l.available[kBulkOut] = false;
    l.run(left);
    check(l.inputs[from_member(0)].size() == 2 && l.inputs[from_member(1)].size() == 1);
    l.available[kBulkOut] = true;
    l.access.carries = [](void*, int, int output) -> int32_t { return output ? 1 : 2; };
    l.run(left);
    check(l.inputs[from_member(0)].size() == 2 && l.inputs[from_member(1)].size() == 1);
    l.access.carries = [](void*, int, int) -> int32_t { return 1; };
    for (int i = 0; i < 3; ++i) {
        l.run(left);
        r.send(kBulkIn, l.take<uint64_t>(kBulkOut));
    }
    r.available[to_member(1)] = false;
    r.send(from_member(0), sample(7));
    r.run(right);
    check(!load(right, outbound));  // pending delivery cannot be reassigned
    r.run(right);
    check(r.inputs[kBulkIn].size() == 2 && r.outputs[to_member(1)].empty());
    l.send(kBulkIn, r.take<uint64_t>(kBulkOut));
    l.run(left);
    expect(l, to_member(1), 7);
    r.available[to_member(1)] = true;
    r.run(right);
    expect(r, to_member(1), 1);
    r.run(right);
    expect(r, to_member(0), 2);
    r.run(right);
    expect(r, to_member(1), 1);
    check(r.inputs[kBulkIn].empty() && r.outputs[to_member(0)].empty() && r.outputs[to_member(1)].empty());

    // Foreign sender, unknown/invalid destination, pointer type and shape
    // overflow must not cause a delivery or retain the rejected frame.
    const auto corrupt = [&](size_t offset, uint64_t word, int width) {
        l.send(from_member(0), sample(3));
        l.run(left);
        auto packet = l.take<uint64_t>(kBulkOut);
        uint8_t bytes[8]{};
        nodus::link::put_le(bytes, word, width);
        check(nodus_tensor_write(packet, offset, bytes, width) == width);
        r.send(kBulkIn, packet);
        r.run(right);
        NodusTensorDesc d{};
        check(nodus_tensor_describe(packet, &d) != NODUS_OK);
        check(r.outputs[to_member(0)].empty() && r.outputs[to_member(1)].empty());
    };
    corrupt(0, 0, 4);
    corrupt(4, b, 8);
    corrupt(12, 0, 8);
    corrupt(12, nodus::kStackBroadcastAddress, 8);
    corrupt(12, b, 8);
    corrupt(20, NODUS_DTYPE_PTR, 4);
    corrupt(24, NODUS_TENSOR_MAX_RANK + 1, 4);
    corrupt(28, ~uint64_t{}, 8);
    corrupt(28, 2, 8);
    check(load(right, settings({{x, b}, {y, a, true, false}})));
    corrupt(4, a, 8); // correct source, receive disabled for this particular lobe
    check(load(right, inbound));
    l.send(from_member(0), sample(4));
    l.run(left);
    r.send(kBulkIn, l.take<uint64_t>(kBulkOut));
    r.run(right);
    expect(r, to_member(1), 4);
    std::puts("Root concentrator passed bidirectional F64, round robin, repeated records, pressure, route guards, invalid tensors and recovery.");
}
