// Exercise the real row, tensor provider, frame and control FIFOs without a graph.
#include "tool_api.h"
#include "edge_tensor_fifo.h"
#include "nodus_headless_abi.h"
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

extern "C" ITool* NODUS_PLUGIN_FACTORY_NAME();
extern "C" void NODUS_PLUGIN_DESTROY_NAME(ITool*);
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "failed line %d: %s\n", __LINE__, #x); std::abort(); } } while (0)

struct Packet {
    NodusRegexRequest header{};
    std::vector<uint8_t> bytes;
    size_t begin;
    Packet(std::string pattern, std::string subject, uint32_t capacity, uint32_t slots)
        : begin(sizeof(header) + pattern.size() + subject.size()) {
        header.version = 1;
        header.flags = NODUS_RE_DEFAULT_FLAGS;
        header.capacity = capacity;
        header.capture_slots = slots;
        header.pattern_bytes = static_cast<uint32_t>(pattern.size());
        header.subject_bytes = static_cast<uint32_t>(subject.size());
        bytes.resize(begin + sizeof(NodusRegexSpan) * capacity * slots, 0xcc);
        std::memcpy(bytes.data() + sizeof(header), pattern.data(), pattern.size());
        std::memcpy(bytes.data() + sizeof(header) + pattern.size(), subject.data(), subject.size());
    }
    void encode() { std::memcpy(bytes.data(), &header, sizeof(header)); }
    void decode() { std::memcpy(&header, bytes.data(), sizeof(header)); }
    void run(uint32_t action = NODUS_RE_FINDITER) {
        encode();
        CHECK(nodus_regex_request(bytes.data(), bytes.size(), action, 0));
        decode();
    }
    void span(size_t i, uint64_t start, uint64_t end) const {
        NodusRegexSpan s{};
        std::memcpy(&s, bytes.data() + begin + i * sizeof(s), sizeof(s));
        CHECK(s.start == start && s.end == end);
    }
};

int main() {
    EdgeTensorFifo controls[2];
    for (auto& edge : controls) {
        edge.configure({1}, 1, 1, sizeof(uint32_t));
        CHECK(edge.subscribe(7, true));
    }
    ToolRowPortAccess ports{};
    ports.host = controls;
    ports.consume = [](void* host, int32_t port, void* out, size_t size, size_t* got) -> int32_t {
        return static_cast<EdgeTensorFifo*>(host)[port].pop(7, out, size, *got);
    };
    auto set = [&](int port, uint32_t value, bool expect_drop = false) {
        bool dropped = false;
        CHECK(controls[port].push(port + 1, 8, &value, sizeof(value), &dropped));
        CHECK(dropped == expect_drop);
    };
    auto* row = NODUS_PLUGIN_FACTORY_NAME();
    CHECK(row->row_port_count() == 2 && row->row_port(0).token_bytes == sizeof(uint32_t));
    std::unique_ptr<RawStackFrame, decltype(&raw_stack_destroy_frame)> owner(
        new RawStackFrame{}, raw_stack_destroy_frame);
    auto& frame = *owner;
    CHECK(raw_stack_init_frame(frame, 128));
    ToolStackContext ctx{};
    ctx.stack.raw = &frame;
    ctx.row_ports = &ports;
    Packet p("(a)?(b*)c", "AC bc", 1, 3);
    p.encode();
    const uint64_t shape[]{p.bytes.size()};
    const uint64_t id = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
    CHECK(id && nodus_tensor_write(id, 0, p.bytes.data(), shape[0]) == int64_t(shape[0]));
    CHECK(raw_stack_push_abstract_tensor(frame, {id}));
    CHECK(raw_stack_push_abstract_tensor(frame, {id}));
    row->execute_stack(ctx);
    CHECK(!ctx.succeeded);
    nodus::tensors::AbstractTensorHandle top{};
    CHECK(raw_stack_pop_abstract_tensor(frame, top) && top.id == id);
    auto execute = [&]() {
        row->execute_stack(ctx);
        CHECK(ctx.succeeded && frame.byte_count == sizeof(top));
        CHECK(raw_stack_peek_abstract_tensor(frame, top) && top.id == id);
        CHECK(nodus_tensor_read(id, 0, p.bytes.data(), shape[0]) == int64_t(shape[0]));
        p.decode();
    };
    set(0, NODUS_RE_FULLMATCH);
    set(0, NODUS_RE_FINDITER, true);
    set(1, NODUS_RE_IGNORECASE);
    execute();
    CHECK(p.header.used == 1 && p.header.status == NODUS_RE_MORE && p.header.groups == 2);
    p.span(0, 0, 2); p.span(1, 0, 1); p.span(2, 1, 1);
    set(0, NODUS_RE_FULLMATCH);
    set(1, 0);
    execute();
    CHECK(p.header.used == 1 && p.header.status == NODUS_RE_DONE);
    p.span(0, 3, 5); p.span(1, UINT64_MAX, UINT64_MAX); p.span(2, 3, 4);
    p.header.next_byte = 0;
    p.encode();
    CHECK(nodus_tensor_write(id, 0, p.bytes.data(), shape[0]) == int64_t(shape[0]));
    execute();
    CHECK(!p.header.used && p.header.effective_action == NODUS_RE_FULLMATCH && !p.header.effective_flags);
    CHECK(raw_stack_pop_abstract_tensor(frame, top));
    nodus_tensor_destroy(id);
    NODUS_PLUGIN_DESTROY_NAME(row);

    Packet empty("|.", "\xc3\xa9", 1, 1);
    empty.run(); empty.span(0, 0, 0); CHECK(empty.header.status == NODUS_RE_MORE);
    empty.run(); empty.span(0, 0, 2); CHECK(empty.header.status == NODUS_RE_MORE);
    empty.run(); empty.span(0, 2, 2); CHECK(empty.header.status == NODUS_RE_DONE);
    Packet boundary(R"(\bfoo\b(?!\.shape))", "foo.shape + foo", 1, 1);
    boundary.header.action = NODUS_RE_SEARCH;
    boundary.run(NODUS_RE_MATCH); boundary.span(0, 12, 15);
    Packet zero("a", "a", 0, 1);
    zero.run(); CHECK(zero.header.status == NODUS_RE_MORE && !zero.header.used);
    Packet bad("(", "a", 1, 1);
    bad.run(); CHECK(bad.header.status == NODUS_RE_BAD_PATTERN && bad.header.error_code);
    Packet narrow("(a)", "a", 1, 1);
    narrow.run(); CHECK(narrow.header.status == NODUS_RE_SHORT_RECORD && !narrow.header.used);
    narrow.header.capacity = UINT32_MAX;
    narrow.header.capture_slots = UINT32_MAX;
    narrow.encode();
    auto original = narrow.bytes;
    CHECK(!nodus_regex_request(narrow.bytes.data(), narrow.bytes.size(), NODUS_RE_SEARCH, 0));
    CHECK(narrow.bytes == original);
    std::puts("regex_row_test passed");
}
