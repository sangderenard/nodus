// A whole stack as one value (include/stack_pack.h; rows stack_pack and stack_unpack).
//
// Unit: stacks of mixed value types and of different sizes pack into one tensor and unpack to the same bytes, types and
// order, onto an empty stack and on top of one that holds items; an empty stack packs nothing; a tensor that is not a
// packed stack, a truncated one and one too large for the stack are refused and leave the stack as it was.
// Tables: a sender table Input(3) | stack_pack | Output(1) and a receiver Input(1) | stack_unpack | Output(3), the
// sender's Output joined to the receiver's Input by one tensor edge. Each tick three tensors go in at the sender; the
// three come out at the receiver in stack order, top first, the same handles, and no tensor is left alive.
// Usage: stack_pack_test <work dir>
#include "stack_pack.h"
#include "headless_rows.h"
#include "nodus_headless_abi.h"

#include <cstdio>
#include <ctime>
#include <filesystem>
#include <string>
#include <vector>

namespace {
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

int live_tensors(uint64_t limit = 1u << 16) {
    int n = 0;
    for (uint64_t id = 1; id <= limit; ++id) {
        NodusTensorDesc d{};
        if (nodus_tensor_describe(id, &d) == NODUS_OK) ++n;
    }
    return n;
}

struct Frame {
    RawStackFrame f{};
    explicit Frame(size_t bytes = 4096) { raw_stack_init_frame(f, bytes); }
    ~Frame() { raw_stack_free_mask(f); if (f.backend) gp_mem_backend_release(f.backend); }
    std::vector<uint8_t> bytes() const { std::vector<uint8_t> b; nodus::stack_pack::frame_bytes(f, b); return b; }
    std::vector<ValueTypeId> types() const { return {f.types_per_byte, f.types_per_byte + f.byte_count}; }
};

ValueTypeId vt(ValueTypeBuiltin b) { return ValueTypeRegistry::global().builtin(b); }

// A stack of `n` items of mixed types: float32, uint64, float64, int8, an AbstractTensor handle, in turn.
void fill(Frame& s, int n, uint64_t tensor) {
    for (int k = 0; k < n; ++k) {
        switch (k % 5) {
            case 0: { const float v = 1.5f * k; raw_stack_push_typed(s.f, &v, vt(VT_FLOAT32)); break; }
            case 1: { const uint64_t v = 0x1000000000ull + k; raw_stack_push_typed(s.f, &v, vt(VT_UINT64)); break; }
            case 2: { const double v = -0.25 * k; raw_stack_push_typed(s.f, &v, vt(VT_FLOAT64)); break; }
            case 3: { const int8_t v = static_cast<int8_t>(-k); raw_stack_push_typed(s.f, &v, vt(VT_INT8)); break; }
            default: raw_stack_push_abstract_tensor(s.f, {tensor}); break;
        }
    }
}

void unit_cases() {
    const int live_before = live_tensors();
    const uint64_t shape[1] = {4};
    const uint64_t carried = nodus_tensor_create(NODUS_DTYPE_F32, 1, shape);
    for (int n : {1, 2, 5, 17, 200}) {
        Frame source, onto, below;
        fill(source, n, carried);
        const auto bytes = source.bytes();
        const auto types = source.types();
        uint64_t packed = 0;
        std::string why;
        CHECK(nodus::stack_pack::pack(source.f, packed, why) && packed && source.f.byte_count == 0);
        CHECK(nodus::stack_pack::is_packed(packed));
        // Onto an empty stack: the same bytes and types, in order.
        CHECK(nodus::stack_pack::unpack(onto.f, packed, why) && onto.bytes() == bytes && onto.types() == types);
        // On top of a stack that holds items: they stay under it.
        const uint32_t mark = 0xC0FFEEu;
        raw_stack_push_typed(below.f, &mark, vt(VT_UINT32));
        CHECK(nodus::stack_pack::unpack(below.f, packed, why));
        auto with = below.bytes();
        auto with_types = below.types();
        CHECK(with.size() == 4 + bytes.size() && std::vector<uint8_t>(with.begin() + 4, with.end()) == bytes &&
              std::vector<ValueTypeId>(with_types.begin() + 4, with_types.end()) == types &&
              with_types[0] == vt(VT_UINT32));
        nodus_tensor_destroy(packed);
    }
    {
        Frame empty;
        uint64_t packed = 0;
        std::string why;
        CHECK(!nodus::stack_pack::pack(empty.f, packed, why) && why.empty() && !packed);   // nothing leaves
    }
    {
        // Refusals leave the stack as it was.
        Frame source, small(16), target;
        fill(source, 9, carried);
        uint64_t packed = 0;
        std::string why;
        CHECK(nodus::stack_pack::pack(source.f, packed, why));
        const uint32_t mark = 7;
        raw_stack_push_typed(small.f, &mark, vt(VT_UINT32));
        CHECK(!nodus::stack_pack::unpack(small.f, packed, why) && small.f.byte_count == 4);   // no room
        NodusTensorDesc d{};
        nodus_tensor_describe(packed, &d);
        const uint64_t cut_shape[1] = {d.shape[0] - 3};
        const uint64_t cut = nodus_tensor_create(NODUS_DTYPE_U8, 1, cut_shape);
        std::vector<uint8_t> head(static_cast<size_t>(cut_shape[0]));
        nodus_tensor_read(packed, 0, head.data(), head.size());
        nodus_tensor_write(cut, 0, head.data(), head.size());
        CHECK(nodus::stack_pack::is_packed(cut) && !nodus::stack_pack::unpack(target.f, cut, why) &&
              target.f.byte_count == 0);   // truncated
        CHECK(!nodus::stack_pack::is_packed(carried) && !nodus::stack_pack::unpack(target.f, carried, why));   // not one
        nodus_tensor_destroy(cut);
        nodus_tensor_destroy(packed);
    }
    nodus_tensor_destroy(carried);
    CHECK(live_tensors() == live_before);
}

void table_case(const char* pack_id, const char* unpack_id) {
    NodusHeadlessGraph* g = nodus_headless_create();
    nodus_headless_set_scheduler_mode(g, 1);
    NodusHeadlessFifoConfig tensors{8, 8, 0, nodus_headless_abstract_tensor_type_id(), 2, 16, 0};
    auto table = [&](const char* label, int x, std::vector<GP_CanvasModuleRowDesc> rows) {
        GP_CanvasModuleDesc desc{};
        desc.x = x; desc.w = 420; desc.h = 320;
        std::snprintf(desc.label, sizeof(desc.label), "%s", label);
        const int m = nodus_headless_add_module(g, &desc);
        CHECK(m >= 0 && nodus_headless_set_module_rows(g, m, rows.data(), static_cast<int32_t>(rows.size())) &&
              nodus_headless_set_module_stack_contract(g, m, 1));
        return m;
    };
    const int sender = table("sender", 0, {{0, 0, 3, 0, nullptr}, {1, 0, 0, 1, pack_id}, {2, 0, 1, 0, nullptr}});
    const int receiver = table("receiver", 500, {{0, 0, 1, 0, nullptr}, {1, 0, 0, 1, unpack_id}, {2, 0, 3, 0, nullptr}});
    GP_CanvasEdgeDesc e{sender, 3, receiver, 0};   // sender's Output (contact in_count + 0) to receiver's Input
    const int edge = nodus_headless_add_edge(g, &e, 0);
    CHECK(edge >= 0 && nodus_headless_configure_edge_fifo(g, edge, &tensors));
    const char* ins[3] = {"a", "b", "c"};
    const char* outs[3] = {"x", "y", "z"};
    for (int k = 0; k < 3; ++k) {
        CHECK(nodus_headless_declare_input_port_ex(g, ins[k], sender, k, &tensors));
        CHECK(nodus_headless_declare_output_port_ex(g, outs[k], receiver, 1 + k, &tensors, 0));
    }
    const int live_before = live_tensors();
    const uint64_t shape[1] = {3};
    int rounds = 0, whole = 0;
    std::vector<std::vector<uint64_t>> sent;
    for (int tick = 0; tick < 40; ++tick) {
        if (tick < 20) {
            std::vector<uint64_t> three;
            for (int k = 0; k < 3; ++k) {
                three.push_back(nodus_tensor_create(NODUS_DTYPE_F32, 1, shape));
                CHECK(nodus_headless_push_token(g, ins[k], &three.back(), sizeof(uint64_t)));
            }
            sent.push_back(three);
        }
        nodus_headless_step(g, 1.0 / 60.0);
        for (;;) {
            uint64_t got[3] = {};
            size_t written = 0;
            if (!nodus_headless_pull_token(g, outs[0], &got[0], sizeof(uint64_t), &written) || written != sizeof(uint64_t))
                break;
            const bool rest = nodus_headless_pull_token(g, outs[1], &got[1], sizeof(uint64_t), &written) &&
                              nodus_headless_pull_token(g, outs[2], &got[2], sizeof(uint64_t), &written);
            // The Output row takes the top first: x gets what came in last (c), z what came in first (a).
            if (rest && rounds < static_cast<int>(sent.size()) && got[0] == sent[rounds][2] && got[1] == sent[rounds][1] &&
                got[2] == sent[rounds][0]) ++whole;
            for (uint64_t id : got) if (id) nodus_tensor_destroy(id);
            ++rounds;
        }
    }
    std::printf("tables: %d of %zu stacks crossed whole, in order\n", whole, sent.size());
    CHECK(whole == static_cast<int>(sent.size()) && rounds == static_cast<int>(sent.size()));
    CHECK(live_tensors() == live_before);   // every packed stack was destroyed after unpacking
    nodus_headless_destroy(g);
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: stack_pack_test <work dir>\n"); return 2; }
    unit_cases();
    const auto lib = std::filesystem::path(argv[1]) / ("stack_pack_test_rows_" + std::to_string(std::time(nullptr)));
    const std::string pack_id = headless_rows::build_named("stack_pack", lib), unpack_id = headless_rows::build_named("stack_unpack", lib);
    CHECK(!pack_id.empty() && !unpack_id.empty());
    if (!pack_id.empty() && !unpack_id.empty()) table_case(pack_id.c_str(), unpack_id.c_str());
    std::printf("%d failures\n", failures);
    return failures ? 1 : 0;
}
