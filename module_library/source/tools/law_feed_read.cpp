// law_feed_read: a CPU law row's receipt answered by its output feeds as one F64 packet, read in place from the
// library (include/law_feed_tools.h). The row tool's source, in the module library: it builds as its own plugin DLL,
// and the image registers it from it (src/law_feed_tools.cpp). Its settings are its saved state; a row with no
// library refuses.
#include "law_feed_tools.h"
#include "mint_blank.h"

#include <array>
#include <cstring>
#include <utility>

namespace nodus::gpu {
namespace {
constexpr std::uint32_t kLawFeedReadMagic = 0x3152464C;   // "LFR1"
}
bool LawFeedReadTool::serialize(OutputArchive& out) const { return law_feed_serialize(out, kLawFeedReadMagic, settings_); }
bool LawFeedReadTool::deserialize(InputArchive& in) { return law_feed_deserialize(in, kLawFeedReadMagic, settings_); }
void LawFeedReadTool::initialize(const ToolInitContext& ctx) {
    if (ctx.serialized_path && ctx.serialized_path[0] != '\0') {
        FileInputArchive in(ctx.serialized_path);
        if (in.ok()) deserialize(in);
    }
}
namespace {
// Object mode: one F64 packet per column from its field of the table's object, columns[0] pushed first. On a refusal
// the packets made are destroyed and the stack is as it was.
bool read_columns(ToolStackContext& context, const LawFeedSettings& s) {
    auto& stack = *context.stack.raw;
    const auto& object = *context.object;
    std::vector<std::uint64_t> packets;
    bool ok = true;
    for (std::size_t k = 0; ok && k < s.columns.size(); ++k) {
        uint64_t count = 0;
        const char* storage = nullptr;
        const void* field = object.field(object.host, s.columns[k].c_str(), &count, &storage);
        ok = field && storage && std::strcmp(storage, "float64") == 0;
        const std::uint64_t shape[1] = {count};
        const std::uint64_t packet = ok ? nodus::mint_blank_or_create(context, 0, NODUS_DTYPE_F64, 1, shape) : 0;
        ok = ok && packet && nodus_tensor_write(packet, 0, field, count * sizeof(double)) == static_cast<int64_t>(count * sizeof(double));
        if (packet) packets.push_back(packet);
    }
    std::size_t pushed = 0;
    // The last column first, so columns[0] is on top: a table's Output rows take them in column order, as its Input
    // rows give feed write its packets in column order.
    for (; ok && pushed < packets.size(); ++pushed)
        ok = raw_stack_push_abstract_tensor(stack, {packets[packets.size() - 1 - pushed]});
    if (!ok) {
        for (std::size_t k = 0; k < pushed; ++k) {
            nodus::tensors::AbstractTensorHandle back{};
            raw_stack_pop_abstract_tensor(stack, back);
        }
        for (const auto p : packets) nodus_tensor_destroy(p);
        return false;
    }
    return true;
}
}  // namespace

void LawFeedReadTool::execute_stack(ToolStackContext& context) {
    context.succeeded = false;
    if (!context.stack.raw || !settings_.valid()) return;
    if (settings_.object_mode()) {
        context.succeeded = context.object && read_columns(context, settings_);
        return;
    }
    if (!library_) return;
    auto& stack = *context.stack.raw;
    nodus::tensors::AbstractTensorHandle receipt{};
    if (!raw_stack_pop_abstract_tensor(stack, receipt)) return;
    const auto& s = settings_;
    const std::uint64_t count = std::uint64_t(s.steps) * s.batch, bytes = count * sizeof(double);
    std::array<std::uint64_t, 9> r{};
    NodusTensorDesc desc{};
    bool ok = nodus_tensor_describe(receipt.id, &desc) == NODUS_OK && desc.dtype == NODUS_DTYPE_U64 && desc.rank == 1 &&
              desc.shape[0] == r.size() && nodus_tensor_read(receipt.id, 0, r.data(), sizeof(r)) == sizeof(r) &&
              r[0] == 0 && r[2] == s.batch && r[5] == s.base && r[8] == s.steps;
    const std::uint64_t shape[2] = {s.feeds.size(), count};
    std::uint64_t packet = ok ? nodus::mint_blank_or_create(context, 0, NODUS_DTYPE_F64, 2, shape) : 0;
    ok = ok && packet;
    for (std::size_t j = 0; ok && j < s.feeds.size(); ++j) {
        auto loan = library_->borrow_cpu(s.card, s.base + s.feeds[j], false);
        ok = loan && loan.bytes() >= bytes &&
             nodus_tensor_write(packet, j * bytes, loan.data(), bytes) == static_cast<int64_t>(bytes);
    }
    ok = ok && raw_stack_push_abstract_tensor(stack, {packet});
    if (!ok) {
        if (packet) nodus_tensor_destroy(packet);
        raw_stack_push_abstract_tensor(stack, receipt);
        return;
    }
    context.succeeded = true;   // a Borrower: the receipt goes back through the table's returns row
}
}  // namespace nodus::gpu

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new nodus::gpu::LawFeedReadTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* tool) { delete tool; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
