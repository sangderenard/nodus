// Rows for tests/row_travel_test.cpp, one a build: work on the stack's one tensor of doubles.
//   CHAIN_KIND 0 widen: 16 times as many values   1 heavy: a costly function of each   2 narrow: the means of each 16
//   3 odd: its first value is how often it has run, so two copies of it never agree
// chain_widen.cpp, chain_heavy.cpp, chain_narrow.cpp and chain_odd.cpp are the sources built from it.
#include "tool_api.h"
#include "value_types.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include <cmath>
#include <vector>
class ChainRow final : public ITool {
public:
    const char* id_cstr() const noexcept override { return CHAIN_NAME; }
    const char* name_cstr() const noexcept override { return CHAIN_NAME; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    void execute_stack(ToolStackContext& c) override {
        nodus::tensors::AbstractTensorHandle t{};
        NodusTensorDesc d{};
        if (!c.stack.raw || !raw_stack_pop_abstract_tensor(*c.stack.raw, t) || nodus_tensor_describe(t.id, &d) != NODUS_OK) { c.succeeded = false; return; }
        std::vector<double> in(size_t(d.total_bytes) / 8), out;
        nodus_tensor_read(t.id, 0, in.data(), in.size() * 8);
        nodus_tensor_destroy(t.id);
#if CHAIN_KIND == 0
        for (const double v : in) for (int k = 0; k < 16; ++k) out.push_back(v + k * .01);
#elif CHAIN_KIND == 1
        for (double v : in) { for (int k = 0; k < 60; ++k) v = std::sin(v) + 1.01 * std::cos(.5 * v); out.push_back(v); }
#elif CHAIN_KIND == 3
        static int runs = 0;
        out = in; out[0] = ++runs;
#else
        for (size_t i = 0; i + 16 <= in.size(); i += 16) { double s = 0; for (int k = 0; k < 16; ++k) s += in[i + k]; out.push_back(s / 16); }
#endif
        const uint64_t shape[1] = {out.size()};
        t.id = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
        nodus_tensor_write(t.id, 0, out.data(), out.size() * 8);
        raw_stack_push_abstract_tensor(*c.stack.raw, t);
    }
};
extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new ChainRow(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
