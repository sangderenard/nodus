// A row for tests/fuse_test.cpp: counts its runs in the field "seen" of its table's object, and where the class has a
// field "done", sets it when the count is a multiple of three. What is on the stack is left as it is.
#include "tool_api.h"

#include <cmath>

class CountSeen final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "count_seen"; }
    const char* name_cstr() const noexcept override { return "Count seen"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    ToolTensorRole tensor_role() const override { return ToolTensorRole::Borrower; }
    void execute_stack(ToolStackContext& c) override {
        c.succeeded = true;
        if (!c.object || !c.object->field) return;
        uint64_t n = 0;
        const char* storage = nullptr;
        auto* seen = static_cast<double*>(c.object->field(c.object->host, "seen", &n, &storage));
        if (!seen || !n) return;
        *seen += 1.0;
        if (auto* done = static_cast<double*>(c.object->field(c.object->host, "done", &n, &storage))) *done = std::fmod(*seen, 3.0) == 0.0 ? 1.0 : 0.0;
    }
};
extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new CountSeen(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
