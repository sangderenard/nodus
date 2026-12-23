// Rows for tests/row_replace_test.cpp: one id, built as versions that differ in what they add to their count at each run.
#include "tool_api.h"
#include <cstdint>

#ifndef SWAP_STEP
#define SWAP_STEP 1
#endif
#ifndef SWAP_TAKES
#define SWAP_TAKES 1
#endif
class SwapRow final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "swap_row"; }
    const char* name_cstr() const noexcept override { return "Swap row"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return total_ ? 1 : 0; }   // from its state, as a row's settings give it
    ToolRowPort row_port(int32_t) const override {
#ifdef SWAP_OTHER_PORT
        return {ToolPortKind::Return, 1.f, .5f, "other", 8};
#else
        return {ToolPortKind::Return, 1.f, .5f, "seen", 8};
#endif
    }
    void execute_stack(ToolStackContext&) override {
        total_ += SWAP_STEP;
#ifdef SWAP_FAULT
        *static_cast<volatile int*>(nullptr) = 1;
#endif
#ifdef SWAP_THROW
        throw 1;
#endif
    }
    bool serialize(OutputArchive& out) const override { return out.write(&total_, sizeof(total_)); }
    bool deserialize(InputArchive& in) override { return SWAP_TAKES && in.read(&total_, sizeof(total_)); }
private:
    int64_t total_ = 0;
};
extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new SwapRow(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
