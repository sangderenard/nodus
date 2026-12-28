#include "house/bench_cable_stock.h"
#include "house/inventory.h"
#include "house/walk_signals.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "tool_api.h"

#include <cstdio>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>

namespace studio::machines {
namespace {
class BenchCableStock final : public ITool {
    using Op = nodus::canvas_hook::Op;
    using Result = nodus::canvas_hook::Result;
public:
    const char* id_cstr() const noexcept override { return "bench_cable_stock"; }
    const char* name_cstr() const noexcept override { return "BNC to BNC cable stock"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return stock_.serialize(out); }
    bool deserialize(InputArchive& in) override { return stock_.deserialize(in); }
    int32_t row_port_count() const override { return stock_.meshes.empty()?5:stock_.plug_poses.empty()?8:9; }
    ToolRowPort row_port(int port) const override {
        switch (port) {
        case 0: return {ToolPortKind::Argument, 0.f, .2f, "hands", sizeof(ActorHand)};
        case 1: return {ToolPortKind::Argument, 0.f, .4f, "plug", sizeof(CableJackPress)};
        case 2: return {ToolPortKind::Return, 1.f, .4f, "patch request", 8};
        case 3: return {ToolPortKind::Argument, 0.f, .8f, "patch result", 8};
        case 4: return {ToolPortKind::Return, 1.f, .8f, "stock remaining", sizeof(InventoryEdit)};
        case 5: return {ToolPortKind::Return, 1.f, .2f, "cable work", 8};
        case 6: return {ToolPortKind::Argument, 0.f, .6f, "cable receipt", 8};
        case 7: return {ToolPortKind::Return, 1.f, .6f, "jacket mesh", 8};
        case 8: return {ToolPortKind::Return, 1.f, .85f, "fitted plugs", sizeof(WalkEdit)};
        default: return {};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        if (!context.row_ports) return;
        const auto& p = *context.row_ports;
        for (ActorHand hand{}; take(p, 0, hand);) {
            hands_.hear(hand);
            if (loose_ && loose_->actor == hand.actor && hand.item != (automatic_ ? stock_.crimper : stock_.item)) loose_.reset();
        }
        for (std::uint64_t tensor{}; take(p, 3, tensor);) {
            Result reply{};
            const auto size = nodus_tensor_read(tensor, 0, &reply, sizeof(reply));
            nodus_tensor_destroy(tensor);
            if (!pending_ || size != sizeof(reply) || reply.magic != nodus::canvas_hook::kResultMagic ||
                reply.op != std::uint32_t(Op::PatchInput) || reply.tag != ticket_) continue;
            if (reply.status == 1) {
                stock_.jacks[pending_->first].occupied = stock_.jacks[pending_->second].occupied = true;
                if (automatic_) {
                    stock_.spool_m -= cut_m_;
                    stock_.ends -= 2;
                    std::fprintf(stderr, "[wire factory] cut %.4f m and consumed two BNC ends (%.4f m and %u ends remain)\n",
                                 cut_m_, stock_.spool_m, stock_.ends);
                } else --stock_.remaining;
                if (!stock_.meshes.empty()) keep_fit(*pending_);
                loose_.reset();
                std::fprintf(stderr, "[bench BNC] connected edge %d, %u leads remain\n", reply.value, stock_.remaining);
            } else {
                std::fprintf(stderr, "[bench BNC] the canvas refused the connection\n");
                hide_preview();
            }
            pending_.reset();
        }
        if (!stock_.meshes.empty()) {
            while (restore_slot_ < stock_.installed) {
                const auto size = 16 + std::size_t(stock_.meshes[restore_slot_].capacity) * 24;
                if (restore_at_ > stock_.laid_meshes.size() || size > stock_.laid_meshes.size() - restore_at_) break;
                if (!send(p, 7, stock_.laid_meshes.data() + restore_at_, size)) break;
                ++restore_slot_;
                restore_at_ += size;
            }
            read_fit(p);
            if (!queued_mesh_.empty() && send(p, 7, queued_mesh_.data(), queued_mesh_.size())) queued_mesh_.clear();
            if (fitting_ && !waiting_) {
                if (cut_m_ > 0.) {
                    if (queued_mesh_.empty() && prefit_) {
                        keep_fit(*fitting_);
                        std::fprintf(stderr,"[bench BNC] settled preconnected lead at %.4f m\n",cut_m_);
                        ++stock_.next_prewired;
                        fitting_.reset();
                        prefit_=false;
                    } else if (queued_mesh_.empty() && patch(p, *fitting_)) fitting_.reset();
                } else {
                    constexpr std::uint8_t advance = 0;
                    waiting_ = send(p, 5, &advance, sizeof(advance));
                }
            }
            if (!fitting_ && !pending_ && stock_.next_prewired<stock_.prewired.size()) {
                const auto& wire=stock_.prewired[stock_.next_prewired];
                if (begin_fit(p,{wire[0],wire[1]},true)) prefit_=true;
            }
        }
        for (CableJackPress press{}; take(p, 1, press);) connect(p, press);
        dress_plugs(p);
        if (stock_.remaining != told_) {
            const InventoryEdit edit{InventoryEdit::stock_quantity, {}, stock_.item - 1, stock_.remaining};
            if (p.can_publish(p.host, 4, 1) && p.publish(p.host, 4, &edit, sizeof(edit))) told_ = stock_.remaining;
        }
    }

private:
    template<class T>
    static bool take(const ToolRowPortAccess& p, int pin, T& value) {
        std::size_t bytes{};
        return p.consume(p.host, pin, &value, sizeof(value), &bytes) && bytes == sizeof(value);
    }
    static bool send(const ToolRowPortAccess& p, int pin, const void* data, std::size_t size) {
        if (!p.can_publish(p.host, pin, 1)) return false;
        const std::uint64_t shape[]{size};
        const auto handle = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
        if (!handle) return false;
        if (nodus_tensor_write(handle, 0, data, size) == std::int64_t(size) &&
            p.publish(p.host, pin, &handle, sizeof(handle))) return true;
        nodus_tensor_destroy(handle);
        return false;
    }
    using Plugs = std::pair<std::uint32_t, std::uint32_t>;
    void keep_fit(const Plugs& plugs) {
        stock_.cut_lengths_m.push_back(cut_m_);
        stock_.laid_meshes.insert(stock_.laid_meshes.end(),final_mesh_.begin(),final_mesh_.end());
        restore_at_=stock_.laid_meshes.size();
        restore_slot_=++stock_.installed;
        if (!stock_.attached.empty()) {
            stock_.attached[plugs.first]=stock_.attached[plugs.second]=1;
        }
    }
    void dress_plugs(const ToolRowPortAccess& p) {
        dressed_.resize(stock_.attached.size());
        const auto& preview=fitting_?fitting_:pending_;
        for (std::size_t slot=0;slot<dressed_.size();++slot) {
            const bool shown=stock_.attached[slot] || (preview && (preview->first==slot || preview->second==slot));
            if (dressed_[slot]==shown) continue;
            WalkEdit dress;
            dress.index=stock_.plug_poses[slot];
            dress.values[0]=dress.values[5]=dress.values[10]=shown?1.:0.;
            dress.values[15]=1.;
            if (!p.can_publish(p.host,8,1) || !p.publish(p.host,8,&dress,sizeof(dress))) break;
            dressed_[slot]=shown;
        }
    }
    void read_fit(const ToolRowPortAccess& p) {
        for (std::uint64_t tensor{}; take(p, 6, tensor);) {
            NodusTensorDesc desc{};
            std::vector<std::uint8_t> bytes;
            if (nodus_tensor_describe(tensor, &desc) == NODUS_OK && desc.total_bytes >= 12 && desc.total_bytes <= 1'000'000) {
                bytes.resize(desc.total_bytes);
                if (nodus_tensor_read(tensor, 0, bytes.data(), bytes.size()) != std::int64_t(bytes.size())) bytes.clear();
            }
            nodus_tensor_destroy(tensor);
            if (!fitting_ || !waiting_) continue;
            waiting_ = false;
            std::uint32_t status = 2;
            double length{};
            if (bytes.size() >= 12) {
                std::memcpy(&status, bytes.data(), 4);
                std::memcpy(&length, bytes.data() + 4, 8);
            }
            const auto mesh_bytes = 16 + std::size_t(stock_.meshes[stock_.installed].capacity) * 24;
            if (status > 1 || (status == 1 && (bytes.size() != mesh_bytes + 12 || !(length > 0.) || !std::isfinite(length) ||
                (!prefit_ && (automatic_ ? length > stock_.spool_m || stock_.ends < 2 : length != stock_.lead_m))))) {
                std::fprintf(stderr, "[wire factory] cannot fit this cable with the available stock\n");
                hide_preview();
                fitting_.reset();
                if (prefit_) { ++stock_.next_prewired; prefit_=false; }
                continue;
            }
            if (bytes.size() == mesh_bytes + 12) queued_mesh_.assign(bytes.begin() + 12, bytes.end());
            if (status == 1) { cut_m_ = length; final_mesh_ = queued_mesh_; }
        }
    }
    void hide_preview() {
        if (stock_.installed >= stock_.meshes.size()) return;
        const auto& mesh = stock_.meshes[stock_.installed];
        queued_mesh_.assign(16 + std::size_t(mesh.capacity) * 24, 0);
        std::memcpy(queued_mesh_.data(), &mesh.first, 4);
        std::memcpy(queued_mesh_.data() + 4, &mesh.capacity, 4);
        const std::uint64_t revision = (std::uint64_t{3} << 62) | ++ticket_;
        std::memcpy(queued_mesh_.data() + 8, &revision, 8);
    }
    void connect(const ToolRowPortAccess& p, const CableJackPress& press) {
        const auto held = hands_.of(press.actor);
        const bool automatic = stock_.crimper > 0 && held == stock_.crimper;
        if (pending_ || fitting_ || stock_.next_prewired<stock_.prewired.size() || (automatic ? stock_.ends < 2 || stock_.spool_m <= 0. : !stock_.remaining || held != stock_.item) || press.jack >= stock_.jacks.size() ||
            stock_.jacks[press.jack].occupied) return;
        if (!loose_ || automatic_ != automatic) { loose_ = press; automatic_ = automatic; return; }
        if (loose_->actor != press.actor || loose_->jack == press.jack) return;
        const auto& first = stock_.jacks[loose_->jack];
        const auto& next = stock_.jacks[press.jack];
        if (first.output == next.output) return;
        const Plugs plugs = first.output ? Plugs{loose_->jack, press.jack} : Plugs{press.jack, loose_->jack};
        if (stock_.meshes.empty()) { patch(p, plugs); return; }
        begin_fit(p,plugs,automatic_);
    }
    bool begin_fit(const ToolRowPortAccess& p,const Plugs& plugs,bool automatic) {
        if (stock_.installed >= stock_.meshes.size()) return false;
        const auto& mesh = stock_.meshes[stock_.installed];
        std::array<std::uint8_t, 24 + 15 * sizeof(double)> packet{};
        const std::uint32_t header[]{mesh.first, mesh.capacity, automatic, 0};
        std::memcpy(packet.data(), header, sizeof(header));
        std::memcpy(packet.data() + 16, &stock_.lead_m, 8);
        std::memcpy(packet.data() + 24, stock_.poses[plugs.first].data(), 48);
        std::memcpy(packet.data() + 72, stock_.poses[plugs.second].data(), 48);
        std::memcpy(packet.data() + 120, mesh.origin.data(), 24);
        if (!send(p,5,packet.data(),packet.size())) return false;
        fitting_=plugs;
        waiting_=true;
        cut_m_=0.;
        return true;
    }
    bool patch(const ToolRowPortAccess& p, const Plugs& plugs) {
        const auto& from = stock_.jacks[plugs.first];
        const auto& into = stock_.jacks[plugs.second];
        const nodus::canvas_hook::PatchNormal normal{into.normal, into.normal_contact, from.normal, from.normal_contact};
        const auto request = nodus::canvas_hook::request(Op::PatchInput, ++ticket_, from.module, from.contact,
                                                         into.module, into.contact, "bnc", &normal, sizeof(normal));
        if (!send(p, 2, request.data(), request.size())) return false;
        pending_ = plugs;
        loose_.reset();
        return true;
    }
    BenchCableStockSettings stock_;
    ActorHands hands_;
    std::optional<CableJackPress> loose_;
    std::optional<Plugs> fitting_, pending_;
    std::vector<std::uint8_t> queued_mesh_, final_mesh_, dressed_;
    std::size_t restore_slot_{}, restore_at_{};
    double cut_m_{};
    bool automatic_{}, waiting_{}, prefit_{};
    std::uint64_t ticket_{};
    std::uint32_t told_{std::numeric_limits<std::uint32_t>::max()};
};
}
}
HOUSE_ROW_PLUGIN(new studio::machines::BenchCableStock)
