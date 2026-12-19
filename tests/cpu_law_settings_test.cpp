// The CPU law row's saved settings (include/cpu_fabric_dispatch_tool.h, CFD1): an object-mode row's passthrough pairs
// (an output the law gives as an input unchanged, copied from the input field) read back as they were written, and a
// row saved before passthroughs (version 4) still reads, with none.
#include "cpu_fabric_dispatch_tool.h"
#include "tool_api.h"

#include <cstdio>
#include <cstring>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); ++failures; }
}

nodus::gpu::CpuLawSettings object_law() {
    nodus::gpu::CpuLawSettings law;
    law.id = "test.law.detector";
    law.dll = "no-such-law.dll";   // the settings are read back; the program is not run
    law.entry = "detector";
    law.batch = 1;
    law.steps = 1;
    law.layout = {};
    law.layout.kind = nodus::gpu::CpuLawLayout::Kind::Law;
    law.layout.inputs = {0, 1};
    law.layout.outputs = {2};
    law.columns = {"sense_v", "active_a", "detected_w"};
    return law;
}
}  // namespace

int main() {
    // Every count of passthrough pairs comes back as written.
    for (std::size_t pairs : {0u, 1u, 3u}) {
        auto law = object_law();
        for (std::size_t k = 0; k < pairs; ++k)
            law.passthrough.emplace_back("out_" + std::to_string(k), k == 0 ? "sense_v" : "in_" + std::to_string(k));
        MemoryOutputArchive out;
        check(law.serialize(out), "an object-mode law's settings are written");
        MemoryInputArchive in(out.bytes);
        nodus::gpu::CpuFabricDispatchTool row;
        check(row.deserialize(in), "an object-mode law's settings are read");
        check(row.settings().passthrough == law.passthrough, "the passthrough pairs read back as written");
        check(row.settings().columns == law.columns, "the columns read back as written");
    }
    // A version-4 row: the same bytes without the passthrough count, the version word 4.
    {
        const auto law = object_law();
        MemoryOutputArchive out;
        check(law.serialize(out), "a law's settings are written");
        auto bytes = out.bytes;
        bytes.resize(bytes.size() - sizeof(std::uint64_t));   // the (empty) passthrough count
        const std::uint32_t four = 4;
        std::memcpy(bytes.data() + sizeof(std::uint32_t), &four, sizeof(four));
        MemoryInputArchive in(bytes);
        nodus::gpu::CpuFabricDispatchTool row;
        check(row.deserialize(in), "a version-4 row's settings are read");
        check(row.settings().passthrough.empty() && row.settings().columns == law.columns,
              "a version-4 row has its columns and no passthrough");
    }
    if (failures) return 1;
    std::printf("cpu_law_settings_test: OK\n");
    return 0;
}
