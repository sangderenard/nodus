// From a developer prompt with nodus_tensor_core.lib on LIB and its DLL on PATH:
// cl /std:c++20 /EHsc /DNOMINMAX /I. /Iinclude tests/structural_review_ports_test.cpp nodus_tensor_core.lib
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house_row_test_ports.h"
#include "module_library/source/tools/structural_review_ports.cpp"
#include <map>

namespace {
struct Field {
    void* data;
    std::uint64_t count;
    const char* type;
};
using Fields = std::map<std::string_view, Field>;

struct Fixture {
    std::int64_t request{1}, completed{1}, sent{}, pose_sent{}, reaction_sent[2]{}, status{};
    std::int64_t received_key{}, received_load{}, key[2]{};
    double load[7]{}, reaction[7]{}, pose[3]{};
    Fields fields{
        {"request_id", {&request, 1, "int64"}},
        {"completed_id", {&completed, 1, "int64"}},
        {"published_id", {&sent, 1, "int64"}},
        {"published_pose_id", {&pose_sent, 1, "int64"}},
        {"published_reaction_id", {reaction_sent, 1, "int64"}},
        {"status", {&status, 1, "int64"}},
        {"received_key", {&received_key, 1, "int64"}},
        {"received_load", {&received_load, 1, "int64"}},
        {"member_key", {key, 2, "int64"}},
        {"load", {load, 7, "float64"}},
        {"reaction", {reaction, 7, "float64"}},
        {"settled_displacement", {pose, 3, "float64"}},
    };
    ToolTableObject table{&fields, nullptr,
        [](void* host, const char* name, std::uint64_t* count, const char** type) -> void* {
            auto& entries = *static_cast<Fields*>(host);
            auto it = entries.find(name);
            if (it == entries.end()) return nullptr;
            *count = it->second.count;
            *type = it->second.type;
            return it->second.data;
        }};
    house_test::Ports ports;
    StructuralReviewPorts row;

    Fixture() {
        const std::vector<std::uint8_t> phase{1};
        MemoryInputArchive input(phase);
        assert(row.deserialize(input));
        ports.available[2] = ports.available[3] = true;
    }

    bool tick() {
        ToolStackContext context{};
        context.object = &table;
        context.row_ports = &ports.access;
        row.execute_stack(context);
        return context.succeeded;
    }

    void drain(int pin) {
        auto token = ports.take<std::uint64_t>(pin);
        assert(token);
        nodus_tensor_destroy(token);
    }

    void empty() const {
        for (const auto& output : ports.outputs) assert(output.empty());
    }
};
}

int main() {
    for (int fault = 0; fault < 3; ++fault) {
        Fixture f;
        if (fault == 0) f.fields.erase("published_reaction_id");
        if (fault == 1) f.fields.at("published_reaction_id").type = "float64";
        if (fault == 2) f.fields.at("published_reaction_id").count = 2;
        for (bool writable : {false, true}) {
            f.ports.available[8] = writable;
            assert(!f.tick());
            f.empty();
            assert(!f.pose_sent && !f.reaction_sent[0] && !f.sent);
        }
    }
    {
        Fixture f;
        assert(f.tick());
        assert(f.pose_sent == 1 && f.reaction_sent[0] == 1 && !f.sent);
        f.drain(3);
        f.drain(2);
        f.empty();
        f.ports.available[8] = true;
        assert(f.tick() && f.sent == 1);
        f.drain(8);
        assert(f.tick());
        f.empty();
    }
    {
        Fixture f;
        f.fields.erase("published_reaction_id");
        f.status = -1;
        f.ports.available[8] = true;
        assert(f.tick() && f.sent == 1 && !f.pose_sent);
        f.drain(8);
        f.empty();
    }
    {
        Fixture f;
        f.fields.erase("published_reaction_id");
        f.ports.access.connected = [](void*, int pin) -> int32_t { return pin != 8; };
        assert(f.tick() && f.sent == 1);
        f.drain(3);
        f.drain(2);
        f.empty();
    }
}
