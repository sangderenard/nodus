// A row for tests/row_process_test.cpp: takes a byte tensor, adds one to its first byte where it is and hands it on, and
// makes another of its own that says which process made it and the level and budget its table is set to. A first byte of 250 touches bad memory, 251 never returns,
// 252 ends the tensor and takes the next one, until none waits, and 240 takes as many more as its table may in one run (row_batch.h).
#include "row_batch.h"
#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include <cstring>
#ifdef _WIN32
#include <process.h>
#define getpid _getpid
#else
#include <unistd.h>
#endif

class ApartRow final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "apart_row"; }
    const char* name_cstr() const noexcept override { return "Apart row"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 3; }
    ToolRowPort row_port(int32_t i) const override {
        static const char* names[] = {"given", "same", "made"};
        return {i ? ToolPortKind::Return : ToolPortKind::Argument, i ? 1.f : 0.f, .5f, names[i], 8};
    }
    void execute_stack(ToolStackContext& c) override {
        if (!c.row_ports) return;
        const int first = one(c);
        if (first == 252) while (one(c) == 252) {}
        if (first == 240)
            for (int32_t n = 1, most = nodus::row_batch(*c.row_ports, 1); n < most && one(c) >= 0; ++n) {}
    }
    int one(ToolStackContext& c) {   // the first byte of the tensor it took, -1 with none
        const auto& p = *c.row_ports;
        uint64_t id = 0;
        size_t n = 0;
        if (!p.can_publish(p.host, 1, 1) || !p.consume(p.host, 0, &id, sizeof(id), &n) || n != sizeof(id)) return -1;
        void* data = nullptr;
        uint64_t bytes = 0;
        if (nodus_tensor_map(id, &data, &bytes) != NODUS_OK || !bytes) return -1;
        const int first = *static_cast<uint8_t*>(data);
        if (first == 250) *static_cast<volatile int*>(nullptr) = 1;
        if (first == 252) { nodus_tensor_unmap(id); nodus_tensor_destroy(id); return first; }
        if (first == 251) for (volatile bool forever = true; forever;) {}
        *static_cast<uint8_t*>(data) = uint8_t(first + 1);
        nodus_tensor_unmap(id);
        ++runs_;
        uint64_t count = 0;
        const char* kind = nullptr;
        if (c.object)   // a field its table shares, by name
            if (auto* total = static_cast<int64_t*>(c.object->field(c.object->host, "total", &count, &kind)); total && count == 3 && !std::strcmp(kind, "int64")) total[2] += 10;
        const uint64_t shape[1] = {4};
        const uint64_t made = nodus_tensor_create(NODUS_DTYPE_I64, 1, shape);
        int32_t level = 0, budget = 0;
        if (p.stress) p.stress(p.host, &level, &budget);
        const int64_t say[4] = {getpid(), runs_, level, budget};
        nodus_tensor_write(made, 0, say, sizeof(say));
        if (!p.connected(p.host, 2) || !p.publish(p.host, 2, &made, sizeof(made))) nodus_tensor_destroy(made);
        if (!p.publish(p.host, 1, &id, sizeof(id))) nodus_tensor_destroy(id);
        return first;
    }
    bool serialize(OutputArchive& out) const override { return out.write(&runs_, sizeof(runs_)); }
    bool deserialize(InputArchive& in) override { return in.read(&runs_, sizeof(runs_)); }
private:
    int64_t runs_ = 0;
};
extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new ApartRow(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
