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
namespace {
// Object mode: each column's packet into its field of the table's object. Packets are popped last column first; on a
// refusal every packet popped goes back, in order, and nothing has been written.
bool write_columns(ToolStackContext& context, const LawFeedSettings& s) {
    auto& stack = *context.stack.raw;
    const auto& object = *context.object;
    std::vector<nodus::tensors::AbstractTensorHandle> packets(s.columns.size());
    std::size_t popped = 0;
    std::vector<std::pair<void*, std::uint64_t>> fields(s.columns.size());
    bool ok = true;
    for (std::size_t k = s.columns.size(); ok && k-- > 0;) {
        ok = raw_stack_pop_abstract_tensor(stack, packets[k]);
        if (ok) ++popped;
        uint64_t count = 0;
        const char* storage = nullptr;
        void* field = ok ? object.field(object.host, s.columns[k].c_str(), &count, &storage) : nullptr;
        NodusTensorDesc desc{};
        ok = ok && field && storage && std::strcmp(storage, "float64") == 0 &&
             nodus_tensor_describe(packets[k].id, &desc) == NODUS_OK && desc.dtype == NODUS_DTYPE_F64 &&
             desc.total_bytes == count * sizeof(double);
        if (ok) fields[k] = {field, count * sizeof(double)};
    }
    for (std::size_t k = 0; ok && k < s.columns.size(); ++k)
        ok = nodus_tensor_read(packets[k].id, 0, fields[k].first, fields[k].second) == static_cast<int64_t>(fields[k].second);
    if (!ok) {
        for (std::size_t k = s.columns.size() - popped; k < s.columns.size(); ++k) raw_stack_push_abstract_tensor(stack, packets[k]);
        return false;
    }
    return true;   // a Borrower: the packets go back through the table's returns row
}
}  // namespace

void LawFeedWriteTool::execute_stack(ToolStackContext& context) {
    context.succeeded = false;
    if (!context.stack.raw || !settings_.valid()) return;
    if (settings_.object_mode()) {
        context.succeeded = context.object && write_columns(context, settings_);
        return;
    }
    if (!library_) return;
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
