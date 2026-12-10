// law_feed_previous: the previous-sample columns of a stateful table (include/law_feed_tools.h). Its columns are pairs
// (field, of); for each, field[k] = of[k - 1] over the frame, field[0] the value carried from the last frame, which it
// keeps in field[steps]. The row tool's source, in the module library: it builds as its own plugin DLL, and the image
// registers it from it (src/law_feed_tools.cpp). Its settings are its saved state.
#include "law_feed_tools.h"

#include <cstring>
#include <vector>

namespace nodus::gpu {
namespace {
constexpr std::uint32_t kLawFeedPreviousMagic = 0x3150464C;   // "LFP1"
}
bool LawFeedPreviousTool::serialize(OutputArchive& out) const { return law_feed_serialize(out, kLawFeedPreviousMagic, settings_); }
bool LawFeedPreviousTool::deserialize(InputArchive& in) { return law_feed_deserialize(in, kLawFeedPreviousMagic, settings_); }
void LawFeedPreviousTool::initialize(const ToolInitContext& ctx) {
    if (ctx.serialized_path && ctx.serialized_path[0] != '\0') {
        FileInputArchive in(ctx.serialized_path);
        if (in.ok()) deserialize(in);
    }
}
void LawFeedPreviousTool::execute_stack(ToolStackContext& context) {
    context.succeeded = false;
    const auto& s = settings_;
    if (!context.object || !s.valid() || !s.object_mode() || s.columns.size() % 2) return;
    const auto& object = *context.object;
    const std::uint64_t n = s.steps;
    std::vector<std::pair<double*, const double*>> pairs;
    for (std::size_t k = 0; k < s.columns.size(); k += 2) {
        uint64_t field_count = 0, of_count = 0;
        const char *field_storage = nullptr, *of_storage = nullptr;
        auto* field = static_cast<double*>(object.field(object.host, s.columns[k].c_str(), &field_count, &field_storage));
        auto* of = static_cast<const double*>(object.field(object.host, s.columns[k + 1].c_str(), &of_count, &of_storage));
        if (!field || !of || !field_storage || !of_storage || std::strcmp(field_storage, "float64") != 0 ||
            std::strcmp(of_storage, "float64") != 0 || field_count != n + 1 || of_count < n) return;
        pairs.push_back({field, of});
    }
    for (const auto& [field, of] : pairs) {
        const double carry = field[n];
        field[n] = of[n - 1];
        std::memmove(field + 1, of, (n - 1) * sizeof(double));
        field[0] = carry;
    }
    context.succeeded = true;
}
}  // namespace nodus::gpu

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new nodus::gpu::LawFeedPreviousTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* tool) { delete tool; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
