// The light of a graph's own cables (module_library/source/tools/house/graph_light.cpp), with this test as the canvas's hook port:
// it asks for the meter and for readings; a line of its picture is dim while nothing goes over that cable, and has light running
// from the cable's start to its end, in the colour of how much there is, while something does.
#undef NDEBUG
#include <thread>
#include "house_row_test_ports.h"
#include "../module_library/source/tools/house/graph_light.cpp"

namespace {
using namespace nodus;
using namespace nodus::house;
house_test::Ports ports;
std::uint64_t ticks = 600;
int leases = 0, readings = 0;

std::uint64_t handle_of(const std::vector<std::uint8_t>& b) {
    const std::uint64_t shape[1]{b.size()};
    const auto h = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
    nodus_tensor_write(h, 0, b.data(), b.size());
    return h;
}
hook::PathReading carried(std::uint64_t writes) {
    hook::PathReading r;
    r.feeds = ticks; r.writes = writes; r.slots = 8; r.metered = true;
    return r;
}
// Two canvases: in the top one a cable with nothing on it, in the other one with two packets a tick; and a wire, one in a hundred.
std::vector<std::uint8_t> snapshot(std::uint64_t tag) {
    hook::TimingSnapshot s;
    s.header.monotonic_ns = ticks * 16666667ull;
    s.header.flags = hook::timing_readings | hook::timing_clock;
    s.canvases = {{-1, -1, -1, 2, 1}, {0, 1, 0, 2, 1}};
    for (int c = 0; c < 2; ++c) for (int m = 0; m < 2; ++m) {
        hook::TimingTable t;
        t.name = "table";
        t.head.canvas = c; t.head.module = m; t.head.runs = ticks; t.head.row_count = 1;
        s.tables.push_back(t);
        s.rows.push_back({{c, m, 0, 1, 0, 1, 0}, "row"});
        if (m) s.edges.push_back({c, 0, 7, 1, 2, 0});
    }
    s.edge_readings = {carried(0), carried(ticks * 2)};
    s.wires.push_back({0, 0, 7, 1, 1, 2, 1});
    s.wire_readings.push_back(carried(ticks / 100));
    s.canvas_meter_ns = {0, 0};
    s.ticks = ticks;
    s.asked_by = 0;
    hook::Result result;
    result.op = std::uint32_t(hook::Op::TimingSnapshot); result.tag = tag; result.status = 1; result.value = int(s.tables.size());
    std::vector<std::uint8_t> bytes;
    assert(hook::encode_timing_snapshot(result, s, bytes));
    return bytes;
}
void canvas() {
    while (!ports.outputs[1].empty()) {
        const auto h = ports.take<std::uint64_t>(1);
        NodusTensorDesc d{};
        nodus_tensor_describe(h, &d);
        std::vector<std::uint8_t> b(std::size_t(d.shape[0]));
        nodus_tensor_read(h, 0, b.data(), b.size());
        nodus_tensor_destroy(h);
        hook::RequestHead head;
        std::string text;
        const std::uint8_t* data = nullptr;
        assert(hook::parse(b.data(), b.size(), head, text, data));
        if (hook::Op(head.op) == hook::Op::MeterEdges) {
            ++leases;
            hook::Result r;
            r.op = head.op; r.tag = head.tag; r.status = 1;
            std::vector<std::uint8_t> answer(sizeof(r));
            std::memcpy(answer.data(), &r, sizeof(r));
            ports.send(0, handle_of(answer));
        } else {
            assert(hook::valid_timing_request(head) && head.a == 0 && head.b == 1);
            ++readings;
            ticks += 1200;
            ports.send(0, handle_of(snapshot(head.tag)));
        }
    }
}
constexpr int width = 200, lines = 5;
using Picture = std::vector<std::uint8_t>;
Picture picture() {
    const auto h = ports.take<std::uint64_t>(2);
    NodusTensorDesc d{};
    assert(nodus_tensor_describe(h, &d) == NODUS_OK && d.rank == 3 && d.shape[0] == lines && d.shape[1] == width && d.shape[2] == 4);
    Picture p(lines * width * 4);
    assert(nodus_tensor_read(h, 0, p.data(), p.size()) == std::int64_t(p.size()));
    nodus_tensor_destroy(h);
    return p;
}
int bright(const Picture& p, int line, int x) { const auto* v = p.data() + (line * width + x) * 4; return std::max({v[0], v[1], v[2]}); }
int most(const Picture& p, int line) { int v = 0; for (int x = 0; x < width; ++x) v = std::max(v, bright(p, line, x)); return v; }
Picture step(ITool& row, int milliseconds) {
    std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
    ports.run(row);
    canvas();
    return picture();
}
}

int main() {
    ports.available.fill(true);
    std::unique_ptr<ITool> row(make_graph_light());
    const std::string text = "nodus graph light 1\nwidth 200\nedge 0 0 10\nedge 1 0 10\nwire -1 0 40\nedge -1 0 10\nstill 0 0 1\n";
    MemoryOutputArchive state;
    const std::uint64_t size = text.size();
    assert(state.write(&size, sizeof(size)) && state.write(text.data(), text.size()));
    MemoryInputArchive in(state.bytes);
    assert(row->deserialize(in));
    ports.run(*row);
    canvas();
    auto p = picture();
    for (int k = 0; k < 4; ++k) assert(most(p, k) < 180);              // nothing is known yet
    for (int k = 0; k < 30; ++k) p = step(*row, 90);                       // two readings later
    assert(leases == 1 && readings >= 2);
    assert(most(p, 0) < 180 && most(p, 3) < 180);                           // none, and a cable the graph does not have
    assert(most(p, 1) > 230 && most(p, 2) > 200);
    assert(bright(p, 4, 0) < 4 && bright(p, 4, width - 1) > 250);         // and what only shines
    const auto* v = p.data() + (width + int(std::max_element(p.begin() + width * 4, p.begin() + 2 * width * 4, [](auto a, auto b) { return a < b; }) - p.begin() - width * 4) / 4) * 4;
    assert(v[0] > v[1] && v[1] > v[2]);                                    // two a tick are orange
    // The light goes on: a tenth of a second is half a metre, ten points of this line.
    const auto began = std::chrono::steady_clock::now();
    const auto next = step(*row, 100);
    const double went = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count() * 5. / 10 * width;
    int best = 0;
    long long least = -1;
    for (int shift = -34; shift <= 34; ++shift) {
        long long off = 0;
        for (int x = 40; x < width - 40; ++x) off += std::abs(bright(next, 1, x) - bright(p, 1, x - shift));
        if (least < 0 || off < least) { least = off; best = shift; }
    }
    std::printf("the light went %d points on, about %.0f were due\n", best, went);
    assert(best > 0 && std::abs(best - went) < 6);
    std::puts("graph light: ok");
}
