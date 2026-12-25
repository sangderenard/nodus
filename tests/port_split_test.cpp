// port_split: every cabled output has every packet, at its own reader's pace; tensors are copied; `newest` holds one.
#include "../module_library/source/tools/port_split.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "common/tensors/abstraction/tensor_abi.h"
#include "house_row_test_ports.h"
#include <memory>

extern "C" ITool* NODUS_PLUGIN_FACTORY_NAME();
static std::unique_ptr<ITool> row(PortSplitSettings s) {
    std::unique_ptr<ITool> made(NODUS_PLUGIN_FACTORY_NAME());
    MemoryOutputArchive saved;
    assert(s.serialize(saved));
    MemoryInputArchive in(saved.bytes);
    assert(made->deserialize(in));
    return made;
}
static std::uint64_t tensor(std::uint8_t v) {
    const std::uint64_t shape[1]{3};
    const auto t = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
    const std::uint8_t b[3]{v, v, v};
    nodus_tensor_write(t, 0, b, 3);
    return t;
}
static int value(std::uint64_t t) {
    std::uint8_t b[3]{};
    assert(nodus_tensor_read(t, 0, b, 3) == 3);
    nodus_tensor_destroy(t);
    return b[0];
}
int main() {
    {
        house_test::Ports p;
        auto r = row({4, 3, 0, 0});
        assert(r->row_port_count() == 4 && r->row_port(2).token_bytes == 4);
        p.available[1] = p.available[3] = true;               // the second reader is behind
        for (std::int32_t i = 1; i <= 3; ++i) p.send(0, i);
        p.run(*r);
        for (std::int32_t i = 1; i <= 3; ++i) assert(p.take<std::int32_t>(1) == i && p.take<std::int32_t>(3) == i);
        assert(p.outputs[2].empty());
        p.available[2] = true;
        p.run(*r);
        for (std::int32_t i = 1; i <= 3; ++i) assert(p.take<std::int32_t>(2) == i);
    }
    {
        house_test::Ports p;
        auto r = row({8, 2, 1, 1});
        p.available[1] = true;
        p.send(0, tensor(5)); p.run(*r);
        p.send(0, tensor(6)); p.run(*r);
        const auto a = p.take<std::uint64_t>(1), b = p.take<std::uint64_t>(1);
        p.available[2] = true;
        p.run(*r);
        const auto c = p.take<std::uint64_t>(2);
        assert(p.outputs[2].empty() && c != a && c != b);     // only the newest, and its own copy
        assert(value(a) == 5 && value(b) == 6 && value(c) == 6);
    }
    std::puts("port split ok");
}
