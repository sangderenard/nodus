// library_levels_test <level_law library>: the tensor state library's levels and its choice among law workers. The library
// row and two law worker rows in one process, their ports joined by this test as a canvas's cables would join them; the
// second worker can be put a trip away (its orders arrive late).
//   1 a level is declared in the program's record, carried on the order, run by the worker and said in the answer: a cut
//     order carries fewer inputs, writes only its level's outputs, and an output it does not write keeps what it held
//   2 how far orders are stripped is a number set by a request packet; an order is stripped no further than its own work
//     packet allows or its law lists, and work that allows nothing is never stripped
//   3 a worker whose record has not the level says so: the order goes again whole, and stays whole for that worker
//   4 the choice of worker: one not yet measured is tried with one order while a measured one takes the rest; once both
//     are measured a burst stays with the near one; `lean` and `at once` change the route on the running row
//   5 levels and the routing numbers are saved with the row and come back the same; settings without them are the
//     version they were; no tensor is left
//   6 a time budget is a number set by a request packet: an order its worker's answers say would be back later leaves
//     one level further stripped, never further than its work packet allows; with time enough it leaves whole again
//   7 a worker that was slow and is quick again is found by looking again: under the same budget its orders leave whole
//     again, and one passed over for another gets orders again; without looking neither happens
//   8 the workers a batch goes to are chosen the same way: one not yet measured is tried with one order while a measured
//     one has room, waiting behind others is not counted twice, and one passed over is looked at again
//   9 a program that travels in batches and has levels is cut by the same numbers: the level goes out in the slot, its
//     time is kept under the level the receipt says it ran at, a budget cuts it and looking again brings it back whole
//  10 the work row hands its job the level and says in the receipt what the job answered; a job that knows no levels
//     is said to have run the order whole
#include "nodus_work_records.h"   // first: winsock2.h before windows.h
#include "law_worker.h"
#include "gpu_work_row_tool.h"
#include "tensor_state_library_tool.h"
#include "tool_registry.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

// The rows no one link owns, the law worker among them (include/nodus_link_rows.h, which is not included here for the
// transports it brings with it).
namespace nodus::link { void register_shared_rows(ToolRegistry& registry); }

namespace {
namespace fs = std::filesystem;
namespace work = nodus::work;
using nodus::link::WorkItem;
using Library = nodus::gpu::TensorStateLibraryTool;
using Clock = std::chrono::steady_clock;
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %d %s\n", __LINE__, #c); ++failures; } } while (0)

constexpr uint64_t kCard = 31, kProgram = 0x71, kNear = Library::kLawTargetBase, kFar = Library::kLawTargetBase + 1, kBase = 9000;

static int live_tensors() {
    int n = 0;
    for (uint64_t id = 1; id <= (1u << 16); ++id) { NodusTensorDesc d{}; if (nodus_tensor_describe(id, &d) == NODUS_OK) ++n; }
    return n;
}

// One law worker's cable from the library and the way back.
struct Way {
    std::deque<std::pair<Clock::time_point, uint64_t>> orders;   // each with the time it arrives at the worker
    std::deque<uint64_t> answers;
    Clock::duration trip{};                                      // how long an order is on its way
    int whole = 0, cut = 0;                                      // orders carried: whole, and cut to a level
    size_t bytes = 0;                                            // the size of the last order carried
};
struct Rig {
    Library library;
    std::unique_ptr<ITool, std::function<void(ITool*)>> worker[2];
    Way way[2];
    std::deque<Library::Settled> settled;
    std::deque<Library::WorkerState> said;
    int32_t settled_pin = 0, workers_pin = 0;
};

static int32_t library_publish(void* host, int32_t pin, const void* data, size_t bytes) {
    auto& rig = *static_cast<Rig*>(host);
    if ((pin == 2 || pin == 3) && bytes == sizeof(uint64_t)) {
        uint64_t token = 0;
        std::memcpy(&token, data, bytes);
        Way& way = rig.way[pin - 2];
        const auto carried = nodus::link::tensor_of(token);
        WorkItem item;
        if (nodus::link::decode_work(carried.bytes, item)) { if (item.level) ++way.cut; else ++way.whole; }
        way.bytes = carried.bytes.size();
        way.orders.push_back({Clock::now() + way.trip, token});
        return 1;
    }
    if (pin == rig.settled_pin && bytes == sizeof(Library::Settled)) {
        Library::Settled value{};
        std::memcpy(value.data(), data, bytes);
        rig.settled.push_back(value);
        return 1;
    }
    if (pin == rig.workers_pin && bytes == sizeof(Library::WorkerState)) {
        Library::WorkerState value;
        std::memcpy(&value, data, bytes);
        rig.said.push_back(value);
        return 1;
    }
    return 0;
}
static int32_t nothing_waits(void*, int32_t, void*, size_t, size_t*) { return 0; }
static int32_t has_room(void*, int32_t, int32_t) { return 1; }
static int32_t worker_consume(void* host, int32_t pin, void* out, size_t capacity, size_t* written) {
    Way& way = *static_cast<Way*>(host);
    if (pin != 0 || capacity < sizeof(uint64_t) || way.orders.empty() || way.orders.front().first > Clock::now()) return 0;
    std::memcpy(out, &way.orders.front().second, sizeof(uint64_t));
    way.orders.pop_front();
    *written = sizeof(uint64_t);
    return 1;
}
static int32_t worker_publish(void* host, int32_t pin, const void* data, size_t bytes) {
    Way& way = *static_cast<Way*>(host);
    if (pin != 1 || bytes != sizeof(uint64_t)) return 0;
    uint64_t token = 0;
    std::memcpy(&token, data, bytes);
    way.answers.push_back(token);
    return 1;
}

// One run of the library, given `tokens` and the answers that have come back, then one of each worker.
static void turn(Rig& rig, std::vector<uint64_t> tokens = {}) {
    for (Way& way : rig.way) {
        tokens.insert(tokens.end(), way.answers.begin(), way.answers.end());
        way.answers.clear();
    }
    RawStackFrame frame{};
    raw_stack_init_frame(frame, 1 << 16);
    for (const auto token : tokens) raw_stack_push_abstract_tensor(frame, {token});
    ToolRowPortAccess ports{&rig, library_publish, nothing_waits, has_room, nullptr};
    ToolStackContext context{};
    context.stack.raw = &frame;
    context.row_ports = &ports;
    rig.library.execute_stack(context);
    raw_stack_free_mask(frame);
    if (frame.backend) gp_mem_backend_release(frame.backend);
    for (int k = 0; k < 2; ++k) {
        ToolRowPortAccess cable{&rig.way[k], worker_publish, worker_consume, has_room, nullptr};
        ToolStackContext at_worker{};
        at_worker.row_ports = &cable;
        rig.worker[k]->execute_stack(at_worker);
    }
}
// Turns until `count` results are on the settled pin.
static bool until(Rig& rig, size_t count, int ms = 5000) {
    const auto from = Clock::now();
    while (rig.settled.size() < count && Clock::now() - from < std::chrono::milliseconds(ms)) {
        turn(rig);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return rig.settled.size() >= count;
}

// A request packet (tensor_state_library_tool.h): the U64[12] request, then its payload.
static uint64_t request(uint64_t op, uint64_t address, const std::vector<uint8_t>& payload = {}, uint64_t fourth = 0, uint64_t fifth = 0) {
    std::array<uint64_t, Library::kRequestWords> q{};
    q[0] = op; q[1] = kCard; q[2] = 1; q[3] = address; q[4] = op == 1 ? uint64_t(1) << 20 : fourth; q[5] = fifth;
    const uint64_t shape[1] = {sizeof(q) + payload.size()};
    const uint64_t h = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
    nodus_tensor_write(h, 0, q.data(), sizeof(q));
    if (!payload.empty()) nodus_tensor_write(h, sizeof(q), payload.data(), payload.size());
    return h;
}
// The result of one request packet.
static uint64_t ask(Rig& rig, uint64_t packet) {
    rig.settled.clear();
    turn(rig, {packet});
    const uint64_t result = rig.settled.size() == 1 ? rig.settled.front()[3] : ~uint64_t(0);
    rig.settled.clear();
    return result;
}
// A work packet: `target` 0 leaves the choice to the library, `may` is the deepest level the work may be stripped to.
static uint64_t order(uint64_t id, uint64_t target, uint64_t may) {
    const uint64_t shape[1] = {8}, words[8] = {kCard, kBase, 1, id, 0, target, kProgram, may};
    const uint64_t h = nodus_tensor_create(NODUS_DTYPE_U64, 1, shape);
    nodus_tensor_write(h, 0, words, sizeof(words));
    return h;
}
static std::vector<uint8_t> bytes_of(const std::vector<double>& v) {
    std::vector<uint8_t> b(v.size() * sizeof(double));
    std::memcpy(b.data(), v.data(), b.size());
    return b;
}
static bool held(Rig& rig, uint64_t at, const std::vector<double>& wanted) {
    const auto loan = rig.library.borrow_cpu(kCard, at, false);
    return loan && loan.bytes() == wanted.size() * sizeof(double) && std::memcmp(loan.data(), wanted.data(), loan.bytes()) == 0;
}
static std::vector<double> each(const std::vector<double>& a, const std::vector<double>& b, double gain, int form) {
    std::vector<double> out(a.size());
    for (size_t i = 0; i < a.size(); ++i) out[i] = form == 0 ? a[i] * gain + b[i] : form == 1 ? a[i] * b[i] : a[i] * gain;
    return out;
}

// The library with two workers that take batches, the CPU and a remote lane, both played by this test.
constexpr uint64_t kCpu = Library::kCpuTarget, kLane = Library::kRemoteTargetBase + 1;
struct Batches {
    using Slots = nodus::gpu::VolunteerSlots;
    Library library;
    std::deque<uint64_t> out;     // batches that left for a worker
    int settled = 0;
    std::array<uint64_t, 4> takes{1, 1, 1, 1};   // ns the played worker says an order took it, by the level it ran at
    bool strips = true;                          // false: it runs everything whole and says so
    std::vector<uint64_t> levels;                // the level each order left at
    std::vector<Library::WorkerState> said;      // what left on the workers port
    static int32_t publish(void* host, int32_t pin, const void* data, size_t bytes) {
        auto& me = *static_cast<Batches*>(host);
        if (pin == me.library.settled_pin()) { ++me.settled; return 1; }
        if (pin == me.library.workers_pin()) {
            me.said.emplace_back();
            std::memcpy(&me.said.back(), data, sizeof(Library::WorkerState));
            return bytes == sizeof(Library::WorkerState);
        }
        if (bytes != sizeof(uint64_t) || pin < 1 || pin > 3) return 0;
        uint64_t token = 0;
        std::memcpy(&token, data, bytes);
        if (pin == 1) nodus_tensor_destroy(token);   // an empty batch goes back to its mint
        else me.out.push_back(token);
        return 1;
    }
    static int32_t consume(void*, int32_t pin, void* out, size_t capacity, size_t* written) {
        if (pin != 0 || capacity < sizeof(uint64_t)) return 0;
        const uint64_t shape[2] = {8, Slots::kWords}, blank = nodus_tensor_create(NODUS_DTYPE_U64, 2, shape);
        std::memcpy(out, &blank, sizeof(blank));
        *written = sizeof(blank);
        return 1;
    }
    void run(const std::vector<uint64_t>& tokens) {
        RawStackFrame frame{};
        raw_stack_init_frame(frame, 1 << 16);
        for (const auto token : tokens) raw_stack_push_abstract_tensor(frame, {token});
        ToolRowPortAccess ports{this, publish, consume, has_room, nullptr};
        ToolStackContext context{};
        context.stack.raw = &frame;
        context.row_ports = &ports;
        library.execute_stack(context);
        raw_stack_free_mask(frame);
        if (frame.backend) gp_mem_backend_release(frame.backend);
    }
    // `count` orders of `program` given at once and all answered at once: the worker each went to.
    std::vector<uint64_t> give(uint64_t first, int count, uint64_t target, uint64_t program, uint64_t allowed = 0) {
        std::vector<uint64_t> orders, went;
        for (int k = 0; k < count; ++k) {
            const uint64_t shape[1] = {8}, words[8] = {kCard, kBase, 1, first + uint64_t(k), 0, target, program, allowed};
            orders.push_back(nodus_tensor_create(NODUS_DTYPE_U64, 1, shape));
            nodus_tensor_write(orders.back(), 0, words, sizeof(words));
        }
        run(orders);
        for (int passes = 0; !out.empty() && passes < 8; ++passes) {
            const uint64_t batch = out.front();
            out.pop_front();
            std::array<uint64_t, 8 * Slots::kWords> words{};
            nodus_tensor_read(batch, 0, words.data(), sizeof(words));
            for (size_t s = 0; s < words.size(); s += Slots::kWords) {
                if (words[s] != Slots::kWork) continue;
                const uint64_t to = words[s + 6], id = words[s + 4];
                went.push_back(to);
                levels.push_back(words[s + Slots::kLevel]);
                const uint64_t ran = strips ? levels.back() : 0;
                const std::array<uint64_t, Slots::kWords> receipt{Slots::kReceipt, 0, to == kCpu ? kCpu : to - 1, 1, takes[ran & 3], id, kBase, 0, takes[ran & 3], 1, ran};
                std::copy(receipt.begin(), receipt.end(), words.begin() + std::ptrdiff_t(s));
            }
            nodus_tensor_write(batch, 0, words.data(), sizeof(words));
            run({batch});
        }
        return went;
    }
};

// The law as both sides declare it: inputs a, b, gain at kBase, kBase + 1, kBase + 2; outputs sum, detail after them.
// Level 1 reads a and gain and writes sum.
static bool make(Rig& rig, const std::string& law, bool second_has_level, Clock::duration second_trip) {
    const work::LawBuffer many{NODUS_DTYPE_F64, {64}}, one{NODUS_DTYPE_F64, {1}};
    bool ok = true;
    for (int k = 0; k < 2; ++k) {
        work::LawWorkerSettings settings;
        settings.threads = 2;
        work::LawProgram program{kProgram, law, "level_law", {many, many, one}, {many, many}, true};
        if (k == 0 || second_has_level) program.levels.push_back({"level_law_plain", {0, 2}, {0}});
        settings.programs.push_back(program);
        MemoryOutputArchive saved;
        ok = settings.serialize(saved) && ok;
        uint32_t version = 0;
        if (saved.bytes.size() >= 8) std::memcpy(&version, saved.bytes.data() + 4, sizeof(version));
        ok = version == (program.levels.empty() ? 1u : 2u) && ok;   // a record with no level is the bytes it always was
        rig.worker[k] = tool_registry_global().create("nodus.law.worker");
        if (!rig.worker[k]) return false;
        rig.worker[k]->initialize({});
        MemoryInputArchive in(saved.bytes);
        ok = rig.worker[k]->deserialize(in) && ok;
    }
    rig.way[1].trip = second_trip;
    Library::Law declared;
    declared.program = kProgram;
    declared.inputs = {many, many, one};
    declared.outputs = {many, many};
    declared.levels.push_back({"", {0, 2}, {0}});
    rig.library.configure(64ull << 20, {}, false);
    rig.library.configure_worker_ports({kNear, kFar});
    rig.library.configure_program_targets({{kProgram, {kNear, kFar}}});
    ok = rig.library.configure_laws({declared}) && ok;
    rig.library.initialize({});
    rig.settled_pin = rig.library.settled_pin();
    rig.workers_pin = rig.library.workers_pin();
    ok = rig.workers_pin == rig.settled_pin + 1 && rig.library.row_port_count() == rig.workers_pin + 1 &&
         std::strcmp(rig.library.row_port(rig.workers_pin).name, "workers") == 0 && ok;
    return ask(rig, request(1, 0)) == 0 && ok;
}
static void close_rig(Rig& rig) {
    for (auto& worker : rig.worker) if (worker) worker->shutdown();
    for (Way& way : rig.way) {
        CHECK(way.orders.empty() && way.answers.empty());
        for (const auto& [when, token] : way.orders) { (void)when; nodus_tensor_destroy(token); }
        for (const auto token : way.answers) nodus_tensor_destroy(token);
    }
    rig.library.shutdown();
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const std::string law = fs::absolute(argv[1]).string();
    nodus::link::register_shared_rows(tool_registry_global());
    const int before = live_tensors();

    std::vector<double> a(64), b(64), moved(64);
    for (int i = 0; i < 64; ++i) { a[size_t(i)] = 1 + i * .5; b[size_t(i)] = 100 - i; moved[size_t(i)] = 11 + i * .5; }
    const std::vector<double> three{3}, two{2};
    {
        // 1, 2: levels on the near worker, which lists the level.
        Rig rig;
        CHECK(make(rig, law, false, Clock::duration::zero()));
        CHECK(ask(rig, request(8, kBase, bytes_of(a))) == 0 && ask(rig, request(8, kBase + 1, bytes_of(b))) == 0 &&
              ask(rig, request(8, kBase + 2, bytes_of(three))) == 0);
        turn(rig, {order(1, kNear, 0)});
        CHECK(until(rig, 1) && rig.settled.front() == (Library::Settled{kCard, kBase, 1, 0}));
        CHECK(held(rig, kBase + 3, each(a, b, 3, 0)) && held(rig, kBase + 4, each(a, b, 3, 1)));
        const size_t whole_bytes = rig.way[0].bytes;
        CHECK(rig.way[0].whole == 1 && !rig.way[0].cut && !rig.said.empty() && rig.said.back().target == kNear &&
              rig.said.back().program == kProgram && !rig.said.back().level && rig.said.back().samples == 1 && rig.said.back().alone_ns > 0);

        // The level is a number on a port. It is refused for a program that is no law here.
        CHECK(ask(rig, request(8, kBase, bytes_of(moved))) == 0);
        CHECK(ask(rig, request(12, kProgram + 1, {}, 1)) == uint64_t(Library::Result::Invalid) && !rig.library.level_now(kProgram));
        CHECK(ask(rig, request(12, kProgram, {}, 1)) == 0 && rig.library.level_now(kProgram) == 1);
        turn(rig, {order(2, kNear, 3)});   // it may be stripped further than the law lists: it leaves at the law's deepest
        CHECK(until(rig, 1) && rig.settled.front() == (Library::Settled{kCard, kBase, 2, 0}));
        CHECK(held(rig, kBase + 3, each(moved, b, 3, 2)));    // the level's sum: b was not read
        CHECK(held(rig, kBase + 4, each(a, b, 3, 1)));        // detail is not written at this level: it keeps what it held
        CHECK(rig.way[0].cut == 1 && rig.way[0].bytes + 64 * sizeof(double) <= whole_bytes);
        CHECK(rig.said.back().level == 1 && rig.said.back().level_now == 1 && rig.said.back().samples == 1);
        std::printf("an order whole %zu bytes, cut to level 1 %zu bytes\n", whole_bytes, rig.way[0].bytes);
        rig.settled.clear();
        turn(rig, {order(3, kNear, 0)});   // work that allows no stripping is whole, whatever the number says
        CHECK(until(rig, 1) && held(rig, kBase + 3, each(moved, b, 3, 0)) && held(rig, kBase + 4, each(moved, b, 3, 1)));
        CHECK(rig.way[0].whole == 2 && rig.way[0].cut == 1);

        // 3: the far worker's record has no level.
        CHECK(ask(rig, request(8, kBase + 2, bytes_of(two))) == 0);
        turn(rig, {order(4, kFar, 1)});
        CHECK(until(rig, 1) && rig.settled.front() == (Library::Settled{kCard, kBase, 4, 0}));
        CHECK(rig.way[1].cut == 1 && rig.way[1].whole == 1 && rig.library.cycle_counts().retried == 1 && !rig.library.cycle_counts().failed);
        CHECK(held(rig, kBase + 3, each(moved, b, 2, 0)) && held(rig, kBase + 4, each(moved, b, 2, 1)));
        rig.settled.clear();
        turn(rig, {order(5, kFar, 1)});
        CHECK(until(rig, 1) && rig.way[1].cut == 1 && rig.way[1].whole == 2 && rig.library.cycle_counts().retried == 1);

        // 5: saved and read back.
        CHECK(ask(rig, request(13, kFar, {}, 4, 250)) == 0 && ask(rig, request(13, 0, {}, 1, 2)) == 0);
        MemoryOutputArchive saved, again;
        uint32_t version = 0;
        CHECK(rig.library.serialize(saved) && saved.bytes.size() >= 8);
        if (saved.bytes.size() >= 8) std::memcpy(&version, saved.bytes.data() + 4, sizeof(version));
        Library reopened;
        MemoryInputArchive in(saved.bytes);
        CHECK(version == 6 && reopened.deserialize(in) && reopened.serialize(again) && again.bytes == saved.bytes &&
              reopened.level_now(kProgram) == 1 && reopened.workers_pin() == rig.workers_pin);
        close_rig(rig);
    }
    {
        // 4: the choice. The far worker's orders are 200 ms on their way.
        Rig rig;
        CHECK(make(rig, law, true, std::chrono::milliseconds(200)));
        CHECK(ask(rig, request(8, kBase, bytes_of(a))) == 0 && ask(rig, request(8, kBase + 1, bytes_of(b))) == 0 &&
              ask(rig, request(8, kBase + 2, bytes_of(three))) == 0);
        turn(rig, {order(10, kNear, 0)});
        CHECK(until(rig, 1));
        rig.settled.clear();
        const auto burst = [&](uint64_t first, int count) {
            std::vector<uint64_t> orders;
            for (int k = 0; k < count; ++k) orders.push_back(order(first + uint64_t(k), 0, 0));
            turn(rig, orders);
        };
        burst(11, 6);   // the near worker is measured, the far one is not: it is tried with one
        CHECK(rig.way[1].whole == 1 && rig.way[0].whole == 6);
        CHECK(until(rig, 6));
        rig.settled.clear();
        Library::WorkerState near_state, far_state;
        for (const auto& state : rig.said) (state.target == kNear ? near_state : far_state) = state;
        std::printf("near: alone %.2f ms, each %.2f ms; far: alone %.2f ms, each %.2f ms\n", near_state.alone_ns / 1e6,
                    near_state.each_ns / 1e6, far_state.alone_ns / 1e6, far_state.each_ns / 1e6);
        CHECK(far_state.samples == 1 && far_state.alone_ns >= 200000000ull && near_state.samples == 6 && near_state.alone_ns < far_state.alone_ns);
        burst(21, 6);   // both measured: six more are done sooner near than one is far
        CHECK(rig.way[1].whole == 1 && rig.way[0].whole == 12);
        CHECK(until(rig, 6));
        rig.settled.clear();

        // The route is numbers on the running row. A lean of 1 per mille makes the far worker's wait count for nothing.
        CHECK(ask(rig, request(13, 7, {}, 4, 500)) == uint64_t(Library::Result::Invalid));   // 7 is no law worker
        CHECK(ask(rig, request(13, kFar, {}, 4, 1)) == 0 && ask(rig, request(13, kNear, {}, 4, 1000000)) == 0);
        burst(31, 1);
        CHECK(rig.way[1].whole == 2 && rig.way[0].whole == 12);
        CHECK(until(rig, 1) && rig.said.back().target == kFar && rig.said.back().lean == 1);
        rig.settled.clear();
        CHECK(ask(rig, request(13, kFar, {}, 4, 1000)) == 0 && ask(rig, request(13, kNear, {}, 4, 1000)) == 0);
        // Two at once at a worker: the near one takes two, the next two go the long way, the fifth waits for room.
        CHECK(ask(rig, request(13, 0, {}, 2, 2)) == 0);
        burst(41, 5);
        CHECK(rig.way[0].whole == 14 && rig.way[1].whole == 4 && rig.library.cycle_counts().queued == 1);
        CHECK(until(rig, 5) && !rig.library.cycle_counts().queued && !rig.library.cycle_counts().outstanding && !rig.library.cycle_counts().failed);
        CHECK(held(rig, kBase + 3, each(a, b, 3, 0)) && held(rig, kBase + 4, each(a, b, 3, 1)));
        close_rig(rig);
    }
    {
        // 6: the budget. Orders go to the near worker, which lists the level.
        Rig rig;
        constexpr uint64_t kHour = 3600ull * 1000000000ull;
        CHECK(make(rig, law, true, Clock::duration::zero()));
        CHECK(ask(rig, request(8, kBase, bytes_of(a))) == 0 && ask(rig, request(8, kBase + 1, bytes_of(b))) == 0 &&
              ask(rig, request(8, kBase + 2, bytes_of(three))) == 0);
        CHECK(ask(rig, request(14, kProgram + 1, {}, 1000)) == uint64_t(Library::Result::Invalid));   // no law here
        CHECK(ask(rig, request(14, kProgram, {}, kHour + 1)) == uint64_t(Library::Result::Invalid) && !rig.library.budget_now(kProgram));
        CHECK(ask(rig, request(14, kProgram, {}, 1)) == 0 && rig.library.budget_now(kProgram) == 1);
        turn(rig, {order(50, kNear, 1)});   // nothing is known of the worker yet: nothing is cut
        CHECK(until(rig, 1) && rig.way[0].whole == 1 && !rig.way[0].cut);
        CHECK(held(rig, kBase + 3, each(a, b, 3, 0)) && held(rig, kBase + 4, each(a, b, 3, 1)));
        rig.settled.clear();
        turn(rig, {order(51, kNear, 1)});   // its answer took longer than 1 ns: the next order is cut
        CHECK(until(rig, 1) && rig.way[0].whole == 1 && rig.way[0].cut == 1);
        CHECK(held(rig, kBase + 3, each(a, b, 3, 2)) && held(rig, kBase + 4, each(a, b, 3, 1)));
        CHECK(rig.said.back().level == 1 && rig.said.back().budget_ns == 1 && !rig.said.back().level_now);
        rig.settled.clear();
        turn(rig, {order(52, kNear, 0)});   // work that allows no stripping is whole under any budget
        CHECK(until(rig, 1) && rig.way[0].whole == 2 && rig.way[0].cut == 1 && held(rig, kBase + 3, each(a, b, 3, 0)));
        rig.settled.clear();
        CHECK(ask(rig, request(14, kProgram, {}, kHour)) == 0);
        turn(rig, {order(53, kNear, 1)});   // time enough: whole again
        CHECK(until(rig, 1) && rig.way[0].whole == 3 && rig.way[0].cut == 1 && rig.said.back().budget_ns == kHour);
        MemoryOutputArchive saved, again;
        uint32_t version = 0;
        CHECK(rig.library.serialize(saved) && saved.bytes.size() >= 8);
        if (saved.bytes.size() >= 8) std::memcpy(&version, saved.bytes.data() + 4, sizeof(version));
        Library reopened;
        MemoryInputArchive in(saved.bytes);
        CHECK(version == 6 && reopened.deserialize(in) && reopened.serialize(again) && again.bytes == saved.bytes &&
              reopened.budget_now(kProgram) == kHour);
        CHECK(ask(rig, request(14, kProgram, {}, 0)) == 0 && !rig.library.budget_now(kProgram));
        close_rig(rig);
    }
    {
        // 7: looking again at a level. Orders take 100 ms to the near worker; they should be back in 50 ms.
        Rig rig;
        CHECK(make(rig, law, true, Clock::duration::zero()));
        CHECK(ask(rig, request(8, kBase, bytes_of(a))) == 0 && ask(rig, request(8, kBase + 1, bytes_of(b))) == 0 &&
              ask(rig, request(8, kBase + 2, bytes_of(three))) == 0);
        uint64_t id = 60;
        const auto one_by_one = [&](int count, uint64_t target, uint64_t may) {
            for (int k = 0; k < count; ++k) {
                rig.settled.clear();
                turn(rig, {order(id++, target, may)});
                CHECK(until(rig, 1) && rig.settled.front()[3] == 0);
            }
            rig.settled.clear();
        };
        CHECK(ask(rig, request(14, kProgram, {}, 50000000)) == 0 && ask(rig, request(13, 7, {}, 5, 4)) == uint64_t(Library::Result::Invalid) &&
              ask(rig, request(13, 0, {}, 5, 65537)) == uint64_t(Library::Result::Invalid) && ask(rig, request(13, 0, {}, 5, 4)) == 0);
        rig.way[0].trip = std::chrono::milliseconds(100);
        one_by_one(1, kNear, 1);
        CHECK(rig.way[0].whole == 1 && !rig.way[0].cut);
        one_by_one(6, kNear, 1);   // four cut, one whole to look, and it is still slow: cut again
        CHECK(rig.way[0].whole == 2 && rig.way[0].cut == 5);
        rig.way[0].trip = Clock::duration::zero();   // the worker is quick from here on; the budget is the same throughout
        CHECK(ask(rig, request(13, 0, {}, 5, 0)) == 0);
        one_by_one(6, kNear, 1);   // never looking, nothing says so
        CHECK(rig.way[0].whole == 2 && rig.way[0].cut == 11);
        CHECK(ask(rig, request(13, 0, {}, 5, 4)) == 0);
        one_by_one(4, kNear, 1);   // the first looks, and its answer is enough: whole from there on
        CHECK(rig.way[0].whole == 6 && rig.way[0].cut == 11);
        CHECK(held(rig, kBase + 3, each(a, b, 3, 0)) && held(rig, kBase + 4, each(a, b, 3, 1)));
        MemoryOutputArchive saved, again;
        uint32_t version = 0;
        CHECK(rig.library.serialize(saved) && saved.bytes.size() >= 8);
        if (saved.bytes.size() >= 8) std::memcpy(&version, saved.bytes.data() + 4, sizeof(version));
        Library reopened;
        MemoryInputArchive in(saved.bytes);
        CHECK(version == 7 && reopened.deserialize(in) && reopened.serialize(again) && again.bytes == saved.bytes);
        CHECK(ask(rig, request(14, kProgram, {}, 0)) == 0);

        // The choice: the far worker is measured at 100 ms, then is quick while the near one takes 60 ms.
        CHECK(ask(rig, request(13, 0, {}, 5, 0)) == 0);
        rig.way[1].trip = std::chrono::milliseconds(100);
        one_by_one(1, kFar, 0);
        rig.way[1].trip = Clock::duration::zero();
        rig.way[0].trip = std::chrono::milliseconds(60);
        const int near_before = rig.way[0].whole;
        one_by_one(4, 0, 0);   // never looking, the far one stays as it was measured
        CHECK(rig.way[1].whole == 1 && rig.way[0].whole == near_before + 4);
        CHECK(ask(rig, request(13, 0, {}, 5, 4)) == 0);
        one_by_one(3, 0, 0);   // the first looks there, and the rest follow it
        CHECK(rig.way[1].whole == 4 && rig.way[0].whole == near_before + 4);
        close_rig(rig);
    }
    {
        // 8: the workers a batch goes to.
        constexpr uint64_t kFlood = 0x81, kLine = 0x82, kOld = 0x83;
        using Api = Library::ExecutionApi;
        using Went = std::vector<uint64_t>;
        Batches rig;
        rig.library.configure(64ull << 20, {}, false);
        rig.library.configure_worker_ports({kCpu, kLane});
        rig.library.configure_program_targets({{kFlood, {kCpu, kLane}}, {kLine, {kCpu, kLane}}, {kOld, {kCpu, kLane}}});
        rig.library.initialize({});
        CHECK(rig.library.set_remote_worker_ready(kLane, true));
        CHECK(rig.give(1, 1, kLane, kFlood) == Went{kLane} && rig.settled == 1);
        // The lane is measured, the CPU is not: the CPU is tried with one, the lane takes the next. A lane takes one at a
        // time, so the rest can only go to the CPU.
        CHECK(rig.give(2, 6, 0, kFlood) == (Went{kCpu, kLane, kCpu, kCpu, kCpu, kCpu}) && rig.settled == 7);
        const auto cpu = rig.library.work_performance(Api::Volunteer, kCpu, kFlood, 1);
        CHECK(cpu && cpu->samples == 5);

        // Four that waited behind each other for 10 ms apiece: one more alone takes 10, not their mean of 25.
        for (uint64_t ahead = 0; ahead < 4; ++ahead)
            rig.library.record_work_completion(Api::Volunteer, kCpu, kLine, 1, 0, 0, (ahead + 1) * 10000000, ahead);
        const auto waited = rig.library.work_performance(Api::Volunteer, kCpu, kLine, 1);
        CHECK(waited && waited->average_total_ns == 25000000 && waited->alone_ns == 10000000 && waited->each_ns == 10000000);
        rig.library.record_work_completion(Api::Volunteer, kLane - 1, kLine, 1, 0, 0, 20000000);
        CHECK(rig.give(20, 1, 0, kLine) == Went{kCpu});

        // The CPU was slow once. Passed over four times, it is looked at, and one answer is enough.
        rig.library.record_work_completion(Api::Volunteer, kCpu, kOld, 1, 0, 0, 1000000000);
        for (int k = 0; k < 8; ++k) rig.library.record_work_completion(Api::Volunteer, kLane - 1, kOld, 1, 0, 0, 50000000);
        CHECK(rig.library.set_route(0, Library::RouteNumber::LookAgain, 0));
        for (uint64_t k = 0; k < 4; ++k) CHECK(rig.give(30 + k, 1, 0, kOld) == Went{kLane});
        CHECK(rig.library.set_route(0, Library::RouteNumber::LookAgain, 4));
        CHECK(rig.give(40, 1, 0, kOld) == Went{kCpu} && rig.give(41, 1, 0, kOld) == Went{kCpu});
        const auto fresh = rig.library.work_performance(Api::Volunteer, kCpu, kOld, 1);
        CHECK(fresh && fresh->samples == 2 && fresh->alone_ns < 50000000);
        // A lean holds for these workers too; a worker that is not there has none.
        CHECK(!rig.library.set_route(9, Library::RouteNumber::Lean, 500) && rig.library.set_route(kCpu, Library::RouteNumber::Lean, 1000000) &&
              rig.library.set_route(kLane, Library::RouteNumber::Lean, 1));
        CHECK(rig.give(50, 1, 0, kOld) == Went{kLane});
        CHECK(!rig.library.cycle_counts().queued && !rig.library.cycle_counts().outstanding && !rig.library.cycle_counts().failed && rig.out.empty());
        rig.library.shutdown();
    }
    {
        // 9: levels of a program that travels in batches.
        constexpr uint64_t kStrip = 0x91, kTimed = 0x92, kStubborn = 0x93, kPlain = 0x94, kMs = 1000000;
        using Api = Library::ExecutionApi;
        using Levels = std::vector<uint64_t>;
        Batches rig;
        rig.library.configure(64ull << 20, {}, false);
        rig.library.configure_worker_ports({kCpu, kLane});
        rig.library.configure_program_targets({{kStrip, {kCpu}}, {kTimed, {kCpu}}, {kStubborn, {kCpu}}, {kPlain, {kCpu}}});
        CHECK(!rig.library.configure_program_levels({{kStrip, 65}}) && !rig.library.configure_program_levels({{0, 2}}) &&
              rig.library.workers_pin() < 0 && !rig.library.set_level(kStrip, 1));
        const int32_t ports = rig.library.row_port_count();
        CHECK(rig.library.configure_program_levels({{kStrip, 2}, {kTimed, 2}, {kStubborn, 2}}));
        CHECK(rig.library.workers_pin() == ports && rig.library.row_port_count() == ports + 1);
        rig.library.initialize({});
        uint64_t next = 1;
        const auto send = [&](int count, uint64_t program, uint64_t allowed) {
            rig.levels.clear();
            for (int k = 0; k < count; ++k) CHECK(rig.give(next++, 1, 0, program, allowed).size() == 1);
            return rig.levels;
        };
        // The Level number: no further than the order allows or the program has; a program with no levels is never cut.
        CHECK(send(1, kStrip, 2) == Levels{0});
        CHECK(rig.library.set_level(kStrip, 1) && send(1, kStrip, 2) == Levels{1} && send(1, kStrip, 0) == Levels{0});
        CHECK(rig.library.set_level(kStrip, 9) && send(2, kStrip, 9) == (Levels{2, 2}) && send(1, kStrip, 1) == Levels{1});
        CHECK(!rig.library.set_level(kPlain, 1) && !rig.library.set_budget(kPlain, kMs) && send(1, kPlain, 2) == Levels{0});
        // Said of it: its first run, and the second in a row at level 2; the others each changed the level.
        CHECK(rig.said.size() == 2 && rig.said[1].target == kCpu && rig.said[1].program == kStrip && rig.said[1].level == 2 &&
              rig.said[1].samples == 1 && rig.said[1].level_now == 9);

        // A budget: whole takes 50 ms, level 1 30 and level 2 10, and 20 are allowed. Each level is tried before the next,
        // and twice: its first run there also pays for the change of level, so it is not counted.
        CHECK(rig.library.set_route(0, Library::RouteNumber::LookAgain, 0) && rig.library.set_budget(kTimed, 20 * kMs));
        rig.takes = {50 * kMs, 30 * kMs, 10 * kMs, 10 * kMs};
        CHECK(send(8, kTimed, 2) == (Levels{0, 1, 1, 2, 2, 2, 2, 2}) && send(2, kTimed, 1) == (Levels{1, 1}) && send(1, kTimed, 0) == Levels{0});
        const auto whole = rig.library.work_performance(Api::Volunteer, kCpu, kTimed, 1);
        const auto deep = rig.library.work_performance(Api::Volunteer, kCpu, kTimed, 1, 2);
        CHECK(whole && whole->samples == 1 && whole->alone_ns >= 50 * kMs && deep && deep->samples == 4 && deep->alone_ns < 20 * kMs);
        // It is quick again: found by looking, one level at a time, and then its orders leave whole.
        rig.takes = {1, 1, 1, 1};
        CHECK(send(6, kTimed, 2) == (Levels{2, 2, 2, 2, 2, 2}));
        CHECK(rig.library.set_route(0, Library::RouteNumber::LookAgain, 4));
        CHECK(send(9, kTimed, 2) == (Levels{1, 1, 1, 1, 1, 1, 0, 0, 0}));

        // A worker that cannot strip says it ran them whole, and that is where their time is kept.
        rig.strips = false;
        rig.takes = {50 * kMs, 1, 1, 1};
        CHECK(rig.library.set_route(0, Library::RouteNumber::LookAgain, 0) && rig.library.set_budget(kStubborn, 20 * kMs));
        CHECK(send(4, kStubborn, 2) == (Levels{0, 1, 1, 1}));
        const auto stubborn = rig.library.work_performance(Api::Volunteer, kCpu, kStubborn, 1);
        CHECK(stubborn && stubborn->samples == 4 && !rig.library.work_performance(Api::Volunteer, kCpu, kStubborn, 1, 1));

        // The levels are saved with the row.
        MemoryOutputArchive saved, again;
        uint32_t version = 0;
        CHECK(rig.library.serialize(saved) && saved.bytes.size() >= 8);
        if (saved.bytes.size() >= 8) std::memcpy(&version, saved.bytes.data() + 4, sizeof(version));
        Library reopened;
        MemoryInputArchive in(saved.bytes);
        CHECK(version == 8 && reopened.deserialize(in) && reopened.serialize(again) && again.bytes == saved.bytes &&
              reopened.level_now(kStrip) == 9 && reopened.budget_now(kTimed) == 20 * kMs && reopened.workers_pin() == ports);
        CHECK(!rig.library.cycle_counts().queued && !rig.library.cycle_counts().outstanding && !rig.library.cycle_counts().failed && rig.out.empty());
        rig.library.shutdown();
    }
    {
        // 10: the work row, with a job that has a port of its own and so runs in this pass.
        using Slots = nodus::gpu::VolunteerSlots;
        struct Job final : ITool {
            std::vector<uint64_t> ticket;
            bool knows = true;
            const char* id_cstr() const noexcept override { return "level_job"; }
            const char* name_cstr() const noexcept override { return "level job"; }
            ToolCaps caps() const override { return ToolCaps::None; }
            int32_t port_count() const override { return 0; }
            ToolPortSpec port_spec(int32_t) const override { return {}; }
            int32_t row_port_count() const override { return 1; }
            void initialize(const ToolInitContext&) override {}
            void shutdown() override {}
            void tick(double, HostAPI&) override {}
            void render(RenderContext&) override {}
            void execute_stack(ToolStackContext& context) override {
                context.succeeded = true;
                nodus::tensors::AbstractTensorHandle in{};
                if (!raw_stack_pop_abstract_tensor(*context.stack.raw, in)) return;
                NodusTensorDesc desc{};
                nodus_tensor_describe(in.id, &desc);
                ticket.assign(size_t(desc.shape[0]), 0);
                nodus_tensor_read(in.id, 0, ticket.data(), ticket.size() * sizeof(uint64_t));
                const uint64_t asked = ticket.size() == 8 ? ticket[7] : 0;
                const uint64_t receipt[10] = {0, 0, 1, 5, ticket[3], ticket[1], 0, 5, 1, asked}, shape[1] = {knows && asked ? 10ull : 9ull};
                const uint64_t out = nodus_tensor_create(NODUS_DTYPE_U64, 1, shape);
                nodus_tensor_write(out, 0, receipt, shape[0] * sizeof(uint64_t));
                raw_stack_push_abstract_tensor(*context.stack.raw, {out});
            }
        } job;
        nodus::gpu::GpuWorkRowTool row("level_work", nodus::gpu::GpuWorkRowTool::JobRow(&job, [](ITool*) {}), 1, 7, 4);
        row.initialize({});
        const auto pass = [&](uint64_t level) {
            std::array<uint64_t, 2 * Slots::kWords> words{Slots::kWork, kCard, kBase, 1, 11, 0, 1, 7, level, 0xabc, 1};
            const uint64_t shape[2] = {2, Slots::kWords}, batch = nodus_tensor_create(NODUS_DTYPE_U64, 2, shape);
            nodus_tensor_write(batch, 0, words.data(), sizeof(words));
            RawStackFrame frame{};
            raw_stack_init_frame(frame, 4096);
            raw_stack_push_abstract_tensor(frame, {batch});
            ToolStackContext context{};
            context.stack.raw = &frame;
            row.execute_stack(context);
            nodus_tensor_read(batch, 0, words.data(), sizeof(words));
            nodus_tensor_destroy(batch);
            raw_stack_free_mask(frame);
            if (frame.backend) gp_mem_backend_release(frame.backend);
            CHECK(words[0] == Slots::kReceipt && words[5] == 11 && words[9] == 1);
            return words[10];
        };
        CHECK(pass(0) == 0 && job.ticket == (std::vector<uint64_t>{kCard, kBase, 1, 11}));
        CHECK(pass(2) == 2 && job.ticket == (std::vector<uint64_t>{kCard, kBase, 1, 11, 0, 0, 0, 2}));
        job.knows = false;
        CHECK(pass(2) == 0);
        row.shutdown();
    }
    {
        // 5: a library whose laws list no level and whose numbers are as built is saved as the version it was.
        Library plain;
        Library::Law declared;
        const work::LawBuffer many{NODUS_DTYPE_F64, {64}};
        declared.program = kProgram;
        declared.inputs = {many};
        declared.outputs = {many};
        plain.configure(64ull << 20, {}, false);
        plain.configure_worker_ports({kNear});
        plain.configure_program_targets({{kProgram, {kNear}}});
        MemoryOutputArchive saved;
        uint32_t version = 0;
        CHECK(plain.configure_laws({declared}) && plain.serialize(saved) && saved.bytes.size() >= 8);
        if (saved.bytes.size() >= 8) std::memcpy(&version, saved.bytes.data() + 4, sizeof(version));
        CHECK(version == 5);
        declared.levels.push_back({"", {0}, {3}});   // an output the law has not
        CHECK(!plain.configure_laws({declared}));
    }
    const int after = live_tensors();
    std::printf("tensors alive %d before, %d after\n", before, after);
    CHECK(after <= before);
    std::printf("library_levels_test: %d failures\n", failures);
    return failures ? 1 : 0;
}
