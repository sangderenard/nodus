// tensor_mint: the mint table's generator row (research case 6393486c). Owner design, 2026-11-19:
//
//   "pull preallocated tensors from a table who's sole responsibility is to take in returned tensors and pass them out
//    again cleaned or make new ones if returns aren't paying for loans, we set up a table doing that with our preferred
//    tensor size set by numeric values sent through edges to the row parameter inputs of the tensor generator row"
//
// One row mints one size. Its parameters are its stack arguments, as every Nodus row takes them: the table's Input row
// receives six numbers over edges and pushes them, dtype d0 d1 d2 d3 depth (top last). A 0 keeps the current value, so
// an idle Input row (which pushes 0) changes nothing. dtype is the Nodus tensor dtype code (2 = float64); the rank is
// the count of leading positive dims; depth is how many cleaned tensors the row keeps in hand (default 8).
//
// Returned tensors come in on the row's own port "returned" and on the stack under its parameters. Those of this row's
// size are zeroed and kept; everything else is destroyed. Owner, 2026-11-21: "change the mint trash to just trash
// anything there is no reason to have mints filtered ... there's no point to filter the garbage slot". So a mint with no
// size set is a plain trash: whatever a returns row hands it (sent files, canvas snapshots, any size) is freed. Each port "blank0".."blank7" wired to a borrowing row is kept full of blanks: the oldest kept
// tensor first, a new one only when none is kept (owner, 2026-11-19: "prefer old tensors before new ones"). Those edges
// are lossless (top_k = 0), so a full edge refuses and the tensor stays here: the loans are bounded by the edges' slots.
// The row's buffer holds depth tensors; the newest arrivals that do not fit are killed (owner, 2026-11-19).
// The returns edge feeding "returned" must hold a whole tick of the borrowing table's returns, or its backlog grows.
//
// Greedy mints (owner, 2026-12-04: "tables would hold many tensor mints that would all respond greedily to matching size
// information, they could be mixed anywhere"). A table may hold many mint rows of mixed sizes; each takes what matches
// it and leaves the rest on the stack for the rows after it:
//   size information: the six numbers on top. A row takes them when it has no size yet, when they name no size (dtype
//     and dims 0: the idle Input row's zeros, or a depth alone), or when they name its own size; six numbers naming
//     another size stay on top for the next row.
//   returns: a sized row keeps those of its size and leaves the others on the stack, oldest at the bottom, under any
//     size information it left; a row with no size is a plain trash, as before (owner, 2026-11-21).
// So a table of greedy mints ends with a mint row given no size, the trash for sizes no row keeps.
//
// A bin's gate (the canvas mint, include/canvas_mint.h): a mint row with no size whose port "passed" is connected is
// no trash. Its table is in stack loopback, so what the rows below it left on the stack last tick is still there: the
// gate hands that on, on "passed", to the next bin (what "passed" refuses stays for the next tick), then takes the
// returns waiting on "returned" and pushes them for the rows below it. New sizes are rows pushed below; nothing is
// rewired as a bin grows down.
#include "tool_api.h"
#include "value_types.h"
#include "common/tensors/abstraction/abstract_tensor_handle.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <vector>

namespace {

constexpr int32_t kBlankPorts = 8;
constexpr uint32_t kMintMagic = 0x31544E4D;   // "MNT1"
constexpr int32_t kPassedPort = 1 + kBlankPorts;   // after "returned" and blank0..blank7
constexpr const char* kBlankNames[kBlankPorts] = {"blank0", "blank1", "blank2", "blank3",
                                                   "blank4", "blank5", "blank6", "blank7"};

// One numeric stack entry as a double; false (nothing popped) at a tensor handle, an empty stack or a non-number.
bool pop_number(RawStackFrame& frame, double& out) {
    ValueTypeId tid = kInvalidValueTypeId;
    if (!raw_stack_peek_type(frame, tid)) return false;
    if (tid == ValueTypeRegistry::global().builtin(VT_ABSTRACT_TENSOR)) return false;
    const ValueType* vt = ValueTypeRegistry::global().get(tid);
    if (!vt) return false;
    if (vt->size == sizeof(float)) {
        float f = 0.0f;
        if (!raw_stack_pop_typed(frame, &f, tid)) return false;
        out = static_cast<double>(f);
        return true;
    }
    if (vt->size == sizeof(double)) {
        double d = 0.0;
        if (!raw_stack_pop_typed(frame, &d, tid)) return false;
        out = d;
        return true;
    }
    return false;
}

class TensorMintTool final : public ITool {
public:
    // The id is the plugin's ("tensor_mint") unless an image registers its own copy under another (nodus_link_rows.cpp:
    // "nodus.link.trash", the trash of a link's send tables).
    explicit TensorMintTool(const char* id = "tensor_mint") : id_(id) {}
    const char* id_cstr() const noexcept override { return id_; }
    const char* name_cstr() const noexcept override { return "Tensor mint"; }
    ToolCaps caps() const override { return static_cast<ToolCaps>(0); }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {
        for (uint64_t id : kept_) nodus_tensor_destroy(id);
        kept_.clear();
    }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Saved state: the row's size (magic "MNT1", version 1: dtype, rank, four dims, depth), not its stock. A table cloned
    // by the parallel-expansion hook (gp_canvas_module_action) carries its mints' sizes this way.
    bool serialize(OutputArchive& out) const override {
        const uint32_t head[2] = {kMintMagic, 1};
        const int32_t kind[2] = {dtype_, rank_};
        const uint64_t depth = depth_;
        return out.write(head, sizeof(head)) && out.write(kind, sizeof(kind)) &&
               out.write(shape_.data(), sizeof(uint64_t) * shape_.size()) && out.write(&depth, sizeof(depth));
    }
    bool deserialize(InputArchive& in) override {
        uint32_t head[2] = {};
        int32_t kind[2] = {};
        std::array<uint64_t, 4> shape{};
        uint64_t depth = 0;
        if (!in.read(head, sizeof(head)) || head[0] != kMintMagic || head[1] != 1 || !in.read(kind, sizeof(kind)) ||
            !in.read(shape.data(), sizeof(uint64_t) * shape.size()) || !in.read(&depth, sizeof(depth)) ||
            kind[1] < 0 || kind[1] > 4 || depth == 0)
            return false;
        dtype_ = kind[0];
        rank_ = kind[1];
        shape_ = shape;
        depth_ = static_cast<size_t>(depth);
        return true;
    }
    int32_t port_count() const override { return 1; }
    ToolPortSpec port_spec(int32_t idx) const override {
        if (idx == 0) return ToolPortSpec{ToolPortKind::Argument, 6};
        return ToolPortSpec{};
    }
    int32_t row_port_count() const override { return 2 + kBlankPorts; }
    ToolRowPort row_port(int32_t idx) const override {
        if (idx == 0) return ToolRowPort{ToolPortKind::Argument, 0.0f, 0.5f, "returned", 8};
        if (idx >= 1 && idx <= kBlankPorts) {
            const float x = 0.30f + 0.70f * static_cast<float>(idx - 1) / static_cast<float>(kBlankPorts - 1);
            return ToolRowPort{ToolPortKind::Return, x, 1.0f, kBlankNames[idx - 1], 8};
        }
        if (idx == kPassedPort) return ToolRowPort{ToolPortKind::Return, 1.0f, 0.5f, "passed", 8};
        return ToolRowPort{};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        if (!ctx.stack.raw) return;
        RawStackFrame& frame = *ctx.stack.raw;

        // Parameters: dtype d0 d1 d2 d3 depth, depth on top.
        std::array<double, 6> p{};
        for (int i = 5; i >= 0; --i) {
            double v = 0.0;
            if (!pop_number(frame, v)) break;
            p[static_cast<size_t>(i)] = v;
        }
        // Greedy: six numbers naming another size than this row's are left for the next row.
        const bool names_size = p[0] > 0.0 && (p[1] > 0.0 || p[2] > 0.0 || p[3] > 0.0 || p[4] > 0.0);
        bool pass_params = false;
        if (names_size && dtype_ > 0 && rank_ > 0) {
            int32_t rank = 0;
            std::array<uint64_t, 4> shape{};
            for (int a = 0; a < 4 && p[static_cast<size_t>(1 + a)] > 0.0; ++a)
                shape[static_cast<size_t>(rank++)] = static_cast<uint64_t>(std::llround(p[static_cast<size_t>(1 + a)]));
            pass_params = static_cast<int32_t>(std::lround(p[0])) != dtype_ || rank != rank_ ||
                          !std::equal(shape.begin(), shape.begin() + rank, shape_.begin());
        }
        const std::array<double, 6> given = p;
        if (pass_params) p = {};
        if (p[0] > 0.0) dtype_ = static_cast<int32_t>(std::lround(p[0]));
        if (p[1] > 0.0 || p[2] > 0.0 || p[3] > 0.0 || p[4] > 0.0) {
            rank_ = 0;
            for (int a = 0; a < 4 && p[static_cast<size_t>(1 + a)] > 0.0; ++a)
                shape_[static_cast<size_t>(rank_++)] = static_cast<uint64_t>(std::llround(p[static_cast<size_t>(1 + a)]));
        }
        if (p[5] > 0.0) depth_ = static_cast<size_t>(std::llround(p[5]));
        const bool sized = dtype_ > 0 && rank_ > 0;

        // A bin's gate: hand last tick's leftovers on, then put this tick's returns on the stack for the rows below.
        const ToolRowPortAccess* rp = ctx.row_ports;
        if (!sized && rp && rp->connected && rp->connected(rp->host, kPassedPort)) {
            std::vector<uint64_t> left;
            for (;;) {
                nodus::tensors::AbstractTensorHandle h{};
                ValueTypeId tid = kInvalidValueTypeId;
                if (!raw_stack_peek_type(frame, tid) || tid != ValueTypeRegistry::global().builtin(VT_ABSTRACT_TENSOR)) break;
                if (!raw_stack_pop_abstract_tensor(frame, h)) break;
                left.push_back(h.id);
            }
            std::vector<uint64_t> kept_back;
            for (auto it = left.rbegin(); it != left.rend(); ++it)   // oldest first
                if (*it && !(rp->publish && rp->publish(rp->host, kPassedPort, &*it, sizeof(uint64_t))))
                    kept_back.push_back(*it);
            for (uint64_t id : kept_back)
                if (!raw_stack_push_abstract_tensor(frame, {id})) nodus_tensor_destroy(id);
            if (rp->consume) {
                for (;;) {
                    uint64_t id = 0;
                    size_t written = 0;
                    if (!rp->consume(rp->host, 0, &id, sizeof(id), &written) || written != sizeof(id)) break;
                    if (id && !raw_stack_push_abstract_tensor(frame, {id})) nodus_tensor_destroy(id);
                }
            }
            return;
        }

        // Returns: from under the parameters and from the "returned" port. Kept if this row's size; another size is
        // left for the next row when this row has a size, and trashed when it has none.
        std::vector<uint64_t> passed;
        auto take = [&](uint64_t id) {
            if (!id) return;
            if (sized && is_my_size(id)) {
                if (nodus_tensor_zero(id, 0, 0) == NODUS_OK) kept_.push_back(id);
                else nodus_tensor_destroy(id);
            } else if (sized) {
                passed.push_back(id);
            } else {
                nodus_tensor_destroy(id);
            }
        };
        std::vector<uint64_t> from_stack;
        for (;;) {
            nodus::tensors::AbstractTensorHandle h{};
            ValueTypeId tid = kInvalidValueTypeId;
            if (!raw_stack_peek_type(frame, tid) || tid != ValueTypeRegistry::global().builtin(VT_ABSTRACT_TENSOR)) break;
            if (!raw_stack_pop_abstract_tensor(frame, h)) break;
            from_stack.push_back(h.id);
        }
        for (auto it = from_stack.rbegin(); it != from_stack.rend(); ++it) take(*it);  // bottom first
        if (ctx.row_ports && ctx.row_ports->consume) {
            for (;;) {
                uint64_t id = 0;
                size_t written = 0;
                if (!ctx.row_ports->consume(ctx.row_ports->host, 0, &id, sizeof(id), &written) || written != sizeof(id)) break;
                take(id);
            }
        }

        // What this row left: the other sizes' returns (oldest at the bottom), then the size information it passed.
        for (uint64_t id : passed)
            if (!raw_stack_push_abstract_tensor(frame, {id})) nodus_tensor_destroy(id);
        if (pass_params) {
            const ValueTypeId f64 = ValueTypeRegistry::global().builtin(VT_FLOAT64);
            for (int i = 0; i < 6; ++i) raw_stack_push_typed(frame, &given[static_cast<size_t>(i)], f64);
        }

        // Loans: keep every wired blank port full.
        if (sized && ctx.row_ports && ctx.row_ports->publish) {
            for (int32_t port = 1; port <= kBlankPorts; ++port) {
                for (;;) {
                    uint64_t id = 0;
                    if (!kept_.empty()) {
                        id = kept_.front();  // old tensors before new ones
                        kept_.pop_front();
                    } else {
                        id = nodus_tensor_create(dtype_, static_cast<uint32_t>(rank_), shape_.data());
                        if (!id) break;
                        if (nodus_tensor_zero(id, 0, 0) != NODUS_OK) { nodus_tensor_destroy(id); break; }
                    }
                    if (!ctx.row_ports->publish(ctx.row_ports->host, port, &id, sizeof(id))) {
                        kept_.push_front(id);  // refused (full, or nothing wired): it stays here, still the oldest
                        break;
                    }
                }
            }
        }
        // The buffer holds depth tensors: the newest arrivals that do not fit are killed.
        while (kept_.size() > depth_) {
            nodus_tensor_destroy(kept_.back());
            kept_.pop_back();
        }
    }

private:
    bool is_my_size(uint64_t id) const {
        NodusTensorDesc d{};
        if (nodus_tensor_describe(id, &d) != NODUS_OK) return false;
        if (d.dtype != dtype_ || static_cast<int32_t>(d.rank) != rank_) return false;
        for (int32_t a = 0; a < rank_; ++a)
            if (d.shape[a] != shape_[static_cast<size_t>(a)]) return false;
        return true;
    }

    int32_t dtype_ = 0;
    int32_t rank_ = 0;
    std::array<uint64_t, 4> shape_{};
    size_t depth_ = 8;
    std::deque<uint64_t> kept_;  // oldest at the front: lent first; newest at the back: killed first when over depth
    const char* id_;
};

}  // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new TensorMintTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
