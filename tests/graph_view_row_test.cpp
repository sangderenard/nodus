// The head's graph view row (module_library/source/tools/house/graph_view.cpp) alone, with this test as the shell on one
// side and the house's hook port on the other: closed it passes everything through; open it asks for readings, draws
// them, puts a changed run mode on trial and undoes it. argv: where to write its pictures (binary PPM).
#undef NDEBUG
#include <thread>
#include "house_row_test_ports.h"
#include "../module_library/source/tools/house/graph_view.cpp"

using namespace studio::graph_view;
namespace {
house_test::Ports ports;
std::vector<policy::Policy> asked;
int leases = 0, samples = 0, mode_now = -1;
std::uint64_t ticks = 600;

std::uint64_t handle_of(const std::vector<std::uint8_t>& b) {
    const std::uint64_t shape[1]{b.size()};
    const auto h = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
    nodus_tensor_write(h, 0, b.data(), b.size());
    return h;
}
std::vector<std::uint8_t> snapshot(std::uint64_t tag) {
    hook::TimingSnapshot s;
    s.header.monotonic_ns = ticks * 16666667ull;
    s.header.flags = hook::timing_readings;
    s.canvases = {{-1, -1, -1, 12, 1}, {0, 3, 0, 20, 1}};
    for (int c = 0; c < 2; ++c) for (int m = 0; m < (c ? 20 : 12); ++m) {
        hook::TimingTable t;
        t.name = (c ? "room/lamp " : "board ") + std::to_string(m);
        t.head.canvas = c; t.head.module = m; t.head.mode = c == 1 && m == 18 ? mode_now : -1; t.head.runs = ticks; t.head.wall_seconds = double(ticks) * 1e-5 * (m + 1);
        t.head.row_count = 1;
        // Lamps 5 to 12 could be one row; 14 to 16 are one already, as table 19; board 6 runs rows sent to it.
        if (c && m >= 5 && m <= 12) t.head.flags |= hook::timing_table_joinable;
        if (c && m >= 14 && m <= 16) t.head.flags |= hook::timing_table_paused;
        if (c && m == 14) t.head.flags |= hook::timing_table_python;
        if (!c && m == 4) t.head.flags |= hook::timing_table_python;
        if (c && m == 18) t.head.flags |= hook::timing_table_gpu_work;
        if (c && m == 19) {
            t.name = "fused 14,15,16";
            t.head.flags |= hook::timing_table_python_callout;
        }
        if (!c && m == 7) t.name = "kit 00aa";      // a kit's own table, as the instance that was given it shows it
        s.tables.push_back(t);
        s.rows.push_back({{c, m, 0, 1, 0, 1, 0}, c ? (m == 19 ? "nodus.fused.lamps_ver_1" : "lamp_ver_1") : m == 1 ? "up.bulk.send" : m == 2 ? "up.bulk.receive" : m == 6 ? "nodus.row.worker_ver_1" : "lamp_ver_1"});
    }
    for (int c = 0; c < 2; ++c) for (int m = 1; m < (c ? 20 : 12); ++m) {
        s.edges.push_back({c, m - 1, 7, m, 2, 0});
        hook::PathReading r;
        r.feeds = ticks; r.writes = m % 3 ? ticks * std::uint64_t(m) : 0; r.bytes = r.writes * 64; r.slots = 8; r.refused = m == 5 ? ticks : 0; r.metered = true;
        r.ssbo = c && (m == 15 || m == 18);
        s.edge_readings.push_back(r);
    }
    // Lamps 5 to 8 are a kit handed to the instance at the far end of link "up": laid there, both roots linked.
    hook::TimingKit kit;
    kit.canvas = 1; kit.tables = {5, 6, 7, 8}; kit.ends = {{5, 0, 1, 0, ticks * 3}, {8, 1, 1, 0, ticks * 3}, {6, 0, 1, 1, ticks}};   // root 0 carries an input and the output; root 1 an input only kit.stage = 4; kit.handed = 1; kit.name = "00aa"; kit.peer = "up";
    s.kits.push_back(kit);
    // A copy of the whole instance: its rows built again, its canvas written, not yet started.
    hook::TimingCopy copy;
    copy.stage = 2; copy.libraries = 6; copy.done = 6; copy.built = 5; copy.name = "twin";
    s.copies.push_back(copy);
    s.wires.push_back({0, 2, 7, 1, 4, 2, 1});
    s.wire_readings.push_back({ticks, ticks, ticks, ticks * 8, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0, true, false, false});
    s.canvas_meter_ns = {1000, 1000};
    hook::Result result;
    result.op = std::uint32_t(hook::Op::TimingSnapshot); result.tag = tag; result.status = 1; result.value = int(s.tables.size());
    std::vector<std::uint8_t> bytes;
    assert(hook::encode_timing_snapshot(result, s, bytes));
    return bytes;
}
// The same graph as a linked instance's.
bool joined = false;
int peer_asks = 0;
nodus::graph_peer::Peer other(std::uint64_t tag) {
    nodus::graph_peer::Peer p;
    p.name = "Second";
    p.link.here = 1;
    p.link.counts = {0, 0, ticks * 10, ticks * 20, ticks, ticks * 2, 0, 0, 0};
    const auto bytes = snapshot(tag);
    hook::Result r;
    assert(hook::decode_timing_snapshot(bytes.data(), bytes.size(), r, p.snapshot));
    p.snapshot.ticks = ticks; p.snapshot.asked_by = 1; p.snapshot.header.flags |= hook::timing_clock;
    return p;
}
// The hook port's side: what the house answers to one request.
void house() {
    while (!ports.outputs[GraphView::out_request].empty()) {
        const auto h = ports.take<std::uint64_t>(GraphView::out_request);
        NodusTensorDesc d{};
        nodus_tensor_describe(h, &d);
        std::vector<std::uint8_t> b(std::size_t(d.shape[0])), answer;
        nodus_tensor_read(h, 0, b.data(), b.size());
        nodus_tensor_destroy(h);
        hook::RequestHead head;
        std::string text;
        const std::uint8_t* data = nullptr;
        assert(hook::parse(b.data(), b.size(), head, text, data));
        if (hook::Op(head.op) == hook::Op::MeterEdges) {
            assert(text == "live page" && head.a == lease_ticks);
            ++leases;
            hook::Result r;
            r.op = head.op; r.tag = head.tag; r.status = 1;
            answer.resize(sizeof(r));
            std::memcpy(answer.data(), &r, sizeof(r));
        } else if (hook::is_timing_request(head)) {
            assert(head.b == 1);
            ++samples;
            ticks += 120;
            answer = snapshot(head.tag);
        } else if (hook::Op(head.op) == hook::Op::PeerGraph) {
            assert(head.a == -2 && head.row == 0 && !head.data_bytes);
            ++peer_asks;
            hook::Result r;
            r.op = head.op; r.tag = head.tag; r.status = 1; r.value = joined;
            if (joined) assert(nodus::graph_peer::encode_peer(r, other(1), answer));
            else { answer.resize(sizeof(r)); std::memcpy(answer.data(), &r, sizeof(r)); }
        } else {
            policy::Policy p;
            assert(hook::Op(head.op) == hook::Op::SetGraphPolicy && policy::decode(data, head.data_bytes, p));
            asked.push_back(p);
            const auto command = policy::Command(p.head.command);
            if (command == policy::Command::apply) { assert(p.head.topology == 99 && p.head.trial_ticks == trial_ticks); for (const auto& t : p.tables) if (t.canvas == 1 && t.module == 18) mode_now = t.mode; }
            if (command == policy::Command::revert) mode_now = -1;
            hook::Result r;
            r.op = head.op; r.tag = head.tag; r.status = 1;
            policy::Receipt receipt;
            receipt.status = 1; receipt.topology = 99;
            answer.resize(sizeof(r) + sizeof(receipt));
            std::memcpy(answer.data(), &r, sizeof(r));
            std::memcpy(answer.data() + sizeof(r), &receipt, sizeof(receipt));
            if (command == policy::Command::current || command == policy::Command::built) {
                policy::Policy now;
                now.head.topology = 99;
                for (int c = 0; c < 2; ++c) for (int m = 0; m < (c ? 20 : 12); ++m) now.tables.push_back({c, m, c == 1 && m == 18 && command == policy::Command::current ? mode_now : -1, 0, 0, 0});
                const auto whole = policy::encode(now);
                answer.insert(answer.end(), whole.begin(), whole.end());
            }
        }
        ports.send(GraphView::in_answer, handle_of(answer));
    }
}
std::vector<std::uint8_t> picture;
int wide = 0, high = 0;
void look() {
    while (!ports.outputs[GraphView::out_picture].empty()) {
        const auto h = ports.take<std::uint64_t>(GraphView::out_picture);
        NodusTensorDesc d{};
        assert(nodus_tensor_describe(h, &d) == NODUS_OK && d.rank == 3 && d.shape[2] == 4);
        high = int(d.shape[0]); wide = int(d.shape[1]);
        picture.resize(std::size_t(wide) * high * 4);
        nodus_tensor_read(h, 0, picture.data(), picture.size());
        nodus_tensor_destroy(h);
    }
}
NodusShellInputV2 key(int code) { NodusShellInputV2 i{}; i.devices.mouse_captured = 1; if (code) i.devices.keys[code >> 6] |= 1ull << (code & 63); return i; }
void step(ITool& row, const NodusShellInputV2& input) { ports.send(GraphView::in_input, input); ports.run(row); house(); look(); }
void save(const char* path) {
    if (!path) return;
    std::FILE* f = std::fopen(path, "wb");
    std::fprintf(f, "P6\n%d %d\n255\n", wide, high);
    for (std::size_t i = 0; i < picture.size(); i += 4) std::fwrite(&picture[i], 1, 3, f);
    std::fclose(f);
}
}  // namespace

// A connection identity joins the two transport endpoints even when they
// share one root. An observation of the very same endpoint is not a wire.
static void check_local_transport() {
    Reading g;
    g.canvases = {0};
    for (const auto* endpoint : {"stack-peer", "stack-dial"})
        for (const auto* suffix : {".bulk.send", ".bulk.receive", ".control.send", ".control.receive"}) {
            Table t;
            t.module = int(g.tables.size());
            t.rows = std::string(endpoint) + suffix;
            g.tables.push_back(t);
        }
    g.connections = {{0, 1, {1}, {}}, {4, 2, {1}, {}}};
    connect_reported_links(g);
    connect_reported_links(g);
    assert(g.paths.size() == 4);
    for (const auto& p : g.paths) assert(p.link && p.a != p.b && !p.r.writes);
    assert(g.paths[0].a == 0 && g.paths[0].b == 5 && g.paths[1].a == 4 && g.paths[1].b == 1);
    assert(g.paths[2].a == 2 && g.paths[2].b == 7 && g.paths[3].a == 6 && g.paths[3].b == 3);
    g.paths.clear();
    g.connections[1].table = 0;
    connect_reported_links(g);
    assert(g.paths.empty());
    g.connections[1].table = 4;
    for (auto& t : g.tables) t.rows.clear();
    connect_reported_links(g);
    assert(g.paths.size() == 1 && g.paths[0].a == 0 && g.paths[0].b == 4 && !g.paths[0].r.metered);
}

static void check_parallel_members() {
    for (int slices : {2, 3, 12}) {
        Reading g;
        g.canvases = {0};
        for (int i = 0; i < slices; ++i) {
            Table holder;
            holder.module = i;
            holder.kids = {i + 1};
            holder.supercanvas_member = true;
            g.tables.push_back(holder);
        }
        for (int i = 0; i < slices; ++i) {
            g.canvases.push_back(int(g.tables.size()));
            for (int m = 0; m < 64; ++m) {
                Table t;
                t.module = m;
                t.canvas = i + 1;
                t.name = m ? "pass" : "ROOT";
                g.tables.push_back(t);
            }
        }
        Reading other = g;
        other.tables[0].supercanvas_member = false;
        assert(!g.same_graph(other));
        other = g;
        std::swap(other.tables[0].kids, other.tables[1].kids);
        assert(!g.same_graph(other));
        Shape shape(g);
        assert(shape.balls.size() == std::size_t(1 + slices));
        for (int i = 1; i <= slices; ++i) {
            const Ball& ball = shape.balls[i];
            assert(ball.c[0] == 0 && ball.c[1] == 0 && ball.slice_band > 0);
            const auto& root = shape.nodes[shape.leaf[g.canvases[i]]];
            assert(root.core > 0 && root.p == ball.c);
            const float height = ball.r * (1 + shell_out) * std::sin(ball.slice_band);
            if (i > 1) assert(ball.c[2] - shape.balls[i-1].c[2] + 1e-6f >= 2 * height);
            for (int m = 0; m < 64; ++m) {
                const auto& node = shape.nodes[shape.leaf[g.canvases[i] + m]];
                assert(node.on == i && std::abs(node.p[2] - ball.c[2]) + node.core <= height);
            }
        }
    }
}

int main(int argc, char** argv) {
    check_local_transport();
    check_parallel_members();
    std::unique_ptr<ITool> row(make_graph_view());
    ports.available.fill(true);
    // Closed: the shell and the house reach one another, and nothing is asked.
    ports.send(GraphView::in_info, NodusShellDisplayInfo{1600, 900, 1, 1, 60.});
    ports.send(GraphView::in_wheel, 2.);
    ports.send(GraphView::in_pointer, NodusShellPointer{{1, 2, 3, 4}});
    const std::uint64_t shape[3]{2, 2, 4};
    const auto frame = nodus_tensor_create(NODUS_DTYPE_U8, 3, shape);
    ports.send(GraphView::in_picture, frame);
    ports.send(GraphView::in_input, key(26));
    ports.run(*row);
    assert(GraphView::pins == row->row_port_count());
    assert(ports.take<NodusShellDisplayInfo>(GraphView::out_info).width == 1600 && ports.take<double>(GraphView::out_wheel) == 2.);
    assert(ports.take<NodusShellPointer>(GraphView::out_pointer).rgba[3] == 4 && ports.take<std::uint64_t>(GraphView::out_picture) == frame);
    assert(ports.take<NodusShellInputV2>(GraphView::out_input).devices.keys[0] == 1ull << 26 && ports.outputs[GraphView::out_request].empty());
    nodus_tensor_destroy(frame);

    // Open: the house hears no key; the readings are asked for and drawn.
    step(*row, key(key_f9));
    assert(ports.take<NodusShellInputV2>(GraphView::out_input).devices.keys[1] == 0);
    const auto until = [&](auto done) {
        const auto start = Clock::now();
        while (!done()) { assert(std::chrono::duration<double>(Clock::now() - start).count() < 20.); step(*row, key(0)); ports.outputs[GraphView::out_input].clear(); std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
    };
    until([&] { return !asked.empty(); });
    assert(leases >= 1 && samples >= 2 && wide == 1600 && high == 900);
    std::set<std::uint32_t> colours;
    for (std::size_t i = 0; i < picture.size(); i += 4) { std::uint32_t c; std::memcpy(&c, &picture[i], 4); colours.insert(c); }
    assert(colours.size() > 200);
    save(argc > 1 ? argv[1] : nullptr);

    // With the mouse: hold the list's first path, step its first table's run mode, try it, undo it. The mouse goes to a
    // corner first, so where it is is known.
    float x = 0, y = 0;
    const auto move = [&](float to_x, float to_y) {
        auto i = key(0);
        i.devices.mouse_dx = -5000; i.devices.mouse_dy = -5000;
        step(*row, i);
        i.devices.mouse_dx = x = to_x; i.devices.mouse_dy = y = to_y;
        step(*row, i);
    };
    const auto click = [&] { auto i = key(0); i.mouse_presses[0] = 1; step(*row, i); };
    // The list by time cost: the fourth way of sorting, three clicks from the first; the queue habits follow it.
    move(1500, 101);
    for (int i = 0; i < 3; ++i) { click(); step(*row, key(0)); }
    for (int i = 0; i < 5; ++i) step(*row, key(0));
    save(argc > 8 ? argv[8] : nullptr);
    for (int i = 0; i < 2; ++i) { click(); step(*row, key(0)); }
    step(*row, key(0));
    move(1400, 154);   // under the row of the table that holds the rest
    const auto before = asked.size();
    click();
    until([&] { return asked.size() > before; });
    for (int i = 0; i < 5; ++i) step(*row, key(0));
    save(argc > 2 ? argv[2] : nullptr);
    if (argc > 5) {
        // The panel's rows end above its buttons; both places are told by the pictures.
        move(300, float(std::atoi(argv[4]))); click();
        move(60, float(std::atoi(argv[5]))); click();
        until([&] { return mode_now >= 0; });
        for (int i = 0; i < 20; ++i) step(*row, key(0));
        save(argc > 3 ? argv[3] : nullptr);
        // "Undo now" is right of "Keep it", on the lowest line of the panel.
        move(130, float(wide ? high - 60 : 0)); click();
        until([&] { return mode_now == -1; });
        assert(asked.size() > 2);
        // The table that holds the inner canvas, with all inside it: one mode for each, and their inputs kept at the latest.
        move(1400, 130);
        const auto held_at = asked.size();
        click();
        until([&] { return asked.size() > held_at; });
        for (int i = 0; i < 5; ++i) step(*row, key(0));
        const auto setting = [&](int k, int times) { move(300, float(high - 40 - 412 + 8 + 26 * k + 10)); while (times--) { click(); step(*row, key(0)); } };
        setting(0, 1); setting(1, 5); setting(9, 1); setting(11, 2);
        for (int i = 0; i < 5; ++i) step(*row, key(0));
        save(argc > 7 ? argv[7] : nullptr);
        move(60, float(high - 60)); click();
        until([&] { return mode_now == 3; });
        for (const auto& p : asked) if (p.head.command == std::uint32_t(policy::Command::apply) && p.tables.size() > 1) {
            assert(p.tables.size() == 21 && !p.paths.empty());
            for (const auto& t : p.tables) assert(t.mode == 3 && t.skip == policy::kLeave && (t.canvas == 1 || t.module == p.tables[0].module));
            for (const auto& e : p.paths) assert(e.keep == 1 && e.on_change == policy::kLeave);
        }
        for (int i = 0; i < 5; ++i) step(*row, key(0));
        move(130, float(high - 60)); click();
        until([&] { return mode_now == -1; });
        // Nothing held: "Load all defaults" puts back what differs from the graph as built, and only that.
        mode_now = 3;
        move(700, 400); { auto i = key(0); i.mouse_presses[2] = 1; step(*row, i); }
        for (int i = 0; i < 20; ++i) step(*row, key(0));
        save(argc > 6 ? argv[6] : nullptr);
        move(60, float(high - 60)); click();
        until([&] { return mode_now == -1; });
    }

    // A linked instance joins: its tables and paths after the house's own, and the link's two ways between the two.
    {
        ticks += 120;
        hook::Result r;
        hook::TimingSnapshot s;
        const auto one = snapshot(1);
        assert(hook::decode_timing_snapshot(one.data(), one.size(), r, s));
        auto before = read(s), after = read(s);
        const auto tables = before.tables.size(), paths = before.paths.size();
        join(before, other(1));
        ticks += 120;
        join(after, other(1));
        assert(before.tables.size() == 2 * tables && before.paths.size() == 2 * paths + 2 && before.same_graph(after));
        assert(before.tables[tables].name == "Second/board 0" && before.tables[tables].canvas == 2 && before.paths[2 * paths].link);
        const auto step = between(before, after);
        const auto& way = step.paths[2 * paths];
        assert(way.a == 1 && way.b == int(tables) + 2 && way.r.writes == 120 && way.r.bytes == 1200 && step.joined[0].ticks == 120);
        const Shape shape(step);
        assert(shape.root >= 0 && shape.nodes[std::size_t(shape.root)].apart && shape.curves.size() == step.paths.size());
        for (const int leaf : shape.leaf) assert(leaf >= 0);
    }
    { auto i = key(0); i.mouse_presses[2] = 1; step(*row, i); }
    joined = true;
    const int asks = peer_asks;
    until([&] { return peer_asks > asks + 2; });
    for (int i = 0; i < 40; ++i) step(*row, key(0));
    save(argc > 9 ? argv[9] : nullptr);

    // Closed again: the camera is back.
    step(*row, key(key_f9));
    ports.outputs[GraphView::out_input].clear();
    while (!ports.outputs[GraphView::out_picture].empty()) nodus_tensor_destroy(ports.take<std::uint64_t>(GraphView::out_picture));
    ports.send(GraphView::in_input, key(26));
    ports.run(*row);
    assert(ports.take<NodusShellInputV2>(GraphView::out_input).devices.keys[0] == 1ull << 26);
    std::puts("graph view row: ok");
}
