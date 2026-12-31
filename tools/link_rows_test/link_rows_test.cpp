// link_rows_test: stage 2 of the Nodus link (research case 98d49cb8520e44d092c5d134c37c3c32). A host endpoint and a
// dialer endpoint registered in the real tool registry; their <id>.control and <id>.bulk rows are created from the
// registry and driven through execute_stack the way the thread manager drives a row, one thread, nothing blocking.
#include "nodus_link_rows.h"
#include "graph_peer.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

using namespace nodus::link;
using Clock = std::chrono::steady_clock;
using Row = std::unique_ptr<ITool, std::function<void(ITool*)>>;

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d  " #cond "  ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

struct Frame {
    RawStackFrame raw{};
    Frame() { raw_stack_init_frame(raw, 1 << 16); }
    ~Frame() { raw_stack_free_mask(raw); if (raw.backend) gp_mem_backend_release(raw.backend); }
};
// One scheduler visit: optional input tensor on the stack, then execute_stack; returns the popped output (0 = none).
static uint64_t visit(ITool& row, Frame& f, uint64_t input, bool* succeeded = nullptr, bool* input_restored = nullptr) {
    if (input) raw_stack_push_abstract_tensor(f.raw, {input});
    ToolStackContext c{}; c.stack.raw = &f.raw;
    row.execute_stack(c);
    if (succeeded) *succeeded = c.succeeded;
    nodus::tensors::AbstractTensorHandle out{};
    if (!raw_stack_pop_abstract_tensor(f.raw, out)) { if (input_restored) *input_restored = false; return 0; }
    if (input && out.id == input) { if (input_restored) *input_restored = true; return 0; }
    if (input_restored) *input_restored = false;
    return out.id;
}
static uint64_t packet_tensor(uint32_t seq) {
    ControlPacket p; p.kind = uint16_t(ControlKind::Api); p.seq = seq; p.length = 4; put_le(p.payload.data(), seq * 7u, 4);
    uint8_t b[kControlPacketBytes]; encode_control(p, b);
    const uint64_t shape[1] = {kControlPacketBytes};
    uint64_t t = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape); nodus_tensor_write(t, 0, b, sizeof(b)); return t;
}
static uint64_t f32_tensor(uint64_t rows, uint64_t cols, float base) {
    const uint64_t shape[2] = {rows, cols};
    uint64_t t = nodus_tensor_create(NODUS_DTYPE_F32, 2, shape);
    std::vector<float> v(size_t(rows * cols)); for (size_t i = 0; i < v.size(); ++i) v[i] = base + float(i) * 0.25f;
    nodus_tensor_write(t, 0, v.data(), v.size() * sizeof(float)); return t;
}
static bool same_tensor(uint64_t a, uint64_t b) {
    NodusTensorDesc da{}, db{};
    if (nodus_tensor_describe(a, &da) != NODUS_OK || nodus_tensor_describe(b, &db) != NODUS_OK) return false;
    if (da.dtype != db.dtype || da.rank != db.rank || da.total_bytes != db.total_bytes) return false;
    for (uint32_t i = 0; i < da.rank; ++i) if (da.shape[i] != db.shape[i]) return false;
    std::vector<uint8_t> x(size_t(da.total_bytes)), y(size_t(db.total_bytes));
    nodus_tensor_read(a, 0, x.data(), x.size()); nodus_tensor_read(b, 0, y.data(), y.size());
    return x == y;
}

// Sends `t` into `from` until accepted, visiting `to` until a tensor comes out; returns it (0 on timeout).
static uint64_t carry(ITool& from, Frame& ff, ITool& to, Frame& tf, uint64_t t, ITool* other_a = nullptr, ITool* other_b = nullptr) {
    bool accepted = false; uint64_t got = 0;
    auto end = Clock::now() + std::chrono::seconds(20);
    Frame spare;
    while (!got && Clock::now() < end) {
        if (!accepted) { bool restored = true; uint64_t o = visit(from, ff, t, nullptr, &restored); accepted = !restored; if (o) nodus_tensor_destroy(o); }
        else { uint64_t o = visit(from, ff, 0); if (o) nodus_tensor_destroy(o); }
        if (other_a) { uint64_t o = visit(*other_a, spare, 0); if (o) nodus_tensor_destroy(o); }
        if (other_b) { uint64_t o = visit(*other_b, spare, 0); if (o) nodus_tensor_destroy(o); }
        got = visit(to, tf, 0);
    }
    return got;
}

// Real listener, dialers, signed ticket pairs and registered rows. No canvas or service.
static void play_admission(ToolRegistry& reg) {
    const std::string seat = "play-1234567890abcdef1234567890abcdef-3";
    const auto now = [] { return uint64_t(std::time(nullptr)); };
    const auto first = new_link_id(), second = new_link_id();
    constexpr uint64_t account = 18446744073709551614ull;
    CHECK(play_link_name(seat) && !play_link_name("house") && !play_link_name(seat + "a") &&
          !play_link_name(seat.substr(0, 38) + "01") && !play_link_name(seat.substr(0, 38) + "4294967296"), "seat grammar");
    const std::string run = "run-1234567890abcdef1234567890abcdef-0";
    CHECK(run_link_name(run) && leased_link_name(run) && leased_link_name(seat) && !play_link_name(run) &&
          !run_link_name(seat) && !run_link_name(run + "a") && !run_link_name("run-1234567890ABCDEF1234567890abcdef-0") &&
          !run_link_name(run.substr(0, 37) + "01") && !run_link_name(run.substr(0, 37) + "4294967296") &&
          !leased_link_name("house") && !leased_link_name("runs-1234567890abcdef1234567890abcdef-0"), "run grammar");
    CHECK(!arm_play_link("proof.link.host", first, account, now() + 30, false), "ordinary host was armed");
    LinkHostConfig cfg;
    cfg.id = cfg.prefix = seat;
    random_bytes(cfg.key.data(), cfg.key.size());
    uint16_t port = 0;
    CHECK(register_link_host(reg, cfg, &port) && port, "play host registration");
    // The front learns only the opaque seat prefix and the actual loopback
    // listener. Ticket ids, account numbers and lease renewals belong to Nodus.
    const auto map = std::filesystem::temp_directory_path() /
        ("nodus-play-" + std::to_string(Clock::now().time_since_epoch().count()) + ".map");
    CHECK(!std::filesystem::exists(map) && register_link_route(reg, seat, seat, map.string()), "play route registration");
    auto route = reg.create(seat + ".route");
    if (!route) { CHECK(false, "missing player route row"); return; }
    auto receive = reg.create(seat + ".bulk.receive");
    auto send = reg.create(seat + ".bulk.send");
    if (!receive || !send) { CHECK(false, "missing player rows"); return; }
    Frame frame;
    const auto check_route = [&](bool present) {
        if (route) visit(*route, frame, 0);
        std::ifstream in(map, std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const std::string header = "# Nodus link routes: <name> <loopback host:port>, one line per hosted link (nodus.link.route).\n";
        const std::string destination = seat + " 127.0.0.1:" + std::to_string(port) + "\n";
        CHECK(bytes == (present ? header + destination : header), "unexpected data in play route map");
        if (present && bytes == header + destination) std::printf("verified play route: %s", destination.c_str());
    };
    auto poll = [&] {
        uint64_t h = visit(*receive, frame, 0);
        if (h) nodus_tensor_destroy(h);
        EndpointReport result;
        link_endpoint_report(seat, &result);
        return result;
    };
    auto dial = [&](LinkId id, uint64_t owner, bool expected, Role role = Role::Dialer, int life = 30) {
        const auto issued = life < 0 ? now() - 20 : now();
        auto ticket = [&](Channel channel) {
            return sign_ticket(make_ticket(channel, role, id, seat, owner, issued, life < 0 ? 1 : life), cfg.key);
        };
        LinkDialer client({"127.0.0.1", port, seat}, ticket(Channel::Control), ticket(Channel::Bulk));
        std::unique_ptr<Link> peer;
        const auto end = Clock::now() + std::chrono::seconds(3);
        EndpointReport state;
        do {
            if (!peer) { client.poll(); if (client.ready()) peer = client.take(); }
            if (peer) peer->poll();
            state = poll();
            if ((state.state == EndpointState::Linked && state.connection == id) || client.failed() || (peer && peer->closed())) break;
        } while (Clock::now() < end);
        if (expected) {
            CHECK(peer && state.state == EndpointState::Linked && state.connection == id && state.account == owner, "wrong play admission");
        } else {
            CHECK(state.state != EndpointState::Linked && (client.failed() || (peer && peer->closed())), "play rejection not observed");
        }
        return peer;
    };
    dial(first, account, false); // no portal admission
    CHECK(!arm_play_link(seat, first, 0, now() + 30, false) && !arm_play_link(seat, first, account, now(), false) &&
          !arm_play_link(seat, first, account, now() + 600, false), "invalid lease accepted");
    CHECK(arm_play_link(seat, first, account, now() + 30, false), "first arm");
    check_route(true);
    CHECK(!arm_play_link(seat, first, account, now() + 60, true), "renewed before connection");
    dial(second, account, false);
    dial(first, account - 1, false);
    dial(first, account, false, Role::Host);
    dial(first, account, false, Role::Dialer, -1);
    auto one = dial(first, account, true, Role::Dialer, 2);
    CHECK(one && !arm_play_link(seat, first, account - 1, now() + 60, true), "renewed wrong account");
    CHECK(!disarm_play_link(seat, second) && poll().state == EndpointState::Linked, "stale release evicted occupant");
    // A valid server Look goes out, but no arbitrary service tensor can be sent on the same socket.
    bool ok = false, restored = false;
    auto data = f32_tensor(1, 4, 1.f);
    visit(*send, frame, data, &ok, &restored);
    CHECK(!ok && restored, "service tensor escaped");
    nodus_tensor_destroy(data);
    nodus::graph_peer::Look look{};
    auto query = nodus::graph_peer::tensor_of(&look, sizeof(look));
    visit(*send, frame, query, &ok, &restored);
    CHECK(ok && !restored, "graph Look refused");
    nodus_tensor_destroy(query);
    const auto after_ticket = now() + 3;
    while (now() < after_ticket) { poll(); if (one) one->poll(); std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
    CHECK(arm_play_link(seat, first, account, now() + 60, true), "current lease failed to renew after one-use ticket expiry");
    CHECK(arm_play_link(seat, second, account - 1, now() + 4, false), "replacement arm");
    check_route(true);
    CHECK(!arm_play_link(seat, first, account, now() + 30, true) && !disarm_play_link(seat, first), "previous session changed seat");
    if (one) one->poll();
    CHECK(one && one->closed() && poll().state == EndpointState::Waiting, "previous peer was not disconnected");
    auto two = dial(second, account - 1, true);
    CHECK(disarm_play_link(seat, second) && !arm_play_link(seat, second, account - 1, now() + 30, true), "revocation");
    dial(second, account - 1, false);
    const auto third = new_link_id();
    CHECK(arm_play_link(seat, third, account, now() + 2, false), "third arm");
    auto three = dial(third, account, true);
    const auto deadline = Clock::now() + std::chrono::seconds(3);
    while (Clock::now() < deadline && poll().state == EndpointState::Linked) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(poll().state == EndpointState::Waiting && !arm_play_link(seat, third, account, now() + 30, true), "expired seat");

    const auto fourth = new_link_id();
    LinkDialConfig browser;
    browser.id = "proof.player.browser";
    browser.target.port = port;
    browser.target.prefix = seat;
    browser.control_ticket = sign_ticket(make_ticket(Channel::Control, Role::Dialer, fourth, seat, account, now(), 30), cfg.key);
    browser.bulk_ticket = sign_ticket(make_ticket(Channel::Bulk, Role::Dialer, fourth, seat, account, now(), 30), cfg.key);
    CHECK(arm_play_link(seat, fourth, account, now() + 30, false) && register_link_dialer(reg, browser), "browser row admission");
    auto publish = reg.create(browser.id + ".bulk.send");
    auto command = reg.create(browser.id + ".control.send");
    auto commands = reg.create(seat + ".control.receive");
    if (publish && command && commands) {
        Frame guest;
        const auto limit = Clock::now() + std::chrono::seconds(3);
        while (Clock::now() < limit && poll().state != EndpointState::Linked) visit(*publish, guest, 0);
        CHECK(poll().connection == fourth, "next occupant could not link");
        // A real encoded snapshot must arrive byte-for-byte. The same channel must
        // discard incoming graph requests, relayed peer snapshots and unrelated data.
        nodus::canvas_hook::Result result{};
        result.op = uint32_t(nodus::canvas_hook::Op::TimingSnapshot);
        result.status = 1; result.value = 0;
        nodus::canvas_hook::TimingSnapshot snapshot{};
        snapshot.canvases.push_back({});
        std::vector<uint8_t> encoded;
        CHECK(nodus::canvas_hook::encode_timing_snapshot(result, snapshot, encoded), "snapshot encode");
        auto record = nodus::graph_peer::tensor_of(encoded.data(), encoded.size());
        const auto got = carry(*publish, guest, *receive, frame, record);
        CHECK(got && same_tensor(record, got), "player graph answer");
        nodus_tensor_destroy(record);
        if (got) nodus_tensor_destroy(got);
        result.op = uint32_t(nodus::canvas_hook::Op::PeerGraph);
        const auto dropped = poll().bulk_dropped;
        for (auto h : {nodus::graph_peer::tensor_of(&look, sizeof(look)),
                       nodus::graph_peer::tensor_of(&result, sizeof(result)), f32_tensor(1, 4, 2.f)}) {
            visit(*publish, guest, h, &ok, &restored);
            CHECK(ok && !restored, "guest failed to send test packet");
            nodus_tensor_destroy(h);
        }
        const auto control = packet_tensor(82);
        visit(*command, guest, control, &ok, &restored);
        CHECK(ok && !restored, "guest failed to send control");
        nodus_tensor_destroy(control);
        const auto cutoff = Clock::now() + std::chrono::seconds(3);
        EndpointReport report;
        do {
            visit(*publish, guest, 0);
            CHECK(!visit(*receive, frame, 0) && !visit(*commands, frame, 0), "unauthorized packet reached a server row");
            link_endpoint_report(seat, &report);
        } while (Clock::now() < cutoff && (report.bulk_dropped < dropped + 3 || !report.link.control_received));
        CHECK(report.bulk_dropped == dropped + 3 && report.link.control_received == 1, "illegal packets did not reach the guard");
    } else CHECK(false, "browser transport rows");
    CHECK(disarm_play_link(seat, fourth), "fourth release");
    check_route(true);
    route.reset();
    check_route(false);
    publish.reset(); command.reset(); commands.reset();
    unregister_link(reg, browser.id);
    receive.reset(); send.reset();
    unregister_link(reg, seat);
    std::printf("play host: ticket binding, lease renewal, replacement, revocation and expiry checked\n");
}

int main() {
    auto& reg = tool_registry_global();
    Key key{}; random_bytes(key.data(), key.size());
    LinkHostConfig hc; hc.id = "proof.link.host"; hc.prefix = "lab"; hc.key = key;
    uint16_t port = 0; std::string err;
    CHECK(register_link_host(reg, hc, &port, &err) && port, "host register: %s", err.c_str());
    play_admission(reg);

    LinkId id = new_link_id(); uint64_t now = uint64_t(std::time(nullptr));
    LinkDialConfig dc; dc.id = "proof.link.dialer"; dc.target.port = port; dc.target.prefix = "lab";
    dc.control_ticket = sign_ticket(make_ticket(Channel::Control, Role::Dialer, id, "lab", 42, now, 60), key);
    dc.bulk_ticket = sign_ticket(make_ticket(Channel::Bulk, Role::Dialer, id, "lab", 42, now, 60), key);
    CHECK(register_link_dialer(reg, dc, &err), "dialer register: %s", err.c_str());
    CHECK(!register_link_dialer(reg, dc, &err), "the same id registered twice");

    // Four rows a link, one duty each: a send row pops off its stack, a receive row pushes arrivals onto its stack.
    Row hcs = reg.create("proof.link.host.control.send"), hcr = reg.create("proof.link.host.control.receive");
    Row hbs = reg.create("proof.link.host.bulk.send"), hbr = reg.create("proof.link.host.bulk.receive");
    Row dcs = reg.create("proof.link.dialer.control.send"), dcr = reg.create("proof.link.dialer.control.receive");
    Row dbs = reg.create("proof.link.dialer.bulk.send"), dbr = reg.create("proof.link.dialer.bulk.receive");
    CHECK(hcs && hcr && hbs && hbr && dcs && dcr && dbs && dbr, "rows from the registry");
    if (!(hcs && hcr && hbs && hbr && dcs && dcr && dbs && dbr)) return 1;
    CHECK(hbs->port_count() == 1 && hbs->port_spec(0).kind == ToolPortKind::Argument &&
          hbr->port_count() == 1 && hbr->port_spec(0).kind == ToolPortKind::Return && hbr->row_port_count() == 0, "ports");
    Frame fhc, fhb, fdc, fdb;

    // Before the link is up an input is refused and restored to the stack.
    {
        uint64_t t = packet_tensor(1); bool ok = true, restored = false;
        visit(*dcs, fdc, t, &ok, &restored);
        EndpointReport r; link_endpoint_report("proof.link.dialer", &r);
        CHECK(!ok && restored, "input before link: succeeded=%d restored=%d state=%d", int(ok), int(restored), int(r.state));
        nodus_tensor_destroy(t);
    }
    // Rows are polled by the scheduler; nothing else drives the endpoints.
    auto end = Clock::now() + std::chrono::seconds(5);
    EndpointReport hr, dr;
    Frame idle;
    while (Clock::now() < end) {
        for (auto* row : {hcs.get(), hcr.get(), hbs.get(), hbr.get(), dcs.get(), dcr.get(), dbs.get(), dbr.get()}) {
            uint64_t o = visit(*row, idle, 0); if (o) nodus_tensor_destroy(o);
        }
        link_endpoint_report("proof.link.host", &hr); link_endpoint_report("proof.link.dialer", &dr);
        if (hr.state == EndpointState::Linked && dr.state == EndpointState::Linked) break;
    }
    CHECK(hr.state == EndpointState::Linked && dr.state == EndpointState::Linked && hr.account == 42, "linked: host %d dialer %d", int(hr.state), int(dr.state));
    std::printf("linked through rows: host listens on %u, account %llu\n", port, (unsigned long long)hr.account);

    // control.out -> control.in, both ways: one 256-byte packet tensor each.
    for (uint32_t i = 0; i < 50; ++i) {
        uint64_t t = packet_tensor(100 + i), got = carry(*dcs, fdc, *hcr, fhc, t);
        CHECK(got && same_tensor(t, got), "control dialer->host %u", i);
        nodus_tensor_destroy(t); if (got) nodus_tensor_destroy(got);
        t = packet_tensor(200 + i); got = carry(*hcs, fhc, *dcr, fdc, t);
        CHECK(got && same_tensor(t, got), "control host->dialer %u", i);
        nodus_tensor_destroy(t); if (got) nodus_tensor_destroy(got);
    }
    std::printf("control rows: 50 packets each way identical\n");
    // A tensor that is not one control packet is refused.
    {
        const uint64_t shape[1] = {100}; uint64_t t = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape); bool restored = false;
        visit(*dcs, fdc, t, nullptr, &restored);
        CHECK(restored, "a 100-byte control input was not refused");
        nodus_tensor_destroy(t);
    }

    // bulk.out -> bulk.in: an F32 [1024, 4096] tensor (16 MiB) each way keeps dtype, shape and bytes.
    for (int dir = 0; dir < 2; ++dir) {
        uint64_t t = f32_tensor(1024, 4096, dir ? -3.5f : 1.0f);
        auto t0 = Clock::now();
        uint64_t got = dir ? carry(*hbs, fhb, *dbr, fdb, t, hcr.get(), dcr.get()) : carry(*dbs, fdb, *hbr, fhb, t, hcr.get(), dcr.get());
        double s = std::chrono::duration<double>(Clock::now() - t0).count();
        CHECK(got && same_tensor(t, got), "bulk %s", dir ? "host->dialer" : "dialer->host");
        std::printf("bulk rows %s: F32 [1024,4096] identical in %.3f s\n", dir ? "host->dialer" : "dialer->host", s);
        nodus_tensor_destroy(t); if (got) nodus_tensor_destroy(got);
    }
    link_endpoint_report("proof.link.host", &hr); link_endpoint_report("proof.link.dialer", &dr);
    CHECK(hr.bulk_tensors_received == 1 && hr.bulk_tensors_sent == 1 && dr.bulk_tensors_received == 1 && dr.bulk_dropped == 0 && hr.bulk_dropped == 0,
          "bulk counters host in %llu out %llu", (unsigned long long)hr.bulk_tensors_received, (unsigned long long)hr.bulk_tensors_sent);
    std::printf("host report: control in %llu out %llu, bulk tensors in %llu out %llu, refused control %llu bulk %llu\n",
                (unsigned long long)hr.link.control_received, (unsigned long long)hr.link.control_sent, (unsigned long long)hr.bulk_tensors_received,
                (unsigned long long)hr.bulk_tensors_sent, (unsigned long long)hr.control_refused, (unsigned long long)hr.bulk_refused);

    for (Row* row : {&hcs, &hcr, &hbs, &hbr, &dcs, &dcr, &dbs, &dbr}) row->reset();
    unregister_link(reg, "proof.link.host"); unregister_link(reg, "proof.link.dialer");
    CHECK(!reg.create("proof.link.host.control.send") && !reg.create("proof.link.host.bulk.receive"), "unregister left a row");
    std::printf("%s (%d failure%s)\n", failures ? "FAILED" : "PASSED", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
