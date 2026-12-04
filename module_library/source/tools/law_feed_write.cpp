// law_feed_write: an F64 sample packet written in place into a CPU law row's library feeds, answered by the law row's
// work token (include/law_feed_tools.h). The row tool's source, in the module library: it builds as its own plugin
// DLL, and the image registers it from it (src/law_feed_tools.cpp). Its settings are its saved state; a row with no
// library refuses.
#include "law_feed_tools.h"
#include "mint_blank.h"

#include <array>
#include <cstring>
#include <utility>

namespace nodus::gpu {
namespace {
constexpr std::uint32_t kLawFeedWriteMagic = 0x3157464C;   // "LFW1"
}
bool LawFeedWriteTool::serialize(OutputArchive& out) const { return law_feed_serialize(out, kLawFeedWriteMagic, settings_); }
bool LawFeedWriteTool::deserialize(InputArchive& in) { return law_feed_deserialize(in, kLawFeedWriteMagic, settings_); }
void LawFeedWriteTool::initialize(const ToolInitContext& ctx) {
    if (ctx.serialized_path && ctx.serialized_path[0] != '\0') {
        FileInputArchive in(ctx.serialized_path);
        if (in.ok()) deserialize(in);
    }
}
void LawFeedWriteTool::execute_stack(ToolStackContext& context) {
    context.succeeded = false;
    if (!context.stack.raw || !library_ || !settings_.valid()) return;
    auto& stack = *context.stack.raw;
    nodus::tensors::AbstractTensorHandle packet{};
    if (!raw_stack_pop_abstract_tensor(stack, packet)) return;
    const auto& s = settings_;
    const std::uint64_t count = std::uint64_t(s.steps) * s.batch, bytes = count * sizeof(double);
    NodusTensorDesc desc{};
    bool ok = nodus_tensor_describe(packet.id, &desc) == NODUS_OK && desc.dtype == NODUS_DTYPE_F64 &&
              desc.total_bytes == bytes * s.feeds.size();
    for (std::size_t j = 0; ok && j < s.feeds.size(); ++j) {
        auto loan = library_->borrow_cpu(s.card, s.base + s.feeds[j], true);
        ok = loan && loan.bytes() >= bytes &&
             nodus_tensor_read(packet.id, j * bytes, loan.data(), bytes) == static_cast<int64_t>(bytes);
    }
    std::uint64_t token = 0;
    if (ok) {
        const std::uint64_t shape[1] = {4};
        const std::array<std::uint64_t, 4> work{s.card, s.base, s.batch, ++packets_};
        token = nodus::mint_blank_or_create(context, 0, NODUS_DTYPE_U64, 1, shape);
        ok = token && nodus_tensor_write(token, 0, work.data(), sizeof(work)) == sizeof(work) &&
             raw_stack_push_abstract_tensor(stack, {token});
    }
    if (!ok) {
        if (token) nodus_tensor_destroy(token);
        raw_stack_push_abstract_tensor(stack, packet);
        return;
    }
    context.succeeded = true;   // a Borrower: the packet goes back through the table's returns row
}
}  // namespace nodus::gpu

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new nodus::gpu::LawFeedWriteTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* tool) { delete tool; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
