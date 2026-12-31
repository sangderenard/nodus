#pragma once
// Several tables compiled into one row (fuse_source.h writes the source, nodus_headless_fuse_tables lays it). Inside, every
// table keeps its own stack and its own rows; a cable between two of them becomes a queue in this row's memory, and a cable
// that leaves the group is one of this row's ports. One run of it: the tables in the order their data flows, each for as
// long as its Inputs hold something and its Outputs have room, so nothing waits a tick between two of them.
// A table's logical flow rows steer its turn here as they do in the table: the same pairing and the same walk
// (table_flow.h), over the table's steps. A table with a representative class keeps its object here, one of its own,
// laid out as the table's was (table_object.h); its rows read and write its fields by name as before.
// What a table or a cable was told to do beyond carrying is stitched in as part of the plan: what an Input does when
// nothing waits (port_empty.h), a row port the table waits on, a stack kept from run to run, a Returns row, several cables
// on one port, and a cable that keeps its newest, sends only what changed or is unplugged. A row that exists only as built
// code, with no source here, is called where it is: its place in the plan names it and the tool registry makes it.
#if defined(_WIN32)
// Rows that never include <windows.h> stand here behind rows that do. It comes once, first, and gives back the plain words
// it takes: min, max, near, far, small.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "fused_state.h"
#include <winsock2.h>
#include <windows.h>
#undef near
#undef far
#undef small
#undef NEAR
#undef FAR
#define NEAR
#define FAR
#endif
#include "tool_api.h"
#include "port_empty.h"
#include "table_flow.h"
#include "tool_registry.h"
#include "value_types.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <new>
#include <string>
#include <vector>

namespace nodus::fused {

struct Row { ITool* (*make)(); void (*end)(ITool*); const char* tool = nullptr; };   // no make: the built row of that name
// A cable: port >= 0 is that port of the fused row; otherwise a queue inside of `slots` packets of `bytes` each.
// carries: 1 tensor handles, 2 pointers, 0 bytes. keep: full, it lets go of all but its newest `keep`, the one coming in
// among them (0: it refuses). does: kChanged, a packet like the last one goes nowhere; kUnplugged, it takes and gives nothing.
constexpr int32_t kChanged = 1, kUnplugged = 2;
struct Cable { int32_t port; uint32_t bytes, slots; int32_t carries; uint32_t keep = 0; int32_t does = 0; };
// What a table does, in order. In and Out move one tensor between the table's stack and cable `a` (-1: it has none); Run is
// row `a`. `empty` is an In's setting (port_empty.h, the table's own already put in): wait and any hold the table back.
enum class Do : int32_t { In, Run, Out };
struct Step { int32_t table; Do what; int32_t a; int32_t empty = kPortEmptyWait; };
// A row port of one of the rows, and its cable. An input may have several, read in this order; an output sends down its first.
struct Pin { int32_t row, port, cable; bool output; };
struct Gate { int32_t table, row, port, empty; };                         // a row port its table waits on (wait or any)
// A table's object: its class's fields as table_object.h lays them. identity null: the table has no class.
struct Field { const char *name, *storage; uint64_t count, itemsize, offset; };
struct Object { const char* identity; const Field* fields; int32_t field_count; uint64_t bytes; };
struct Plan {
    const char *id, *name;
    const Row* rows; int32_t row_count;
    const Cable* cables; int32_t cable_count;
    const Step* steps; int32_t step_count;
    const Pin* pins; int32_t pin_count;
    const ToolRowPort* ports; int32_t port_count;
    int32_t table_count;
    const Object* objects;                                                // one per table
    const Gate* gates = nullptr; int32_t gate_count = 0;
    const int32_t* keeps = nullptr;                                       // one per table: it keeps its stack from run to run
    bool python_callout = false, gpu_work = false;
};

constexpr uint64_t kObjectsMagic = 0x314a424f44455355ull;                 // after the rows' settings: the tables' objects
constexpr uint64_t kMembersMagic = 0x314d454d44455355ull;                 // then which tables these were: kept, not read here
constexpr uint64_t kWaitingMagic = 0x3154494157455355ull;                 // then what waits in the cables inside
// Alone, instead of settings: the next time its settings are asked for, what waits inside goes with them, tensors too,
// and is no longer here. For taking the group apart: a tensor has one owner.
constexpr uint64_t kHandOverMagic = 0x31564f4857455355ull;

class FusedRow final : public ITool {
public:
    explicit FusedRow(const Plan& p) : p_(p) {}
    const char* id_cstr() const noexcept override { return p_.id; }
    const char* name_cstr() const noexcept override { return p_.name; }
    ToolCaps caps() const override {
        return (p_.python_callout ? ToolCaps::PythonCallout : ToolCaps::None) |
               (p_.gpu_work ? ToolCaps::GpuWork : ToolCaps::None);
    }
    void initialize(const ToolInitContext& ctx) override {
        if (!rows_.empty()) return;
        (void)ctx;
        rows_.resize(size_t(p_.row_count));
        given_.assign(size_t(p_.row_count), 0);
        pins_.assign(size_t(p_.row_count), {});
        reader_.assign(size_t(p_.cable_count), -1);
        for (int32_t i = 0; i < p_.pin_count; ++i) {
            const Pin& pin = p_.pins[i];
            auto& mine = pins_[size_t(pin.row)][pin.output ? 1 : 0];
            if (mine.size() <= size_t(pin.port)) mine.resize(size_t(pin.port) + 1);
            mine[size_t(pin.port)].push_back(pin.cable);
        }
        queues_.resize(size_t(p_.cable_count));
        table_of_.assign(size_t(p_.row_count), 0);
        returns_.assign(size_t(p_.table_count), {});
        has_returns_.assign(size_t(p_.table_count), 0); whole_.assign(size_t(p_.table_count), 1); refused_.assign(size_t(p_.table_count), 0);
        for (int32_t i = 0; i < p_.step_count; ++i) {
            const Step& s = p_.steps[i];
            if (s.what == Do::In && s.a >= 0) reader_[size_t(s.a)] = s.table;
            if (s.what != Do::Run) continue;
            table_of_[size_t(s.a)] = s.table;
        }
        for (int32_t i = 0; i < p_.pin_count; ++i) if (!p_.pins[i].output) reader_[size_t(p_.pins[i].cable)] = table_of_[size_t(p_.pins[i].row)];
        gates_.assign(size_t(p_.table_count), {});
        for (int32_t i = 0; i < p_.gate_count; ++i) gates_[size_t(p_.gates[i].table)].push_back(&p_.gates[i]);
        frames_.resize(size_t(p_.table_count));
        for (auto& f : frames_) raw_stack_init_frame(f, 1 << 16);
        inputs_.assign(size_t(p_.table_count), 0);
        for (int32_t i = 0; i < p_.step_count; ++i) if (p_.steps[i].what == Do::In) ++inputs_[size_t(p_.steps[i].table)];
        objects_.resize(size_t(p_.table_count));
        for (int32_t t = 0; t < p_.table_count; ++t) {
            const Object& o = p_.objects[t];
            auto& mine = objects_[size_t(t)];
            mine.of = &o;
            if (!o.identity || !o.bytes) continue;
            mine.at = static_cast<uint8_t*>(::operator new(size_t(o.bytes), std::align_val_t(64)));
            std::memset(mine.at, 0, size_t(o.bytes));
            mine.access.host = &mine;
            mine.access.identity = [](void* h) { return static_cast<Held*>(h)->of->identity; };
            mine.access.field = [](void* h, const char* name, uint64_t* count, const char** storage) -> void* {
                auto& x = *static_cast<Held*>(h);
                for (int32_t i = 0; name && i < x.of->field_count; ++i) {
                    const Field& f = x.of->fields[i];
                    if (std::strcmp(f.name, name)) continue;
                    if (count) *count = f.count;
                    if (storage) *storage = f.storage;
                    return x.at + f.offset;
                }
                return nullptr;
            };
        }
        flows_.clear();
    }
    // A group fused while it runs brings its rows with it: they change places with what is here, and go on as they were, with
    // all they hold and have open; and the tables bring the memory their objects are in. Rows are made here only for want
    // of those: when a graph starts with the group fused.
    void exchange(int32_t i, std::unique_ptr<ITool, std::function<void(ITool*)>>& other) {
        if (i < 0 || size_t(i) >= rows_.size()) return;
        if (!other) make_row(i);                                            // whoever takes one wants one
        std::swap(rows_[size_t(i)], other);
        given_[size_t(i)] = rows_[size_t(i)] != nullptr;
        flows_.clear(); settled_ = false;
    }
    void lend_object(int32_t t, void* at) {
        if (t < 0 || size_t(t) >= objects_.size() || !objects_[size_t(t)].at) return;
        auto& o = objects_[size_t(t)];
        if (!o.lent) ::operator delete(o.at, std::align_val_t(64));
        o.lent = at != nullptr;
        o.at = at ? static_cast<uint8_t*>(at) : static_cast<uint8_t*>(::operator new(size_t(o.of->bytes), std::align_val_t(64)));
        if (!at) std::memset(o.at, 0, size_t(o.of->bytes));
    }
    void shutdown() override {
        for (size_t c = 0; c < queues_.size(); ++c)
            for (auto& q = queues_[c]; q.held; pop(q, p_.cables[c]))
                if (p_.cables[c].carries == 1) { uint64_t h = 0; std::memcpy(&h, front(q, p_.cables[c]), 8); nodus_tensor_destroy(h); }
        for (auto& r : rows_) if (r) { r->shutdown(); r.reset(); }
        for (auto& f : frames_) { drop(f, -1); raw_stack_free_mask(f); if (f.backend) gp_mem_backend_release(f.backend); }
        for (auto& r : returns_) for (const uint64_t id : r) nodus_tensor_destroy(id);
        for (auto& o : objects_) if (o.at && !o.lent) ::operator delete(o.at, std::align_val_t(64));
        rows_.clear(); given_.clear(); settled_ = false; queues_.clear(); frames_.clear(); objects_.clear(); flows_.clear(); returns_.clear();
    }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t port_count() const override { return 0; }
    ToolPortSpec port_spec(int32_t) const override { return {}; }
    int32_t row_port_count() const override { return p_.port_count; }
    ToolRowPort row_port(int32_t i) const override { return i >= 0 && i < p_.port_count ? p_.ports[i] : ToolRowPort{}; }

    // The rows' own settings, one after another; then the tables' objects, each as its bytes.
    bool serialize(OutputArchive& out) const override {
        const uint64_t head[2] = {kStateMagic, rows_.size()};
        if (!out.write(head, sizeof(head))) return false;
        for (const auto& r : rows_) {
            MemoryOutputArchive one;
            if (!r || !r->serialize(one)) one.bytes.clear();
            const uint64_t n = one.bytes.size();
            if (!out.write(&n, sizeof(n)) || (n && !out.write(one.bytes.data(), one.bytes.size()))) return false;
        }
        const uint64_t tail[2] = {kObjectsMagic, objects_.size()};
        if (!out.write(tail, sizeof(tail))) return false;
        for (const auto& o : objects_) {
            const uint64_t n = o.at ? o.of->bytes : 0;
            if (!out.write(&n, sizeof(n)) || (n && !out.write(o.at, size_t(n)))) return false;
        }
        const uint64_t members[2] = {kMembersMagic, members_.size()};
        if (!out.write(members, sizeof(members)) || (members_.size() && !out.write(members_.data(), members_.size()))) return false;
        const bool over = std::exchange(hand_over_, false);
        const uint64_t waiting[2] = {kWaitingMagic, queues_.size()};
        if (!out.write(waiting, sizeof(waiting))) return false;
        for (size_t c = 0; c < queues_.size(); ++c) {
            const Cable& cable = p_.cables[c];
            auto& q = queues_[c];
            const uint64_t n = cable.port < 0 && (over || !cable.carries) ? q.held : 0;      // a handle means nothing in a file
            if (!out.write(&n, sizeof(n))) return false;
            for (uint64_t i = 0; i < n; ++i) if (!out.write(q.at.data() + size_t((q.first + i) % q.room) * cable.bytes, cable.bytes)) return false;
            if (over && n) q.held = 0;
        }
        uint64_t last[2] = {kUnsavedMagic, 0};
        const bool carried = std::exchange(whole_state_, false) && carry(out);
        for (size_t c = 0; c < queues_.size(); ++c) if (p_.cables[c].port < 0 && p_.cables[c].carries && !(carried && p_.cables[c].carries == 1)) last[1] += queues_[c].held;
        for (size_t t = 0; p_.keeps && t < frames_.size(); ++t) last[1] += p_.keeps[t] && frames_[t].byte_count ? 1 : 0;
        return out.write(last, sizeof(last));
    }
    bool deserialize(InputArchive& in) override {
        uint64_t head[2] = {};
        if (!in.read(head, sizeof(head))) return false;
        if (head[0] == kHandOverMagic) { hand_over_ = true; return true; }
        if (head[0] == kWholeMagic) { whole_state_ = true; return true; }
        if (head[0] != kStateMagic || head[1] != rows_.size()) return false;
        for (size_t i = 0; i < rows_.size(); ++i) {
            uint64_t n = 0;
            if (!in.read(&n, sizeof(n)) || n > (uint64_t(1) << 30)) return false;
            std::vector<uint8_t> bytes(static_cast<size_t>(n));
            if (!n) continue;
            if (!in.read(bytes.data(), bytes.size())) return false;
            if (given_[i]) continue;                                    // it is what it is
            make_row(int32_t(i));
            MemoryInputArchive one(bytes);
            if (rows_[i] && !rows_[i]->deserialize(one)) return false;
        }
        flows_.clear();      // a flow row's settings say how its block runs: paired again at the next run
        uint64_t tail[2] = {};
        if (!in.read(tail, sizeof(tail))) return true;      // settings written before tables kept objects here
        if (tail[0] != kObjectsMagic || tail[1] != objects_.size()) return false;
        for (auto& o : objects_) {
            uint64_t n = 0;
            if (!in.read(&n, sizeof(n)) || (n && (!o.at || n != o.of->bytes))) return false;
            if (o.lent) { std::vector<uint8_t> same(static_cast<size_t>(n)); if (!in.read(same.data(), same.size())) return false; }
            else if (n && !in.read(o.at, size_t(n))) return false;
        }
        uint64_t next[2] = {};
        if (!in.read(next, sizeof(next))) return true;
        if (next[0] != kMembersMagic || next[1] > (uint64_t(1) << 24)) return false;
        members_.resize(size_t(next[1]));
        if (next[1] && !in.read(members_.data(), members_.size())) return false;
        if (!in.read(next, sizeof(next)) || next[0] != kWaitingMagic) return true;
        if (next[1] != queues_.size()) return false;
        std::vector<uint8_t> packet;
        for (size_t c = 0; c < queues_.size(); ++c) {
            uint64_t n = 0;
            if (!in.read(&n, sizeof(n)) || n > p_.cables[c].slots) return false;
            packet.resize(p_.cables[c].bytes);
            for (uint64_t i = 0; i < n; ++i) if (!in.read(packet.data(), packet.size()) || !push(int32_t(c), packet.data())) return false;
        }
        return in.read(next, sizeof(next)) && next[0] == kCarriedMagic ? bring(in, next[1]) : true;
    }

    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        outer_ = ctx.row_ports;
        if (!outer_ || !outer_->consume || !outer_->publish || rows_.empty()) return;
        settle();
        if (flows_.empty() && !pair_flows()) { ctx.succeeded = false; outer_ = nullptr; return; }
        for (int32_t at = 0; at < p_.step_count;) {
            int32_t end = at;
            while (end < p_.step_count && p_.steps[end].table == p_.steps[at].table) ++end;
            const int32_t table = p_.steps[at].table;
            // A table with no Input runs once: its rows take what they want from their own ports. Runs after its first
            // are for what else waits, in the same tick: no time passes in them.
            for (int32_t turn = 0; whole_[size_t(table)] && turn < (inputs_[size_t(table)] ? kTurns : 1) && ready(at, end, turn); ++turn)
                if (!run(at, end, ctx, turn)) break;
            at = end;
        }
        outer_ = nullptr;
    }

private:
    // The tensors waiting in the cables inside, each once however many cables it waits in: what they are and what is in
    // them, then the places in each cable. False with nothing written when there is too much of it or one cannot be read.
    bool carry(OutputArchive& out) const {
        std::vector<uint64_t> ids;
        std::vector<uint8_t> all, places;
        const auto put = [](std::vector<uint8_t>& to, const void* at, size_t n) { const auto* b = static_cast<const uint8_t*>(at); to.insert(to.end(), b, b + n); };
        for (size_t c = 0; c < queues_.size(); ++c) {
            const Cable& cable = p_.cables[c];
            const auto& q = queues_[c];
            const uint64_t n = cable.port < 0 && cable.carries == 1 ? q.held : 0;
            put(places, &n, sizeof(n));
            for (uint64_t i = 0; i < n; ++i) {
                uint64_t id = 0;
                std::memcpy(&id, q.at.data() + size_t((q.first + i) % q.room) * cable.bytes, sizeof(id));
                uint64_t at = uint64_t(std::find(ids.begin(), ids.end(), id) - ids.begin());
                if (at == ids.size()) {
                    NodusTensorDesc d{};
                    void* data = nullptr;
                    uint64_t bytes = 0;
                    if (nodus_tensor_describe(id, &d) != NODUS_OK || nodus_tensor_map(id, &data, &bytes) != NODUS_OK) return false;
                    const bool fits = all.size() + bytes <= kMostCarried;
                    if (fits) { put(all, &d.dtype, sizeof(d.dtype)); put(all, &d.rank, sizeof(d.rank)); put(all, d.shape, d.rank * sizeof(uint64_t)); put(all, &bytes, sizeof(bytes)); put(all, data, size_t(bytes)); }
                    nodus_tensor_unmap(id);
                    if (!fits) return false;
                    ids.push_back(id);
                }
                put(places, &at, sizeof(at));
            }
        }
        const uint64_t head[2] = {kCarriedMagic, ids.size()};
        return out.write(head, sizeof(head)) && (all.empty() || out.write(all.data(), all.size())) && out.write(places.data(), places.size());
    }
    bool bring(InputArchive& in, uint64_t count) {
        std::vector<uint64_t> ids;
        std::vector<uint8_t> data;
        const auto all = [&]() -> bool {
            for (uint64_t i = 0; i < count; ++i) {
                NodusTensorDesc d{};
                uint64_t bytes = 0;
                if (!in.read(&d.dtype, sizeof(d.dtype)) || !in.read(&d.rank, sizeof(d.rank)) || d.rank > sizeof(d.shape) / sizeof(d.shape[0]) ||
                    (d.rank && !in.read(d.shape, d.rank * sizeof(uint64_t))) || !in.read(&bytes, sizeof(bytes)) || bytes > kMostCarried) return false;
                data.resize(size_t(bytes));
                if (bytes && !in.read(data.data(), data.size())) return false;
                ids.push_back(nodus_tensor_create(d.dtype, d.rank, d.shape));
                if (!ids.back() || (bytes && nodus_tensor_write(ids.back(), 0, data.data(), bytes) != int64_t(bytes))) return false;
            }
            return true;
        };
        std::vector<uint8_t> placed(size_t(count), 0);
        bool good = all();
        for (size_t c = 0; good && c < queues_.size(); ++c) {
            uint64_t n = 0;
            good = in.read(&n, sizeof(n)) && (!n || (p_.cables[c].carries == 1 && n <= p_.cables[c].slots));
            for (uint64_t i = 0, at = 0; good && i < n; ++i) {
                good = in.read(&at, sizeof(at)) && at < ids.size() && push(int32_t(c), &ids[size_t(at)]);
                if (good) placed[size_t(at)] = 1;
            }
        }
        for (size_t i = 0; i < ids.size(); ++i) if (!placed[i]) nodus_tensor_destroy(ids[i]);
        return good;
    }
    void make_row(int32_t i) {
        const Row& r = p_.rows[i];
        auto& made = rows_[size_t(i)];
        if (made) return;
        if (r.make) made = {r.make(), r.end};
        else {
            auto& tools = tool_registry_global();
            made = tools.create(tools.resolve(r.tool));
            if (!made) std::fprintf(stderr, "[fused row] %s: no built row %s here; its table does not run\n", p_.name, r.tool);
        }
        if (made) made->initialize({});
    }
    void settle() {
        if (settled_) return;
        settled_ = true;
        std::fill(whole_.begin(), whole_.end(), 1); std::fill(has_returns_.begin(), has_returns_.end(), 0);
        for (int32_t i = 0; i < p_.row_count; ++i) {
            make_row(i);
            const ITool* row = rows_[size_t(i)].get();
            if (!row) whole_[size_t(table_of_[size_t(i)])] = 0;
            else if (row->tensor_role() == ToolTensorRole::Returns) has_returns_[size_t(table_of_[size_t(i)])] = 1;
        }
    }
    static constexpr int32_t kTurns = 4096;                       // of one table in one run: a ring of tables cannot spin here
    // `at` holds `room` packets, as many as have been needed so far and at most the cable's slots.
    struct Queue { std::vector<uint8_t> at; uint32_t first = 0, held = 0, room = 0; std::vector<uint8_t> waiting, last; bool has = false; };
    struct Host { FusedRow* row; int32_t which; };
    static uint8_t* front(Queue& q, const Cable& c) { return q.at.data() + size_t(q.first) * c.bytes; }
    static void pop(Queue& q, const Cable&) { q.first = (q.first + 1) % q.room; --q.held; }
    bool push(int32_t cable, const void* bytes) {
        const Cable& c = p_.cables[cable];
        auto& q = queues_[size_t(cable)];
        if (q.held == c.slots) return false;
        if (q.held == q.room) {
            const uint32_t room = std::min(c.slots, std::max<uint32_t>(4, q.room * 2));
            std::vector<uint8_t> larger(size_t(room) * c.bytes);
            for (uint32_t i = 0; i < q.held; ++i) std::memcpy(larger.data() + size_t(i) * c.bytes, q.at.data() + size_t((q.first + i) % q.room) * c.bytes, c.bytes);
            q.at = std::move(larger); q.first = 0; q.room = room;
        }
        std::memcpy(q.at.data() + size_t((q.first + q.held) % q.room) * c.bytes, bytes, c.bytes);
        ++q.held;
        return true;
    }

    // An outer Input's next packet is fetched ahead, so a table with several Inputs starts only when each has one.
    bool holds(int32_t cable) {
        const Cable& c = p_.cables[cable];
        auto& q = queues_[size_t(cable)];
        if (c.port < 0) return q.held > 0;
        if (q.has) return true;
        q.waiting.resize(c.bytes);
        size_t n = 0;
        return q.has = outer_->consume(outer_->host, c.port, q.waiting.data(), q.waiting.size(), &n) && n == c.bytes;
    }
    bool room(int32_t cable, int32_t count = 1) {
        const Cable& c = p_.cables[cable];
        if (c.port < 0) return !(c.does & kUnplugged) && (c.keep || queues_[size_t(cable)].held + uint32_t(count) <= c.slots);
        return !outer_->can_publish || outer_->can_publish(outer_->host, c.port, count);
    }
    bool take(int32_t cable, void* out, size_t capacity, size_t* written) {
        const Cable& c = p_.cables[cable];
        auto& q = queues_[size_t(cable)];
        if (c.port >= 0 && !q.has) return outer_->consume(outer_->host, c.port, out, capacity, written) != 0;
        if (capacity < c.bytes || !holds(cable)) return false;
        std::memcpy(out, c.port >= 0 ? q.waiting.data() : front(q, c), c.bytes);
        if (written) *written = c.bytes;
        if (c.port >= 0) q.has = false; else pop(q, c);
        return true;
    }
    bool give(int32_t cable, const void* bytes, size_t n) {
        const Cable& c = p_.cables[cable];
        if (c.port >= 0) return outer_->publish(outer_->host, c.port, bytes, n) != 0;
        auto& q = queues_[size_t(cable)];
        if (n != c.bytes || (c.does & kUnplugged)) return false;
        if ((c.does & kChanged) && q.last.size() == n && !std::memcmp(q.last.data(), bytes, n)) return true;
        if (q.held == c.slots && c.keep)
            for (const uint32_t left = std::min(c.keep, c.slots) - 1; q.held > left; pop(q, c))
                if (c.carries == 1) { uint64_t h = 0; std::memcpy(&h, front(q, c), 8); used_up(reader_[size_t(cable)], h); }
        if (!push(cable, bytes)) return false;
        if (c.does & kChanged) q.last.assign(static_cast<const uint8_t*>(bytes), static_cast<const uint8_t*>(bytes) + n);
        return true;
    }
    // A tensor no one in the table names any more: the table's Returns row hands it on, or it ends here.
    void used_up(int32_t table, uint64_t id) {
        if (!id) return;
        if (table < 0 || !has_returns_[size_t(table)]) { nodus_tensor_destroy(id); return; }
        auto& mine = returns_[size_t(table)];
        if (std::find(mine.begin(), mine.end(), id) == mine.end()) mine.push_back(id);
    }
    // May the table run now? Its first run of a tick is held back as the scheduler holds a table back; a further one also
    // wants something still waiting on an Input. With something to take, it waits until its Outputs have room.
    bool ready(int32_t at, int32_t end, int32_t turn) {
        const size_t table = size_t(p_.steps[at].table);
        bool any = false, one = false, waits = false;
        for (int32_t i = at; i < end; ++i) {
            const Step& s = p_.steps[i];
            if (s.what != Do::In || s.a < 0) continue;                        // an Input with no cable holds nothing back
            const bool h = holds(s.a);
            if (s.empty == kPortEmptyWait && !h) return false;
            if (s.empty == kPortEmptyAny) { any = true; one |= h; }
            waits |= h;
        }
        for (const Gate* g : gates_[table]) {
            bool h = false;
            if (const auto* c = cables(g->row, g->port, false)) for (const int32_t x : *c) h = h || holds(x);
            if (g->empty == kPortEmptyWait && !h) return false;
            if (g->empty == kPortEmptyAny) { any = true; one |= h; }
        }
        if (turn && !waits) return false;
        if (any && !one && !(turn == 0 && refused_[table])) return false;
        if (p_.keeps && p_.keeps[table]) return !turn || !frames_[table].byte_count;
        if (waits) for (int32_t i = at; i < end; ++i) if (p_.steps[i].what == Do::Out && p_.steps[i].a >= 0 && !room(p_.steps[i].a)) return false;
        return true;
    }
    // Each table's flow rows paired over its steps, as the scheduler pairs them over a table's rows. False when a
    // table's do not pair: as a table whose flow rows do not pair, the row does not run.
    bool pair_flows() {
        flows_.assign(size_t(p_.table_count), {});
        for (int32_t at = 0; at < p_.step_count;) {
            int32_t end = at;
            while (end < p_.step_count && p_.steps[end].table == p_.steps[at].table) ++end;
            const size_t n = size_t(end - at);
            std::vector<ToolFlow> roles(n, ToolFlow::None);
            std::vector<double> cases(n, 0.0);
            std::vector<ToolFlowLoop> loops(n, ToolFlowLoop::Run);
            std::vector<int8_t*> memory(n, nullptr);
            for (int32_t i = at; i < end; ++i) {
                if (p_.steps[i].what != Do::Run) continue;
                ITool* row = rows_[size_t(p_.steps[i].a)].get();
                roles[size_t(i - at)] = row->flow_role();
                cases[size_t(i - at)] = row->flow_case();
                loops[size_t(i - at)] = row->flow_loop();
                if (loops[size_t(i - at)] != ToolFlowLoop::Run) memory[size_t(i - at)] = row->flow_suspended();
            }
            auto& flow = flows_[size_t(p_.steps[at].table)];
            std::string why;
            if (!flow.pair(std::move(roles), std::move(cases), std::move(loops), &why)) {
                std::fprintf(stderr, "[fused row] %s: table %d: its flow rows do not pair (%s); the row does not run\n", p_.name, int(p_.steps[at].table), why.c_str());
                flows_.clear();
                return false;
            }
            flow.memory = std::move(memory);
            at = end;
        }
        return true;
    }
    // One run of a table. A row that refuses puts back what it took and the rows after it run, as in a table; what is left
    // on the stack at the end is dropped, unless the table keeps its stack. False when a row or an Output refused.
    bool run(int32_t at, int32_t end, const ToolStackContext& given, int32_t turn) {
        const int32_t table = p_.steps[at].table, count = end - at;
        auto& frame = frames_[size_t(table)];
        auto& flow = flows_[size_t(table)];
        const bool keeps = p_.keeps && p_.keeps[table];
        bool good = true, carried = false;
        if (keeps) { read(frame, before_); carried = !before_.empty(); }       // a tensor still on it: no new one is taken
        refused_[size_t(table)] = 0;
        if (flow.any) flow.resume();
        for (int32_t i = 0; i < count; ++i) {
            // An Else, Case or Default step reached from the arm above goes to its block's End.
            if (flow.any && (flow.role[size_t(i)] == ToolFlow::Else || flow.role[size_t(i)] == ToolFlow::Case || flow.role[size_t(i)] == ToolFlow::Default)) { i = flow.end_of_block(i) - 1; continue; }
            const Step& s = p_.steps[at + i];
            nodus::tensors::AbstractTensorHandle t{};
            if (s.what == Do::In) {
                if (s.a >= 0 && holds(s.a)) {
                    if (!carried && take(s.a, &t.id, sizeof(t.id), nullptr)) raw_stack_push_abstract_tensor(frame, t);
                } else if (s.empty != kPortEmptySkip && s.empty != kPortEmptyAny && given.stack.default_type != kInvalidValueTypeId) {
                    const double zero = 0.0;                                    // as an Input row of a table with nothing to take
                    raw_stack_push_typed(frame, &zero, given.stack.default_type);
                }
            } else if (s.what == Do::Out) {
                if (!raw_stack_pop_abstract_tensor(frame, t)) continue;
                if (s.a < 0) { if (!named(frame, t.id)) used_up(table, t.id); }
                else if (!give(s.a, &t.id, sizeof(t.id))) {
                    good = false; refused_[size_t(table)] = 1;
                    if (keeps) raw_stack_push_abstract_tensor(frame, t); else if (!named(frame, t.id)) used_up(table, t.id);
                }
            } else {
                bool taken = true;
                double value = 0.0;
                good = run_row(s.a, table, frame, given, turn, flow.any ? flow.arrival_at(i) : 0, taken, value) && good;
                if (flow.any && flow.role[size_t(i)] != ToolFlow::None) i = flow.after(i, taken, value, count) - 1;
            }
        }
        if (flow.any) flow.suspend();
        if (!keeps) drop(frame, table);
        return good;
    }
    bool named(const RawStackFrame& frame, uint64_t id) {
        read(frame, after_);
        return std::find(after_.begin(), after_.end(), id) != after_.end();
    }
    // The stack emptied, each tensor on it used up. table -1: the row itself ends.
    void drop(RawStackFrame& frame, int32_t table) {
        if (!frame.byte_count) return;
        std::vector<uint64_t> left;
        read(frame, left);
        frame.byte_count = 0;
        std::sort(left.begin(), left.end());
        left.erase(std::unique(left.begin(), left.end()), left.end());
        for (const uint64_t id : left) used_up(table, id);
    }
    bool run_row(int32_t which, int32_t table, RawStackFrame& frame, const ToolStackContext& given, int32_t turn, int32_t arrival, bool& taken, double& value) {
        ITool* row = rows_[size_t(which)].get();
        const auto role = row->tensor_role();
        const bool borrows = role == ToolTensorRole::Borrower;
        if (borrows) read(frame, before_);
        Host host{this, which};
        ToolRowPortAccess access{};
        access.host = &host;
        access.publish = [](void* h, int32_t port, const void* b, size_t n) -> int32_t {
            auto& x = *static_cast<Host*>(h);
            const auto* c = x.row->cables(x.which, port, true);
            if (!c || !b) return 0;
            const bool went = x.row->give(c->front(), b, n);
            if (!went) x.row->refused_[size_t(x.row->table_of_[size_t(x.which)])] = 1;
            return went;
        };
        access.consume = [](void* h, int32_t port, void* b, size_t n, size_t* w) -> int32_t {
            auto& x = *static_cast<Host*>(h);
            if (w) *w = 0;
            if (const auto* c = x.row->cables(x.which, port, false); c && b) for (const int32_t one : *c) if (x.row->take(one, b, n, w)) return 1;
            return 0;
        };
        access.can_publish = [](void* h, int32_t port, int32_t n) -> int32_t {
            auto& x = *static_cast<Host*>(h);
            const auto* c = x.row->cables(x.which, port, true);
            if (!c) return 0;
            if (x.row->room(c->front(), n)) return 1;
            x.row->refused_[size_t(x.row->table_of_[size_t(x.which)])] = 1;
            return 0;
        };
        access.connected = [](void* h, int32_t port) -> int32_t {
            auto& x = *static_cast<Host*>(h);
            const auto* c = x.row->cables(x.which, port, true);
            return c && !(x.row->p_.cables[c->front()].does & kUnplugged);
        };
        access.carries = [](void* h, int32_t port, int32_t output) -> int32_t { auto& x = *static_cast<Host*>(h); const auto* c = x.row->cables(x.which, port, output != 0); return c ? x.row->p_.cables[c->front()].carries : 0; };
        access.stress = [](void* h, int32_t* level, int32_t* budget) -> int32_t { const auto* o = static_cast<Host*>(h)->row->outer_; return o->stress ? o->stress(o->host, level, budget) : 0; };
        access.batch = [](void* h, int32_t usual) -> int32_t { const auto* o = static_cast<Host*>(h)->row->outer_; return o->batch ? o->batch(o->host, usual) : usual; };
        access.holds = [](void* h, int32_t n) { const auto* o = static_cast<Host*>(h)->row->outer_; if (o->holds) o->holds(o->host, n); };
        ToolStackContext c = given;
        c.stack.raw = &frame;
        c.row_ports = row->row_port_count() > 0 ? &access : nullptr;
        c.object = objects_[size_t(table)].at ? &objects_[size_t(table)].access : nullptr;
        c.flow_arrival = arrival; c.flow_taken = true; c.flow_value = 0.0;
        c.succeeded = true; c.returns = nullptr;
        if (turn) c.dt = 0.0;
        ToolReturnedTensors back;
        auto& mine = returns_[size_t(table)];
        if (role == ToolTensorRole::Returns) {
            read(frame, after_);                                                // one still on the stack is not used up
            std::erase_if(mine, [&](uint64_t id) { return std::find(after_.begin(), after_.end(), id) != after_.end(); });
            back.ids = mine.data(); back.count = mine.size();
            c.returns = &back;
        }
        row->execute_stack(c);
        taken = c.flow_taken; value = c.flow_value;
        if (role == ToolTensorRole::Returns) mine.erase(mine.begin(), mine.begin() + std::ptrdiff_t(std::min(back.taken, mine.size())));
        // A Borrower row leaves what it used up to the table.
        if (borrows && c.succeeded) {
            read(frame, after_);
            std::sort(before_.begin(), before_.end());
            before_.erase(std::unique(before_.begin(), before_.end()), before_.end());
            for (const auto h : before_) if (std::find(after_.begin(), after_.end(), h) == after_.end()) used_up(table, h);
        }
        return c.succeeded;
    }
    const std::vector<int32_t>* cables(int32_t row, int32_t port, bool output) const {
        const auto& mine = pins_[size_t(row)][output ? 1 : 0];
        return port >= 0 && size_t(port) < mine.size() && !mine[size_t(port)].empty() ? &mine[size_t(port)] : nullptr;
    }
    // The tensors on a stack, bottom first, whatever else is on it.
    static void read(const RawStackFrame& frame, std::vector<uint64_t>& out) {
        out.clear();
        if (!frame.byte_count || !frame.types_per_byte || !frame.backend) return;
        const auto* memory = gp_mem_backend_get_vtable(frame.backend);
        const ValueTypeId tensor = ValueTypeRegistry::global().builtin(VT_ABSTRACT_TENSOR);
        for (size_t at = 0; memory && memory->copy_from_backend && at < frame.byte_count;) {
            const ValueType* type = ValueTypeRegistry::global().get(frame.types_per_byte[at]);
            if (!type || !type->size) return;
            uint64_t id = 0;
            if (frame.types_per_byte[at] == tensor && memory->copy_from_backend(frame.backend, at, &id, sizeof(id)) && id) out.push_back(id);
            at += type->size;
        }
    }

    using Ports = std::vector<std::vector<int32_t>>;                       // each port's cables
    struct Pins { Ports way[2]; Ports& operator[](int i) { return way[i]; } const Ports& operator[](int i) const { return way[i]; } };
    const Plan& p_;
    std::vector<std::unique_ptr<ITool, std::function<void(ITool*)>>> rows_;
    std::vector<uint8_t> given_;                                          // by row: it came with its table, live
    bool settled_ = false;                                                // every row that can be is here
    std::vector<Pins> pins_;
    mutable std::vector<Queue> queues_;                                   // emptied by a hand-over
    mutable bool hand_over_ = false, whole_state_ = false;
    std::vector<uint8_t> members_;
    std::vector<int32_t> reader_, table_of_;                              // the table that reads each cable; each row's table
    std::vector<uint8_t> has_returns_, whole_, refused_;                  // by table: a Returns row; every row is here; an Output refused in its last run
    std::vector<std::vector<uint64_t>> returns_;                          // by table: tensors its rows used up, for its Returns row
    std::vector<std::vector<const Gate*>> gates_;
    std::vector<RawStackFrame> frames_;
    struct Held { const Object* of = nullptr; uint8_t* at = nullptr; ToolTableObject access{}; bool lent = false; };
    std::vector<Held> objects_;       // never resized after initialize: `access.host` points into it
    std::vector<TableFlow> flows_;    // empty until the first run after the rows are set
    std::vector<int32_t> inputs_;
    std::vector<uint64_t> before_, after_;
    const ToolRowPortAccess* outer_ = nullptr;
};
}  // namespace nodus::fused
