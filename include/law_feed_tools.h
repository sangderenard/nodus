#pragma once
// The feed rows around a CPU law row (cpu_fabric_dispatch_tool.h) on the tensor state library. Sources:
// module_library/source/tools/law_feed_write.cpp and module_library/source/tools/law_feed_read.cpp.
//
//   feed write   Argument: an F64 packet of feeds.size() * steps * batch values (any shape), feed after feed. Each
//                feed's steps * batch values are written in place into (card, base + feed) through a writable CPU
//                loan. Return: the law row's work token U64[4] {card, base, batch, packet number}.
//   feed read    Argument: the law row's receipt U64[9] (status 0, this base, batch and steps). Each feed's
//                steps * batch values are read from (card, base + feed) through a CPU loan. Return: F64
//                [feeds.size(), steps * batch].
// A refused argument (wrong dtype, size, receipt, or a loan refused) is put back on the stack and the row fails.
// Settings are the row's saved state (serialize / deserialize): id, card, base, batch, steps, feeds.
#include "tensor_state_library_tool.h"
#include "tool_registry.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace nodus::gpu {
struct LawFeedSettings {
    std::string id;
    std::uint64_t card = 0, base = 0, batch = 0;
    std::uint32_t steps = 1;
    std::vector<std::uint32_t> feeds;
    bool valid() const {
        return !id.empty() && card && base && batch && steps && steps <= 4096 && !feeds.empty() && feeds.size() <= 4096;
    }
};
// Saved state shared by both rows: magic, version 1, id, card, base, batch, steps, feeds.
inline bool law_feed_serialize(OutputArchive& out, std::uint32_t magic, const LawFeedSettings& s) {
    auto u32 = [&](std::uint32_t v) { return out.write(&v, sizeof(v)); };
    auto u64 = [&](std::uint64_t v) { return out.write(&v, sizeof(v)); };
    if (!(u32(magic) && u32(1) && u32(static_cast<std::uint32_t>(s.id.size())) && (s.id.empty() || out.write(s.id.data(), s.id.size())) &&
          u64(s.card) && u64(s.base) && u64(s.batch) && u64(s.steps) && u64(s.feeds.size())))
        return false;
    for (const auto f : s.feeds) if (!u64(f)) return false;
    return true;
}
inline bool law_feed_deserialize(InputArchive& in, std::uint32_t magic, LawFeedSettings& s) {
    auto u32 = [&](std::uint32_t& v) { return in.read(&v, sizeof(v)); };
    auto u64 = [&](std::uint64_t& v) { return in.read(&v, sizeof(v)); };
    std::uint32_t m = 0, version = 0, n = 0;
    LawFeedSettings r;
    std::uint64_t steps = 0, count = 0;
    if (!u32(m) || !u32(version) || m != magic || version != 1 || !u32(n) || n > 4096) return false;
    r.id.resize(n);
    if ((n && !in.read(r.id.data(), n)) || !u64(r.card) || !u64(r.base) || !u64(r.batch) || !u64(steps) || steps > 4096 ||
        !u64(count) || count > 4096) return false;
    r.steps = static_cast<std::uint32_t>(steps);
    for (std::uint64_t i = 0; i < count; ++i) {
        std::uint64_t f = 0;
        if (!u64(f) || f > 0xFFFFFFFFull) return false;
        r.feeds.push_back(static_cast<std::uint32_t>(f));
    }
    if (!r.valid()) return false;
    s = std::move(r);
    return true;
}

class LawFeedWriteTool final : public ITool {
public:
    LawFeedWriteTool() = default;             // no library: the row refuses until a host gives it one
    LawFeedWriteTool(TensorStateLibraryTool& library, LawFeedSettings settings) : library_(&library), settings_(std::move(settings)) {}
    const LawFeedSettings& settings() const noexcept { return settings_; }
    bool serialize(OutputArchive& out) const override;
    bool deserialize(InputArchive& in) override;
    const char* id_cstr() const noexcept override { return settings_.id.empty() ? "nodus.law.feed.write" : settings_.id.c_str(); }
    const char* name_cstr() const noexcept override { return "Law feed write"; }
    ToolCaps caps() const override { return ToolCaps::None; }
    int32_t port_count() const override { return 2; }
    ToolPortSpec port_spec(int32_t index) const override {
        if (index == 0) return {ToolPortKind::Argument, 1};
        if (index == 1) return {ToolPortKind::Return, 1};
        return {};
    }
    void initialize(const ToolInitContext&) override;
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    void execute_stack(ToolStackContext&) override;
    ToolTensorRole tensor_role() const override { return ToolTensorRole::Borrower; }   // reads its packet, never frees it
    // Its output comes from the mint on its own port "blank" when one of the right size is lent (mint_blank.h).
    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t index) const override {
        return index == 0 ? ToolRowPort{ToolPortKind::Argument, 0.0f, 0.5f, "blank", 8} : ToolRowPort{};
    }
private:
    TensorStateLibraryTool* library_ = nullptr;
    LawFeedSettings settings_;
    std::uint64_t packets_ = 0;
};

class LawFeedReadTool final : public ITool {
public:
    LawFeedReadTool() = default;              // no library: the row refuses until a host gives it one
    LawFeedReadTool(TensorStateLibraryTool& library, LawFeedSettings settings) : library_(&library), settings_(std::move(settings)) {}
    const LawFeedSettings& settings() const noexcept { return settings_; }
    bool serialize(OutputArchive& out) const override;
    bool deserialize(InputArchive& in) override;
    const char* id_cstr() const noexcept override { return settings_.id.empty() ? "nodus.law.feed.read" : settings_.id.c_str(); }
    const char* name_cstr() const noexcept override { return "Law feed read"; }
    ToolCaps caps() const override { return ToolCaps::None; }
    int32_t port_count() const override { return 2; }
    ToolPortSpec port_spec(int32_t index) const override {
        if (index == 0) return {ToolPortKind::Argument, 1};
        if (index == 1) return {ToolPortKind::Return, 1};
        return {};
    }
    void initialize(const ToolInitContext&) override;
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    void execute_stack(ToolStackContext&) override;
    ToolTensorRole tensor_role() const override { return ToolTensorRole::Borrower; }   // reads its receipt, never frees it
    // Its output comes from the mint on its own port "blank" when one of the right size is lent (mint_blank.h).
    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t index) const override {
        return index == 0 ? ToolRowPort{ToolPortKind::Argument, 0.0f, 0.5f, "blank", 8} : ToolRowPort{};
    }
private:
    TensorStateLibraryTool* library_ = nullptr;
    LawFeedSettings settings_;
};

bool register_law_feed_write(ToolRegistry& registry, TensorStateLibraryTool& library, const LawFeedSettings& settings);
bool register_law_feed_read(ToolRegistry& registry, TensorStateLibraryTool& library, const LawFeedSettings& settings);
}  // namespace nodus::gpu
