// mint_learner: the canvas mint's learner (include/canvas_mint.h; owner, 2026-12-04: "we'd let inference shape
// behaviors of this system, and we'd make the dynamic canvas operator hooks tied into the ui action that we need to
// perform live optimization").
//
// It sits in the canvas mint's nested canvas, at the end of the class tables' gate chain: what reaches it on "unknown"
// is a returned tensor whose size no mint row keeps. For each new size it asks its canvas, through the canvas's hook
// port (include/canvas_hook.h), to push a tensor_mint row of that size, with its class's defaults, onto that class's
// table -- the same Plugin-menu action a person would take. It holds the tensors of that size meanwhile (at most the
// class's depth; more are destroyed), and when the canvas answers that the row is there it hands them on, on
// "passed", back to the first gate, where the new row keeps them. A size the canvas refused is not asked for again;
// its tensors are destroyed, as the last gate's trash would have done.
//
// Ports: 0 "unknown" (Argument: tensors), 1 "hooks" (Return: requests, to the hook port), 2 "results" (Argument: the
// hook port's results), 3 "passed" (Return: tensors, to the first gate's "returned").
// Saved state "MLN1" v1: u32 magic, u32 version, i32 the class tables (canvas_mint.h kSizeClassCount), u32 the mint
// plugin id's length, the id. The canvas mint sets it when it adds the learner; requests in flight are not saved.
#include "tool_api.h"
#include "canvas_hook.h"
#include "canvas_mint.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

using nodus::canvas_mint::kSizeClassCount;
constexpr uint32_t kLearnerMagic = 0x314E4C4Du;   // "MLN1"
constexpr int32_t kUnknownPort = 0, kHooksPort = 1, kResultsPort = 2, kPassedPort = 3;
using SizeKey = std::array<uint64_t, 6>;          // dtype, rank, shape[4]

class MintLearnerTool final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "mint_learner"; }
    const char* name_cstr() const noexcept override { return "Mint learner"; }
    ToolCaps caps() const override { return static_cast<ToolCaps>(0); }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {
        for (auto& [key, held] : held_)
            for (uint64_t id : held) nodus_tensor_destroy(id);
        held_.clear();
        for (uint64_t id : outbox_) nodus_tensor_destroy(id);
        outbox_.clear();
    }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}

    bool serialize(OutputArchive& out) const override {
        const uint32_t head[2] = {kLearnerMagic, 1};
        const uint32_t id_bytes = static_cast<uint32_t>(mint_id_.size());
        return out.write(head, sizeof(head)) && out.write(tables_.data(), sizeof(int32_t) * tables_.size()) &&
               out.write(&id_bytes, sizeof(id_bytes)) && (mint_id_.empty() || out.write(mint_id_.data(), id_bytes));
    }
    bool deserialize(InputArchive& in) override {
        uint32_t head[2] = {};
        std::array<int32_t, kSizeClassCount> tables{};
        uint32_t id_bytes = 0;
        if (!in.read(head, sizeof(head)) || head[0] != kLearnerMagic || head[1] != 1 ||
            !in.read(tables.data(), sizeof(int32_t) * tables.size()) || !in.read(&id_bytes, sizeof(id_bytes)) ||
            id_bytes == 0 || id_bytes > 1024)
            return false;
        std::string id(id_bytes, '\0');
        if (!in.read(id.data(), id_bytes)) return false;
        tables_ = tables;
        mint_id_ = std::move(id);
        return true;
    }

    int32_t row_port_count() const override { return 4; }
    ToolRowPort row_port(int32_t idx) const override {
        switch (idx) {
        case kUnknownPort: return ToolRowPort{ToolPortKind::Argument, 0.0f, 0.3f, "unknown", 8};
        case kHooksPort: return ToolRowPort{ToolPortKind::Return, 1.0f, 0.3f, "hooks", 8};
        case kResultsPort: return ToolRowPort{ToolPortKind::Argument, 0.0f, 0.7f, "results", 8};
        case kPassedPort: return ToolRowPort{ToolPortKind::Return, 1.0f, 0.7f, "passed", 8};
        default: return ToolRowPort{};
        }
    }

    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        const ToolRowPortAccess* rp = ctx.row_ports;
        if (!rp || !rp->consume || !rp->publish) return;

        // The canvas's answers: a size whose row is there is known; its held tensors go back to the first gate.
        for (;;) {
            uint64_t handle = 0;
            size_t got = 0;
            if (!rp->consume(rp->host, kResultsPort, &handle, sizeof(handle), &got) || got != sizeof(handle)) break;
            nodus::canvas_hook::Result r{};
            const bool whole = handle && nodus_tensor_read(handle, 0, &r, sizeof(r)) == static_cast<int64_t>(sizeof(r)) &&
                               r.magic == nodus::canvas_hook::kResultMagic;
            if (handle) nodus_tensor_destroy(handle);
            if (!whole) continue;
            auto it = pending_.find(r.tag);
            if (it == pending_.end()) continue;
            const SizeKey key = it->second;
            pending_.erase(it);
            if (r.status == 1) {
                known_.insert(key);
            } else {
                refused_.insert(key);
                std::fprintf(stderr, "[mint learner] the canvas refused a mint row for a size; its tensors are destroyed\n");
                for (uint64_t id : held_[key]) nodus_tensor_destroy(id);
                held_.erase(key);
            }
        }

        // What no mint row kept: held until its size has a row, destroyed if the canvas refused one.
        for (;;) {
            uint64_t id = 0;
            size_t got = 0;
            if (!rp->consume(rp->host, kUnknownPort, &id, sizeof(id), &got) || got != sizeof(id)) break;
            NodusTensorDesc d{};
            if (!id || nodus_tensor_describe(id, &d) != NODUS_OK || d.rank == 0 || d.rank > 4) {
                if (id) nodus_tensor_destroy(id);
                continue;
            }
            SizeKey key{static_cast<uint64_t>(d.dtype), d.rank, 0, 0, 0, 0};
            uint64_t bytes = nodus_tensor_dtype_size(d.dtype);
            for (uint32_t a = 0; a < d.rank; ++a) { key[2 + a] = d.shape[a]; bytes *= d.shape[a]; }
            const int k = nodus::canvas_mint::class_of(bytes);
            auto& held = held_[key];
            if (refused_.count(key) || held.size() >= nodus::canvas_mint::kSizeClasses[k].depth) {
                nodus_tensor_destroy(id);
                continue;
            }
            held.push_back(id);
            if (!known_.count(key) && !asked(key)) ask(key, k);
        }

        // The requests the hook port has not taken yet, then the tensors whose size now has a row.
        while (!outbox_.empty()) {
            if (!rp->publish(rp->host, kHooksPort, &outbox_.front(), sizeof(uint64_t))) break;
            outbox_.pop_front();
        }
        for (auto it = held_.begin(); it != held_.end();) {
            auto& held = it->second;
            if (known_.count(it->first)) {
                while (!held.empty() && rp->publish(rp->host, kPassedPort, &held.front(), sizeof(uint64_t)))
                    held.pop_front();
            }
            it = held.empty() ? held_.erase(it) : std::next(it);
        }
    }

private:
    bool asked(const SizeKey& key) const {
        for (const auto& [tag, k] : pending_)
            if (k == key) return true;
        return false;
    }
    // One request: push a tensor_mint row of this size onto its class's table, its state the class's defaults.
    void ask(const SizeKey& key, int k) {
        if (mint_id_.empty() || tables_[static_cast<size_t>(k)] < 0) return;
        const uint64_t shape[4] = {key[2], key[3], key[4], key[5]};
        const std::vector<uint8_t> state = nodus::canvas_mint::mint_size_state(
            static_cast<int32_t>(key[0]), static_cast<uint32_t>(key[1]), shape, nodus::canvas_mint::kSizeClasses[k].depth);
        const uint64_t tag = ++next_tag_;
        const std::vector<uint8_t> req = nodus::canvas_hook::request(nodus::canvas_hook::Op::PushRow, tag,
                                                                     tables_[static_cast<size_t>(k)], -1, -1, -1,
                                                                     mint_id_, state.data(), state.size());
        const uint64_t rshape[1] = {req.size()};
        const uint64_t t = nodus_tensor_create(NODUS_DTYPE_U8, 1, rshape);
        if (!t) return;
        if (nodus_tensor_write(t, 0, req.data(), req.size()) != static_cast<int64_t>(req.size())) {
            nodus_tensor_destroy(t);
            return;
        }
        outbox_.push_back(t);
        pending_[tag] = key;
    }

    std::array<int32_t, kSizeClassCount> tables_{-1, -1, -1, -1, -1};
    std::string mint_id_;
    uint64_t next_tag_ = 0;
    std::map<uint64_t, SizeKey> pending_;          // request tag -> the size asked for
    std::set<SizeKey> known_, refused_;
    std::map<SizeKey, std::deque<uint64_t>> held_;  // oldest first
    std::deque<uint64_t> outbox_;                   // request tensors the hook port has not taken yet
};

}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new MintLearnerTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
