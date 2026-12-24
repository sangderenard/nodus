#pragma once
// Several tables compiled into one row (fuse_source.h writes the source, nodus_headless_fuse_tables lays it). Inside, every
// table keeps its own stack and its own rows; a cable between two of them becomes a queue in this row's memory, and a cable
// that leaves the group is one of this row's ports. One run of it: the tables in the order their data flows, each for as
// long as its Inputs hold something and its Outputs have room, so nothing waits a tick between two of them.
// A table's logical flow rows steer its turn here as they do in the table: the same pairing and the same walk
// (table_flow.h), over the table's steps. A table with a representative class keeps its object here, one of its own,
// laid out as the table's was (table_object.h); its rows read and write its fields by name as before.
#include "tool_api.h"
#include "table_flow.h"
#include "value_types.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <vector>

namespace nodus::fused {

struct Row { ITool* (*make)(); void (*end)(ITool*); };
// A cable: port >= 0 is that port of the fused row; otherwise a queue inside of `slots` packets of `bytes` each.
struct Cable { int32_t port; uint32_t bytes, slots; int32_t carries; };   // carries: 1 tensor handles, 2 pointers, 0 bytes
// What a table does, in order. In and Out move one tensor between the table's stack and cable `a`; Run is row `a`.
enum class Do : int32_t { In, Run, Out };
struct Step { int32_t table; Do what; int32_t a; };
struct Pin { int32_t row, port, cable; bool output; };                    // a row port of one of the rows, and its cable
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
};

constexpr uint64_t kStateMagic = 0x3144455355460001ull;
constexpr uint64_t kObjectsMagic = 0x314a424f44455355ull;                 // after the rows' settings: the tables' objects

class FusedRow final : public ITool {
public:
    explicit FusedRow(const Plan& p) : p_(p) {}
    const char* id_cstr() const noexcept override { return p_.id; }
    const char* name_cstr() const noexcept override { return p_.name; }
    void initialize(const ToolInitContext& ctx) override {
        if (!rows_.empty()) return;
        ToolInitContext inner = ctx;
        inner.serialized_path = nullptr;
        for (int32_t i = 0; i < p_.row_count; ++i) { rows_.push_back(p_.rows[i].make()); rows_.back()->initialize(inner); }
        pins_.assign(size_t(p_.row_count), {});
        for (int32_t i = 0; i < p_.pin_count; ++i) {
            const Pin& pin = p_.pins[i];
            auto& mine = pins_[size_t(pin.row)][pin.output ? 1 : 0];
            if (mine.size() <= size_t(pin.port)) mine.resize(size_t(pin.port) + 1, -1);
            mine[size_t(pin.port)] = pin.cable;
        }
        for (int32_t i = 0; i < p_.cable_count; ++i) {
            queues_.push_back({});
            if (p_.cables[i].port < 0) queues_.back().at.resize(size_t(p_.cables[i].bytes) * p_.cables[i].slots);
        }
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
    void shutdown() override {
        for (size_t c = 0; c < queues_.size(); ++c)
            for (auto& q = queues_[c]; q.held; pop(q, p_.cables[c]))
                if (p_.cables[c].carries == 1) { uint64_t h = 0; std::memcpy(&h, front(q, p_.cables[c]), 8); nodus_tensor_destroy(h); }
        for (size_t i = 0; i < rows_.size(); ++i) { rows_[i]->shutdown(); p_.rows[i].end(rows_[i]); }
        for (auto& f : frames_) { raw_stack_free_mask(f); if (f.backend) gp_mem_backend_release(f.backend); }
        for (auto& o : objects_) if (o.at) ::operator delete(o.at, std::align_val_t(64));
        rows_.clear(); queues_.clear(); frames_.clear(); objects_.clear(); flows_.clear();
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
        for (const auto* r : rows_) {
            MemoryOutputArchive one;
            if (!r->serialize(one)) one.bytes.clear();
            const uint64_t n = one.bytes.size();
            if (!out.write(&n, sizeof(n)) || (n && !out.write(one.bytes.data(), one.bytes.size()))) return false;
        }
        const uint64_t tail[2] = {kObjectsMagic, objects_.size()};
        if (!out.write(tail, sizeof(tail))) return false;
        for (const auto& o : objects_) {
            const uint64_t n = o.at ? o.of->bytes : 0;
            if (!out.write(&n, sizeof(n)) || (n && !out.write(o.at, size_t(n)))) return false;
        }
        return true;
    }
    bool deserialize(InputArchive& in) override {
        uint64_t head[2] = {};
        if (!in.read(head, sizeof(head)) || head[0] != kStateMagic || head[1] != rows_.size()) return false;
        for (auto* r : rows_) {
            uint64_t n = 0;
            if (!in.read(&n, sizeof(n)) || n > (uint64_t(1) << 30)) return false;
            std::vector<uint8_t> bytes(static_cast<size_t>(n));
            if (!n) continue;
            if (!in.read(bytes.data(), bytes.size())) return false;
            MemoryInputArchive one(bytes);
            if (!r->deserialize(one)) return false;
        }
        flows_.clear();      // a flow row's settings say how its block runs: paired again at the next run
        uint64_t tail[2] = {};
        if (!in.read(tail, sizeof(tail))) return true;      // settings written before tables kept objects here
        if (tail[0] != kObjectsMagic || tail[1] != objects_.size()) return false;
        for (auto& o : objects_) {
            uint64_t n = 0;
            if (!in.read(&n, sizeof(n)) || (n && (!o.at || n != o.of->bytes))) return false;
            if (n && !in.read(o.at, size_t(n))) return false;
        }
        return true;
    }

    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        outer_ = ctx.row_ports;
        if (!outer_ || !outer_->consume || !outer_->publish || rows_.empty()) return;
        if (flows_.empty() && !pair_flows()) { ctx.succeeded = false; outer_ = nullptr; return; }
        for (int32_t at = 0; at < p_.step_count;) {
            int32_t end = at;
            while (end < p_.step_count && p_.steps[end].table == p_.steps[at].table) ++end;
            const int32_t table = p_.steps[at].table;
            // A table with no Input runs once: its rows take what they want from their own ports.
            for (int32_t turn = 0; turn < (inputs_[size_t(table)] ? kTurns : 1) && ready(at, end); ++turn) if (!run(at, end, ctx)) break;
            at = end;
        }
        outer_ = nullptr;
    }

private:
    static constexpr int32_t kTurns = 4096;                       // of one table in one run: a ring of tables cannot spin here
    struct Queue { std::vector<uint8_t> at; uint32_t first = 0, held = 0; std::vector<uint8_t> waiting; bool has = false; };
    struct Host { FusedRow* row; int32_t which; };
    static uint8_t* front(Queue& q, const Cable& c) { return q.at.data() + size_t(q.first) * c.bytes; }
    static void pop(Queue& q, const Cable& c) { q.first = (q.first + 1) % c.slots; --q.held; }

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
        if (c.port < 0) return queues_[size_t(cable)].held + uint32_t(count) <= c.slots;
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
        if (n != c.bytes || q.held == c.slots) return false;
        std::memcpy(q.at.data() + size_t((q.first + q.held) % c.slots) * c.bytes, bytes, n);
        ++q.held;
        return true;
    }
    bool ready(int32_t at, int32_t end) {
        for (int32_t i = at; i < end; ++i) {
            const Step& s = p_.steps[i];
            if ((s.what == Do::In && !holds(s.a)) || (s.what == Do::Out && !room(s.a))) return false;
        }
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
                ITool* row = rows_[size_t(p_.steps[i].a)];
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
    // One turn of a table. A row that refuses ends it: what is on the stack is dropped, as in a table.
    bool run(int32_t at, int32_t end, const ToolStackContext& given) {
        const int32_t table = p_.steps[at].table, count = end - at;
        auto& frame = frames_[size_t(table)];
        auto& flow = flows_[size_t(table)];
        if (flow.any) flow.resume();
        bool good = true;
        for (int32_t i = 0; good && i < count; ++i) {
            // An Else, Case or Default step reached from the arm above goes to its block's End.
            if (flow.any && (flow.role[size_t(i)] == ToolFlow::Else || flow.role[size_t(i)] == ToolFlow::Case || flow.role[size_t(i)] == ToolFlow::Default)) { i = flow.end_of_block(i) - 1; continue; }
            const Step& s = p_.steps[at + i];
            nodus::tensors::AbstractTensorHandle t{};
            if (s.what == Do::In) good = take(s.a, &t.id, sizeof(t.id), nullptr) && raw_stack_push_abstract_tensor(frame, t);
            else if (s.what == Do::Out) good = raw_stack_pop_abstract_tensor(frame, t) && give(s.a, &t.id, sizeof(t.id));
            else {
                bool taken = true;
                double value = 0.0;
                good = run_row(s.a, table, frame, given, flow.any ? flow.arrival_at(i) : 0, taken, value);
                if (good && flow.any && flow.role[size_t(i)] != ToolFlow::None) i = flow.after(i, taken, value, count) - 1;
            }
        }
        if (flow.any) flow.suspend();
        nodus::tensors::AbstractTensorHandle left{};
        while (raw_stack_pop_abstract_tensor(frame, left)) nodus_tensor_destroy(left.id);
        frame.byte_count = 0;
        return good;
    }
    bool run_row(int32_t which, int32_t table, RawStackFrame& frame, const ToolStackContext& given, int32_t arrival, bool& taken, double& value) {
        ITool* row = rows_[size_t(which)];
        const bool borrows = row->tensor_role() == ToolTensorRole::Borrower;
        if (borrows) read(frame, before_);
        Host host{this, which};
        ToolRowPortAccess access{};
        access.host = &host;
        access.publish = [](void* h, int32_t port, const void* b, size_t n) -> int32_t { auto& x = *static_cast<Host*>(h); const int32_t c = x.row->cable(x.which, port, true); return c >= 0 && x.row->give(c, b, n); };
        access.consume = [](void* h, int32_t port, void* b, size_t n, size_t* w) -> int32_t { auto& x = *static_cast<Host*>(h); const int32_t c = x.row->cable(x.which, port, false); return c >= 0 && x.row->take(c, b, n, w); };
        access.can_publish = [](void* h, int32_t port, int32_t n) -> int32_t { auto& x = *static_cast<Host*>(h); const int32_t c = x.row->cable(x.which, port, true); return c >= 0 && x.row->room(c, n); };
        access.connected = [](void* h, int32_t port) -> int32_t { auto& x = *static_cast<Host*>(h); return x.row->cable(x.which, port, true) >= 0; };
        access.carries = [](void* h, int32_t port, int32_t output) -> int32_t { auto& x = *static_cast<Host*>(h); const int32_t c = x.row->cable(x.which, port, output != 0); return c < 0 ? 0 : x.row->p_.cables[c].carries; };
        access.batch = [](void* h, int32_t usual) -> int32_t { const auto* o = static_cast<Host*>(h)->row->outer_; return o->batch ? o->batch(o->host, usual) : usual; };
        access.holds = [](void* h, int32_t n) { const auto* o = static_cast<Host*>(h)->row->outer_; if (o->holds) o->holds(o->host, n); };
        ToolStackContext c = given;
        c.stack.raw = &frame;
        c.row_ports = row->row_port_count() > 0 ? &access : nullptr;
        c.object = objects_[size_t(table)].at ? &objects_[size_t(table)].access : nullptr;
        c.flow_arrival = arrival; c.flow_taken = true; c.flow_value = 0.0;
        c.succeeded = true;
        row->execute_stack(c);
        taken = c.flow_taken; value = c.flow_value;
        // A Borrower row leaves what it used up to the table.
        if (borrows && c.succeeded) {
            read(frame, after_);
            for (const auto h : before_) if (std::find(after_.begin(), after_.end(), h) == after_.end()) nodus_tensor_destroy(h);
        }
        return c.succeeded;
    }
    int32_t cable(int32_t row, int32_t port, bool output) const {
        const auto& mine = pins_[size_t(row)][output ? 1 : 0];
        return port >= 0 && size_t(port) < mine.size() ? mine[size_t(port)] : -1;
    }
    static void read(RawStackFrame& frame, std::vector<uint64_t>& out) {
        out.clear();
        nodus::tensors::AbstractTensorHandle t{};
        while (raw_stack_pop_abstract_tensor(frame, t)) out.push_back(t.id);
        for (auto i = out.rbegin(); i != out.rend(); ++i) raw_stack_push_abstract_tensor(frame, {*i});
    }

    struct Pins { std::vector<int32_t> way[2]; std::vector<int32_t>& operator[](int i) { return way[i]; } const std::vector<int32_t>& operator[](int i) const { return way[i]; } };
    const Plan& p_;
    std::vector<ITool*> rows_;
    std::vector<Pins> pins_;
    std::vector<Queue> queues_;
    std::vector<RawStackFrame> frames_;
    struct Held { const Object* of = nullptr; uint8_t* at = nullptr; ToolTableObject access{}; };
    std::vector<Held> objects_;       // never resized after initialize: `access.host` points into it
    std::vector<TableFlow> flows_;    // empty until the first run after the rows are set
    std::vector<int32_t> inputs_;
    std::vector<uint64_t> before_, after_;
    const ToolRowPortAccess* outer_ = nullptr;
};
}  // namespace nodus::fused
